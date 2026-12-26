#include "r_war3map.h"
#include "common/map_load_debug.h"
#include "games/warcraft-3/common/war3map_vertices.h"
#include "games/warcraft-3/common/asset_names.h"
#include "games/warcraft-3/common/minimap_render.h"
#include "../mdx/r_mdx.h"
#include "../mdx/r_mdx_popcorn.h"
#include "../r_hd.h"
#include "renderer/r_game.h"
#include "renderer/r_shader.h"
#include <float.h>
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define R_W3_SHADOW_CELLS 4 // war3map.shd cells along a tile's side: one per 32-unit pathing cell
mapsegment_t *g_mapSegments = NULL;
maplayer_t *g_groundLayers = NULL;

#define WC3_TERRAIN_DEFORM_MAX 32
#define WC3_TERRAIN_DEFORM_UPDATE_MS 33
typedef struct {
    terrainDeform_t params;
    uint32_t start_time, stop_time, stop_fade_ms;
    float stop_base_fade;
    bool active, stopping;
} wc3TerrainDeformation_t;
static wc3TerrainDeformation_t w3_deformations[WC3_TERRAIN_DEFORM_MAX];
static float *w3_terrain_offsets;
/* The map's own ground of each vertex. The cliff bake paints a cliff's ground tile onto the corners it covers in the
 * drawn vertices (R_MakeCliff), where the ground bake reads it; an edit compares against this, and a rebuilt segment
 * starts from it again so a cliff lowered away leaves no paint behind (R_W3UpdateTerrain, R_W3EmitChangedTerrain). */
static uint8_t *w3_authored_ground;
static uint8_t (*w3_map_ground)[2]; /* each vertex's ground and variation as the file has them, from the first paint on */
static uint8_t *w3_terrain_dirty_segments;
static uint32_t w3_terrain_offset_count, w3_deform_last_update, w3_terrain_segment_count;
static bool w3_terrain_rebuild_pending;
static int w3_deform_x0, w3_deform_y0, w3_deform_x1, w3_deform_y1;
static bool w3_deform_bounds_valid;
bool w3_terrain_offsets_active;
static bool w3_warn_deform_unavailable, w3_warn_deform_type, w3_warn_deform_pool;
static void R_W3ResetTerrainDeformations(void);
static void R_W3KeepAuthoredGround(war3map_t const *map);
static mapsegment_t *R_BuildMapSegment(war3map_t const *map, uint32_t sx, uint32_t sy);
static vec3_t R_GetMapVertexPoint(war3map_t const *map, uint32_t x, uint32_t y);
static void R_LoadMapSegments(war3map_t const *map);
static bool R_W3GetGridBounds(war3map_t const *map, wc3TerrainDeformation_t const *deform,
                              int *x0, int *y0, int *x1, int *y1);


static float R_W3SmoothStep(float t) {
    t = MAX(0.0f, MIN(1.0f, t));
    return t * t * (3.0f - 2.0f * t);
}

static uint32_t R_W3DeformHash(uint32_t x, uint32_t y, uint32_t seed) {
    uint32_t v = x * 0x9e3779b9u ^ y * 0x85ebca6bu ^ seed * 0xc2b2ae35u;
    v ^= v >> 16; v *= 0x7feb352du; v ^= v >> 15; v *= 0x846ca68bu; v ^= v >> 16;
    return v;
}

static float R_W3DeformationValue(wc3TerrainDeformation_t const *deform, float x, float y, uint32_t now) {
    terrainDeform_t const *p = &deform->params;
    float elapsed = (float)(now - deform->start_time) * 0.001f;
    float duration = (float)p->duration_ms * 0.001f;
    float fade = 1.0f, dx, dy, radius = 0.0f, shape = 0.0f;

    if (deform->stopping) {
        if (!deform->stop_fade_ms || now - deform->stop_time >= deform->stop_fade_ms) return 0.0f;
        fade *= deform->stop_base_fade *
                (1.0f - R_W3SmoothStep((float)(now - deform->stop_time) / deform->stop_fade_ms));
    } else if (!(p->flags & TERRAIN_DEFORM_PERMANENT)) {
        if (!duration || elapsed >= duration) return 0.0f;
        fade *= sinf((float)M_PI * elapsed / duration);
    }

    dx = x - p->origin.x; dy = y - p->origin.y;
    switch (p->type) {
    case TERRAIN_DEFORM_CRATER:
        radius = p->crater.radius;
        if (radius <= 0.0f) return 0.0f;
        {
            float q = sqrtf(dx * dx + dy * dy) / radius;
            float edge = 1.0f - R_W3SmoothStep(q);
            shape = -fabsf(p->crater.depth) * edge * edge;
        }
        break;
    case TERRAIN_DEFORM_RIPPLE:
        radius = p->ripple.radius;
        if (radius <= 0.0f) return 0.0f;
        {
            float q = sqrtf(dx * dx + dy * dy) / radius;
            float cycles = MAX(1.0f, p->ripple.space_waves);
            float period = MAX(0.05f, p->ripple.time_waves);
            float inner = MAX(0.0f, MIN(0.99f, p->ripple.radius_start));
            if (q > 1.0f || q < inner) return 0.0f;
            shape = p->ripple.depth * sinf((q - elapsed / period) * cycles * 2.0f * (float)M_PI) *
                    R_W3SmoothStep((1.0f - q) / MAX(0.001f, 1.0f - inner));
            if (p->flags & TERRAIN_DEFORM_LIMIT_NEGATIVE) shape = MAX(0.0f, shape);
        }
        break;
    case TERRAIN_DEFORM_WAVE:
        {
            float dir_x = p->wave.dir.x, dir_y = p->wave.dir.y;
            float dir_len = sqrtf(dir_x * dir_x + dir_y * dir_y);
            float along, across, speed = fabsf(p->wave.speed);
            radius = p->wave.radius;
            if (dir_len <= 0.0001f || speed <= 0.0f || radius <= 0.0f) return 0.0f;
            dir_x /= dir_len; dir_y /= dir_len;
            along = dx * dir_x + dy * dir_y;
            across = fabsf(dx * dir_y - dy * dir_x);
            if (along < 0.0f || along > p->wave.distance || across > radius) return 0.0f;
            shape = p->wave.depth * sinf((along - speed * elapsed) * (float)M_PI / speed) *
                    (1.0f - R_W3SmoothStep(across / radius));
            break;
        }
    case TERRAIN_DEFORM_RANDOM:
        radius = p->random.radius;
        if (radius <= 0.0f) return 0.0f;
        {
            float q = sqrtf(dx * dx + dy * dy) / radius;
            uint32_t interval = MAX(1u, p->update_ms);
            uint32_t sample = (now - deform->start_time) / interval;
            float random_value;
            if (q > 1.0f) return 0.0f;
            random_value = (float)(R_W3DeformHash((uint32_t)lroundf(x / TILE_SIZE),
                                                   (uint32_t)lroundf(y / TILE_SIZE),
                                                   p->id ^ sample) & 0xffffu) / 65535.0f;
            shape = LerpNumber(p->random.min_delta, p->random.max_delta, random_value) * (1.0f - R_W3SmoothStep(q));
            break;
        }
    default:
        return 0.0f;
    }
    return shape * fade;
}

static bool R_W3DeformationBounds(wc3TerrainDeformation_t const *deform, float *min_x,
                                  float *min_y, float *max_x, float *max_y) {
    terrainDeform_t const *p = &deform->params;
    float radius;
    FOR_LOOP(i, TERRAIN_DEFORM_FLOATS) if (!isfinite(p->data[i])) return false;
    switch (p->type) {
    case TERRAIN_DEFORM_WAVE: {
        float dir_x = p->wave.dir.x, dir_y = p->wave.dir.y, distance = p->wave.distance, width = p->wave.radius;
        float len = sqrtf(dir_x * dir_x + dir_y * dir_y);
        if (len <= 0.0001f || distance <= 0.0f || width <= 0.0f) return false;
        dir_x /= len; dir_y /= len;
        *min_x = p->origin.x + MIN(0.0f, dir_x * distance) - fabsf(dir_y) * width;
        *max_x = p->origin.x + MAX(0.0f, dir_x * distance) + fabsf(dir_y) * width;
        *min_y = p->origin.y + MIN(0.0f, dir_y * distance) - fabsf(dir_x) * width;
        *max_y = p->origin.y + MAX(0.0f, dir_y * distance) + fabsf(dir_x) * width;
        return true;
    }
    case TERRAIN_DEFORM_CRATER: radius = p->crater.radius; break;
    case TERRAIN_DEFORM_RIPPLE: radius = p->ripple.radius; break;
    case TERRAIN_DEFORM_RANDOM: radius = p->random.radius; break;
    default: return false;
    }
    if (radius <= 0.0f) return false;
    *min_x = p->origin.x - radius; *max_x = p->origin.x + radius;
    *min_y = p->origin.y - radius; *max_y = p->origin.y + radius;
    return true;
}

