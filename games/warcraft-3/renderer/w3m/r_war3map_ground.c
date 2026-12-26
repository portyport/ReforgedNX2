#include "r_war3map.h"
#include "../mdx/r_mdx.h"
#include "../r_hd.h"
#include "renderer/r_game.h"
#include "renderer/r_shader.h"

typedef struct { spriteState_t base; vec2_t textureSize; } w3ShadowState_t;
typedef struct { shaderProg_t prog; w3ShadowState_t state; } w3ShadowShader_t;
static w3ShadowShader_t w3_shadow_shader; /* Classic (default) shadow splat shader compiled with BZ_CLASSIC_ONLY */
static w3ShadowShader_t w3_shadow_shader_enhanced;
static shader_desc_t w3_shadow_desc;
static char const w3_shadow_fragment[] =
    BZ_ENHANCED_FOG_GLSL
    "vec4 frag() {\n"
    /* A virtual transparent texel, rather than CLAMP_TO_EDGE followed by a
     * hard crop, preserves opaque edge pixels and lets them fade outside. */
    "  vec2 edge = clamp(min(v_texcoord, vec2(1.0) - v_texcoord) * u_textureSize + vec2(0.5), 0.0, 1.0);\n"
    "  float alpha = texture(u_texture, v_texcoord).a * v_color.a * edge.x * edge.y;\n"
    "  vec4 col = vec4(0.0, 0.0, 0.0, alpha);\n"
    BZ_SCENE_FOG_GLSL
    "  return col;\n"
    "}\n";

#define GROUND_SEGMENT_SIZE 8

texture_t const *g_groundTextures[MAX_MAP_LAYERS] = { NULL };
static bool g_warn_missing_terrain_art[MAX_MAP_LAYERS];
/* Whole-map ground buffer plus the first vertex of each segment's slice (segment count + 1 entries). */
typedef struct { maplayer_t *layer; uint32_t *first; uint32_t columns, rows; } groundBatch_t;
static groundBatch_t g_groundBatches[GROUND_BATCHES];
static box3_t *g_groundSegmentBounds;
static bool *g_groundSegmentVisible;
static uint32_t g_groundSegmentColumns, g_groundSegmentRows;
/* Cached W3E_CELL_GROUND lookup per cell ((width-1)*(height-1) bytes); rebuilt on map load/retile and
 * refreshed on terrain edits so splat generation never re-runs W3E_ClassifyGridCell per tile. */
static struct {
    war3map_t const *map;
    uint32_t width, height;
    uint8_t *ground;
} g_tile_ground;
typedef struct {
    size_t index;
    uint32_t generation;
    vec3_t normal;
} terrainNormalCacheEntry_t;
static terrainNormalCacheEntry_t *terrain_normal_cache;
static size_t terrain_normal_cache_capacity, terrain_normal_cache_count;
static uint32_t terrain_normal_cache_generation;
static war3map_t const *terrain_normal_cache_map;
static bool terrain_normal_cache_active, terrain_normal_cache_warned;
typedef struct {
    war3map_t const *map;
    mapsegment_t const *segments;
    size_t cell_count;
    size_t *offsets;
    vec3_t const **triangles;
    size_t triangle_count;
    bool ready, failed;
} cliffSplatIndex_t;
static cliffSplatIndex_t cliff_splat_index;

#ifdef WC3_TERRAIN_NORMAL_TESTS
static uint32_t terrain_normal_cache_hits, terrain_normal_cache_misses;
#endif

splat_shader_t *R_W3ShadowShader(texture_t const *texture) {
    bool const enhanced = tr.scene.mode == LIGHTING_ENHANCED;
    w3ShadowShader_t *target = enhanced ? &w3_shadow_shader_enhanced : &w3_shadow_shader;
    if (!target->prog.progid) {
        if (!w3_shadow_desc.Name) {
            uint32_t i = 0;
            w3_shadow_desc = sd_shadow_splat;
            w3_shadow_desc.Name = "wc3_shadow_splat";
            w3_shadow_desc.FragmentBody = w3_shadow_fragment;
            while (w3_shadow_desc.Uniforms[i].name) i++;
            w3_shadow_desc.Uniforms[i] = (shaderUniform_t){ .name = "u_textureSize",
                .offset = offsetof(w3ShadowState_t, textureSize),
                .type = UT_FLOAT_VEC2, .precision = PRECISION_HIGH };
        }
        R_LoadShader(&w3_shadow_desc, enhanced ? NULL : "#define BZ_CLASSIC_ONLY 1\n", target);
    }
    target->state.textureSize = (vec2_t){ texture->width, texture->height };
    target->state.base.fogEnable = tr.viewDef.fogEnable && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL);
    target->state.base.fogColor = tr.viewDef.fogColor;
    target->state.base.fogParams = R_SceneFogParams(&tr.viewDef);
    target->state.base.fogShape = R_SceneFogShape(&tr.viewDef);
    target->state.base.scene = tr.scene;
    return R_SPLAT_SHADER(target);
}

void R_W3ShutdownShadowShader(void) {
    if (w3_shadow_shader.prog.progid) R_DeleteShader(&w3_shadow_shader.prog);
    if (w3_shadow_shader_enhanced.prog.progid) R_DeleteShader(&w3_shadow_shader_enhanced.prog);
    memset(&w3_shadow_shader, 0, sizeof(w3_shadow_shader));
    memset(&w3_shadow_shader_enhanced, 0, sizeof(w3_shadow_shader_enhanced));
}

static size_t R_TerrainNormalCacheSlot(size_t index, size_t capacity) {
    return (size_t)(((uint64_t)index * UINT64_C(11400714819323198485)) & (capacity - 1));
}

static bool R_GrowTerrainNormalCache(void) {
    size_t capacity = terrain_normal_cache_capacity ? terrain_normal_cache_capacity * 2 : 256;
    terrainNormalCacheEntry_t *entries;
    if (capacity < terrain_normal_cache_capacity || capacity > SIZE_MAX / sizeof(*entries)) return false;
    entries = ri.MemAlloc(capacity * sizeof(*entries));
    if (!entries) return false;
    memset(entries, 0, capacity * sizeof(*entries));
    if (terrain_normal_cache) {
        for (size_t i = 0; i < terrain_normal_cache_capacity; i++) {
            terrainNormalCacheEntry_t const *old = &terrain_normal_cache[i];
            if (old->generation != terrain_normal_cache_generation) continue;
            size_t slot = R_TerrainNormalCacheSlot(old->index, capacity);
            while (entries[slot].generation == terrain_normal_cache_generation)
                slot = (slot + 1) & (capacity - 1);
            entries[slot] = *old;
        }
        ri.MemFree(terrain_normal_cache);
    }
    terrain_normal_cache = entries;
    terrain_normal_cache_capacity = capacity;
    return true;
}

void R_BeginTerrainNormalCache(war3map_t const *map) {
    terrain_normal_cache_active = map != NULL;
    terrain_normal_cache_map = map;
    terrain_normal_cache_count = 0;
    if (++terrain_normal_cache_generation == 0) {
        if (terrain_normal_cache)
            memset(terrain_normal_cache, 0,
                terrain_normal_cache_capacity * sizeof(*terrain_normal_cache));
        terrain_normal_cache_generation = 1;
    }
}

void R_EndTerrainNormalCache(void) {
    terrain_normal_cache_active = false;
    terrain_normal_cache_map = NULL;
}

void R_ResetTerrainNormalCache(void) {
    SAFE_DELETE(terrain_normal_cache, ri.MemFree);
    terrain_normal_cache_capacity = terrain_normal_cache_count = 0;
    terrain_normal_cache_generation = 0;
    terrain_normal_cache_map = NULL;
    terrain_normal_cache_active = terrain_normal_cache_warned = false;
}

/* The layers themselves belong to g_groundLayers and are freed with it; only the range tables live here. */
void R_ResetGroundTextures(void) {
    R_InvalidateSplatGeometryCache();
    FOR_LOOP(i, GROUND_BATCHES) SAFE_DELETE(g_groundBatches[i].first, ri.MemFree);
    SAFE_DELETE(g_groundSegmentBounds, ri.MemFree);
    SAFE_DELETE(g_groundSegmentVisible, ri.MemFree);
    SAFE_DELETE(g_tile_ground.ground, ri.MemFree);
    memset(&g_tile_ground, 0, sizeof(g_tile_ground));
    g_groundSegmentColumns = g_groundSegmentRows = 0;
    memset(g_groundBatches, 0, sizeof(g_groundBatches));
    memset(g_groundTextures, 0, sizeof(g_groundTextures));
    memset(g_warn_missing_terrain_art, 0, sizeof(g_warn_missing_terrain_art));
}

#define GROUND_VERTEX_BUFFER_CAPACITY (SEGMENT_SIZE * SEGMENT_SIZE * 6)
#define SPLAT_TILE_MAX_VERTICES 30 // vertices; two clipped terrain triangles can each form a seven-corner polygon

static vertex_t ground_vertex_buffer[GROUND_VERTEX_BUFFER_CAPACITY];
static vertex_t *ground_current_vertex = NULL;

vec3_t R_GetVertexPosition(war3map_t const *map, uint32_t x, uint32_t y, bool useLevel) {
    war3mapVertex_t const *vert = GetWar3MapVertex(map, x, y);
    float level = useLevel ? vert->level * TILE_SIZE - HEIGHT_COR : 0;
    if (useLevel && vert->ramp && vert->cliffVariation) {
        level += 0.5 * TILE_SIZE;
    }
    float z = DECODE_HEIGHT(vert->accurate_height) + level;
    if (map == tr.world && w3_terrain_offsets_active)
        z += R_W3TerrainOffsetAtPoint(map->center.x + x * TILE_SIZE, map->center.y + y * TILE_SIZE);
    return (vec3_t) {
        .x = map->center.x + x * TILE_SIZE,
        .y = map->center.y + y * TILE_SIZE,
        .z = z,
    };
}

static float r_war3_normal_height(void const *data, uint32_t x, uint32_t y) {
    return R_GetVertexPosition(data, x, y, false).z;
}

vec3_t R_GetVertexNormal(war3map_t const *map, uint32_t x, uint32_t y) {
    terrainNormals_t grid = { map, r_war3_normal_height, map->width, map->height, TILE_SIZE };
    size_t index;
    if (!terrain_normal_cache_active || map != terrain_normal_cache_map)
        return R_TerrainGridNormal(&grid, x, y);
    index = (size_t)x + (size_t)y * map->width;
    if (!terrain_normal_cache_capacity ||
        terrain_normal_cache_count >= terrain_normal_cache_capacity - terrain_normal_cache_capacity / 4 - 1) {
        if (!R_GrowTerrainNormalCache() && !terrain_normal_cache_warned) {
            fprintf(stderr, "WC3 renderer: unable to grow terrain normal cache; calculating normals directly\n");
            terrain_normal_cache_warned = true;
        }
    }
    if (!terrain_normal_cache_capacity)
        return R_TerrainGridNormal(&grid, x, y);
    {
        size_t slot = R_TerrainNormalCacheSlot(index, terrain_normal_cache_capacity);
        for (size_t n = 0; n < terrain_normal_cache_capacity; n++) {
            terrainNormalCacheEntry_t *entry = &terrain_normal_cache[slot];
            if (entry->generation == terrain_normal_cache_generation && entry->index == index) {
#ifdef WC3_TERRAIN_NORMAL_TESTS
                terrain_normal_cache_hits++;
#endif
                return entry->normal;
            }
            if (entry->generation != terrain_normal_cache_generation) {
                entry->index = index;
                entry->generation = terrain_normal_cache_generation;
                entry->normal = R_TerrainGridNormal(&grid, x, y);
                terrain_normal_cache_count++;
#ifdef WC3_TERRAIN_NORMAL_TESTS
                terrain_normal_cache_misses++;
#endif
                return entry->normal;
            }
            slot = (slot + 1) & (terrain_normal_cache_capacity - 1);
        }
    }
    if (!terrain_normal_cache_warned) {
        fprintf(stderr, "WC3 renderer: terrain normal cache is full; calculating normals directly\n");
        terrain_normal_cache_warned = true;
    }
    return R_TerrainGridNormal(&grid, x, y);
}

/* The picture whose cells a ground's tiles take: Reforged's where there is one. */
static texture_t const *R_GroundPicture(uint32_t ground) {
    hdTextures_t set;
    return R_HdTextures(g_groundTextures[ground], &set) ? set.color : g_groundTextures[ground];
}

/* The ground that hides layer 0 and all else beneath it in a cell, or 0: the lowest one there, where its art lets nothing
 * through. Such a tile is drawn as layer 0 is, without blending, and layer 0 leaves the cell out. On Reforged's maps that
 * is most of them, and each cost a whole lit pixel that nobody saw. */
static uint32_t R_GroundCovers(war3map_t const *map, uint32_t x, uint32_t y, war3mapVertex_t const tile[4]) {
    uint32_t const low = MIN(MIN(tile[0].ground, tile[1].ground), MIN(tile[2].ground, tile[3].ground));
    texture_t const *art = low ? R_GroundPicture(low) : NULL;
    if (!art || !art->whole_cells) return 0;
    vertex_t quad[6];
    SetTileUV(GetWar3MapVertex(map, x, y), 15, quad, art);
    /* A square atlas is four cells wide, an extended one eight: a cell is one or two of the picture's eight columns. */
    float const left = quad[0].texcoord.x, wide = quad[1].texcoord.x - left;
    uint32_t const row = (uint32_t)((quad[0].texcoord.y + quad[2].texcoord.y) * 2.0f) * 8;
    uint32_t const parts = 1u << (row + (uint32_t)((left + wide * 0.25f) * 8.0f)) | 1u << (row + (uint32_t)((left + wide * 0.75f) * 8.0f));
    return (art->whole_cells & parts) == parts ? low : 0;
}