static void R_W3MarkDeformationBounds(wc3TerrainDeformation_t const *deform) {
    war3map_t const *map = tr.world;
    int x0, y0, x1, y1;
    if (!map || !w3_terrain_dirty_segments || !R_W3GetGridBounds(map, deform, &x0, &y0, &x1, &y1)) return;
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++)
        for (int sy = y / SEGMENT_SIZE - (y % SEGMENT_SIZE == 0 && y > 0);
             sy <= y / SEGMENT_SIZE && sy < (int)((map->height - 1) / SEGMENT_SIZE); sy++)
            for (int sx = x / SEGMENT_SIZE - (x % SEGMENT_SIZE == 0 && x > 0);
                 sx <= x / SEGMENT_SIZE && sx < (int)((map->width - 1) / SEGMENT_SIZE); sx++)
                w3_terrain_dirty_segments[sx + sy * ((map->width - 1) / SEGMENT_SIZE)] = 1;
}

static void R_W3MarkMapVertex(war3map_t const *map, uint32_t x, uint32_t y) {
    if (!map || !w3_terrain_dirty_segments) return;
    for (int sy = (int)y / SEGMENT_SIZE - (y % SEGMENT_SIZE == 0 && y > 0);
         sy <= (int)y / SEGMENT_SIZE && sy < (int)((map->height - 1) / SEGMENT_SIZE); sy++)
        for (int sx = (int)x / SEGMENT_SIZE - (x % SEGMENT_SIZE == 0 && x > 0);
             sx <= (int)x / SEGMENT_SIZE && sx < (int)((map->width - 1) / SEGMENT_SIZE); sx++)
            w3_terrain_dirty_segments[sx + sy * ((map->width - 1) / SEGMENT_SIZE)] = 1;
}

static bool R_W3GetGridBounds(war3map_t const *map, wc3TerrainDeformation_t const *deform,
                              int *x0, int *y0, int *x1, int *y1) {
    float min_x, min_y, max_x, max_y;
    if (!map || !map->width || !map->height ||
        !R_W3DeformationBounds(deform, &min_x, &min_y, &max_x, &max_y) ||
        !isfinite(min_x) || !isfinite(min_y) || !isfinite(max_x) || !isfinite(max_y) ||
        min_x > map->center.x + (map->width - 1) * TILE_SIZE || max_x < map->center.x ||
        min_y > map->center.y + (map->height - 1) * TILE_SIZE || max_y < map->center.y) return false;
    *x0 = (int)MAX(0.0f, MIN((float)map->width - 1.0f,
                             floorf((min_x - map->center.x) / TILE_SIZE)));
    *y0 = (int)MAX(0.0f, MIN((float)map->height - 1.0f,
                             floorf((min_y - map->center.y) / TILE_SIZE)));
    *x1 = (int)MAX(0.0f, MIN((float)map->width - 1.0f,
                             ceilf((max_x - map->center.x) / TILE_SIZE)));
    *y1 = (int)MAX(0.0f, MIN((float)map->height - 1.0f,
                             ceilf((max_y - map->center.y) / TILE_SIZE)));
    return true;
}

void R_W3StartTerrainDeformation(terrainDeform_t const *deformation) {
    wc3TerrainDeformation_t *slot = NULL;
    if (!deformation || !deformation->id || !tr.world) return;
    if (!w3_terrain_offsets) {
        if (!w3_warn_deform_unavailable) {
            fprintf(stderr, "WC3 renderer: terrain deformation unavailable for this map\n");
            w3_warn_deform_unavailable = true;
        }
        return;
    }
    if (deformation->type > TERRAIN_DEFORM_RANDOM) {
        if (!w3_warn_deform_type) {
            fprintf(stderr, "WC3 renderer: unsupported terrain deformation type %u\n", (unsigned)deformation->type);
            w3_warn_deform_type = true;
        }
        return;
    }
    FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) {
        if (w3_deformations[i].active && w3_deformations[i].params.id == deformation->id) {
            slot = &w3_deformations[i]; break;
        }
        if (!slot && !w3_deformations[i].active) slot = &w3_deformations[i];
    }
    if (!slot) {
        if (!w3_warn_deform_pool) {
            fprintf(stderr, "WC3 renderer: terrain deformation pool full; replacing oldest entry\n");
            w3_warn_deform_pool = true;
        }
        slot = &w3_deformations[0];
        FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX)
            if (w3_deformations[i].start_time < slot->start_time) slot = &w3_deformations[i];
    }
    if (slot->active)
        R_W3MarkDeformationBounds(slot);
    *slot = (wc3TerrainDeformation_t){ .params = *deformation,
        .start_time = tr.viewDef.time, .active = true };
    R_W3MarkDeformationBounds(slot);
    w3_terrain_rebuild_pending = true;
    w3_deform_last_update = 0;
}

void R_W3StopTerrainDeformation(uint32_t id, uint32_t fade_ms) {
    if (!id) return;
    FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) {
        wc3TerrainDeformation_t *deform = &w3_deformations[i];
        if (!deform->active || deform->params.id != id) continue;
        if (!fade_ms) {
            deform->active = false;
            R_W3MarkDeformationBounds(deform);
            w3_terrain_rebuild_pending = true;
        }
        else {
            deform->stopping = true;
            deform->stop_time = tr.viewDef.time;
            deform->stop_fade_ms = fade_ms;
            if (deform->params.flags & TERRAIN_DEFORM_PERMANENT) deform->stop_base_fade = 1.0f;
            else {
                uint32_t elapsed = tr.viewDef.time - deform->start_time;
                deform->stop_base_fade = deform->params.duration_ms
                    ? sinf((float)M_PI * MIN(1.0f, (float)elapsed / deform->params.duration_ms)) : 0.0f;
            }
            w3_terrain_rebuild_pending = true;
        }
        w3_deform_last_update = 0;
        return;
    }
}

void R_W3StopAllTerrainDeformations(void) {
    R_W3ResetTerrainDeformations();
}

float R_W3TerrainOffsetAtPoint(float x, float y) {
    war3map_t const *map = tr.world;
    float gx, gy, fx, fy, a, b, c, d, ab, cd;
    uint32_t x0, y0, x1, y1;
    if (!map || !w3_terrain_offsets ||
        w3_terrain_offset_count != (size_t)map->width * map->height) return 0.0f;
    gx = MAX(0.0f, MIN((float)map->width - 1.0f, (x - map->center.x) / TILE_SIZE));
    gy = MAX(0.0f, MIN((float)map->height - 1.0f, (y - map->center.y) / TILE_SIZE));
    /* Terrain vertex callers land exactly on grid points. Avoid four loads,
     * two floor operations, and bilinear lerps for that common case. */
    if (isfinite(gx) && isfinite(gy) && gx < (float)UINT32_MAX && gy < (float)UINT32_MAX) {
        uint32_t const ix = (uint32_t)gx, iy = (uint32_t)gy;
        if (gx == (float)ix && gy == (float)iy)
            return w3_terrain_offsets[ix + (size_t)iy * map->width];
    }
    fx = floorf(gx); fy = floorf(gy); x0 = (uint32_t)fx; y0 = (uint32_t)fy;
    x1 = MIN(map->width - 1, x0 + 1); y1 = MIN(map->height - 1, y0 + 1);
    a = w3_terrain_offsets[x0 + y0 * map->width]; b = w3_terrain_offsets[x1 + y0 * map->width];
    c = w3_terrain_offsets[x0 + y1 * map->width]; d = w3_terrain_offsets[x1 + y1 * map->width];
    ab = LerpNumber(a, b, gx - fx); cd = LerpNumber(c, d, gx - fx);
    return LerpNumber(ab, cd, gy - fy);
}

static void R_FreeMapLayers(maplayer_t * *layers) {
    while (*layers) {
        maplayer_t *layer = *layers;
        *layers = layer->next;
        if (layer->buffer) R_ReleaseVertexArrayObject((buffer_t *)layer->buffer);
        if (layer->splat_vertices) ri.MemFree(layer->splat_vertices);
        ri.MemFree(layer);
    }
}

static void R_FreeMapSegments(void) {
    while (g_mapSegments) {
        mapsegment_t *segment = g_mapSegments;
        g_mapSegments = segment->next;
        R_FreeMapLayers(&segment->layers);
        ri.MemFree(segment);
    }
}

static void R_FreeWar3Map(war3map_t *map) {
    if (!map) return;
    SAFE_DELETE(map->grounds, ri.MemFree);
    SAFE_DELETE(map->cliffs, ri.MemFree);
    SAFE_DELETE(map->vertices, ri.MemFree);
    ri.MemFree(map);
}

static void R_W3ClearTerrainDeformations(void) {
    SAFE_DELETE(w3_terrain_offsets, ri.MemFree);
    SAFE_DELETE(w3_authored_ground, ri.MemFree);
    SAFE_DELETE(w3_map_ground, ri.MemFree);
    SAFE_DELETE(w3_terrain_dirty_segments, ri.MemFree);
    w3_terrain_offset_count = 0;
    w3_terrain_segment_count = 0;
    w3_deform_last_update = 0;
    w3_terrain_rebuild_pending = false;
    w3_deform_bounds_valid = false;
    w3_terrain_offsets_active = false;
    memset(w3_deformations, 0, sizeof(w3_deformations));
}

static void R_W3ResetTerrainDeformations(void) {
    R_InvalidateSplatGeometryCache();
    memset(w3_deformations, 0, sizeof(w3_deformations));
    if (w3_terrain_offsets) memset(w3_terrain_offsets, 0, (size_t)w3_terrain_offset_count * sizeof(float));
    if (w3_terrain_dirty_segments) memset(w3_terrain_dirty_segments, 1, w3_terrain_segment_count);
    w3_deform_last_update = 0;
    w3_deform_bounds_valid = false;
    w3_terrain_offsets_active = false;
    w3_terrain_rebuild_pending = true;
}

static void R_W3SetMapTerrainOffsets(war3map_t *map) {
    size_t count;
    R_W3ClearTerrainDeformations();
    if (!map || !map->width || !map->height) return;
    if (map->width - 1 < SEGMENT_SIZE || map->height - 1 < SEGMENT_SIZE ||
        (map->width - 1) % SEGMENT_SIZE || (map->height - 1) % SEGMENT_SIZE) {
        fprintf(stderr, "WC3 renderer: terrain deformation requires complete terrain segments\n");
        return;
    }
    count = (size_t)map->width * map->height;
    if (count > UINT32_MAX || count > SIZE_MAX / sizeof(float)) {
        fprintf(stderr, "WC3 renderer: terrain deformation grid dimensions overflow\n");
        return;
    }
    w3_terrain_segment_count = ((map->width - 1) / SEGMENT_SIZE) * ((map->height - 1) / SEGMENT_SIZE);
    w3_terrain_offsets = ri.MemAlloc((long)(count * sizeof(float)));
    w3_authored_ground = ri.MemAlloc((long)count);
    w3_terrain_dirty_segments = ri.MemAlloc((long)w3_terrain_segment_count);
    if (!w3_terrain_offsets || !w3_authored_ground || !w3_terrain_dirty_segments) {
        fprintf(stderr, "WC3 renderer: failed to allocate terrain deformation grid\n");
        R_W3ClearTerrainDeformations();
        return;
    }
    memset(w3_terrain_offsets, 0, count * sizeof(float));
    memset(w3_terrain_dirty_segments, 0, w3_terrain_segment_count);
    w3_terrain_offset_count = (uint32_t)count;
    R_W3KeepAuthoredGround(map);
}

/* Note each vertex's ground as the map has it, before the cliff bake paints any (registration, Modify Tileset). */
static void R_W3KeepAuthoredGround(war3map_t const *map) {
    if (w3_authored_ground && map->vertices && w3_terrain_offset_count == map->width * map->height)
        FOR_LOOP(i, w3_terrain_offset_count) w3_authored_ground[i] = ((war3mapVertex_t const *)map->vertices)[i].ground;
}

/* A rebuilt segment's corners start from the map's own ground again; its cliffs and its clean neighbours' paint them
 * anew before its ground is baked (R_W3EmitChangedTerrain). */
static void R_W3RestoreAuthoredGround(war3map_t const *map, uint32_t sx, uint32_t sy) {
    if (!w3_authored_ground) return;
    for (uint32_t y = sy * SEGMENT_SIZE; y <= (sy + 1) * SEGMENT_SIZE; y++)
        for (uint32_t x = sx * SEGMENT_SIZE; x <= (sx + 1) * SEGMENT_SIZE; x++)
            ((war3mapVertex_t *)GetWar3MapVertex(map, x, y))->ground = w3_authored_ground[x + y * map->width];
}

/* The game painted these vertices (SetTerrainType); the next frame bakes their segments again. */
static void R_W3PaintVertex(war3map_t const *map, uint32_t x, uint32_t y, uint8_t ground, uint8_t variation) {
    uint32_t const i = x + y * map->width;
    war3mapVertex_t *const vertex = (war3mapVertex_t *)map->vertices + i;
    if (w3_authored_ground[i] == ground && vertex->groundVariation == variation) return;
    w3_authored_ground[i] = vertex->ground = ground, vertex->groundVariation = variation;
    R_W3MarkMapVertex(map, x, y);
    w3_terrain_rebuild_pending = true;
}

void R_W3PaintGround(groundCell_t const *cells, uint32_t count, bool reset) {
    war3map_t const *const map = tr.world;
    uint32_t const total = map ? map->width * map->height : 0;
    if (!map || !map->vertices || !w3_authored_ground || w3_terrain_offset_count != total) return;
    if (reset && w3_map_ground)
        FOR_LOOP(i, total) R_W3PaintVertex(map, i % map->width, i / map->width, w3_map_ground[i][0], w3_map_ground[i][1]);
    if (count && !w3_map_ground) {
        if (!(w3_map_ground = ri.MemAlloc((long)(total * sizeof(*w3_map_ground))))) return;
        FOR_LOOP(i, total) {
            w3_map_ground[i][0] = w3_authored_ground[i];
            w3_map_ground[i][1] = ((war3mapVertex_t const *)map->vertices)[i].groundVariation;
        }
    }
    FOR_LOOP(i, count)
        if (cells[i].x < map->width && cells[i].y < map->height && cells[i].ground < map->num_grounds)
            R_W3PaintVertex(map, cells[i].x, cells[i].y, cells[i].ground, cells[i].variation & 31);
}

/* A deformed or edited segment rebuilds its own water and cliff layers; its slice of each whole-map ground buffer
 * follows once every cliff has painted its corners (R_W3EmitChangedTerrain), so the ground stays one draw call per
 * layer while a deformation is running. */
static void R_W3RebuildSegmentGeometry(mapsegment_t *segment) {
    mapsegment_t *fresh;
    if (!tr.world || !segment) return;
    fresh = R_BuildMapSegment(tr.world, segment->sx, segment->sy);
    R_FreeMapLayers(&segment->layers);
    /* the mask goes with the layers: it kept registration's, water alone on a map without cliffs, and
     * R_DrawTerrainSegment skipped the cliffs the map editor raised there (issue #410) */
    segment->layers = fresh->layers, segment->layer_mask = fresh->layer_mask;
    fresh->layers = NULL;
    segment->bbox = (box3_t){ .min = MAKE(vec3_t, FLT_MAX, FLT_MAX, FLT_MAX),
                              .max = MAKE(vec3_t, -FLT_MAX, -FLT_MAX, -FLT_MAX) };
    FOR_LOOP(sx, SEGMENT_SIZE + 1) FOR_LOOP(sy, SEGMENT_SIZE + 1) {
        uint32_t x = segment->sx * SEGMENT_SIZE + sx, y = segment->sy * SEGMENT_SIZE + sy;
        vec3_t v = R_GetMapVertexPoint(tr.world, x, y);
        segment->bbox.min.x = MIN(segment->bbox.min.x, v.x);
        segment->bbox.min.y = MIN(segment->bbox.min.y, v.y);
        segment->bbox.min.z = MIN(segment->bbox.min.z, v.z);
        segment->bbox.max.x = MAX(segment->bbox.max.x, v.x);
        segment->bbox.max.y = MAX(segment->bbox.max.y, v.y);
        segment->bbox.max.z = MAX(segment->bbox.max.z, v.z);
    }
    ri.MemFree(fresh);
}