static void R_MakeTile(war3map_t const *map, uint32_t x, uint32_t y, uint32_t batch, texture_t const *texture) {
    struct War3MapVertex tile[4];
    uint32_t const ground = batch % MAX_MAP_LAYERS;
    GetTileVertices(x, y, map, tile);
    int _tile = GetTile(tile, ground);
    if (_tile == 15) {
        uint32_t const covers = R_GroundCovers(map, x, y, tile);
        if (batch >= GROUND_WHOLE ? !ground || covers != ground : covers && (!ground || covers == ground)) return;
    } else if (batch >= GROUND_WHOLE) return;
    /* Special doodads replace cliff meshes; the authored ground remains beneath the cave. */
    if (!_tile || !R_TileHasGround(map, x, y))
        return;
    
    vec3_t const p[] = {
        R_GetVertexPosition(map, x, y, true),
        R_GetVertexPosition(map, x + 1, y, true),
        R_GetVertexPosition(map, x + 1, y + 1, true),
        R_GetVertexPosition(map, x, y + 1, true),
    };

    vec3_t const n[] = {
        R_GetVertexNormal(map, x, y),
        R_GetVertexNormal(map, x + 1, y),
        R_GetVertexNormal(map, x + 1, y + 1),
        R_GetVertexNormal(map, x, y + 1),
    };

    /* Fix (#3130): the ground used to darken with the water level above it, also where no water lies, so dry ground
     * with a level left in its vertices showed dark patches. 1.29.2 colours neither the bed nor dry ground. */
    struct vertex geom[] = {
        { .position = p[0], .texcoord = {0, 0}, .normal = n[0], .color = COLOR32_WHITE, },
        { .position = p[1], .texcoord = {1, 0}, .normal = n[1], .color = COLOR32_WHITE, },
        { .position = p[2], .texcoord = {1, 1}, .normal = n[2], .color = COLOR32_WHITE, },
        { .position = p[0], .texcoord = {0, 0}, .normal = n[0], .color = COLOR32_WHITE, },
        { .position = p[2], .texcoord = {1, 1}, .normal = n[2], .color = COLOR32_WHITE, },
        { .position = p[3], .texcoord = {0, 1}, .normal = n[3], .color = COLOR32_WHITE, },
    };
    
    if (texture) {
        SetTileUV(GetWar3MapVertex(map, x, y), _tile, geom, texture);
    }

    memcpy(ground_current_vertex, geom, sizeof(geom));
    ground_current_vertex += sizeof(geom) / sizeof(vertex_t);
}

static void R_EnsureTileGroundCache(war3map_t const *map) {
    if (!map || map->width < 2 || map->height < 2) return;
    if (g_tile_ground.map == map && g_tile_ground.ground &&
        g_tile_ground.width == map->width && g_tile_ground.height == map->height) return;
    SAFE_DELETE(g_tile_ground.ground, ri.MemFree);
    size_t const w = map->width - 1, h = map->height - 1;
    uint8_t *buf = ri.MemAlloc(w * h);
    if (!buf) { memset(&g_tile_ground, 0, sizeof(g_tile_ground)); return; }
    FOR_LOOP(y, h) FOR_LOOP(x, w) buf[x + y * w] = R_TileHasGround(map, (int)x, (int)y) ? 1 : 0;
    g_tile_ground.map = map; g_tile_ground.width = map->width; g_tile_ground.height = map->height;
    g_tile_ground.ground = buf;
}

static bool R_TileAcceptsSplat(war3map_t const *map, uint32_t x, uint32_t y) {
    /* Splats follow the same ground ownership as base tiles. */
    if (g_tile_ground.map == map && g_tile_ground.ground &&
        x + 1 < g_tile_ground.width && y + 1 < g_tile_ground.height)
        return g_tile_ground.ground[x + y * (g_tile_ground.width - 1)] != 0;
    return R_TileHasGround(map, x, y);
}

void R_ResetCliffSplatIndex(void) {
    SAFE_DELETE(cliff_splat_index.offsets, ri.MemFree);
    SAFE_DELETE(cliff_splat_index.triangles, ri.MemFree);
    memset(&cliff_splat_index, 0, sizeof(cliff_splat_index));
}

/* Share the original UV/triangle layout with Blight and the unclipped splat
 * path. A partially covered splat only needs the positions, not these UVs. */
static void R_BuildSplatQuadFromCorners(vec3_t const p[4], vec2_t const *mins,
                                        float width, float height, color32_t color,
                                        vertex_t *geom) {
    vec2_t const uv[] = {
        { (p[0].x - mins->x) / width, 1 - (p[0].y - mins->y) / height },
        { (p[1].x - mins->x) / width, 1 - (p[1].y - mins->y) / height },
        { (p[2].x - mins->x) / width, 1 - (p[2].y - mins->y) / height },
        { (p[3].x - mins->x) / width, 1 - (p[3].y - mins->y) / height },
    };
    vec3_t const normal = { 0, 0, 1 };
    vertex_t const quad[] = {
        { .position = p[0], .texcoord = uv[0], .normal = normal, .color = color },
        { .position = p[1], .texcoord = uv[1], .normal = normal, .color = color },
        { .position = p[2], .texcoord = uv[2], .normal = normal, .color = color },
        { .position = p[0], .texcoord = uv[0], .normal = normal, .color = color },
        { .position = p[2], .texcoord = uv[2], .normal = normal, .color = color },
        { .position = p[3], .texcoord = uv[3], .normal = normal, .color = color },
    };
    memcpy(geom, quad, sizeof(quad));
}


static void R_BuildSplatQuad(war3map_t const *map, uint32_t x, uint32_t y,
                             vec2_t const *mins, float width, float height,
                             color32_t color, vertex_t *geom) {
    vec3_t const p[4] = {
        R_GetVertexPosition(map, x, y, true),
        R_GetVertexPosition(map, x + 1, y, true),
        R_GetVertexPosition(map, x + 1, y + 1, true),
        R_GetVertexPosition(map, x, y + 1, true),
    };
    R_BuildSplatQuadFromCorners(p, mins, width, height, color, geom);
}
/* Clip in world XY while interpolating Z on each original terrain triangle.
 * Keep axis selection outside the vertex loop; this runs for every edge of
 * the many moving-shadow triangles that need clipping. */
#define DEFINE_SPLAT_CLIP(axis_, coord_, hit_) \
static inline uint32_t R_ClipSplatPoly##axis_(vec3_t const *src, vec3_t *dst, uint32_t count, float edge, bool above) { \
    vec3_t const *prev = &src[count - 1]; \
    float pv = prev->coord_; \
    bool pin = above ? pv >= edge : pv <= edge; \
    uint32_t out = 0; \
    FOR_LOOP(i, count) { \
        vec3_t const *cur = &src[i]; \
        float cv = cur->coord_; \
        bool cin = above ? cv >= edge : cv <= edge; \
        if (pin != cin && pv != edge && cv != edge) { \
            float t = (edge - pv) / (cv - pv); \
            dst[out++] = (hit_); \
        } \
        if (cin) dst[out++] = *cur; \
        prev = cur; pv = cv; pin = cin; \
    } \
    return out; \
}
DEFINE_SPLAT_CLIP(X, x, ((vec3_t){edge, prev->y + (cur->y - prev->y) * t, prev->z + (cur->z - prev->z) * t}))
DEFINE_SPLAT_CLIP(Y, y, ((vec3_t){prev->x + (cur->x - prev->x) * t, edge, prev->z + (cur->z - prev->z) * t}))
#undef DEFINE_SPLAT_CLIP

typedef struct {
    war3map_t const *map;
    uint32_t x, y;
    vec2_t const *mins, *uv_mins, *uv_maxs;
    float width, height;
    color32_t color;
} splatTileParams_t;

enum {
    SPLAT_CLIP_MIN_X = 1u << 0,
    SPLAT_CLIP_MAX_X = 1u << 1,
    SPLAT_CLIP_MIN_Y = 1u << 2,
    SPLAT_CLIP_MAX_Y = 1u << 3,
    SPLAT_CLIP_ALL = SPLAT_CLIP_MIN_X | SPLAT_CLIP_MAX_X | SPLAT_CLIP_MIN_Y | SPLAT_CLIP_MAX_Y,
};
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
static bool test_splat_force_all_clip_edges;
#endif

/* Match LerpNumber's arithmetic while keeping the hot per-vertex UV mapping
 * local to this translation unit instead of calling through libshared. */
static inline float R_SplatLerpNumber(float a, float b, float t) {
    return a * (1.0f - t) + b * t;
}

/* Clip real receiver triangles in XY while retaining their authored Z. The
 * same operation serves base tiles and the cliff meshes replacing their cells. */
static inline void R_WriteSplatVertex(vertex_t *dst, vec3_t pos, float u, float v, color32_t color) {
    dst->position = pos;
    dst->texcoord.x = u;
    dst->texcoord.y = v;
    dst->normal.x = 0.0f;
    dst->normal.y = 0.0f;
    dst->normal.z = 1.0f;
    dst->color = color;
    dst->skin[0] = dst->skin[1] = dst->skin[2] = dst->skin[3] = 0;
    dst->boneWeight[0] = dst->boneWeight[1] = dst->boneWeight[2] = dst->boneWeight[3] = 0;
}

static void R_EmitSplatTriangle(splatTileParams_t const *params, vec3_t const triangle[3],
                               vec2_t const *clip_mins, vec2_t const *clip_maxs,
                               uint32_t clip_edges) {
    float const inv_w = 1.0f / params->width, inv_h = 1.0f / params->height;
    float const mx = params->mins->x, my = params->mins->y;
    float const u0 = params->uv_mins->x, u1 = params->uv_maxs->x;
    float const v0 = params->uv_mins->y, v1 = params->uv_maxs->y;
    color32_t const color = params->color;
    /* Most terrain triangles lie wholly within the current shadow rectangle.
     * Avoid four polygon-clipping passes for that common case. */
    if (triangle[0].x >= clip_mins->x && triangle[0].x <= clip_maxs->x &&
        triangle[1].x >= clip_mins->x && triangle[1].x <= clip_maxs->x &&
        triangle[2].x >= clip_mins->x && triangle[2].x <= clip_maxs->x &&
        triangle[0].y >= clip_mins->y && triangle[0].y <= clip_maxs->y &&
        triangle[1].y >= clip_mins->y && triangle[1].y <= clip_maxs->y &&
        triangle[2].y >= clip_mins->y && triangle[2].y <= clip_maxs->y) {
        FOR_LOOP(i, 3) {
            vec3_t const point = triangle[i];
            R_WriteSplatVertex(ground_current_vertex++, point,
                R_SplatLerpNumber(u0, u1, (point.x - mx) * inv_w),
                R_SplatLerpNumber(v0, v1, 1.0f - (point.y - my) * inv_h), color);
        }
        return;
    }
    vec3_t a[8], b[8], *poly = a, *scratch = b;
    float min_x = MIN(triangle[0].x, MIN(triangle[1].x, triangle[2].x));
    float max_x = MAX(triangle[0].x, MAX(triangle[1].x, triangle[2].x));
    float min_y = MIN(triangle[0].y, MIN(triangle[1].y, triangle[2].y));
    float max_y = MAX(triangle[0].y, MAX(triangle[1].y, triangle[2].y));
    uint32_t n = 3;
    a[0] = triangle[0]; a[1] = triangle[1]; a[2] = triangle[2];
#define CLIP_SPLAT_EDGE(clip_fn_, edge_, above_, reject_, skip_, bounds_) do { \
        float const edge_value = (edge_); \
        if (n && (reject_)) { n = 0; } \
        else if (n && !(skip_)) { \
            n = clip_fn_(poly, scratch, n, edge_value, (above_)); \
            vec3_t *swap = poly; poly = scratch; scratch = swap; \
            bounds_; \
        } \
    } while (0)
    if (clip_edges & SPLAT_CLIP_MIN_X)
        CLIP_SPLAT_EDGE(R_ClipSplatPolyX, clip_mins->x, true, max_x < clip_mins->x, min_x >= clip_mins->x, min_x = clip_mins->x);
    if (clip_edges & SPLAT_CLIP_MAX_X)
        CLIP_SPLAT_EDGE(R_ClipSplatPolyX, clip_maxs->x, false, min_x > clip_maxs->x, max_x <= clip_maxs->x, max_x = clip_maxs->x);
    if (clip_edges & SPLAT_CLIP_MIN_Y)
        CLIP_SPLAT_EDGE(R_ClipSplatPolyY, clip_mins->y, true, max_y < clip_mins->y, min_y >= clip_mins->y, min_y = clip_mins->y);
    if (clip_edges & SPLAT_CLIP_MAX_Y)
        CLIP_SPLAT_EDGE(R_ClipSplatPolyY, clip_maxs->y, false, min_y > clip_maxs->y, max_y <= clip_maxs->y, max_y = clip_maxs->y);
#undef CLIP_SPLAT_EDGE
    if (n < 3) {
        return;
    }
    vec3_t const p0 = poly[0];
    vec2_t const tc0 = { R_SplatLerpNumber(u0, u1, (p0.x - mx) * inv_w),
                         R_SplatLerpNumber(v0, v1, 1.0f - (p0.y - my) * inv_h) };
    vec3_t p_prev = poly[1];
    vec2_t tc_prev = { R_SplatLerpNumber(u0, u1, (p_prev.x - mx) * inv_w),
                       R_SplatLerpNumber(v0, v1, 1.0f - (p_prev.y - my) * inv_h) };
    for (uint32_t i = 2; i < n; i++) {
        vec3_t const p_cur = poly[i];
        vec2_t const tc_cur = { R_SplatLerpNumber(u0, u1, (p_cur.x - mx) * inv_w),
                                R_SplatLerpNumber(v0, v1, 1.0f - (p_cur.y - my) * inv_h) };
        R_WriteSplatVertex(ground_current_vertex++, p0, tc0.x, tc0.y, color);
        R_WriteSplatVertex(ground_current_vertex++, p_prev, tc_prev.x, tc_prev.y, color);
        R_WriteSplatVertex(ground_current_vertex++, p_cur, tc_cur.x, tc_cur.y, color);
        p_prev = p_cur; tc_prev = tc_cur;
    }
}

/* Emit one terrain tile with its already sampled corner positions. The
 * clipped path constructs UVs from the final vertices; a moving rectangle
 * can reuse neighbouring corners without altering clipping or draw order. */
static void R_EmitSplatTile(splatTileParams_t const *params, vec3_t const p[4]) {
    vec2_t const *mins = params->mins;
    vec2_t const *uv_mins = params->uv_mins;
    vec2_t const *uv_maxs = params->uv_maxs;
    float const width = params->width, height = params->height;

    if (p[0].x >= mins->x && p[1].x <= mins->x + width &&
        p[0].y >= mins->y && p[2].y <= mins->y + height) {
        vertex_t geom[6];
        R_BuildSplatQuadFromCorners(p, mins, width, height, params->color, geom);
        /* Four distinct corners, not six independent UV transforms: the
         * two shared triangle corners must use identical atlas coordinates. */
        geom[0].texcoord.x = R_SplatLerpNumber(uv_mins->x, uv_maxs->x, geom[0].texcoord.x);
        geom[0].texcoord.y = R_SplatLerpNumber(uv_mins->y, uv_maxs->y, geom[0].texcoord.y);
        geom[1].texcoord.x = R_SplatLerpNumber(uv_mins->x, uv_maxs->x, geom[1].texcoord.x);
        geom[1].texcoord.y = R_SplatLerpNumber(uv_mins->y, uv_maxs->y, geom[1].texcoord.y);
        geom[2].texcoord.x = R_SplatLerpNumber(uv_mins->x, uv_maxs->x, geom[2].texcoord.x);
        geom[2].texcoord.y = R_SplatLerpNumber(uv_mins->y, uv_maxs->y, geom[2].texcoord.y);
        geom[5].texcoord.x = R_SplatLerpNumber(uv_mins->x, uv_maxs->x, geom[5].texcoord.x);
        geom[5].texcoord.y = R_SplatLerpNumber(uv_mins->y, uv_maxs->y, geom[5].texcoord.y);
        geom[3].texcoord = geom[0].texcoord;
        geom[4].texcoord = geom[2].texcoord;
        memcpy(ground_current_vertex, geom, sizeof(geom));
        ground_current_vertex += 6;
        return;
    }

    vec2_t maxs = { mins->x + width, mins->y + height };
    vec3_t const triangles[][3] = { {p[0],p[1],p[2]}, {p[0],p[2],p[3]} };
    uint32_t clip_edges = 0;
    if (p[0].x < mins->x) clip_edges |= SPLAT_CLIP_MIN_X;
    if (p[1].x > maxs.x) clip_edges |= SPLAT_CLIP_MAX_X;
    if (p[0].y < mins->y) clip_edges |= SPLAT_CLIP_MIN_Y;
    if (p[2].y > maxs.y) clip_edges |= SPLAT_CLIP_MAX_Y;
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
    if (test_splat_force_all_clip_edges) clip_edges = SPLAT_CLIP_ALL;
#endif
    FOR_LOOP(i, 2) R_EmitSplatTriangle(params, triangles[i], mins, &maxs, clip_edges);
}

static void R_MakeSplatTile(splatTileParams_t const *params) {
    /* The original four-sample path also serves oversized rectangles and
     * stationary splats being baked into the persistent geometry cache. */
    vec3_t const p[4] = {
        R_GetVertexPosition(params->map, params->x, params->y, true),
        R_GetVertexPosition(params->map, params->x + 1, params->y, true),
        R_GetVertexPosition(params->map, params->x + 1, params->y + 1, true),
        R_GetVertexPosition(params->map, params->x, params->y + 1, true),
    };
    R_EmitSplatTile(params, p);
}

static void R_MakeBlightTile(war3map_t const *map, uint32_t x, uint32_t y, vec2_t const *mins, float width, float height, uint32_t blight_tile) {
    vertex_t geom[6];
    R_BuildSplatQuad(map, x, y, mins, width, height, COLOR32_WHITE, geom);
    /* Mixed tiles use the atlas's left-hand alpha mask selected by the
     * four-corner bitmask.  Tile 15 is special in SetTileUV: it selects
     * the right-hand opaque variation, which is correct only when every
     * corner is Blighted. */
    SetTileUV(GetWar3MapVertex(map, x, y), blight_tile, geom, R_BlightTexture());
    memcpy(ground_current_vertex, geom, sizeof(geom));
    ground_current_vertex += sizeof(geom) / sizeof(vertex_t);
}

static void R_FlushSplatBatch(void) {
    uint32_t num_vertices = (uint32_t)(ground_current_vertex - ground_vertex_buffer);
    if (num_vertices == 0) {
        return;
    }

    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertex_t) * num_vertices, ground_vertex_buffer, GL_STREAM_DRAW);
    R_StatsDraw(GL_TRIANGLES, num_vertices, 1);
    R_Call(glDrawArrays, GL_TRIANGLES, 0, num_vertices);
    ground_current_vertex = ground_vertex_buffer;
}

/* Persistent CPU geometry for repeated terrain-conforming splat rectangles. The
 * cache is four-way set associative: a crowded group of stationary unit
 * shadows must not evict each other merely because their positions hash to
 * the same index. A two-observation admission rule still excludes one-frame
 * and moving effects, and both the entry count and vertex budget are bounded. */
#define SPLAT_CACHE_SETS 1024u // sets; 4,096 rects: a standing crowd of 2,000 units keeps every shadow baked (512 rects thrashed)
#define SPLAT_CACHE_WAYS 4u // ways per set; collision partners stay resident
#define SPLAT_CACHE_SLOTS (SPLAT_CACHE_SETS * SPLAT_CACHE_WAYS)
#define SPLAT_CACHE_MAX_VERTICES 1024u // vertices; largest stationary rect baked (fits 9x9 building shadows)
#define SPLAT_CACHE_MAX_TILES 32u // tiles; shared-corner stack limit for moving rects
#define SPLAT_CACHE_MAX_BAKE_TILES 144u // tiles; 12x12 covers Town Hall/Tree of Life/Gold Mine shadows and ubersplats
#define SPLAT_CACHE_BUDGET (4u * 1024u * 1024u) // bytes; ~4,000 unit shadows of about 1 KB, up from 512 KB
/* Store only the per-vertex position and neutral [0,1] UV: normal ({0,0,1}), skin, and boneWeight
 * are constant for all splats, shrinking cached shadow memory by 3.4x so large crowds stay resident. */
typedef struct {
    vec3_t position;
    vec2_t texcoord;
} splatCachedVertex_t;

typedef struct {
    war3map_t const *map;
    vec2_t mins, maxs;
    splatCachedVertex_t *vertices;
    uint32_t count;
    uint64_t last_used;
    bool unavailable;
} splatGeometryCacheEntry_t;
static splatGeometryCacheEntry_t splat_geometry_cache[SPLAT_CACHE_SLOTS];
static size_t splat_cache_bytes;
static uint64_t splat_cache_clock;
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
static uint32_t splat_cache_hits, splat_cache_bakes, splat_corner_reuses;
#endif

static void R_ClearSplatCacheEntry(splatGeometryCacheEntry_t *entry) {
    if (entry->vertices) {
        splat_cache_bytes -= (size_t)entry->count * sizeof(splatCachedVertex_t);
        ri.MemFree(entry->vertices);
    }
    memset(entry, 0, sizeof(*entry));
}

void R_InvalidateSplatGeometryCache(void) {
    FOR_LOOP(i, SPLAT_CACHE_SLOTS) R_ClearSplatCacheEntry(&splat_geometry_cache[i]);
    splat_cache_bytes = 0;
    splat_cache_clock = 0;
}

/* Grid-aligned map objects have exact integer IEEE-754 float coordinates whose low 10-16 mantissa
 * bits are all zero; word-wide FNV-1a alone never propagates upper bits down into the low 10 index
 * bits, mapping every tree and building into a single set. Apply Murmur3 fmix32 avalanche so high
 * mantissa and exponent bits spread evenly across all SPLAT_CACHE_SETS buckets. */
static uint32_t R_SplatCacheHash(vec2_t const *mins, vec2_t const *maxs) {
    uint32_t bits[4], hash = UINT32_C(2166136261);
    memcpy(bits, mins, sizeof(*mins));
    memcpy(bits + 2, maxs, sizeof(*maxs));
    FOR_LOOP(i, 4) { hash ^= bits[i]; hash *= UINT32_C(16777619); }
    hash ^= hash >> 16;
    hash *= UINT32_C(0x85ebca6b);
    hash ^= hash >> 13;
    hash *= UINT32_C(0xc2b2ae35);
    hash ^= hash >> 16;
    return hash & (SPLAT_CACHE_SETS - 1);
}

static splatGeometryCacheEntry_t *R_SplatCacheLookup(rectSplatParams_t const *params) {
    splatGeometryCacheEntry_t *vacant = NULL, *oldest = NULL;
    vec2_t const *mins = params->mins, *maxs = params->maxs;
    if (!tr.world || !isfinite(mins->x) || !isfinite(mins->y) ||
        !isfinite(maxs->x) || !isfinite(maxs->y)) return NULL;
    uint32_t const base = R_SplatCacheHash(mins, maxs) * SPLAT_CACHE_WAYS;
    FOR_LOOP(way, SPLAT_CACHE_WAYS) {
        splatGeometryCacheEntry_t *entry = &splat_geometry_cache[base + way];
        if (entry->map == tr.world && !memcmp(&entry->mins, mins, sizeof(*mins)) &&
            !memcmp(&entry->maxs, maxs, sizeof(*maxs))) {
            entry->last_used = ++splat_cache_clock;
            return entry;
        }
        if (!entry->map && !vacant) vacant = entry;
        if (!oldest || entry->last_used < oldest->last_used) oldest = entry;
    }
    /* Evict only a way in this set. Other collision partners stay resident. */
    splatGeometryCacheEntry_t *entry = vacant ? vacant : oldest;
    R_ClearSplatCacheEntry(entry);
    entry->map = tr.world;
    entry->mins = *mins;
    entry->maxs = *maxs;
    entry->last_used = ++splat_cache_clock;
    return NULL; /* First observation: avoid capturing transient geometry. */
}

/* Reclaim oldest baked geometry when the fixed vertex budget fills. Unbaked
 * entries cost no vertex memory and are handled by per-set replacement. */
static bool R_SplatCacheReserve(size_t bytes, splatGeometryCacheEntry_t const *incoming) {
    if (bytes > SPLAT_CACHE_BUDGET) return false;
    while (bytes > SPLAT_CACHE_BUDGET - splat_cache_bytes) {
        splatGeometryCacheEntry_t *oldest = NULL;
        FOR_LOOP(i, SPLAT_CACHE_SLOTS) {
            splatGeometryCacheEntry_t *entry = &splat_geometry_cache[i];
            if (entry == incoming || !entry->vertices) continue;
            if (!oldest || entry->last_used < oldest->last_used) oldest = entry;
        }
        if (!oldest) return false;
        R_ClearSplatCacheEntry(oldest);
    }
    return true;
}

/* Replay through the original shared splat batch, respecting its flush boundary
 * and preserving per-draw tint/UV changes and texture-group draw order.
 * Write fields directly into dst[j] (no stack template struct) to avoid x86 store-to-load forwarding stalls. */
static void R_ReplaySplatGeometry(splatGeometryCacheEntry_t const *entry, rectSplatParams_t const *params) {
    bool const unit_uv = params->uv_mins->x == 0.0f && params->uv_mins->y == 0.0f &&
                         params->uv_maxs->x == 1.0f && params->uv_maxs->y == 1.0f;
    color32_t const color = params->color;
    for (uint32_t i = 0; i < entry->count;) {
        uint32_t room = (uint32_t)(GROUND_VERTEX_BUFFER_CAPACITY -
            (ground_current_vertex - ground_vertex_buffer));
        uint32_t take = MIN(room, entry->count - i);
        if (!room) { R_FlushSplatBatch(); continue; }
        splatCachedVertex_t const *src = entry->vertices + i;
        vertex_t *dst = ground_current_vertex;
        if (unit_uv) {
            FOR_LOOP(j, take) {
                R_WriteSplatVertex(dst + j, src[j].position, src[j].texcoord.x, src[j].texcoord.y, color);
            }
        } else {
            float const u0 = params->uv_mins->x, u1 = params->uv_maxs->x;
            float const v0 = params->uv_mins->y, v1 = params->uv_maxs->y;
            FOR_LOOP(j, take) {
                R_WriteSplatVertex(dst + j, src[j].position,
                    R_SplatLerpNumber(u0, u1, src[j].texcoord.x),
                    R_SplatLerpNumber(v0, v1, src[j].texcoord.y), color);
            }
        }
        ground_current_vertex = dst + take;
        i += take;
    }
}