void R_W3UpdateTerrainDeformations(void) {
    war3map_t const *map = tr.world;
    bool active = false, changed = false, bounds_valid = false;
    uint32_t now = tr.viewDef.time;
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
    int current_x0 = 0, current_y0 = 0, current_x1 = -1, current_y1 = -1;
    bool current_bounds_valid;
    int deform_x0[WC3_TERRAIN_DEFORM_MAX], deform_y0[WC3_TERRAIN_DEFORM_MAX];
    int deform_x1[WC3_TERRAIN_DEFORM_MAX], deform_y1[WC3_TERRAIN_DEFORM_MAX];
    if (!map || !w3_terrain_offsets ||
        w3_terrain_offset_count != (size_t)map->width * map->height) return;
    if (!w3_terrain_dirty_segments) return;
    FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) active |= w3_deformations[i].active;
    if (!active && !w3_deform_last_update && !w3_terrain_rebuild_pending) return;
    if (w3_deform_last_update && now - w3_deform_last_update < WC3_TERRAIN_DEFORM_UPDATE_MS &&
        !w3_terrain_rebuild_pending) return;
    w3_deform_last_update = now ? now : 1;
    FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) {
        wc3TerrainDeformation_t *deform = &w3_deformations[i];
        deform_x0[i] = 0; deform_y0[i] = 0; deform_x1[i] = -1; deform_y1[i] = -1;
        if (!deform->active) continue;
        if (deform->stopping && (!deform->stop_fade_ms || now - deform->stop_time >= deform->stop_fade_ms)) {
            deform->active = false;
            w3_terrain_rebuild_pending = true;
            continue;
        }
        if (!deform->stopping && !(deform->params.flags & TERRAIN_DEFORM_PERMANENT) &&
            (!deform->params.duration_ms || now - deform->start_time >= deform->params.duration_ms)) {
            deform->active = false;
            w3_terrain_rebuild_pending = true;
            continue;
        }
        if (!R_W3GetGridBounds(map, deform, &deform_x0[i], &deform_y0[i], &deform_x1[i], &deform_y1[i])) {
            deform->active = false;
            w3_terrain_rebuild_pending = true;
            continue;
        }
        x0 = bounds_valid ? MIN(x0, deform_x0[i]) : deform_x0[i];
        y0 = bounds_valid ? MIN(y0, deform_y0[i]) : deform_y0[i];
        x1 = bounds_valid ? MAX(x1, deform_x1[i]) : deform_x1[i];
        y1 = bounds_valid ? MAX(y1, deform_y1[i]) : deform_y1[i];
        bounds_valid = true;
    }
    current_bounds_valid = bounds_valid;
    current_x0 = x0; current_y0 = y0; current_x1 = x1; current_y1 = y1;
    if (w3_deform_bounds_valid) {
        x0 = bounds_valid ? MIN(x0, w3_deform_x0) : w3_deform_x0;
        y0 = bounds_valid ? MIN(y0, w3_deform_y0) : w3_deform_y0;
        x1 = bounds_valid ? MAX(x1, w3_deform_x1) : w3_deform_x1;
        y1 = bounds_valid ? MAX(y1, w3_deform_y1) : w3_deform_y1;
        bounds_valid = true;
    }
    if (bounds_valid) {
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
            float wx = map->center.x + x * TILE_SIZE, wy = map->center.y + y * TILE_SIZE;
            float offset = 0.0f;
            uint32_t index = x + y * map->width;
            FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) {
                wc3TerrainDeformation_t const *deform = &w3_deformations[i];
                if (!deform->active || x < deform_x0[i] || x > deform_x1[i] ||
                    y < deform_y0[i] || y > deform_y1[i]) continue;
                offset += R_W3DeformationValue(deform, wx, wy, now);
            }
            if (fabsf(w3_terrain_offsets[index] - offset) < 0.001f) continue;
            w3_terrain_offsets[index] = offset;
            changed = true;
            R_W3MarkMapVertex(map, (uint32_t)x, (uint32_t)y);
        }
    }
    active = false;
    FOR_LOOP(i, WC3_TERRAIN_DEFORM_MAX) active |= w3_deformations[i].active;
    if (active) {
        w3_deform_bounds_valid = current_bounds_valid;
        w3_deform_x0 = current_x0; w3_deform_y0 = current_y0;
        w3_deform_x1 = current_x1; w3_deform_y1 = current_y1;
        w3_terrain_offsets_active = true;
    } else {
        w3_deform_bounds_valid = false;
        w3_terrain_offsets_active = false;
    }
    if (changed) {
        R_InvalidateSplatGeometryCache(); /* Height offsets changed before mesh rebake. */
        w3_terrain_rebuild_pending = true;
    }
    if (!active) w3_deform_last_update = 0;
}

static bool R_W3SegmentBordersDirty(uint32_t sx, uint32_t sy, uint32_t columns, uint32_t rows) {
    for (int y = (int)sy - 1; y <= (int)sy + 1; y++) for (int x = (int)sx - 1; x <= (int)sx + 1; x++)
        if (x >= 0 && y >= 0 && x < (int)columns && y < (int)rows && w3_terrain_dirty_segments[x + y * columns])
            return true;
    return false;
}

static void R_W3EmitChangedTerrain(void) {
    war3map_t const *map = tr.world;
    uint32_t columns, rows;
    bool rebuilt = false;
    if (!map || !w3_terrain_dirty_segments) return;
    columns = (map->width - 1) / SEGMENT_SIZE; rows = (map->height - 1) / SEGMENT_SIZE;
    R_BeginTerrainNormalCache(map);
    /* Cliffs paint their ground tile onto the corners they cover and the ground bake reads it, so as at load every
     * cliff comes first: the changed segments start from the map's own ground, bake their cliffs, then their clean
     * neighbours' (which paint the shared border too), and only then their ground. The ground used to be baked first,
     * from corners an edit had just reset, and its slices came out of another size. */
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
        if (w3_terrain_dirty_segments[segment->sx + segment->sy * columns])
            R_W3RestoreAuthoredGround(map, segment->sx, segment->sy);
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments) {
        if (!w3_terrain_dirty_segments[segment->sx + segment->sy * columns]) continue;
        if (!rebuilt) R_ResetCliffSplatIndex();
        R_W3RebuildSegmentGeometry(segment);
        rebuilt = true;
    }
    /* Clean neighbours join the cliff bake as weld context only, so a rebuilt segment's
     * border normals weld across the seam as they did in the load-time whole-map bake. */
    if (rebuilt) FOR_LOOP(sy, rows) FOR_LOOP(sx, columns) {
        if (w3_terrain_dirty_segments[sx + sy * columns] || !R_W3SegmentBordersDirty(sx, sy, columns, rows))
            continue;
        FOR_LOOP(cliff, map->num_cliffs) {
            R_BakeMapSegmentCliffsForWeld(map, sx, sy, cliff);
        }
    }
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
        if (w3_terrain_dirty_segments[segment->sx + segment->sy * columns])
            R_UpdateGroundSegment(map, segment->sx, segment->sy);
    if (rebuilt) {
        R_InvalidateSplatGeometryCache();
        R_W3InvalidateSpecialModels();
        R_FinishCliffs();
        R_InvalidateBlightLayer();
    }
    R_EndTerrainNormalCache();
    memset(w3_terrain_dirty_segments, 0, w3_terrain_segment_count);
    w3_terrain_rebuild_pending = false;
}

/* Retail layers the nested "<tileset>.mpq" from War3(x).mpq between map imports and base data while a map is
 * loaded. It supplies the tileset's ReplaceableTextures (Cliff0/Cliff1, uber splats, water frames) and a few
 * model skins; Outland's abyss cliffs exist only there. Kept open so membership checks are hash lookups. */
static struct {
    handle_t archive;
    void *data;
    char name[8];
    bool folder; /* a 3.x storage keeps the layer as a folder it answers for by the archive's name */
} w3_tileset_archive;

static void R_W3CloseTilesetArchive(void) {
    if (w3_tileset_archive.archive) SFileCloseArchive(w3_tileset_archive.archive);
    if (w3_tileset_archive.data) ri.FS_FreeFile(w3_tileset_archive.data);
    memset(&w3_tileset_archive, 0, sizeof(w3_tileset_archive));
}

void R_W3OpenTilesetArchive(uint8_t tileset) {
    int size;

    R_W3CloseTilesetArchive();
    snprintf(w3_tileset_archive.name, sizeof(w3_tileset_archive.name), "%c.mpq", tileset);
    size = ri.FS_ReadFile(w3_tileset_archive.name, &w3_tileset_archive.data);
    if (size <= 0 || !w3_tileset_archive.data) {
        if ((w3_tileset_archive.folder = ri.FS_IsArchiveMounted && ri.FS_IsArchiveMounted(w3_tileset_archive.name))) return;
        fprintf(stderr, "WC3 renderer: no tileset archive %s; tileset textures resolve from base data\n",
                w3_tileset_archive.name);
        R_W3CloseTilesetArchive();
        return;
    }
    if (!SFileOpenArchiveFromMemory(w3_tileset_archive.data, (uint32_t)size, 0, &w3_tileset_archive.archive)) {
        fprintf(stderr, "WC3 renderer: failed to open tileset archive %s\n", w3_tileset_archive.name);
        R_W3CloseTilesetArchive();
    }
}

bool R_GameAssetCandidate(cstring_t asset, string_t candidate, uint32_t candidate_size) {
    handle_t file;
    char archive_asset[PATH_MAX];
    cstring_t ext;
    int written;

    if (!asset || !*asset || !candidate || !candidate_size) return false;
    if (w3_tileset_archive.folder) {
        /* Tried and passed over when the tileset has no such file, like a map's own candidate. */
        written = strchr(asset, ':') ? 0 : snprintf(candidate, candidate_size, "%s\\%s", w3_tileset_archive.name, asset);
        return written > 0 && (uint32_t)written < candidate_size;
    }
    if (!w3_tileset_archive.archive) return false;
    if (SFileOpenFileEx(w3_tileset_archive.archive, asset, SFILE_OPEN_FROM_MPQ, &file)) {
        SFileCloseFile(file);
    } else {
        /* Object data often names replaceable images as .tga, while retail
         * MPQs store the image as .blp. Keep the authored name in the
         * candidate; R_ReadTextureFile performs the same conversion later. */
        ext = strrchr(asset, '.');
        if (!ext || strcasecmp(ext, ".tga")) return false;
        written = snprintf(archive_asset, sizeof(archive_asset), "%.*s.blp", (int)(ext - asset), asset);
        if (written <= 0 || (size_t)written >= sizeof(archive_asset) ||
            !SFileOpenFileEx(w3_tileset_archive.archive, archive_asset, SFILE_OPEN_FROM_MPQ, &file)) return false;
        SFileCloseFile(file);
    }
    written = snprintf(candidate, candidate_size, "%s\\%s", w3_tileset_archive.name, asset);
    return written > 0 && (uint32_t)written < candidate_size;
}

/* Object data names dummy units' models ".mdl", " .mdl" or "none.mdl"; the server registers them as they are. */
bool R_GameNamesNoAsset(cstring_t asset) { return asset && !W3_AssetPath(asset); }