static bool R_CliffTriangleCellRange(war3map_t const *map, vec3_t const *p,
                                     int *x0, int *y0, int *x1, int *y1) {
    float const lo_x = MIN(p[0].x, MIN(p[1].x, p[2].x));
    float const lo_y = MIN(p[0].y, MIN(p[1].y, p[2].y));
    float const hi_x = MAX(p[0].x, MAX(p[1].x, p[2].x));
    float const hi_y = MAX(p[0].y, MAX(p[1].y, p[2].y));
    *x0 = MAX(0, (int)floorf((lo_x - map->center.x) / TILE_SIZE));
    *y0 = MAX(0, (int)floorf((lo_y - map->center.y) / TILE_SIZE));
    *x1 = MIN((int)map->width - 2, (int)floorf((hi_x - map->center.x) / TILE_SIZE));
    *y1 = MIN((int)map->height - 2, (int)floorf((hi_y - map->center.y) / TILE_SIZE));
    return *x0 <= *x1 && *y0 <= *y1;
}

static bool R_BuildCliffSplatIndex(war3map_t const *map) {
    if (map->width > 1 && map->height > 1 &&
        (size_t)(map->width - 1) > SIZE_MAX / (map->height - 1)) return false;
    size_t const cell_count = map->width > 1 && map->height > 1 ?
        (size_t)(map->width - 1) * (map->height - 1) : 0;
    uint32_t *counts = NULL;
    size_t *cursor = NULL;
    size_t refs = 0;
    if (!cell_count) {
        cliff_splat_index.map = map;
        cliff_splat_index.segments = g_mapSegments;
        cliff_splat_index.ready = true;
        return true;
    }
    if (cell_count > SIZE_MAX / sizeof(*cliff_splat_index.offsets) - 1 ||
        cell_count > SIZE_MAX / sizeof(*counts)) return false;
    counts = ri.MemAlloc(cell_count * sizeof(*counts));
    cliff_splat_index.offsets = ri.MemAlloc((cell_count + 1) * sizeof(*cliff_splat_index.offsets));
    if (!counts || !cliff_splat_index.offsets) goto fail;
    memset(counts, 0, cell_count * sizeof(*counts));

    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
    FOR_EACH_LIST(maplayer_t, layer, segment->layers) {
        if (IS_ARRAY_EMPTY(layer->splat_vertices)) continue;
        for (uint32_t i = 0; i + 2 < ARRAY_COUNT(layer->splat_vertices); i += 3) {
            vec3_t const *p = layer->splat_vertices + i;
            int x0, y0, x1, y1;
            if (!R_CliffTriangleCellRange(map, p, &x0, &y0, &x1, &y1)) continue;
            for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                size_t const cell = (size_t)x + (size_t)y * (map->width - 1);
                if (R_TileAcceptsSplat(map, (uint32_t)x, (uint32_t)y)) continue;
                if (counts[cell] == UINT32_MAX) goto fail;
                counts[cell]++;
            }
        }
    }
    cliff_splat_index.offsets[0] = 0;
    for (size_t cell = 0; cell < cell_count; cell++) {
        refs += counts[cell];
        if (refs < cliff_splat_index.offsets[cell] || refs > SIZE_MAX / sizeof(*cliff_splat_index.triangles)) goto fail;
        cliff_splat_index.offsets[cell + 1] = refs;
    }
    cliff_splat_index.triangle_count = refs;
    if (refs) {
        cliff_splat_index.triangles = ri.MemAlloc(refs * sizeof(*cliff_splat_index.triangles));
        cursor = ri.MemAlloc(cell_count * sizeof(*cursor));
        if (!cliff_splat_index.triangles || !cursor) goto fail;
        memcpy(cursor, cliff_splat_index.offsets, cell_count * sizeof(*cursor));
        FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
        FOR_EACH_LIST(maplayer_t, layer, segment->layers) {
            if (IS_ARRAY_EMPTY(layer->splat_vertices)) continue;
            for (uint32_t i = 0; i + 2 < ARRAY_COUNT(layer->splat_vertices); i += 3) {
                vec3_t const *p = layer->splat_vertices + i;
                int x0, y0, x1, y1;
                if (!R_CliffTriangleCellRange(map, p, &x0, &y0, &x1, &y1)) continue;
                for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                    size_t const cell = (size_t)x + (size_t)y * (map->width - 1);
                    if (R_TileAcceptsSplat(map, (uint32_t)x, (uint32_t)y)) continue;
                    cliff_splat_index.triangles[cursor[cell]++] = p;
                }
            }
        }
        ri.MemFree(cursor);
    }
    ri.MemFree(counts);
    cliff_splat_index.cell_count = cell_count;
    cliff_splat_index.map = map;
    cliff_splat_index.segments = g_mapSegments;
    cliff_splat_index.ready = true;
    return true;

fail:
    if (cursor) ri.MemFree(cursor);
    if (counts) ri.MemFree(counts);
    SAFE_DELETE(cliff_splat_index.offsets, ri.MemFree);
    SAFE_DELETE(cliff_splat_index.triangles, ri.MemFree);
    return false;
}

static bool R_EnsureCliffSplatIndex(war3map_t const *map) {
    if (cliff_splat_index.map == map && cliff_splat_index.segments == g_mapSegments && cliff_splat_index.ready) return true;
    if (cliff_splat_index.map == map && cliff_splat_index.segments == g_mapSegments && cliff_splat_index.failed) return false;
    R_ResetCliffSplatIndex();
    if (!R_BuildCliffSplatIndex(map)) {
        cliff_splat_index.map = map;
        cliff_splat_index.segments = g_mapSegments;
        cliff_splat_index.failed = true;
        fprintf(stderr, "WC3 renderer: no memory for the cliffs' splat index; splats on cliffs are slower\n");
        return false;
    }
    return true;
}

/* Fallback for allocation failure: preserve the cliff projection behavior. */
static bool R_GenerateCliffSplatsSlow(rectSplatParams_t const *params, vertex_t *limit) {
    splatTileParams_t clip = { .mins = params->mins, .uv_mins = params->uv_mins, .uv_maxs = params->uv_maxs,
        .width = params->maxs->x - params->mins->x, .height = params->maxs->y - params->mins->y, .color = params->color };
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments) FOR_EACH_LIST(maplayer_t, layer, segment->layers) {
        if (IS_ARRAY_EMPTY(layer->splat_vertices) || layer->splat_bounds.max.x < params->mins->x ||
            layer->splat_bounds.max.y < params->mins->y || layer->splat_bounds.min.x > params->maxs->x ||
            layer->splat_bounds.min.y > params->maxs->y) continue;
        for (uint32_t i = 0; i + 2 < ARRAY_COUNT(layer->splat_vertices); i += 3) {
            vec3_t const *p = layer->splat_vertices + i;
            vec2_t lo = { MAX(params->mins->x, MIN(p[0].x, MIN(p[1].x, p[2].x))),
                MAX(params->mins->y, MIN(p[0].y, MIN(p[1].y, p[2].y))) };
            vec2_t hi = { MIN(params->maxs->x, MAX(p[0].x, MAX(p[1].x, p[2].x))),
                MIN(params->maxs->y, MAX(p[0].y, MAX(p[1].y, p[2].y))) };
            if (lo.x > hi.x || lo.y > hi.y) continue;
            int x0 = MAX(0, (int)floorf((lo.x - tr.world->center.x) / TILE_SIZE));
            int y0 = MAX(0, (int)floorf((lo.y - tr.world->center.y) / TILE_SIZE));
            int x1 = MIN((int)tr.world->width - 2, (int)floorf((hi.x - tr.world->center.x) / TILE_SIZE));
            int y1 = MIN((int)tr.world->height - 2, (int)floorf((hi.y - tr.world->center.y) / TILE_SIZE));
            for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
                if (R_TileAcceptsSplat(tr.world, x, y)) continue;
                vec2_t cell = { tr.world->center.x + x * TILE_SIZE, tr.world->center.y + y * TILE_SIZE };
                vec2_t mins = { MAX(lo.x, cell.x), MAX(lo.y, cell.y) };
                vec2_t maxs = { MIN(hi.x, cell.x + TILE_SIZE), MIN(hi.y, cell.y + TILE_SIZE) };
                if (limit && limit - ground_current_vertex < SPLAT_TILE_MAX_VERTICES) return false;
                if (!limit && ground_vertex_buffer + GROUND_VERTEX_BUFFER_CAPACITY - ground_current_vertex < SPLAT_TILE_MAX_VERTICES)
                    R_FlushSplatBatch();
                R_EmitSplatTriangle(&clip, p, &mins, &maxs, SPLAT_CLIP_ALL);
            }
        }
    }
    return true;
}

/* A cliff-owned cell has no base quad. Project onto its actual replacement
 * mesh; the spatial index prevents rescanning every map triangle per shadow. */
static bool R_GenerateCliffSplats(rectSplatParams_t const *params, vertex_t *limit) {
    war3map_t const *map = tr.world;
    if (!R_EnsureCliffSplatIndex(map)) return R_GenerateCliffSplatsSlow(params, limit);
    if (!cliff_splat_index.triangle_count) return true;
    splatTileParams_t clip = { .mins = params->mins, .uv_mins = params->uv_mins, .uv_maxs = params->uv_maxs,
        .width = params->maxs->x - params->mins->x, .height = params->maxs->y - params->mins->y, .color = params->color };
    int x0 = MAX(0, (int)floorf((params->mins->x - map->center.x) / TILE_SIZE));
    int y0 = MAX(0, (int)floorf((params->mins->y - map->center.y) / TILE_SIZE));
    int x1 = MIN((int)map->width - 2, (int)floorf((params->maxs->x - map->center.x) / TILE_SIZE));
    int y1 = MIN((int)map->height - 2, (int)floorf((params->maxs->y - map->center.y) / TILE_SIZE));
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
        size_t const cell_index = (size_t)x + (size_t)y * (map->width - 1);
        vec2_t const cell = { map->center.x + x * TILE_SIZE, map->center.y + y * TILE_SIZE };
        vec2_t const mins = { MAX(params->mins->x, cell.x), MAX(params->mins->y, cell.y) };
        vec2_t const maxs = { MIN(params->maxs->x, cell.x + TILE_SIZE), MIN(params->maxs->y, cell.y + TILE_SIZE) };
        for (size_t i = cliff_splat_index.offsets[cell_index]; i < cliff_splat_index.offsets[cell_index + 1]; i++) {
            vec3_t const *triangle = cliff_splat_index.triangles[i];
            float const triangle_min_x = MIN(triangle[0].x, MIN(triangle[1].x, triangle[2].x));
            float const triangle_min_y = MIN(triangle[0].y, MIN(triangle[1].y, triangle[2].y));
            float const triangle_max_x = MAX(triangle[0].x, MAX(triangle[1].x, triangle[2].x));
            float const triangle_max_y = MAX(triangle[0].y, MAX(triangle[1].y, triangle[2].y));
            if (triangle_max_x < mins.x || triangle_max_y < mins.y ||
                triangle_min_x > maxs.x || triangle_min_y > maxs.y) continue;
            if (limit && limit - ground_current_vertex < SPLAT_TILE_MAX_VERTICES) return false;
            if (!limit && ground_vertex_buffer + GROUND_VERTEX_BUFFER_CAPACITY - ground_current_vertex < SPLAT_TILE_MAX_VERTICES)
                R_FlushSplatBatch();
            R_EmitSplatTriangle(&clip, triangle, &mins, &maxs, SPLAT_CLIP_ALL);
        }
    }
    return true;
}

/* Build the neutral mesh in a local vertex array without disturbing the
 * accumulated batch. Keep the original generator for large splats. */
static bool R_BakeSplatGeometry(rectSplatParams_t const *params,
                                int x0, int y0, int x1, int y1,
                                splatGeometryCacheEntry_t *entry) {
    /* Static scratch keeps 68 KB off the Emscripten/worker stack while baking large building splats. */
    static vertex_t scratch[SPLAT_CACHE_MAX_VERTICES];
    vertex_t *saved = ground_current_vertex;
    vec2_t const uv0 = {0, 0}, uv1 = {1, 1};
    float width = params->maxs->x - params->mins->x;
    float height = params->maxs->y - params->mins->y;
    uint32_t count;
    splatCachedVertex_t *stored;
    bool any_cliff = false;
    ground_current_vertex = scratch;
    for (int x = x0; x < x1; x++) for (int y = y0; y < y1; y++) {
        if (!R_TileAcceptsSplat(tr.world, (uint32_t)x, (uint32_t)y)) { any_cliff = true; continue; }
        if (ground_current_vertex - scratch > SPLAT_CACHE_MAX_VERTICES - SPLAT_TILE_MAX_VERTICES) {
            ground_current_vertex = saved;
            return false;
        }
        R_MakeSplatTile(&MAKE(splatTileParams_t, .map = tr.world, .x = (uint32_t)x, .y = (uint32_t)y,
            .mins = params->mins, .uv_mins = &uv0, .uv_maxs = &uv1,
            .width = width, .height = height, .color = COLOR32_WHITE));
    }
    if (any_cliff || params->maxs->x >= tr.world->center.x + x1 * TILE_SIZE ||
        params->maxs->y >= tr.world->center.y + y1 * TILE_SIZE) {
        rectSplatParams_t receivers = *params;
        receivers.uv_mins = &uv0; receivers.uv_maxs = &uv1; receivers.color = COLOR32_WHITE;
        if (!R_GenerateCliffSplats(&receivers, scratch + SPLAT_CACHE_MAX_VERTICES)) {
            ground_current_vertex = saved;
            return false;
        }
    }
    count = (uint32_t)(ground_current_vertex - scratch);
    ground_current_vertex = saved;
    if (!count || !R_SplatCacheReserve((size_t)count * sizeof(splatCachedVertex_t), entry))
        return false;
    stored = ri.MemAlloc((size_t)count * sizeof(splatCachedVertex_t));
    if (!stored) return false;
    FOR_LOOP(i, count) {
        stored[i].position = scratch[i].position;
        stored[i].texcoord = scratch[i].texcoord;
    }
    entry->vertices = stored;
    entry->count = count;
    splat_cache_bytes += (size_t)count * sizeof(splatCachedVertex_t);
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
    splat_cache_bakes++;
#endif
    return true;
}