/* war3map.w3i sets which shores show waves and the playable area the minimap shows (r_war3map_bounds.c); without
 * it a map shows no waves and its minimap spans the whole terrain. Reads after tr.world, which the margins must fit. */
static void R_W3ReadMapInfo(handle_t archive) {
    handle_t file;
    if (!SFileOpenFileEx(archive, "war3map.w3i", SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "WC3 renderer: map has no war3map.w3i; no shore waves, the minimap shows the whole terrain\n");
        R_W3LoadMapInfo(NULL, 0);
        return;
    }
    uint32_t const size = SFileGetFileSize(file, NULL);
    uint8_t *bytes = size ? ri.MemAlloc(size) : NULL;
    bool const read = bytes && SFileReadFile(file, bytes, size, NULL, NULL);
    if (!read) fprintf(stderr, "WC3 renderer: cannot read war3map.w3i; shore waves are off\n");
    R_W3LoadMapInfo(read ? bytes : NULL, read ? size : 0);
    if (bytes) ri.MemFree(bytes);
    SFileCloseFile(file);
}

void _W3M_ClearMap(void) {
    texture_t *shadow = tr.texture[TEX_TERRAIN_SHADOW];

    MDLX_ResetSquirtCache();
    MDLX_ResetPopcorn();
    R_ResetCliffSplatIndex();
    R_ResetWaterSplats();
    R_FreeMapSegments();
    R_FreeMapLayers(&g_groundLayers);
    R_W3ClearTerrainDeformations();
    R_ResetTerrainNormalCache();
    R_ResetGroundTextures();
    R_ResetCliffCache();
    R_W3ClearSpecialCutouts();
    R_W3ClearPlacedLights();
    R_W3ClearShoreWaves();
    R_ClearFoliage();
    R_W3LoadMapInfo(NULL, 0);
    R_ResetBlightCache();
    R_W3CloseTilesetArchive();
    R_ShutdownFogOfWar();
    R_ShadeClear();
    SAFE_DELETE(tr.minimap, R_ReleaseTexture);
    tr.texture[TEX_TERRAIN_SHADOW] = NULL;
    if (shadow) R_ReleaseTexture(shadow);
    if (tr.world) {
        R_FreeWar3Map((war3map_t *)tr.world);
        tr.world = NULL;
    }
}

/* The map's baked shadows; one without war3map.shd still has a grid, for the shadows of its buildings. */
static void R_FileReadShadowMap(handle_t hMpq, war3map_t *pWorld) {
    handle_t file;
    uint32_t const w = (pWorld->width - 1) * R_W3_SHADOW_CELLS, h = (pWorld->height - 1) * R_W3_SHADOW_CELLS;
    if (!SFileOpenFileEx(hMpq, "war3map.shd", SFILE_OPEN_FROM_MPQ, &file)) {
        R_ShadeBaked(NULL, w, h);
        return;
    }
    uint8_t *shadows = ri.MemAlloc((long)(w * h));
    bool const read = SFileReadFile(file, shadows, w * h, NULL, NULL);
    if (!read) fprintf(stderr, "WC3 renderer: war3map.shd holds fewer than %u by %u cells; no baked shadows\n", w, h);
    R_ShadeBaked(read ? shadows : NULL, w, h);
    SFileCloseFile(file);
    ri.MemFree(shadows);
}

/* The map editor baked new shadow cells (docs/editor/shadows.md): the texture takes them. Cells that are not one per
 * pathing cell of the drawn map are refused, logged, and the shadows stay as drawn. */
static bool R_W3UpdateShadows(uint8_t const *cells, uint32_t size) {
    war3map_t const *map = tr.world;
    uint32_t const w = map ? (map->width - 1) * R_W3_SHADOW_CELLS : 0;
    uint32_t const h = map ? (map->height - 1) * R_W3_SHADOW_CELLS : 0;
    if (!map || size != w * h) {
        fprintf(stderr, "WC3 renderer: war3map.shd has %u cells, the map drawn %u by %u; shadows stay\n", size, w, h);
        return false;
    }
    R_ShadeBaked(cells, w, h);
    return true;
}

static mapsegment_t *R_BuildMapSegment(war3map_t const *map, uint32_t sx, uint32_t sy) {
    mapsegment_t *mapSegment = ri.MemAlloc(sizeof(mapsegment_t));
    maplayer_t *mapLayer;
    mapSegment->sx = sx;
    mapSegment->sy = sy;
    mapLayer = R_BuildMapSegmentWater(map, sx, sy);
    R_AddMapSegmentLayer(mapSegment, mapLayer);
    FOR_LOOP(cliff, map->num_cliffs) {
        if ((mapLayer = R_BuildMapSegmentCliffs(map, sx, sy, cliff))) {
            R_AddMapSegmentLayer(mapSegment, mapLayer);
        }
    }
    mapSegment->bbox.min = MAKE(vec3_t, FLT_MAX, FLT_MAX, FLT_MAX);
    mapSegment->bbox.max = MAKE(vec3_t, -FLT_MAX, -FLT_MAX, -FLT_MAX);
    return mapSegment;
}

/* The first ground, the whole tiles of every other one, and then what is blended over them, ground after ground. */
static void R_BuildGroundLayers(war3map_t const *map) {
    for (uint32_t layer = map->num_grounds; layer > 1; layer--) {
        maplayer_t *blended = R_BuildGroundLayerGlobal(map, layer - 1);
        if (blended) { ADD_TO_LIST(blended, g_groundLayers); }
    }
    for (uint32_t layer = map->num_grounds; layer > 0; layer--) {
        maplayer_t *solid = R_BuildGroundLayerGlobal(map, layer > 1 ? GROUND_WHOLE + layer - 1 : 0);
        if (solid) { ADD_TO_LIST(solid, g_groundLayers); }
    }
}

static vec3_t R_GetMapVertexPoint(war3map_t const *map, uint32_t x, uint32_t y) {
    war3mapVertex_t const *mapVertex = GetWar3MapVertex(map, x, y);
    float height = GetWar3MapVertexHeight(mapVertex);
    if (map == tr.world) height += R_W3TerrainOffsetAtPoint(map->center.x + x * TILE_SIZE,
                                                            map->center.y + y * TILE_SIZE);
    return (vec3_t) {
        .x = map->center.x + x * TILE_SIZE,
        .y = map->center.y + y * TILE_SIZE,
        .z = height,
    };
}

static void R_LoadMapSegments(war3map_t const *map) {
    FOR_LOOP(fx, (map->width - 1) / SEGMENT_SIZE) {
        FOR_LOOP(fy, (map->height - 1) / SEGMENT_SIZE) {
            mapsegment_t *segment = R_BuildMapSegment(map, fx, fy);
            ADD_TO_LIST(segment, g_mapSegments);
            FOR_LOOP(sx, SEGMENT_SIZE+1) FOR_LOOP(sy, SEGMENT_SIZE+1) {
                uint32_t x = fx * SEGMENT_SIZE + sx, y = fy * SEGMENT_SIZE + sy;
                vec3_t v = R_GetMapVertexPoint(map, x, y);
                segment->bbox.min.x = MIN(segment->bbox.min.x, v.x);
                segment->bbox.min.y = MIN(segment->bbox.min.y, v.y);
                segment->bbox.min.z = MIN(segment->bbox.min.z, v.z);
                segment->bbox.max.x = MAX(segment->bbox.max.x, v.x);
                segment->bbox.max.y = MAX(segment->bbox.max.y, v.y);
                segment->bbox.max.z = MAX(segment->bbox.max.z, v.z);
            }
        }
    }
}

void R_AllocateFogOfWar(war3map_t *map) {
    R_InitFogOfWar((map->width - 1) * 4, (map->height - 1) * 4);
}

/* The game's minimap draws the map's own minimap image; a map without one (none, or only empty members) keeps
 * tr.minimap NULL. Any member that opened used to be taken, so an empty war3mapMap.blp drew the placeholder. */
static void R_LoadMapMinimap(handle_t hMpq, cstring_t mapFilename) {
    cstring_t const image = wc3_map_picture(hMpq, WC3_MAP_MINIMAP_IMAGES, mapFilename);
    PATHSTR path;

    SAFE_DELETE(tr.minimap, R_ReleaseTexture);
    if (!image) return;
    snprintf(path, sizeof(path), "%s\\%s", mapFilename, image);
    tr.minimap = R_LoadTexture(path);
}

/* Ramp vertices reuse cliffVariation to mark the low end of a ramp, which the cliff and ground bakes lift to the
 * midpoint; run after the vertices are decoded, from the file or from the map editor (R_W3ReadVertices), over
 * columns box[0] to box[2] and rows box[1] to box[3]. A vertex on the west or south edge has no neighbour past it:
 * x - 1 wrapped to the vertex on the far edge before, which an edit of one rectangle could not follow. */