/* Bind the splat shader/VAO/VBO and upload the per-view uniforms once.  All
 * splats in a batch share this state; only the texture and per-tile geometry
 * vary, so re-issuing it per splat was pure overhead. */
static texture_t const *g_splat_texture;
static splat_shader_t *g_splat_shader;
static bool g_splat_additive; /* of the batch under way, as rectSplatParams_t.additive */
static bool g_splat_batch_active;

static void R_SetSplatDepthBias(bool enabled) {
    if (enabled) {
        R_Call(glEnable, GL_POLYGON_OFFSET_FILL);
        R_Call(glPolygonOffset, -1.0f, -1.0f);
    } else {
        R_Call(glDisable, GL_POLYGON_OFFSET_FILL);
        R_Call(glPolygonOffset, 0.0f, 0.0f);
    }
}

static void R_SetupSplatState(rectSplatParams_t const *params) {
    texture_t const *texture = params->texture;
    splat_shader_t *shader = params->shader;
    mat4_t mModelMatrix;

    Matrix4_identity(&mModelMatrix);
    g_splat_texture = texture;
    g_splat_shader = shader;
    g_splat_additive = params->additive;
    R_BindTexture(texture, 0);
    R_SetTextureWrap(texture, false, false); /* splats are decals, so repeating the source texture smears the edges */

    shader->state.viewProjection = tr.viewDef.viewProjectionMatrix;
    shader->state.model = mModelMatrix;
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, params->additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
    R_Call(glDepthMask, GL_FALSE);
    R_SetSplatDepthBias(true);
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    ground_current_vertex = ground_vertex_buffer;
    /* Added light keeps its strength in the distance fog, as on models: 1.29.2's demon blood glows in full fog (#3131).
     * Only the ground's program draws additive splats. */
    bool const fog = tr.shader_default.state.fogEnable;
    if (params->additive) tr.shader_default.state.fogEnable = false;
    R_ApplyShader(shader);
    tr.shader_default.state.fogEnable = fog;
}

/* The persistent cache deliberately misses moving splats. Their adjacent
 * tiles still share terrain vertices, however. Cache the two x-columns of
 * corners only while generating THIS rectangle, so deformation/map changes
 * cannot leave stale heights behind. Maximum eligible area is 32 tiles,
 * therefore each column needs at most 33 corners and no allocations. */
static bool R_GenerateSplatTilesWithSharedCorners(rectSplatParams_t const *params,
                                                  int x_start, int y_start, int x_end, int y_end) {
    vec3_t columns[2][SPLAT_CACHE_MAX_TILES + 1];
    bool valid[2][SPLAT_CACHE_MAX_TILES + 1] = {{false}};
    float const width = params->maxs->x - params->mins->x;
    float const height = params->maxs->y - params->mins->y;
    bool any_cliff = false;

    for (int x = x_start; x < x_end; x++) {
        int const left = (x - x_start) & 1;
        int const right = left ^ 1;
        /* The old right column becomes the new left column; the next right
         * column is unobserved until a tile actually needs its vertices. */
        memset(valid[right], 0, sizeof(valid[right]));
        for (int y = y_start; y < y_end; y++) {
            if (!R_TileAcceptsSplat(tr.world, (uint32_t)x, (uint32_t)y)) { any_cliff = true; continue; }
            int const row = y - y_start;
            vec3_t p[4];
            if (!valid[left][row]) {
                columns[left][row] = R_GetVertexPosition(tr.world, (uint32_t)x, (uint32_t)y, true);
                valid[left][row] = true;
            }
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
            else splat_corner_reuses++;
#endif
            if (!valid[right][row]) {
                columns[right][row] = R_GetVertexPosition(tr.world, (uint32_t)x + 1, (uint32_t)y, true);
                valid[right][row] = true;
            }
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
            else splat_corner_reuses++;
#endif
            if (!valid[right][row + 1]) {
                columns[right][row + 1] = R_GetVertexPosition(tr.world, (uint32_t)x + 1, (uint32_t)y + 1, true);
                valid[right][row + 1] = true;
            }
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
            else splat_corner_reuses++;
#endif
            if (!valid[left][row + 1]) {
                columns[left][row + 1] = R_GetVertexPosition(tr.world, (uint32_t)x, (uint32_t)y + 1, true);
                valid[left][row + 1] = true;
            }
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
            else splat_corner_reuses++;
#endif
            p[0] = columns[left][row];
            p[1] = columns[right][row];
            p[2] = columns[right][row + 1];
            p[3] = columns[left][row + 1];
            if (ground_current_vertex - ground_vertex_buffer >
                GROUND_VERTEX_BUFFER_CAPACITY - SPLAT_TILE_MAX_VERTICES) {
                R_FlushSplatBatch();
            }
            R_EmitSplatTile(&MAKE(splatTileParams_t, .map = tr.world,
                .x = (uint32_t)x, .y = (uint32_t)y, .mins = params->mins,
                .uv_mins = params->uv_mins, .uv_maxs = params->uv_maxs,
                .width = width, .height = height, .color = params->color), p);
        }
    }
    return any_cliff;
}

/* Two triangles for a level square, its picture turned with it. */
static void R_EmitLevelSplat(rectSplatParams_t const *params) {
    static uint8_t const corner[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } }; /* east, north */
    vec2_t const half = { (params->maxs->x - params->mins->x) / 2, (params->maxs->y - params->mins->y) / 2 };
    vec2_t const middle = { params->mins->x + half.x, params->mins->y + half.y };
    float const c = cosf(params->angle), s = sinf(params->angle);
    if (ground_vertex_buffer + GROUND_VERTEX_BUFFER_CAPACITY - ground_current_vertex < 6) R_FlushSplatBatch();
    FOR_LOOP(i, 6) {
        float const dx = corner[i][0] ? half.x : -half.x, dy = corner[i][1] ? half.y : -half.y;
        R_WriteSplatVertex(ground_current_vertex++, MAKE(vec3_t, middle.x + dx * c - dy * s, middle.y + dx * s + dy * c, params->z),
                           corner[i][0] ? params->uv_maxs->x : params->uv_mins->x,
                           corner[i][1] ? params->uv_mins->y : params->uv_maxs->y, params->color);
    }
}

/* Emit terrain-conforming tiles for one splat rect into the shared buffer,
 * flushing to the GPU only when the buffer fills. */
static void R_GenerateSplatTiles(rectSplatParams_t const *params) {
    int x_start, x_end;
    int y_start, y_end;
    vec2_t const *mins = params->mins, *maxs = params->maxs;
    float const width = maxs->x - mins->x;
    float const height = maxs->y - mins->y;
    if (width <= 0 || height <= 0) {
        return;
    }
    if (params->level) {
        R_EmitLevelSplat(params);
        return;
    }

    x_start = MAX(0, (int)floorf((mins->x - tr.world->center.x) * (1.0f / TILE_SIZE)));
    y_start = MAX(0, (int)floorf((mins->y - tr.world->center.y) * (1.0f / TILE_SIZE)));
    x_end = MIN((int)tr.world->width - 1, (int)ceilf((maxs->x - tr.world->center.x) * (1.0f / TILE_SIZE)));
    y_end = MIN((int)tr.world->height - 1, (int)ceilf((maxs->y - tr.world->center.y) * (1.0f / TILE_SIZE)));

    if (x_start >= x_end || y_start >= y_end) {
        return;
    }

    /* Stationary rectangles up to 12x12 tiles qualify for persistent geometry;
     * smaller moving rectangles reuse corners within the current traversal. */
    size_t const tiles = (size_t)(x_end - x_start) * (size_t)(y_end - y_start);
    if (tiles <= SPLAT_CACHE_MAX_BAKE_TILES) {
        splatGeometryCacheEntry_t *entry = params->transient ? NULL : R_SplatCacheLookup(params);
        if (entry) {
            if (!entry->vertices && !entry->unavailable &&
                !R_BakeSplatGeometry(params, x_start, y_start, x_end, y_end, entry))
                entry->unavailable = true; /* Do not re-bake an oversized/uncacheable rect each draw. */
            if (entry->vertices) {
#ifdef WC3_SPLAT_GEOMETRY_CACHE_TESTS
                splat_cache_hits++;
#endif
                R_ReplaySplatGeometry(entry, params);
                return;
            }
        }
        /* Single-tile splats cannot share corners; avoid setup overhead. */
        if (tiles > 1 && tiles <= SPLAT_CACHE_MAX_TILES) {
            bool const any_cliff = R_GenerateSplatTilesWithSharedCorners(params, x_start, y_start, x_end, y_end);
            if (any_cliff || maxs->x >= tr.world->center.x + x_end * TILE_SIZE ||
                maxs->y >= tr.world->center.y + y_end * TILE_SIZE)
                R_GenerateCliffSplats(params, NULL);
            return;
        }
    }

    bool any_cliff = false;
    for (int x = x_start; x < x_end; x++) {
        for (int y = y_start; y < y_end; y++) {
            if (!R_TileAcceptsSplat(tr.world, (uint32_t)x, (uint32_t)y)) {
                any_cliff = true;
                continue;
            }
            if (ground_current_vertex - ground_vertex_buffer >
                GROUND_VERTEX_BUFFER_CAPACITY - SPLAT_TILE_MAX_VERTICES) {
                R_FlushSplatBatch();
            }
            R_MakeSplatTile(&MAKE(splatTileParams_t, .map = tr.world, .x = (uint32_t)x, .y = (uint32_t)y,
                .mins = mins, .uv_mins = params->uv_mins, .uv_maxs = params->uv_maxs,
                .width = width, .height = height, .color = params->color));
        }
    }
    if (any_cliff || maxs->x >= tr.world->center.x + x_end * TILE_SIZE ||
        maxs->y >= tr.world->center.y + y_end * TILE_SIZE)
        R_GenerateCliffSplats(params, NULL);
}

void R_BeginSplatBatch(splat_shader_t *shader) {
    g_splat_shader = shader;
    g_splat_texture = NULL;
    g_splat_batch_active = true;
    ground_current_vertex = ground_vertex_buffer;
}

/* Preserve submission order, including alpha blending: only consecutive
 * rectangles using the same texture, shader and blending may share a draw. Atlas UVs
 * and per-rectangle tint are baked per vertex, never used as batch keys. */
void R_AddRectSplatUV(rectSplatParams_t const *params) {
    if (!params || !tr.world || !params->mins || !params->maxs || !params->uv_mins ||
        !params->uv_maxs || !params->texture || !params->shader) return;
    if (!g_splat_batch_active) {
        R_RenderRectSplatUV(params); /* Preserve unscoped immediate callers. */
        return;
    }
    if (params->texture != g_splat_texture || params->shader != g_splat_shader ||
        params->additive != g_splat_additive) {
        R_FlushSplatBatch();
        R_SetupSplatState(params);
    }
    R_GenerateSplatTiles(params);
}

void R_AddRectSplat(vec2_t const *mins, vec2_t const *maxs, texture_t const *texture, color32_t color) {
    vec2_t const uv0 = { 0, 0 }, uv1 = { 1, 1 };
    R_AddRectSplatUV(&MAKE(rectSplatParams_t, .mins = mins, .maxs = maxs,
        .uv_mins = &uv0, .uv_maxs = &uv1, .texture = texture,
        .shader = g_splat_shader, .color = color));
}

void R_EndSplatBatch(void) {
    if (!g_splat_batch_active) return;
    if (g_splat_texture) {
        R_FlushSplatBatch();
        R_SetSplatDepthBias(false);
        R_Call(glDepthMask, GL_TRUE);
    }
    g_splat_batch_active = false;
    g_splat_texture = NULL;
    g_splat_shader = NULL;
}

/* The shadows of this view that reach over water, laid on its surface once it is drawn. Values, not the caller's
 * pointers: the rectangles live on the stack of the pass that lays them on the ground. */
typedef struct {
    vec2_t mins, maxs, uv_mins, uv_maxs;
    texture_t const *texture;
    splat_shader_t *shader;
    color32_t color;
} waterSplat_t;
static waterSplat_t *water_splats;
static uint32_t num_water_splats, max_water_splats;

void R_ResetWaterSplats(void) {
    SAFE_DELETE(water_splats, ri.MemFree);
    num_water_splats = max_water_splats = 0;
}

/* The cells under a rectangle, clamped to the map: x0 to x1 and y0 to y1, both ends excluded at the top. */
typedef struct { int x0, y0, x1, y1; } splatCells_t;