static void R_W3MarkRampMidpoints(war3map_t const *map, uint32_t const box[4]) {
    for (uint32_t y = box[1]; y <= box[3]; y++)
        for (uint32_t x = box[0]; x <= box[2]; x++) {
            war3mapVertex_t *vert = (war3mapVertex_t *)GetWar3MapVertex(map, x, y);
            if (!vert->ramp) continue;
            war3mapVertex_t const *side[4] = { x ? GetWar3MapVertex(map, x - 1, y) : NULL,
                                               GetWar3MapVertex(map, x + 1, y),
                                               y ? GetWar3MapVertex(map, x, y - 1) : NULL,
                                               GetWar3MapVertex(map, x, y + 1) };
            vert->cliffVariation = W3E_RampMidpoint(vert, side);
        }
}

war3map_t *FileReadWar3Map(handle_t archive) {
    handle_t file;
    if (!SFileOpenFileEx(archive, "war3map.w3e", SFILE_OPEN_FROM_MPQ, &file)) return NULL;
    war3map_t *map = ri.MemAlloc(sizeof(war3map_t));
    if (!map) {
        SFileCloseFile(file);
        return NULL;
    }
    if (!W3E_ReadHeader(file, map, ri.MemAlloc)) {
        SFileCloseFile(file);
        R_FreeWar3Map(map);
        return NULL;
    }
    bool const valid_vertices = W3E_ReadVertexBlock(file, map, ri.MemAlloc, ri.MemFree);
    SFileCloseFile(file);
    if (!valid_vertices) {
        R_FreeWar3Map(map);
        return NULL;
    }
    R_AllocateFogOfWar(map);
    R_W3MarkRampMidpoints(map, (uint32_t const[4]){ 0, 0, map->width - 1, map->height - 1 });
    return map;
}

/* A map file's bytes read front to back, for the files the map editor hands over (_W3M_UpdateMapFile). */
typedef struct {
    uint8_t const *p;
    uint32_t left;
} w3Bytes_t;

static bool R_W3Take(w3Bytes_t *b, void *out, uint32_t n) {
    if (b->left < n) return false;
    if (out) memcpy(out, b->p, n);
    b->p += n, b->left -= n;
    return true;
}

/* The next word is a tile list's count and its ids follow, into ids (the renderer's memory, NULL for none). */
static bool R_W3TakeTiles(w3Bytes_t *b, uint32_t *num, uint32_t **ids) {
    if (!R_W3Take(b, num, 4) || *num > b->left / 4) return false;
    if (*num && !(*ids = ri.MemAlloc((long)(*num * 4)))) return false;
    return R_W3Take(b, *ids, *num * 4);
}

static bool R_W3SameIds(uint32_t const *a, uint32_t na, uint32_t const *b, uint32_t nb) {
    return na == nb && (!na || !memcmp(a, b, na * 4));
}

/* The drawn map has another size or corner (the map editor resized it): everything that is as large as the terrain
 * is made again for the vertices the map holds now. The baked shadows go until the editor hands the new cells, which
 * it does next. TODO: the cutouts under special terrain doodads are read from the map's archive at registration and
 * are gone until the map is registered again; their ground shows under them. */
static void R_W3Resized(war3map_t *map) {
    texture_t *shadow = tr.texture[TEX_TERRAIN_SHADOW];
    tr.texture[TEX_TERRAIN_SHADOW] = NULL;
    if (shadow) R_ReleaseTexture(shadow);
    R_W3ClearSpecialCutouts();
    R_ResetTerrainNormalCache();
    R_ShutdownFogOfWar(), R_AllocateFogOfWar(map);
    R_W3SetMapTerrainOffsets(map);
}

/* The map editor changed the tileset or its tile lists (Modify Tileset) or the terrain's size (Map Size and Camera
 * Bounds): the drawn map takes to's, and its terrain is built again whole as at registration, with a new tileset's
 * archive, Blight texture and water style. */
static void R_W3Retile(war3map_t *map, war3map_t *to) {
    bool const tileset = to->tileset != map->tileset;
    bool const sized = to->width != map->width || to->height != map->height || to->center.x != map->center.x ||
        to->center.y != map->center.y;
    SAFE_DELETE(map->grounds, ri.MemFree);
    SAFE_DELETE(map->cliffs, ri.MemFree);
    SAFE_DELETE(map->vertices, ri.MemFree);
    map->tileset = to->tileset, map->custom = to->custom, map->vertices = to->vertices;
    map->grounds = to->grounds, map->num_grounds = to->num_grounds, map->cliffs = to->cliffs;
    map->num_cliffs = to->num_cliffs;
    map->width = to->width, map->height = to->height, map->center = to->center;
    R_W3InvalidateBoundary();
    if (sized) R_W3Resized(map);
    if (tileset) R_W3OpenTilesetArchive(map->tileset), R_ResetBlightCache();
    if (tileset) R_LoadBlightTexture(map->tileset), R_LoadWaterStyle(map->tileset), R_HdRegisterMap(map->tileset);
    R_ResetCliffSplatIndex(), R_FreeMapSegments(), R_FreeMapLayers(&g_groundLayers);
    R_ResetGroundTextures(), R_ResetCliffCache(), R_W3InvalidateSpecialModels();
    R_W3BuildShoreWaves(map, R_W3MapFlags());
    R_W3KeepAuthoredGround(map);
    R_LoadMapSegments(map), R_FinishCliffs(), R_BuildGroundLayers(map), R_InvalidateBlightLayer();
    /* a resized terrain of incomplete segments has none to mark (R_W3SetMapTerrainOffsets logged it) */
    if (w3_terrain_dirty_segments) memset(w3_terrain_dirty_segments, 0, w3_terrain_segment_count);
    w3_terrain_rebuild_pending = false;
}

/* The Reforged pictures of the moving water, all of them: each loaded when its turn came, one of the first two seconds'
 * late frames after the other. */
void R_GameMapReady(void) {
    wc3WaterStyle_t const *style = R_WaterStyle();
    bool water = false;
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
        FOR_EACH_LIST(maplayer_t, layer, segment->layers)
            water |= layer->type == MAPLAYERTYPE_WATER && layer->num_vertices;
    if (!water) return;
    FOR_LOOP(i, style->num_frames) {
        hdTextures_t set;
        R_HdTextures(style->frames[i], &set);
    }
}

/* The vertices of columns box[0] to box[2], rows box[1] to box[3] read again from a war3map.w3e's vertex block, as
 * the map editor changed them. Each one that differs marks its segments, which the next frame rebuilds as it does a
 * deformation's; a ramp's midpoint follows its neighbours, so the ring of vertices around the box is marked again and
 * compared with it. The camera heights follow around the box, the shore waves where water is near. Nothing here
 * walks the whole map for a box that is a brush's: it did, and a stroke on a 256 by 256 map took 40 ms of it. */
static bool R_W3ReadVertices(war3map_t *map, uint8_t const *block, uint32_t stride, uint32_t const box[4]) {
    uint32_t const ring[4] = { box[0] ? box[0] - 1 : 0, box[1] ? box[1] - 1 : 0, MIN(box[2] + 1, map->width - 1),
                               MIN(box[3] + 1, map->height - 1) };
    uint32_t const rw = ring[2] - ring[0] + 1, rh = ring[3] - ring[1] + 1;
    war3mapVertex_t *verts = (war3mapVertex_t *)map->vertices, *old = ri.MemAlloc((long)(rw * rh * sizeof(*old)));
    uint32_t changed = 0;
    bool water = false;
    if (!old) return fprintf(stderr, "WC3 renderer: no memory for war3map.w3e's %u changed vertices\n", rw * rh), false;
    FOR_LOOP(j, rh) memcpy(old + j * rw, verts + (ring[1] + j) * map->width + ring[0], rw * sizeof(*old));
    for (uint32_t y = box[1]; y <= box[3]; y++)
        for (uint32_t x = box[0]; x <= box[2]; x++)
            W3E_DecodeVertex(block + (x + y * map->width) * stride, map->version, &verts[x + y * map->width]);
    R_W3MarkRampMidpoints(map, ring);
    /* A drawn vertex holds the ground its cliffs painted; it is compared as the map had it, and one that did not
     * change keeps that paint. Comparing the drawn ground marked every painted corner of the map on every edit. */
    FOR_LOOP(j, rh) FOR_LOOP(k, rw) {
        uint32_t const x = ring[0] + k, y = ring[1] + j, i = x + y * map->width;
        war3mapVertex_t was = old[k + j * rw];
        uint8_t const painted = was.ground;
        if (w3_authored_ground && x >= box[0] && x <= box[2] && y >= box[1] && y <= box[3])
            was.ground = w3_authored_ground[i], w3_authored_ground[i] = verts[i].ground;
        if (!memcmp(&verts[i], &was, sizeof(was))) {
            verts[i].ground = painted;
            continue;
        }
        R_W3MarkMapVertex(map, x, y);
        if (was.mapedge != verts[i].mapedge || was.boundary != verts[i].boundary) R_W3InvalidateBoundary();
        water |= was.water;
        changed++;
    }
    ri.MemFree(old);
    if (!changed) return true;
    R_InvalidateSplatGeometryCache(); /* splats lie on the old heights */
    w3_terrain_rebuild_pending = true;
    /* A tile shows a wave when one of its corners is water: the tiles at a changed vertex have theirs within one
     * vertex of the ring, so a stroke on dry land leaves the map's waves as they are. */
    for (uint32_t y = ring[1] ? ring[1] - 1 : 0; !water && y <= MIN(ring[3] + 1, map->height - 1); y++)
        for (uint32_t x = ring[0] ? ring[0] - 1 : 0; !water && x <= MIN(ring[2] + 1, map->width - 1); x++)
            water = verts[x + y * map->width].water;
    if (water) R_W3BuildShoreWaves(map, R_W3MapFlags());
    return true;
}