static splatCells_t R_SplatCells(vec2_t const *mins, vec2_t const *maxs) {
    war3map_t const *map = tr.world;
    return (splatCells_t){
        .x0 = MAX(0, (int)floorf((mins->x - map->center.x) / TILE_SIZE)),
        .y0 = MAX(0, (int)floorf((mins->y - map->center.y) / TILE_SIZE)),
        .x1 = MIN((int)map->width - 1, (int)ceilf((maxs->x - map->center.x) / TILE_SIZE)),
        .y1 = MIN((int)map->height - 1, (int)ceilf((maxs->y - map->center.y) / TILE_SIZE)),
    };
}

/* Fix (#3130): shadows lay on the bed alone, so deep water hid them. 1.29.2 draws a shadow on the ground and a second
 * time on the surface, there as strong as the water is opaque: in shallow water the one on the bed still shows, over deep
 * water only the one on the surface does (input-water-depths.j). */
void R_LaySplatOnWater(rectSplatParams_t const *params) {
    if (!tr.world || (tr.viewDef.rdflags & RDF_NOWORLDMODEL)) return;
    splatCells_t const at = R_SplatCells(params->mins, params->maxs);
    bool wet = false;
    for (int y = at.y0; y < at.y1 && !wet; y++) for (int x = at.x0; x < at.x1 && !wet; x++) wet = R_CellHasWater(tr.world, x, y);
    if (!wet) return;
    if (num_water_splats == max_water_splats) {
        uint32_t const room = MAX(64, max_water_splats * 2);
        waterSplat_t *grown = ri.MemAlloc(room * sizeof(*grown));
        if (!grown) { fprintf(stderr, "WC3 renderer: no memory for %u shadows on water\n", room); return; }
        if (water_splats) memcpy(grown, water_splats, num_water_splats * sizeof(*grown)), ri.MemFree(water_splats);
        water_splats = grown, max_water_splats = room;
    }
    water_splats[num_water_splats++] = (waterSplat_t){ .mins = *params->mins, .maxs = *params->maxs,
        .uv_mins = *params->uv_mins, .uv_maxs = *params->uv_maxs, .texture = params->texture, .shader = params->shader,
        .color = params->color };
}

/* One cell's share of a splat on the surface, its strength taken from the water's corners. */
static void R_EmitWaterCell(splatTileParams_t const *clip, vec2_t const *maxs) {
    vec3_t p[4];
    color32_t water[4];
    R_WaterTileCorners(clip->map, clip->x, clip->y, p, water);
    FOR_LOOP(half, 2) {
        int const b = half ? 2 : 1, c = half ? 3 : 2; /* the water's own two triangles: 0 1 2 and 0 2 3 */
        float const east = half ? water[2].a - water[3].a : water[1].a - water[0].a;
        float const north = half ? water[3].a - water[0].a : water[2].a - water[1].a;
        vec3_t const triangle[3] = { p[0], p[b], p[c] };
        vertex_t *v = ground_current_vertex;
        R_EmitSplatTriangle(clip, triangle, clip->mins, maxs, SPLAT_CLIP_ALL);
        for (; v < ground_current_vertex; v++) {
            float const opaque = water[0].a + (east * (v->position.x - p[0].x) + north * (v->position.y - p[0].y)) / TILE_SIZE;
            v->color.a = (uint8_t)(clip->color.a * MIN(255, MAX(0, opaque)) / 255 + 0.5f);
        }
    }
}

void R_DrawSplatsOnWater(void) {
    if (!num_water_splats) return;
    R_BeginSplatBatch(water_splats->shader);
    FOR_LOOP(i, num_water_splats) {
        waterSplat_t const *splat = water_splats + i;
        splatCells_t const at = R_SplatCells(&splat->mins, &splat->maxs);
        if (splat->texture != g_splat_texture || splat->shader != g_splat_shader) {
            R_FlushSplatBatch();
            R_SetupSplatState(&MAKE(rectSplatParams_t, .texture = splat->texture, .shader = splat->shader));
        }
        for (int y = at.y0; y < at.y1; y++) for (int x = at.x0; x < at.x1; x++) {
            if (!R_CellHasWater(tr.world, x, y)) continue;
            if (ground_current_vertex - ground_vertex_buffer > GROUND_VERTEX_BUFFER_CAPACITY - SPLAT_TILE_MAX_VERTICES)
                R_FlushSplatBatch();
            R_EmitWaterCell(&MAKE(splatTileParams_t, .map = tr.world, .x = (uint32_t)x, .y = (uint32_t)y,
                .mins = &splat->mins, .uv_mins = &splat->uv_mins, .uv_maxs = &splat->uv_maxs,
                .width = splat->maxs.x - splat->mins.x, .height = splat->maxs.y - splat->mins.y,
                .color = splat->color), &splat->maxs);
        }
    }
    R_EndSplatBatch();
    num_water_splats = 0;
}

typedef struct {
    uint8_t *active;
    uint8_t *corners;
    uint32_t width, height;
    uint32_t generation;
    vec2_t origin;
    float cell_size;
} blightTileCache_t;

static blightTileCache_t blight_tiles;
static maplayer_t blight_layer;
static bool blight_layer_valid;
static uint32_t blight_layer_generation = ~0u;

static bool R_BlightTileCacheUpdate(viewDef_t const *view);

static void R_ResetBlightLayer(void) {
    if (blight_layer.buffer) R_ReleaseVertexArrayObject((buffer_t *)blight_layer.buffer);
    memset(&blight_layer, 0, sizeof(blight_layer));
    blight_layer_valid = false;
    blight_layer_generation = ~0u;
}

/* The Blight mesh is baked on terrain heights; a deformation rebuild must rebake it on the next draw. */
void R_InvalidateBlightLayer(void) {
    blight_layer_generation = ~0u;
}

void R_ResetBlightCache(void) {
    R_ResetBlightLayer();
    SAFE_DELETE(blight_tiles.active, ri.MemFree);
    SAFE_DELETE(blight_tiles.corners, ri.MemFree);
    memset(&blight_tiles, 0, sizeof(blight_tiles));
}

static uint32_t R_BlightEmittedTiles(void) {
    uint32_t count = 0, stride = blight_tiles.width + 1;
    FOR_LOOP(ty, blight_tiles.height) FOR_LOOP(tx, blight_tiles.width) {
        uint32_t const blight_tile = TerrainMask_TileMask(blight_tiles.corners, stride, tx, ty);
        vec2_t mins = { blight_tiles.origin.x + tx * TILE_SIZE, blight_tiles.origin.y + ty * TILE_SIZE };
        int const map_x = (int)floorf((mins.x - tr.world->center.x) / TILE_SIZE);
        int const map_y = (int)floorf((mins.y - tr.world->center.y) / TILE_SIZE);
        if (!blight_tiles.active[tx + ty * blight_tiles.width] || !blight_tile ||
            map_x < 0 || map_y < 0 || map_x >= (int)tr.world->width - 1 ||
            map_y >= (int)tr.world->height - 1 ||
            !R_TileAcceptsSplat(tr.world, (uint32_t)map_x, (uint32_t)map_y)) continue;
        count++;
    }
    return count;
}

void R_UpdateBlightLayer(void) {
    vertex_t *vertices;
    uint32_t count = 0, tiles;
    uint32_t stride = blight_tiles.width + 1;

    if (!R_BlightTileCacheUpdate(&tr.viewDef) || !R_BlightTexture()) {
        R_ResetBlightLayer();
        return;
    }
    if (blight_layer_valid && blight_layer.texture == R_BlightTexture() &&
        blight_layer_generation == tr.viewDef.terrain_mask.generation)
        return;
    tiles = R_BlightEmittedTiles();
    if (!tiles) {
        /* Cache the empty state for this terrain_mask generation so blight-free maps do not rescan every frame. */
        R_ResetBlightLayer();
        blight_layer.texture = R_BlightTexture();
        blight_layer_valid = true;
        blight_layer_generation = tr.viewDef.terrain_mask.generation;
        return;
    }
    vertices = ri.MemAlloc(sizeof(*vertices) * tiles * 6);
    if (!vertices) {
        fprintf(stderr, "R_UpdateBlightLayer: failed to allocate %u-tile Blight layer\n", (unsigned)tiles);
        R_ResetBlightLayer();
        return;
    }
    ground_current_vertex = vertices;
    FOR_LOOP(ty, blight_tiles.height) FOR_LOOP(tx, blight_tiles.width) {
        uint32_t const blight_tile = TerrainMask_TileMask(blight_tiles.corners, stride, tx, ty);
        vec2_t mins = { blight_tiles.origin.x + tx * TILE_SIZE, blight_tiles.origin.y + ty * TILE_SIZE };
        int const map_x = (int)floorf((mins.x - tr.world->center.x) / TILE_SIZE);
        int const map_y = (int)floorf((mins.y - tr.world->center.y) / TILE_SIZE);
        if (!blight_tiles.active[tx + ty * blight_tiles.width] || !blight_tile ||
            map_x < 0 || map_y < 0 || map_x >= (int)tr.world->width - 1 ||
            map_y >= (int)tr.world->height - 1 ||
            !R_TileAcceptsSplat(tr.world, (uint32_t)map_x, (uint32_t)map_y)) continue;
        R_MakeBlightTile(tr.world, (uint32_t)map_x, (uint32_t)map_y, &mins, TILE_SIZE, TILE_SIZE, blight_tile);
    }
    count = (uint32_t)(ground_current_vertex - vertices);
    R_ResetBlightLayer();
    if (count) {
        blight_layer.texture = R_BlightTexture();
        blight_layer.type = MAPLAYERTYPE_GROUND;
        blight_layer.num_vertices = count;
        blight_layer.buffer = R_MakeVertexArrayObject(vertices, count);
        blight_layer_valid = blight_layer.buffer != NULL;
        blight_layer_generation = tr.viewDef.terrain_mask.generation;
    }
    ri.MemFree(vertices);
    ground_current_vertex = NULL;
}

bool R_BlightedCorner(uint32_t x, uint32_t y) {
    if (!blight_layer_valid || !blight_layer.buffer || !blight_tiles.corners) return false;
    int const cx = (int)x - (int)lroundf((blight_tiles.origin.x - tr.world->center.x) / TILE_SIZE);
    int const cy = (int)y - (int)lroundf((blight_tiles.origin.y - tr.world->center.y) / TILE_SIZE);
    return cx >= 0 && cy >= 0 && cx <= (int)blight_tiles.width && cy <= (int)blight_tiles.height &&
        blight_tiles.corners[cx + cy * (int)(blight_tiles.width + 1)];
}

void R_DrawBlightLayer(void) {
    if (!blight_layer_valid || !blight_layer.buffer) return;
    R_HdBindGround(blight_layer.texture);
    tr.shader_default.state.material |= BZ_HD_LAID;
    R_ApplyShader(&tr.shader_default);
    R_DrawBuffer(blight_layer.buffer, blight_layer.num_vertices);
}

static bool R_BlightTileCacheUpdate(viewDef_t const *view) {
    uint32_t cells_per_tile;
    uint32_t old_width = blight_tiles.width, old_height = blight_tiles.height;
    uint32_t new_width, new_height;

    if (!view || !view->terrain_mask.cells || !view->terrain_mask.width ||
        !view->terrain_mask.height || view->terrain_mask.cell_size <= 0.0f)
        return false;
    cells_per_tile = (uint32_t)floorf(TILE_SIZE / view->terrain_mask.cell_size + 0.5f);
    if (!cells_per_tile || fabsf(cells_per_tile * view->terrain_mask.cell_size - TILE_SIZE) > 0.01f)
        return false;
    new_width = (view->terrain_mask.width + cells_per_tile - 1) / cells_per_tile;
    new_height = (view->terrain_mask.height + cells_per_tile - 1) / cells_per_tile;
    if (!blight_tiles.active || old_width != new_width || old_height != new_height ||
        blight_tiles.origin.x != view->terrain_mask.origin.x ||
        blight_tiles.origin.y != view->terrain_mask.origin.y ||
        blight_tiles.cell_size != view->terrain_mask.cell_size) {
        blight_tiles.width = new_width;
        blight_tiles.height = new_height;
        SAFE_DELETE(blight_tiles.active, ri.MemFree);
        SAFE_DELETE(blight_tiles.corners, ri.MemFree);
        blight_tiles.active = ri.MemAlloc(blight_tiles.width * blight_tiles.height);
        blight_tiles.corners = ri.MemAlloc((blight_tiles.width + 1) * (blight_tiles.height + 1));
        if (!blight_tiles.active || !blight_tiles.corners) {
            fprintf(stderr, "R_UpdateBlightLayer: failed to allocate %ux%u tile cache\n",
                    (unsigned)blight_tiles.width, (unsigned)blight_tiles.height);
            SAFE_DELETE(blight_tiles.active, ri.MemFree);
            SAFE_DELETE(blight_tiles.corners, ri.MemFree);
            blight_tiles.width = blight_tiles.height = 0;
            return false;
        }
        memset(blight_tiles.active, 0, blight_tiles.width * blight_tiles.height);
        memset(blight_tiles.corners, 0, (blight_tiles.width + 1) * (blight_tiles.height + 1));
        blight_tiles.origin = view->terrain_mask.origin;
        blight_tiles.cell_size = view->terrain_mask.cell_size;
        blight_tiles.generation = ~0u;
    }
    if (blight_tiles.generation == view->terrain_mask.generation) return true;
    BLIGHT_LOG("cache generation=%u tiles=%ux%u\n",
            (unsigned)view->terrain_mask.generation,
            (unsigned)blight_tiles.width, (unsigned)blight_tiles.height);
    FOR_LOOP(cy, blight_tiles.height + 1) FOR_LOOP(cx, blight_tiles.width + 1) {
        int x = (int)lroundf((blight_tiles.origin.x - tr.world->center.x) / TILE_SIZE) + cx;
        int y = (int)lroundf((blight_tiles.origin.y - tr.world->center.y) / TILE_SIZE) + cy;
        /* Blight changes eligible ground corners, never the terrain type owned by a cliff mesh. The mask is asked
         * first: classifying the tiles around every corner of a map without blight took 80 ms on 256 by 256. */
        blight_tiles.corners[cx + cy * (blight_tiles.width + 1)] =
            TerrainMask_CornerValue(view->terrain_mask.cells, view->terrain_mask.width,
                view->terrain_mask.height, cells_per_tile, cx, cy) && !R_CliffOwnsCorner(tr.world, x, y);
    }
    FOR_LOOP(ty, blight_tiles.height) FOR_LOOP(tx, blight_tiles.width) {
        uint8_t const *corners = &blight_tiles.corners[tx + ty * (blight_tiles.width + 1)];
        blight_tiles.active[tx + ty * blight_tiles.width] =
            corners[0] || corners[1] || corners[blight_tiles.width + 1] ||
            corners[blight_tiles.width + 2];
    }
    blight_tiles.generation = view->terrain_mask.generation;
    return true;
}

/* Draw an immediate terrain-conforming splat using an explicit texture-atlas rectangle. */
void R_RenderRectSplatUV(rectSplatParams_t const *params)
{
    if (!params || !tr.world || !params->mins || !params->maxs || !params->uv_mins ||
        !params->uv_maxs || !params->texture) return;
    R_SetupSplatState(params);
    R_GenerateSplatTiles(params);
    R_FlushSplatBatch();
    R_SetSplatDepthBias(false);
    R_Call(glDepthMask, GL_TRUE);
}

void R_RenderRectSplat(vec2_t const *mins,
                       vec2_t const *maxs,
                       texture_t const *texture,
                       splat_shader_t *shader,
                       color32_t color)
{
    vec2_t const uv_mins = { 0, 0 }, uv_maxs = { 1, 1 };
    R_RenderRectSplatUV(&MAKE(rectSplatParams_t, .mins = mins, .maxs = maxs,
        .uv_mins = &uv_mins, .uv_maxs = &uv_maxs, .texture = texture, .shader = shader, .color = color));
}

/* Resolve and cache one ground layer's tileset texture; a missing TerrainArt row is reported once per layer. */
static texture_t const *R_GroundLayerTexture(war3map_t const *map, uint32_t layer) {
    PATHSTR path;
    w3TerrainArt_t const *terrain;
    if (layer >= MAX_MAP_LAYERS) return NULL;
    if (g_groundTextures[layer]) return g_groundTextures[layer];
    terrain = R_TerrainArt(map->grounds[layer]);
    if (terrain && terrain->file && terrain->dir) {
        snprintf(path, sizeof(path), "%s\\%s.blp", terrain->dir, terrain->file);
        return g_groundTextures[layer] = R_LoadTexture(path);
    }
    if (!g_warn_missing_terrain_art[layer]) {
        fprintf(stderr, "WC3 renderer: missing terrain art for ground layer %u (rawcode %u)\n", layer, map->grounds[layer]);
        g_warn_missing_terrain_art[layer] = true;
    }
    return NULL;
}

/* Bake one segment's tiles for a ground batch into the scratch buffer and return the vertex count. */
static uint32_t R_BakeGroundSegment(war3map_t const *map, uint32_t sx, uint32_t sy, uint32_t batch) {
    uint32_t const x0 = sx * GROUND_SEGMENT_SIZE, y0 = sy * GROUND_SEGMENT_SIZE;
    uint32_t const x1 = MIN(x0 + GROUND_SEGMENT_SIZE, map->width - 1);
    uint32_t const y1 = MIN(y0 + GROUND_SEGMENT_SIZE, map->height - 1);
    texture_t const *texture = R_GroundPicture(batch % MAX_MAP_LAYERS); /* its own shape: with or without the extra tiles */
    ground_current_vertex = ground_vertex_buffer;
    for (uint32_t x = x0; x < x1; x++)
        for (uint32_t y = y0; y < y1; y++)
            R_MakeTile(map, x, y, batch, texture);
    return (uint32_t)(ground_current_vertex - ground_vertex_buffer);
}

static box3_t R_GroundSegmentBounds(war3map_t const *map, uint32_t sx, uint32_t sy) {
    uint32_t const x0 = sx * GROUND_SEGMENT_SIZE, y0 = sy * GROUND_SEGMENT_SIZE;
    uint32_t const x1 = MIN(x0 + GROUND_SEGMENT_SIZE, map->width - 1);
    uint32_t const y1 = MIN(y0 + GROUND_SEGMENT_SIZE, map->height - 1);
    box3_t bounds = { .min = MAKE(vec3_t, FLT_MAX, FLT_MAX, FLT_MAX),
                      .max = MAKE(vec3_t, -FLT_MAX, -FLT_MAX, -FLT_MAX) };
    for (uint32_t x = x0; x <= x1; x++) for (uint32_t y = y0; y <= y1; y++) {
        vec3_t const point = R_GetVertexPosition(map, x, y, true);
        bounds.min.x = MIN(bounds.min.x, point.x);
        bounds.min.y = MIN(bounds.min.y, point.y);
        bounds.min.z = MIN(bounds.min.z, point.z);
        bounds.max.x = MAX(bounds.max.x, point.x);
        bounds.max.y = MAX(bounds.max.y, point.y);
        bounds.max.z = MAX(bounds.max.z, point.z);
    }
    return bounds;
}

/* One whole-map vertex buffer per ground texture keeps the ground at one draw call per layer instead of one
 * per segment per layer. Tiles are baked segment by segment and each segment's first vertex is recorded, so
 * a terrain deformation or a map editor edit re-bakes only its own slice (R_UpdateGroundSegment). A ground of the
 * tile list that no corner uses yet still gets its batch, empty, so the editor's first stroke of it has one to grow. */
maplayer_t *R_BuildGroundLayerGlobal(war3map_t const *map, uint32_t batch) {
    uint32_t const layer = batch % MAX_MAP_LAYERS;
    uint32_t const segs_x = (map->width - 1 + GROUND_SEGMENT_SIZE - 1) / GROUND_SEGMENT_SIZE;
    uint32_t const segs_y = (map->height - 1 + GROUND_SEGMENT_SIZE - 1) / GROUND_SEGMENT_SIZE;
    uint32_t const segment_count = segs_x * segs_y;
    maplayer_t *mapLayer;
    vertex_t *whole, *cursor;
    uint32_t *first;

    if (!R_GroundLayerTexture(map, layer)) return NULL;
    FOR_LOOP(i, MIN(map->num_grounds, MAX_MAP_LAYERS)) R_GroundLayerTexture(map, i); /* any of them may cover a cell */
    R_EnsureTileGroundCache(map);
    /* Construction scratch must not remain resident (or leak when the next map is larger). */
    whole = cursor = ri.MemAlloc(sizeof(vertex_t) * (map->width - 1) * (map->height - 1) * 6);
    first = ri.MemAlloc(sizeof(uint32_t) * (segment_count + 1));
    if (!g_groundSegmentBounds || !g_groundSegmentVisible ||
        g_groundSegmentColumns != segs_x || g_groundSegmentRows != segs_y) {
        SAFE_DELETE(g_groundSegmentBounds, ri.MemFree);
        SAFE_DELETE(g_groundSegmentVisible, ri.MemFree);
        g_groundSegmentBounds = ri.MemAlloc(sizeof(*g_groundSegmentBounds) * segment_count);
        g_groundSegmentVisible = ri.MemAlloc(sizeof(*g_groundSegmentVisible) * segment_count);
        if (g_groundSegmentBounds && g_groundSegmentVisible) {
            g_groundSegmentColumns = segs_x;
            g_groundSegmentRows = segs_y;
            FOR_LOOP(sy, segs_y) FOR_LOOP(sx, segs_x)
                g_groundSegmentBounds[sx + sy * segs_x] = R_GroundSegmentBounds(map, sx, sy);
        } else {
            SAFE_DELETE(g_groundSegmentBounds, ri.MemFree);
            SAFE_DELETE(g_groundSegmentVisible, ri.MemFree);
            g_groundSegmentColumns = g_groundSegmentRows = 0;
        }
    }
    FOR_LOOP(sy, segs_y) FOR_LOOP(sx, segs_x) {
        uint32_t const count = R_BakeGroundSegment(map, sx, sy, batch);
        first[sx + sy * segs_x] = (uint32_t)(cursor - whole);
        memcpy(cursor, ground_vertex_buffer, count * sizeof(vertex_t));
        cursor += count;
    }
    first[segment_count] = (uint32_t)(cursor - whole);
    ground_current_vertex = NULL;
    mapLayer = ri.MemAlloc(sizeof(maplayer_t));
    mapLayer->texture = g_groundTextures[layer];
    mapLayer->whole = batch >= GROUND_WHOLE;
    mapLayer->type = MAPLAYERTYPE_GROUND;
    mapLayer->num_vertices = (uint32_t)(cursor - whole);
    mapLayer->buffer = R_MakeVertexArrayObject(whole, mapLayer->num_vertices);
    ri.MemFree(whole);
    g_groundBatches[batch] = (groundBatch_t){ .layer = mapLayer, .first = first,
                                               .columns = segs_x, .rows = segs_y };
    return mapLayer;
}

/* Put a slice of another length, count vertices baked in ground_vertex_buffer, in place of slice index: the layer's
 * buffer is made again at its exact new size around it on the GPU, and every later slice's first vertex moves. */
static void R_ResizeGroundSlice(groundBatch_t *batch, uint32_t index, uint32_t count) {
    maplayer_t *layer = batch->layer;
    uint32_t const last = batch->columns * batch->rows, old = batch->first[index + 1] - batch->first[index];
    layer->buffer = R_SpliceVertexArrayObject((buffer_t *)layer->buffer, &MAKE(vertexSplice_t, .total = layer->num_vertices, .first = batch->first[index], .removed = old, .count = count, .vertices = ground_vertex_buffer));
    for (uint32_t i = index + 1; i <= last; i++) batch->first[i] += count - old;
    layer->num_vertices = batch->first[last];
}

/* Re-bake one segment of every ground batch. A height change (a deformation, a height brush) keeps each tile's count,
 * and the slice is overwritten where it lives. A ground painted over another, or a cliff raised or lowered, changes how
 * many tiles a layer has there (a tile joins every layer up to its highest corner's ground), and the slice is resized.
 * Such a slice used to be refused and logged on every edit, so the ground under an Apply Texture stroke never showed. */
void R_UpdateGroundSegment(war3map_t const *map, uint32_t sx, uint32_t sy) {
    uint32_t const chunks = SEGMENT_SIZE / GROUND_SEGMENT_SIZE;
    if (g_tile_ground.map == map && g_tile_ground.ground &&
        g_tile_ground.width == map->width && g_tile_ground.height == map->height) {
        uint32_t const x0 = sx * SEGMENT_SIZE > 0 ? sx * SEGMENT_SIZE - 1 : 0;
        uint32_t const y0 = sy * SEGMENT_SIZE > 0 ? sy * SEGMENT_SIZE - 1 : 0;
        uint32_t const x1 = MIN((sx + 1) * SEGMENT_SIZE + 1, map->width - 1);
        uint32_t const y1 = MIN((sy + 1) * SEGMENT_SIZE + 1, map->height - 1);
        for (uint32_t y = y0; y < y1; y++) for (uint32_t x = x0; x < x1; x++)
            g_tile_ground.ground[x + y * (map->width - 1)] = R_TileHasGround(map, (int)x, (int)y) ? 1 : 0;
    }
    FOR_LOOP(dy, chunks) FOR_LOOP(dx, chunks) {
        uint32_t const gx = sx * chunks + dx, gy = sy * chunks + dy;
        if (g_groundSegmentBounds && gx < g_groundSegmentColumns && gy < g_groundSegmentRows)
            g_groundSegmentBounds[gx + gy * g_groundSegmentColumns] = R_GroundSegmentBounds(map, gx, gy);
        FOR_LOOP(i, GROUND_BATCHES) {
            groundBatch_t *batch = &g_groundBatches[i];
            if (!batch->layer || gx >= batch->columns || gy >= batch->rows) continue;
            uint32_t const index = gx + gy * batch->columns, count = R_BakeGroundSegment(map, gx, gy, i);
            ground_current_vertex = NULL;
            if (count != batch->first[index + 1] - batch->first[index]) R_ResizeGroundSlice(batch, index, count);
            else if (count) R_UpdateVertexArrayObject(batch->layer->buffer, batch->first[index], ground_vertex_buffer, count);
        }
    }
}

/* Ground batches retain each terrain segment as one contiguous range. Avoid sending
 * off-screen tile vertices through the vertex shader and reuse per-view culling
 * results across all texture layers. */
void R_PrepareGroundVisibility(bool cull) {
    uint32_t const count = g_groundSegmentColumns * g_groundSegmentRows;
    if (!g_groundSegmentVisible || !g_groundSegmentBounds) return;
    FOR_LOOP(index, count) {
        g_groundSegmentVisible[index] = !cull ||
            (Frustum_ContainsAABox(&tr.viewDef.frustum, &g_groundSegmentBounds[index]) != 0);
    }
}