/* war3map.w3e again, as the map editor changed it (docs/editor/terrain.md): whole, or with part naming the rectangle
 * of vertices that differ from the file last handed over. With the size and tile lists drawn, the rectangle's vertices
 * are read again (R_W3ReadVertices). Another tileset, other tile lists or another size or corner build the terrain
 * again whole (R_W3Retile), whatever rectangle was named. Another version needs the map registered again; a rectangle
 * off the map is refused. */
static bool R_W3UpdateTerrain(uint8_t const *data, uint32_t size, mapFilePart_t const *part) {
    war3map_t *map = (war3map_t *)tr.world;
    w3Bytes_t b = { data, size };
    war3map_t to = { 0 };
    if (!map || !w3_terrain_dirty_segments)
        return fprintf(stderr, "WC3 renderer: war3map.w3e changed, but no map with whole segments is drawn\n"), false;
    mapFilePart_t const whole = { .w = map->width, .h = map->height };
    if (!part) part = &whole;
    bool const read = R_W3Take(&b, &to.header, 4) && R_W3Take(&b, &to.version, 4) && R_W3Take(&b, &to.tileset, 1) &&
        R_W3Take(&b, &to.custom, 4) && R_W3TakeTiles(&b, &to.num_grounds, &to.grounds) &&
        R_W3TakeTiles(&b, &to.num_cliffs, &to.cliffs) && R_W3Take(&b, &to.width, 4) &&
        R_W3Take(&b, &to.height, 4) && R_W3Take(&b, &to.center, sizeof(to.center));
    uint32_t const stride = to.version >= 12 ? W3E_VERTEX_FILE_SIZE_V12 : W3E_VERTEX_FILE_SIZE_V11;
    bool const sane = read && to.width > 1 && to.height > 1 && to.width <= W3E_MAX_VERTEX_DIMENSION &&
        to.height <= W3E_MAX_VERTEX_DIMENSION;
    uint32_t const count = sane ? to.width * to.height : 0;
    bool const sized = sane && (to.width != map->width || to.height != map->height || to.center.x != map->center.x ||
                                to.center.y != map->center.y);
    bool const same = sane && to.version == map->version && b.left >= count * stride;
    bool const retile = same && (sized || to.tileset != map->tileset || to.custom != map->custom ||
        !R_W3SameIds(to.grounds, to.num_grounds, map->grounds, map->num_grounds) ||
        !R_W3SameIds(to.cliffs, to.num_cliffs, map->cliffs, map->num_cliffs));
    bool const on = retile || (part->w && part->h && part->w <= map->width && part->x <= map->width - part->w &&
                               part->h <= map->height && part->y <= map->height - part->h);
    war3mapVertex_t *verts = retile ? ri.MemAlloc((long)(count * sizeof(*verts))) : NULL;
    if (!same || !on || (retile && !verts)) {
        if (!same) fprintf(stderr, "WC3 renderer: war3map.w3e changed its version, has no tile or is cut short; it "
                           "must be registered again\n");
        else if (!on) fprintf(stderr, "WC3 renderer: war3map.w3e's changed vertices %u,%u %ux%u are not on the %ux%u "
                              "map; the terrain stays\n", part->x, part->y, part->w, part->h, map->width, map->height);
        else fprintf(stderr, "WC3 renderer: no memory for war3map.w3e's %u vertices\n", count);
        if (to.grounds) ri.MemFree(to.grounds);
        if (to.cliffs) ri.MemFree(to.cliffs);
        return false;
    }
    if (retile) {
        uint32_t const all[4] = { 0, 0, to.width - 1, to.height - 1 };
        /* new tile lists or another size come with the whole file: every vertex is read, whatever the rectangle */
        FOR_LOOP(i, count) W3E_DecodeVertex(b.p + i * stride, to.version, &verts[i]);
        R_W3MarkRampMidpoints(&MAKE(war3map_t, .width = to.width, .height = to.height, .vertices = verts), all);
        return to.vertices = verts, R_W3Retile(map, &to), true;
    }
    if (to.grounds) ri.MemFree(to.grounds);
    if (to.cliffs) ri.MemFree(to.cliffs);
    uint32_t const box[4] = { part->x, part->y, part->x + part->w - 1, part->y + part->h - 1 };
    return R_W3ReadVertices(map, b.p, stride, box);
}

bool _W3M_UpdateMapFile(cstring_t name, void const *data, uint32_t size) {
    if (!strcasecmp(name, "war3map.w3e")) return R_W3UpdateTerrain(data, size, NULL);
    if (!strcasecmp(name, "war3map.shd")) return R_W3UpdateShadows(data, size);
    fprintf(stderr, "WC3 renderer: %s cannot change while its map is drawn; register the map again\n", name);
    return false;
}

/* A rectangle of a map file's records changed: the terrain's vertices; no other file is taken in parts (logged). */
bool _W3M_UpdateMapFilePart(cstring_t name, mapFilePart_t const *part) {
    if (!strcasecmp(name, "war3map.w3e")) return R_W3UpdateTerrain(part->data, part->size, part);
    fprintf(stderr, "WC3 renderer: %s is not taken in parts; hand the whole file\n", name);
    return false;
}