void R_DrawGroundLayer(maplayer_t const *layer) {
    R_DrawGroundLayerLit(layer, NULL);
}

/* Draw one ground texture layer, lighting each 8x8-tile segment with the omni lights reaching its AABB (#2799).
 * When no omni lights are active (or on unlit segments), adjacent runs still batch in one R_DrawBufferRanges call. */
void R_DrawGroundLayerLit(maplayer_t const *layer, terrainLighting_t const *base_env) {
    groundBatch_t const *batch = NULL;
    bool const per_segment_lights = base_env && base_env->count > 0 && MDLX_SceneLightsCount() > 0 &&
                                    g_groundSegmentBounds != NULL;

    if (!layer || !layer->buffer || !layer->num_vertices) return;
    FOR_LOOP(i, GROUND_BATCHES) {
        if (g_groundBatches[i].layer == layer) {
            batch = &g_groundBatches[i];
            break;
        }
    }
    if (!batch || !batch->first || !g_groundSegmentVisible ||
        ((tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) && !per_segment_lights)) {
        R_ApplyShader(&tr.shader_default);
        R_DrawBuffer(layer->buffer, layer->num_vertices);
        return;
    }

    GLint firsts[256];
    GLsizei counts[256];
    GLsizei run_count = 0;
    if (per_segment_lights) {
        bool base_bound = false;
        FOR_LOOP(y, batch->rows) FOR_LOOP(x, batch->columns) {
            uint32_t const index = x + y * batch->columns;
            uint32_t const first = batch->first[index], end = batch->first[index + 1];
            if (end <= first || !g_groundSegmentVisible[index]) continue;
            terrainLighting_t seg = *base_env;
            int const room = BZ_TERRAIN_LIGHT_MAX - (int)seg.count;
            int const added = room > 0
                ? MDLX_SceneLightsForBox(&g_groundSegmentBounds[index], MDLX_TERRAIN_LIGHT_SHARE,
                                         &seg.lights[seg.count], room)
                : 0;
            if (!added) {
                firsts[run_count] = (GLint)first;
                counts[run_count] = (GLsizei)(end - first);
                if (++run_count == 256) {
                    if (!base_bound) {
                        R_SetTerrainLighting(&tr.shader_default, base_env);
                        R_ApplyShader(&tr.shader_default);
                        base_bound = true;
                    }
                    R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
                    run_count = 0;
                }
                continue;
            }
            if (run_count) {
                if (!base_bound) {
                    R_SetTerrainLighting(&tr.shader_default, base_env);
                    R_ApplyShader(&tr.shader_default);
                }
                R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
                run_count = 0;
            }
            seg.count += (uint32_t)added;
            R_SetTerrainLighting(&tr.shader_default, &seg);
            R_ApplyShader(&tr.shader_default);
            base_bound = false;
            GLint const sf = (GLint)first;
            GLsizei const sc = (GLsizei)(end - first);
            R_DrawBufferRanges(layer->buffer, &sf, &sc, 1);
        }
        if (run_count) {
            if (!base_bound) {
                R_SetTerrainLighting(&tr.shader_default, base_env);
                R_ApplyShader(&tr.shader_default);
            }
            R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
        }
        return;
    }

    R_ApplyShader(&tr.shader_default);
    FOR_LOOP(y, batch->rows) {
        uint32_t run_first = 0, run_end = 0;
        bool in_run = false;
        FOR_LOOP(x, batch->columns) {
            uint32_t const index = x + y * batch->columns;
            uint32_t const first = batch->first[index], end = batch->first[index + 1];
            bool const visible = end > first && g_groundSegmentVisible[index];
            if (visible) {
                if (!in_run) run_first = first;
                run_end = end;
                in_run = true;
            } else if (in_run) {
                firsts[run_count] = (GLint)run_first;
                counts[run_count] = (GLsizei)(run_end - run_first);
                if (++run_count == 256) {
                    R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
                    run_count = 0;
                }
                in_run = false;
            }
        }
        if (in_run) {
            firsts[run_count] = (GLint)run_first;
            counts[run_count] = (GLsizei)(run_end - run_first);
            if (++run_count == 256) {
                R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
                run_count = 0;
            }
        }
    }
    if (run_count) R_DrawBufferRanges(layer->buffer, firsts, counts, run_count);
}

void R_RenderSplatVertices(vertex_t const *vertices, uint32_t count, texture_t const *texture, splat_shader_t *shader) {
    mat4_t model_matrix;
    if (!vertices || !count || !texture || !shader) return;

    Matrix4_identity(&model_matrix);
    R_BindTexture(texture, 0);
    R_SetTextureWrap(texture, false, false); /* this pass uses 0..1 UVs, so clamp the border instead of tiling */

    shader->state.viewProjection = tr.viewDef.viewProjectionMatrix;
    shader->state.model = model_matrix;

    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_Call(glDepthMask, GL_FALSE);
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, (GLsizeiptr)(count * sizeof(vertex_t)), vertices, GL_STREAM_DRAW);
    R_StatsDraw(GL_TRIANGLES, count, 1);
    R_ApplyShader(shader);
    R_Call(glDrawArrays, GL_TRIANGLES, 0, (GLsizei)count);
    R_Call(glDepthMask, GL_TRUE);
}

void R_RenderFlatRectSplat(vec2_t const *mins,
                           vec2_t const *maxs,
                           float z,
                           texture_t const *texture,
                           splat_shader_t *shader,
                           color32_t color)
{
    float const width = maxs->x - mins->x;
    float const height = maxs->y - mins->y;
    if (!texture || width <= 0 || height <= 0) {
        return;
    }

    vertex_t vertices[6] = {
        { .position = { mins->x, mins->y, z }, .texcoord = { 0, 1 }, .normal = { 0, 0, 1 }, .color = color },
        { .position = { maxs->x, mins->y, z }, .texcoord = { 1, 1 }, .normal = { 0, 0, 1 }, .color = color },
        { .position = { maxs->x, maxs->y, z }, .texcoord = { 1, 0 }, .normal = { 0, 0, 1 }, .color = color },
        { .position = { mins->x, mins->y, z }, .texcoord = { 0, 1 }, .normal = { 0, 0, 1 }, .color = color },
        { .position = { maxs->x, maxs->y, z }, .texcoord = { 1, 0 }, .normal = { 0, 0, 1 }, .color = color },
        { .position = { mins->x, maxs->y, z }, .texcoord = { 0, 0 }, .normal = { 0, 0, 1 }, .color = color },
    };
    R_RenderSplatVertices(vertices, sizeof(vertices) / sizeof(vertices[0]), texture, shader);
}

void R_RenderSplat(vec2_t const *position,
                   float radius,
                   texture_t const *texture,
                   splat_shader_t *shader,
                   color32_t color)
{
    vec2_t mins = {
        .x = position->x - radius,
        .y = position->y - radius,
    };
    vec2_t maxs = {
        .x = position->x + radius,
        .y = position->y + radius,
    };

    R_RenderRectSplat(&mins, &maxs, texture, shader, color);
}

vec3_t CM_PointIntoHeightmap(vec3_t const *point) {
    if (!point || !tr.world) {
        return (vec3_t){0};
    }
    return (vec3_t) {
        .x = (point->x - tr.world->center.x) / TILE_SIZE,
        .y = (point->y - tr.world->center.y) / TILE_SIZE,
        .z = point->z
    };
}

float R_GetHeightMapValue(int x, int y) {
    return GetWar3MapVertexHeight(GetWar3MapVertex(tr.world, x, y)) +
        R_W3TerrainOffsetAtPoint(tr.world->center.x + x * TILE_SIZE,
                                 tr.world->center.y + y * TILE_SIZE);
}

vec3_t R_PointFromHeightmap(vec3_t const *point) {
    return (vec3_t) {
        .x = point->x * TILE_SIZE + tr.world->center.x,
        .y = point->y * TILE_SIZE + tr.world->center.y,
        .z = point->z
    };
}

static bool R_ClipTraceToHeightmap(line3_t const *line, float max_x, float max_y, float *t0, float *t1) {
    float const bounds_min[2] = { 0.0f, 0.0f };
    float const bounds_max[2] = { max_x, max_y };
    float const start[2] = { line->a.x, line->a.y };
    float const finish[2] = { line->b.x, line->b.y };

    *t0 = 0.0f;
    *t1 = 1.0f;
    FOR_LOOP(axis, 2) {
        float const dir = finish[axis] - start[axis];
        float near_t;
        float far_t;

        if (fabsf(dir) < EPSILON) {
            if (start[axis] < bounds_min[axis] || start[axis] > bounds_max[axis]) {
                return false;
            }
            continue;
        }

        near_t = (bounds_min[axis] - start[axis]) / dir;
        far_t = (bounds_max[axis] - start[axis]) / dir;
        if (near_t > far_t) {
            float const swap = near_t;
            near_t = far_t;
            far_t = swap;
        }
        *t0 = MAX(*t0, near_t);
        *t1 = MIN(*t1, far_t);
        if (*t0 > *t1) {
            return false;
        }
    }
    return true;
}

#define TILE_EDGE_SLACK 1e-3f // tiles; far more than the rounding of a sight line, far less than a pathing cell

/* Fix (#2769): with the camera on a tile edge the middle column of the screen looks along that edge, and a strict
 * triangle test let rounding put the hit outside both tiles that share it. No ground was found there, so the building
 * ghost flickered away and clicks were lost. Each half of the tile now takes a hit a little past its edges. */
static bool R_TraceHeightmapTile(int x, int y, line3_t const *line, vec3_t *output) {
    float const h00 = R_GetHeightMapValue(x, y), h10 = R_GetHeightMapValue(x + 1, y);
    float const h01 = R_GetHeightMapValue(x, y + 1), h11 = R_GetHeightMapValue(x + 1, y + 1);
    vec3_t const a = { line->a.x - x, line->a.y - y, line->a.z }, b = { line->b.x - x, line->b.y - y, line->b.z };
    vec3_t const step = Vector3_sub(&b, &a);

    /* The half below the diagonal from (0, 0) to (1, 1), then the one above it. */
    FOR_LOOP(upper, 2) {
        float const slope_x = upper ? h11 - h01 : h10 - h00, slope_y = upper ? h01 - h00 : h11 - h10;
        float const above_a = a.z - h00 - slope_x * a.x - slope_y * a.y;
        float const above_b = b.z - h00 - slope_x * b.x - slope_y * b.y;
        if ((above_a > 0) == (above_b > 0)) continue;
        vec3_t const at = Vector3_mad(&a, above_a / (above_a - above_b), &step);
        float const low = upper ? at.x : at.y, high = upper ? at.y : at.x;
        if (low < -TILE_EDGE_SLACK || high > 1.0f + TILE_EDGE_SLACK || low > high + TILE_EDGE_SLACK) continue;
        *output = (vec3_t){ at.x + x, at.y + y, at.z };
        return true;
    }
    return false;
}

/* Where a world line first meets the terrain. */
bool _W3M_TraceLine(line3_t const *gline, vec3_t *output) {
    if (!gline || !output || !tr.world) {
        return false;
    }
    line3_t line = {
        .a = CM_PointIntoHeightmap(&gline->a),
        .b = CM_PointIntoHeightmap(&gline->b),
    };
    int const tiles_x = (int)tr.world->width - 1;
    int const tiles_y = (int)tr.world->height - 1;
    float t0;
    float t1;
    float dir_x;
    float dir_y;
    int tile_x;
    int tile_y;
    int step_x;
    int step_y;
    float t_max_x;
    float t_max_y;
    float t_delta_x;
    float t_delta_y;

    if (tiles_x <= 0 || tiles_y <= 0 ||
        !R_ClipTraceToHeightmap(&line, (float)tiles_x, (float)tiles_y, &t0, &t1)) {
        return false;
    }

    dir_x = line.b.x - line.a.x;
    dir_y = line.b.y - line.a.y;
    tile_x = (int)floorf(line.a.x + dir_x * t0);
    tile_y = (int)floorf(line.a.y + dir_y * t0);
    tile_x = MAX(0, MIN(tiles_x - 1, tile_x));
    tile_y = MAX(0, MIN(tiles_y - 1, tile_y));

    if (fabsf(dir_x) < EPSILON) {
        step_x = 0;
        t_max_x = 1.0e30f;
        t_delta_x = 1.0e30f;
    } else {
        step_x = dir_x > 0.0f ? 1 : -1;
        t_max_x = (((float)tile_x + (step_x > 0 ? 1.0f : 0.0f)) - line.a.x) / dir_x;
        t_delta_x = fabsf(1.0f / dir_x);
    }

    if (fabsf(dir_y) < EPSILON) {
        step_y = 0;
        t_max_y = 1.0e30f;
        t_delta_y = 1.0e30f;
    } else {
        step_y = dir_y > 0.0f ? 1 : -1;
        t_max_y = (((float)tile_y + (step_y > 0 ? 1.0f : 0.0f)) - line.a.y) / dir_y;
        t_delta_y = fabsf(1.0f / dir_y);
    }

    while (tile_x >= 0 && tile_y >= 0 && tile_x < tiles_x && tile_y < tiles_y) {
        if (R_TraceHeightmapTile(tile_x, tile_y, &line, output)) {
            *output = R_PointFromHeightmap(output);
            return true;
        }
        if (t_max_x < t_max_y) {
            if (t_max_x > t1) {
                break;
            }
            tile_x += step_x;
            t_max_x += t_delta_x;
        } else {
            if (t_max_y > t1) {
                break;
            }
            tile_y += step_y;
            t_max_y += t_delta_y;
        }
    }
    return false;
}