void _W3M_RegisterMap(char const *mapFilename) {
    handle_t hMpq;
    uint8_t *mapData;
    int mapSize;
    war3map_t *map;
    double stage_start;

    /* A map registration replaces the whole WC3 world.  Free GPU buffers,
     * map-owned models, fog targets and source terrain before creating the
     * next level so repeated campaign transitions do not accumulate state. */
    stage_start = MAP_LOAD_NOW();
    _W3M_ClearMap();
    MAP_LOAD_LOG("map=%s phase=renderer-world-clear ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);

    /* Load .w3m file (which is itself an MPQ archive) */
    stage_start = MAP_LOAD_NOW();
    mapSize = ri.FS_ReadFile(mapFilename, (void **)&mapData);
    MAP_LOAD_LOG("map=%s phase=renderer-world-read-file bytes=%d ms=%.3f\n",
                     mapFilename, mapSize, MAP_LOAD_NOW() - stage_start);
    if (mapSize < 0 || !mapData) {
        ri.error("R_RegisterMap: failed to open map %s\n", mapFilename);
        return;
    }
    
    /* Open the .w3m as a nested MPQ archive to read internal files */
    stage_start = MAP_LOAD_NOW();
    if (!SFileOpenArchiveFromMemory(mapData, (uint32_t)mapSize, 0, &hMpq)) {
        ri.FS_FreeFile(mapData);
        ri.error("R_RegisterMap: failed to open map archive %s\n", mapFilename);
        return;
    }
    MAP_LOAD_LOG("map=%s phase=renderer-world-open-archive ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    map = FileReadWar3Map(hMpq);
    if (!map) {
        SFileCloseArchive(hMpq);
        ri.FS_FreeFile(mapData);
        ri.error("R_RegisterMap: invalid or truncated war3map.w3e in %s\n", mapFilename);
        return;
    }
    MAP_LOAD_LOG("map=%s phase=renderer-world-parse-terrain width=%u height=%u ms=%.3f\n",
                     mapFilename, map ? map->width : 0, map ? map->height : 0,
                     MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_FileReadShadowMap(hMpq, map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-shadow-map ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_LoadMapMinimap(hMpq, mapFilename);
    MAP_LOAD_LOG("map=%s phase=renderer-world-minimap ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    tr.world = map;
    stage_start = MAP_LOAD_NOW();
    R_W3OpenTilesetArchive(map->tileset);
    MAP_LOAD_LOG("map=%s phase=renderer-world-tileset-archive ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    /* Read special-doodad footprint masks while the nested map MPQ is open,
     * before baking either ground or ordinary cliff meshes. */
    stage_start = MAP_LOAD_NOW();
    R_W3LoadSpecialCutouts(hMpq, map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-special-cutouts ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    R_W3ReadMapInfo(hMpq);
    SFileCloseArchive(hMpq);
    ri.FS_FreeFile(mapData);
    stage_start = MAP_LOAD_NOW();
    R_LoadBlightTexture(map->tileset);
    R_HdRegisterMap(map->tileset);
    R_RegisterFoliage(map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-blight-texture ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_LoadWaterStyle(map->tileset);
    MAP_LOAD_LOG("map=%s phase=renderer-world-water-style ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_W3BuildShoreWaves(map, R_W3MapFlags());
    MAP_LOAD_LOG("map=%s phase=renderer-world-shore-waves count=%u ms=%.3f\n",
                     mapFilename, R_W3ShoreWaveCount(), MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_W3SetMapTerrainOffsets(map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-terrain-offsets ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);

    stage_start = MAP_LOAD_NOW();
    R_LoadMapSegments(map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-segments count=%u ms=%.3f\n",
                     mapFilename, ((map->width - 1) / SEGMENT_SIZE) * ((map->height - 1) / SEGMENT_SIZE),
                     MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_FinishCliffs();
    MAP_LOAD_LOG("map=%s phase=renderer-world-finish-cliffs ms=%.3f\n",
                     mapFilename, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_BuildGroundLayers(map);
    MAP_LOAD_LOG("map=%s phase=renderer-world-ground-layers count=%u ms=%.3f\n",
                     mapFilename, map->num_grounds, MAP_LOAD_NOW() - stage_start);
    w3_terrain_rebuild_pending = false;
#ifndef DEBUG_MAP_LOAD
    (void)stage_start;
#endif
}

/* The game's camera ground (w3_camera_height.h, the same function CM_GetCameraHeightAtPoint reads) read from the drawn
 * vertices at each call, so an editor stroke moves it at once; terrain deformations lift it at the point.
 * TODO: whether 1.29.2's camera follows a terrain deformation is not measured. */
float R_W3CameraHeightAtPoint(float x, float y) {
    R_W3UpdateTerrainDeformations();
    return W3_CameraHeight(tr.world, x, y) + R_W3TerrainOffsetAtPoint(x, y);
}

/* Sample the exact world terrain source used to build the client camera height map. */
float R_W3TerrainHeightAtPoint(float x, float y) {
    R_W3UpdateTerrainDeformations();
    float gx, gy, tx, ty, h0, h1;
    uint32_t x0, y0, x1, y1;

    if (!tr.world || !tr.world->vertices || !tr.world->width || !tr.world->height) return 0.0f;
    gx = (x - tr.world->center.x) / TILE_SIZE;
    gy = (y - tr.world->center.y) / TILE_SIZE;
    gx = MAX(0.0f, MIN((float)tr.world->width - 1.0f, gx));
    gy = MAX(0.0f, MIN((float)tr.world->height - 1.0f, gy));
    x0 = (uint32_t)floorf(gx); y0 = (uint32_t)floorf(gy);
    x1 = MIN(tr.world->width - 1, x0 + 1); y1 = MIN(tr.world->height - 1, y0 + 1);
    tx = gx - x0; ty = gy - y0;
    h0 = LerpNumber(GetWar3MapVertexHeight(GetWar3MapVertex(tr.world, x0, y0)),
                    GetWar3MapVertexHeight(GetWar3MapVertex(tr.world, x1, y0)), tx);
    h1 = LerpNumber(GetWar3MapVertexHeight(GetWar3MapVertex(tr.world, x0, y1)),
                    GetWar3MapVertexHeight(GetWar3MapVertex(tr.world, x1, y1)), tx);
    return LerpNumber(h0, h1, ty) + R_W3TerrainOffsetAtPoint(x, y);
}

/* Real-time shadows' terrain casters: the cliff meshes, which also hold war3map.shd's largest baked shadows.
 * Ground tiles only receive; their gentle slopes would mostly shadow themselves. */
void _W3M_DrawShadowCasters(void) {
    if (!tr.world || (tr.viewDef.rdflags & RDF_NOWORLDMODEL)) return;
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments)
        R_DrawTerrainSegment(segment, 1 << MAPLAYERTYPE_CLIFF);
}

/* Copy the server-authored scene fog into the terrain shader before each pass. */
static void _W3M_SetSceneFog(void) {
    tr.shader_default.state.fogEnable = tr.viewDef.fogEnable;
    tr.shader_default.state.fogColor = tr.viewDef.fogColor;
    tr.shader_default.state.fogParams = R_SceneFogParams(&tr.viewDef);
    tr.shader_default.state.fogShape = R_SceneFogShape(&tr.viewDef);
}

void _W3M_DrawWorld(void) {
    R_W3UpdateTerrainDeformations();
    if (w3_terrain_rebuild_pending) {
        R_W3EmitChangedTerrain();
        w3_terrain_rebuild_pending = false;
    }
    if (tr.viewDef.rdflags & RDF_NOWORLDMODEL)
        return;

    R_Call(glEnable, GL_DEPTH_TEST);
    R_Call(glDepthMask, GL_TRUE);
    R_Call(glDepthFunc, GL_LEQUAL);
    _W3M_SetSceneFog();
    /* Ground and cliffs read the shadow grid in the terrain shader at the fog-of-war coordinates: no geometry, where
     * clipping it as a splat cost 0.35 ms a frame over a wide view. */
    if (R_ShadowMode() == SHADOWS_CLASSIC) R_ShadeEntities();
    bool const shaded = R_ShadeGround(true);

    /* Day/night environment light plus per-chunk omni lights from the current view's scene light list
     * (R_W3CollectSceneLights in R_DrawWorld). Selecting up to 15 omni lights per 8x8-tile ground/cliff chunk
     * matches 1.29.2's chunked terrain lighting without the old global 7-light cap or panning cutoffs (#2799). */
    terrainLighting_t base_env;
    bool const env = R_TerrainLightingFromEnviron(&tr.viewDef.terrainLight, &base_env);
    terrainLighting_t view_lighting = base_env;
    if (env && MDLX_SceneLightsCount() > 0) {
        int const room = BZ_TERRAIN_LIGHT_MAX - (int)view_lighting.count;
        view_lighting.count += (uint32_t)MDLX_SceneLightsNear(
            &tr.viewDef.camerastate[0].origin, 0.0f, &view_lighting.lights[view_lighting.count], room);
    }
    R_SetTerrainLighting(&tr.shader_default, env ? &view_lighting : NULL);

    bool const cull_ground_segments = R_CvarEnabled("r_ground_cull", "1");
    R_PrepareGroundVisibility(cull_ground_segments &&
                              !(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL));
    tr.shader_default.state.surface = SURFACE_ATLAS;
    R_HdBeginGround(false);
    FOR_EACH_LIST(maplayer_t, layer, g_groundLayers) {
        bool const solid = layer == g_groundLayers || layer->whole;
        if (solid) {
            R_Call(glDisable, GL_BLEND);
            R_Call(glDepthMask, GL_TRUE);
        } else {
            /* Blended transition layers are coplanar with the solid ones; skip redundant depth writes. */
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            R_Call(glDepthMask, GL_FALSE);
        }
        R_HdBindGround(layer->texture);
        if (!solid) tr.shader_default.state.material |= BZ_HD_LAID;
        if (cull_ground_segments || (env && MDLX_SceneLightsCount() > 0)) {
            R_DrawGroundLayerLit(layer, env ? &base_env : NULL);
        } else {
            R_ApplyShader(&tr.shader_default);
            R_DrawBuffer(layer->buffer, layer->num_vertices);
        }
    }

    R_SetTerrainLighting(&tr.shader_default, env ? &view_lighting : NULL);
    R_UpdateBlightLayer();
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_DrawBlightLayer();
    tr.shader_default.state.surface = SURFACE_PLAIN;
    R_Call(glDepthMask, GL_TRUE);

    bool const cliff_omni = env && MDLX_SceneLightsCount() > 0;
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments) {
        if (cliff_omni) {
            terrainLighting_t seg = base_env;
            int const room = BZ_TERRAIN_LIGHT_MAX - (int)seg.count;
            seg.count += (uint32_t)MDLX_SceneLightsForBox(&segment->bbox, MDLX_TERRAIN_LIGHT_SHARE,
                                                          &seg.lights[seg.count], room);
            R_SetTerrainLighting(&tr.shader_default, &seg);
        }
        R_DrawTerrainSegment(segment, (1 << MAPLAYERTYPE_CLIFF));
    }
    if (cliff_omni) R_SetTerrainLighting(&tr.shader_default, &view_lighting);
    tr.shader_default.state.material = 0;
    if (shaded) R_ShadeGround(false); /* splats and water share this program */
    R_W3DrawShoreWaves();
}

void _W3M_DrawAlphaSurfaces(void) {
    if (tr.viewDef.rdflags & RDF_NOWORLDMODEL)
        return;

    /* Blend against the opaque scene, leaving its depth for later particles and alpha layers (#1943). */
    texture_t const *frame = R_WaterFrame(R_WaterStyle(), tr.viewDef.time);
    uint32_t const mask = 1u << MAPLAYERTYPE_WATER;
    bool drawing = false;
    FOR_EACH_LIST(mapsegment_t, segment, g_mapSegments) {
        if (segment->layer_mask && !(segment->layer_mask & mask)) continue;
        if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &segment->bbox)) continue;
        if (!drawing) {
            R_HdBeginWater();
            R_Call(glEnable, GL_DEPTH_TEST);
            R_Call(glDepthFunc, GL_LEQUAL);
            R_SetAlphaKeyState(false);
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            R_Call(glDepthMask, GL_FALSE);
            _W3M_SetSceneFog();
            R_HdBeginGround(true);
            drawing = true;
        }
        FOR_EACH_LIST(maplayer_t, layer, segment->layers)
            if (layer->type == MAPLAYERTYPE_WATER) layer->texture = frame;
        R_DrawTerrainSegment(segment, mask);
    }
    if (drawing) {
        R_Call(glDepthMask, GL_TRUE);
    }
    R_DrawSplatsOnWater();
}
