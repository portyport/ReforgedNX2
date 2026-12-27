/* r_foliage.c - the grass, weeds and stones on the ground of the Reforged and Definitive graphics (docs/nx/hd-graphics.md).
 *
 * Environment\Foliage\Foliage.txt names, for each kind of ground, models with a density, a limit to their tilt and how
 * far wind moves them. The plants of a patch of ground are one buffer, made when the patch comes into view and again
 * when what stands on it changes: its heights, its ground, its blight or the foundations of buildings. That is a
 * signature of the patch, so nothing that changes terrain has to tell this file. Where the plants stand is found on the
 * drawing thread, their vertices are written by a worker, and the patch appears when they are ready; patches around the
 * view are made ahead of it, so that a moving camera meets grown ones. The bones of the model program are
 * the wind: bone 0 stands still, the others lean, and a vertex hangs on both by its height. */
#include "r_war3map.h"
#include "../r_hd.h"
#include "games/warcraft-3/renderer/mdx/r_mdx.h"
#include "renderer/r_game.h"
#include "renderer/r_async.h"
#include <stdlib.h>
#include <string.h>

#define PATCH_CELLS 4 // ground tiles along a patch
#define PATCHES 160 // patches held; about 60 are in view, and at most 0.7 MB each on the densest ground
#define PATCH_STARTS_MS 1.0f // of a frame, for finding places for the plants of new patches; one patch in any case
#define PATCH_UPLOADS 6 // grown patches that go to the chip in one frame
#define PATCH_REACH 7 // patches from the camera's target to the farthest drawn
#define PATCH_FOUNDATIONS 8 // buildings that keep plants off one patch
#define KIND_MODELS 8 // models of one kind of ground; the table has at most eight
#define KIND_BLIGHT MAX_MAP_LAYERS // kinds[]: the map's grounds, then blight
#define PLANT_SETS 24 // materials on one map
#define PLANT_HEIGHT 24.0f // world units; from here up a plant takes all of the wind
#define ROOT_LIGHT 0.3f // what is left of a display value at a plant's foot, where its blades shade each other
#define ROOT_HEIGHT 16.0f // world units; from here up a plant is lit in full
#define WIND_FULL 50.0f // WindStrength of the table's most moved plants
#define WIND_REACH 1.5f // world units a plant's top moves to either side at WIND_FULL, as 3.0.1's program has it
#define WIND_BONES 15 // steps of the wave of wind, beside the still bone
#define WIND_WAVE 900.0f // world units from one crest to the next
#define WIND_PERIOD 2600 // ms between crests
#define PUSH_REACH 1.4f // of a unit's own radius; this far from its middle the plants give way
#define PUSH_HEIGHT 20.0f // world units; what floats higher than this over the ground touches no plant
#define SCALE_SPREAD 0.2f // plants are this much smaller or larger than their model
#define PLANT_CUT 0.65f // alpha at a blade's edge; a model's cut-out, 0.75, thins blades of a few pixels to specks
#define SHADE_SET PLANT_SETS // plantRun_t.set of the shade under a patch's plants
#define SHADE_SIDES 8
#define SHADE_VERTS (1 + 2 * SHADE_SIDES) // a middle and two rings
#define SHADE_TRIANGLES (3 * SHADE_SIDES)
#define SHADE_DARK 0.25f // of a display value, that a full-grown plant takes from the ground at its foot
#define SHADE_REACH 36.0f // world units from there to where it takes none; about that of 3.0.1's own shading
#define SHADE_LIFT 2.0f // world units over the ground, whose bends between corners the shade does not follow
#define CLUMP_SIZE 110.0f // world units from a clump of plants to a thinner place
#define FOUNDATION_SHARE 0.75f // of a foundation picture's half side; its rim is faded, and grass may stand there

typedef struct { mdxGeoset_t const *mesh; uint32_t set; float density, slope, wind, shade; } plant_t;
typedef struct { plant_t plants[KIND_MODELS]; uint32_t count; } plantKind_t;
typedef struct { mdxModel_t const *model; mdxMaterialLayer_t const *layer; uint32_t id; } plantSet_t; /* one material */
typedef struct { plant_t const *plant; vec3_t at; float turn, scale, dx, dy; } placed_t;
typedef struct { uint32_t set, first, count; } plantRun_t;
typedef struct { /* a patch in the making: the worker's until its work is done */
    rWork_t work;
    uint32_t signature, num_placed, num_sets, num_runs, verts, elems;
    placed_t *placed;
    vertex_t *vertices;
    uint32_t *indices;
    plantRun_t runs[PLANT_SETS + 1];
} growth_t;
typedef struct {
    uint32_t x, y, signature, seen; /* seen: the pass it was last wanted in; 0, an empty slot */
    buffer_t *buffer;
    plantRun_t runs[PLANT_SETS + 1];
    uint32_t num_runs;
    growth_t *growth;
} patch_t;
typedef struct { vec2_t at; float reach; } foundation_t;
typedef struct { box3_t box; uint32_t ground; bool visible; } plot_t; /* a patch's place in this frame; ground: its signature without buildings */

static struct {
    bool read; /* the table, for this map */
    plantKind_t kinds[MAX_MAP_LAYERS + 1];
    plantSet_t sets[PLANT_SETS];
    model_t *models[(MAX_MAP_LAYERS + 1) * KIND_MODELS];
    uint32_t num_sets, num_models, pass;
    patch_t patches[PATCHES];
    placed_t *placed;
    uint32_t num_placed, max_placed, uploads;
    uint64_t starts; /* performance counts spent on them in this frame */
    plot_t plots[2 * PATCH_REACH + 1][2 * PATCH_REACH + 1];
    foundation_t *built; /* every building's in this frame */
    uint32_t num_built, max_built;
} foliage;

static void R_FreeGrowth(patch_t *patch) {
    growth_t *growth = patch->growth;
    if (!growth) return;
    R_FinishWork(&growth->work);
    ri.MemFree(growth->placed);
    if (growth->vertices) ri.MemFree(growth->vertices);
    if (growth->indices) ri.MemFree(growth->indices);
    ri.MemFree(growth);
    patch->growth = NULL;
}

static void R_FreePatch(patch_t *patch) {
    R_FreeGrowth(patch);
    if (patch->buffer) R_ReleaseVertexArrayObject(patch->buffer);
    memset(patch, 0, sizeof(*patch));
}

void R_ClearFoliage(void) {
    FOR_LOOP(i, PATCHES) R_FreePatch(foliage.patches + i);
    FOR_LOOP(i, foliage.num_models) R_ReleaseRegisteredModel(foliage.models[i]);
    SAFE_DELETE(foliage.placed, ri.MemFree);
    SAFE_DELETE(foliage.built, ri.MemFree);
    memset(&foliage, 0, sizeof(foliage));
}

/* Plants on a tile for each one of the table's density, by the level of the Foliage option. High was counted in a retail
 * picture: about 14 clumps of flowers on 80 tiles whose table says 1.3. */
static float R_FoliageShare(void) {
    static float const shares[] = { 0.0f, 3.0f / 64, 3.0f / 32, 3.0f / 16 };
    int const level = ri.CvarString ? atoi(ri.CvarString("r_foliage", "2")) : 0;
    return R_HdView() ? shares[MIN(MAX(level, 0), 3)] : 0.0f;
}

/* The `index`th of the values after "<key>=" in one section; a shorter list repeats its last. */
static bool R_FoliageValue(char const *section, cstring_t key, uint32_t index, string_t out, size_t size) {
    size_t const length = strlen(key);
    for (char const *line = section; line && *line != '['; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL) {
        if (strncasecmp(line, key, length) || line[length] != '=') continue;
        char const *value = line + length + 1;
        while (index-- && value[strcspn(value, ",\r\n")] == ',') value += strcspn(value, ",\r\n") + 1;
        snprintf(out, size, "%.*s", (int)strcspn(value, ",\r\n"), value);
        return true;
    }
    return false;
}

static float R_FoliageNumber(char const *section, cstring_t key, uint32_t index) {
    char text[32];
    return R_FoliageValue(section, key, index, text, sizeof(text)) ? (float)atof(text) : 0.0f;
}

/* The material's place in sets[], by its texture: a ground's five grasses share one. */
static uint32_t R_FoliageSet(mdxModel_t const *model, mdxGeoset_t const *mesh) {
    mdxMaterial_t const *material = MDLX_GetMaterialAtIndex(mesh, model);
    if (!material || !material->num_layers) return PLANT_SETS;
    mdxMaterialLayer_t const *layer = material->layers;
    if (layer->textureId >= (uint32_t)model->num_textures) return PLANT_SETS;
    uint32_t const id = model->textures[layer->textureId].texid;
    FOR_LOOP(i, foliage.num_sets) if (foliage.sets[i].id == id) return i;
    if (foliage.num_sets == PLANT_SETS) return PLANT_SETS;
    foliage.sets[foliage.num_sets] = (plantSet_t){ .model = model, .layer = layer, .id = id };
    return foliage.num_sets++;
}

static void R_FoliageKind(char const *text, char const *name, plantKind_t *kind) {
    char const *section = text;
    while (section && !(*section == '[' && !strncmp(section + 1, name, 4) && section[5] == ']'))
        section = strchr(section, '\n') ? strchr(section, '\n') + 1 : NULL;
    if (!section || !(section = strchr(section, '\n'))) return;
    section++;
    char const *list = strstr(section, "Model=");
    uint32_t count = 1;
    if (!list) return;
    for (char const *c = list; *c && *c != '\r' && *c != '\n'; c++) count += *c == ',';
    FOR_LOOP(i, MIN(count, KIND_MODELS)) {
        PATHSTR path;
        plant_t plant = { .density = R_FoliageNumber(section, "Density", i), .wind = R_FoliageNumber(section, "WindStrength", i) };
        if (plant.density <= 0.0f || !R_FoliageValue(section, "Model", i, path, sizeof(path) - 4) || !path[0]) continue;
        char *dot = strrchr(path, '.');
        strcpy(dot ? dot : path + strlen(path), ".mdx"); /* the table says .mdl, or nothing */
        for (char *c = path; *c; c++) if (*c == '/') *c = '\\';
        model_t *model = R_LoadRegisteredModel(path);
        if (!model) continue;
        foliage.models[foliage.num_models++] = model;
        if (model->modeltype != ID_MDLX || !model->mdx || !model->mdx->geosets) continue;
        plant.mesh = model->mdx->geosets;
        plant.set = R_FoliageSet(model->mdx, plant.mesh);
        float tall = 0.0f;
        FOR_LOOP(v, plant.mesh->num_vertices) tall = MAX(tall, plant.mesh->vertices[v].z);
        plant.shade = SHADE_DARK * MIN(tall / PLANT_HEIGHT, 1.0f);
        plant.slope = tanf(MIN(R_FoliageNumber(section, "FoliageSnap", i), 80.0f) * (float)M_PI / 180.0f);
        if (plant.set < PLANT_SETS && plant.mesh->normals && plant.mesh->texcoord) kind->plants[kind->count++] = plant;
    }
}

/* Called as the map loads, so that no model is read in play. */
void R_RegisterFoliage(war3map_t const *map) {
    char *text = NULL;
    R_ClearFoliage();
    foliage.read = true;
    if (!atoi(ri.CvarString("fs_graphics", "0")) || !atoi(ri.CvarString("r_foliage", "2"))) {
        foliage.read = false; /* read when the option is turned on */
        return;
    }
    if (ri.FS_ReadFile("Environment\\Foliage\\Foliage.txt", (void **)&text) < 0 || !text) {
        fprintf(stderr, "Environment\\Foliage\\Foliage.txt is missing: bare ground\n");
        return;
    }
    FOR_LOOP(i, MIN(map->num_grounds, MAX_MAP_LAYERS))
        R_FoliageKind(text, (char const *)&map->grounds[i], foliage.kinds + i);
    R_FoliageKind(text, "blig", foliage.kinds + KIND_BLIGHT);
    ri.FS_FreeFile(text);
}

static uint32_t R_FoliageHash(uint32_t hash, uint32_t value) {
    hash = (hash ^ value) * 16777619u;
    return hash ^ hash >> 15;
}

/* 0 to 1, the next of a patch's own row of numbers: a patch made anew has its plants where they were. */
static float R_FoliageRoll(uint32_t *state) {
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) / 16777216.0f;
}

static uint32_t R_CornerKind(war3map_t const *map, uint32_t x, uint32_t y) {
    return R_BlightedCorner(x, y) ? KIND_BLIGHT : GetWar3MapVertex(map, x, y)->ground;
}

static float R_CornerHeight(war3map_t const *map, uint32_t x, uint32_t y) {
    return GetWar3MapVertexHeight(GetWar3MapVertex(map, x, y)) +
        (w3_terrain_offsets_active ? R_W3TerrainOffsetAtPoint(map->center.x + x * TILE_SIZE, map->center.y + y * TILE_SIZE) : 0.0f);
}

static void R_PlacePlant(placed_t const *placed) {
    if (foliage.num_placed == foliage.max_placed) {
        uint32_t const room = MAX(foliage.max_placed * 2, 512u);
        placed_t *more = ri.MemAlloc((long)(room * sizeof(*more)));
        if (foliage.placed) {
            memcpy(more, foliage.placed, foliage.num_placed * sizeof(*more));
            ri.MemFree(foliage.placed);
        }
        foliage.placed = more, foliage.max_placed = room;
    }
    foliage.placed[foliage.num_placed++] = *placed;
}

/* Plants stand in clumps with thinner ground between: a smooth noise over the map, 0 to 2, 1 in the mean. */
static float R_FoliageClump(float x, float y) {
    float const gx = x / CLUMP_SIZE, gy = y / CLUMP_SIZE;
    int const ix = (int)floorf(gx), iy = (int)floorf(gy);
    float at[4], u = gx - ix, v = gy - iy;
    FOR_LOOP(i, 4) {
        uint32_t state = R_FoliageHash(R_FoliageHash(2166136261u, (uint32_t)(ix + (int)(i & 1))), (uint32_t)(iy + (int)(i >> 1)));
        at[i] = R_FoliageRoll(&state);
    }
    u = u * u * (3 - 2 * u), v = v * v * (3 - 2 * v);
    float const noise = LerpNumber(LerpNumber(at[0], at[1], u), LerpNumber(at[2], at[3], u), v);
    return MIN(MAX((noise - 0.5f) * 4.0f + 1.0f, 0.0f), 2.0f);
}

/* Each quarter of a tile grows what its corner's ground does. */
static void R_GrowTile(war3map_t const *map, uint32_t x, uint32_t y, foundation_t const *built, uint32_t num_built) {
    uint32_t state = R_FoliageHash(R_FoliageHash(2166136261u, x), y);
    float const share = R_FoliageShare() / 4.0f;
    float const h[4] = { R_CornerHeight(map, x, y), R_CornerHeight(map, x + 1, y), R_CornerHeight(map, x, y + 1),
                         R_CornerHeight(map, x + 1, y + 1) };
    if (!R_TileHasGround(map, x, y) || R_W3SpecialCellCovered(map, x, y)) return;
    FOR_LOOP(corner, 4) {
        plantKind_t const *kind = foliage.kinds + R_CornerKind(map, x + (corner & 1), y + (corner >> 1));
        FOR_LOOP(i, kind->count) {
            plant_t const *plant = kind->plants + i;
            uint32_t const count = (uint32_t)(plant->density * share * 2.0f + R_FoliageRoll(&state)); /* half of them stay */
            FOR_LOOP(n, count) {
                float const kept = 2.0f * R_FoliageRoll(&state);
                float const u = ((corner & 1) + R_FoliageRoll(&state)) / 2.0f, v = ((corner >> 1) + R_FoliageRoll(&state)) / 2.0f;
                placed_t placed = { .plant = plant, .turn = R_FoliageRoll(&state) * 2.0f * (float)M_PI,
                                    .scale = 1.0f + SCALE_SPREAD * (2.0f * R_FoliageRoll(&state) - 1.0f) };
                placed.at = (vec3_t){ map->center.x + (x + u) * TILE_SIZE, map->center.y + (y + v) * TILE_SIZE,
                                      LerpNumber(LerpNumber(h[0], h[1], u), LerpNumber(h[2], h[3], u), v) };
                placed.dx = LerpNumber(h[1] - h[0], h[3] - h[2], v) / TILE_SIZE;
                placed.dy = LerpNumber(h[2] - h[0], h[3] - h[1], u) / TILE_SIZE;
                float const steep = sqrtf(placed.dx * placed.dx + placed.dy * placed.dy);
                if (steep > plant->slope) placed.dx *= plant->slope / steep, placed.dy *= plant->slope / steep;
                float surface;
                bool stands = !R_W3WaterAtPoint(&(vec2_t){ placed.at.x, placed.at.y }, &surface) || surface < placed.at.z;
                FOR_LOOP(b, num_built)
                    stands &= fabsf(placed.at.x - built[b].at.x) > built[b].reach || fabsf(placed.at.y - built[b].at.y) > built[b].reach;
                if (stands && kept < R_FoliageClump(placed.at.x, placed.at.y)) R_PlacePlant(&placed);
            }
        }
    }
}

static uint32_t R_WritePlant(placed_t const *placed, vertex_t *out) {
    mdxGeoset_t const *mesh = placed->plant->mesh;
    float const c = cosf(placed->turn) * placed->scale, s = sinf(placed->turn) * placed->scale;
    float const crest = (placed->at.x + 0.5f * placed->at.y) / WIND_WAVE;
    uint8_t const bone = (uint8_t)(1 + (uint32_t)((crest - floorf(crest)) * WIND_BONES) % WIND_BONES);
    FOR_LOOP(i, mesh->num_vertices) {
        vec3_t const p = mesh->vertices[i], n = mesh->normals[i];
        float const x = p.x * c - p.y * s, y = p.x * s + p.y * c, up = p.z * placed->scale;
        float const nx = (n.x * c - n.y * s) / placed->scale, ny = (n.x * s + n.y * c) / placed->scale;
        float const lean = MIN(MAX(up / PLANT_HEIGHT, 0.0f), 1.0f) * MIN(placed->plant->wind / WIND_FULL, 1.0f);
        uint8_t const weight = (uint8_t)(lean * 255.0f);
        uint8_t const lit = (uint8_t)(255.0f * LerpNumber(ROOT_LIGHT, 1.0f, MIN(MAX(up / ROOT_HEIGHT, 0.0f), 1.0f)));
        out[i] = (vertex_t){
            .position = { placed->at.x + x, placed->at.y + y, placed->at.z + up + x * placed->dx + y * placed->dy },
            .texcoord = mesh->texcoord[i],
            .normal = { nx - placed->dx * n.z, ny - placed->dy * n.z, n.z },
            .color = { lit, lit, lit, 255 },
            .skin = { 0, bone }, .boneWeight = { (uint8_t)(255 - weight), weight },
        };
    }
    return mesh->num_vertices;
}

/* The shade that a plant's blades cast on the ground between them. 3.0.1 has it from its ambient occlusion, for which
 * its plants write their depth; ours is one soft dark round, which costs next to nothing and leaves the rings alone. */
static void R_WriteShade(placed_t const *placed, vertex_t *out, uint32_t *index, uint32_t first) {
    uint8_t const dark = (uint8_t)(255.0f * placed->plant->shade);
    FOR_LOOP(i, SHADE_VERTS) {
        uint32_t const ring = i ? 1 + (i - 1) / SHADE_SIDES : 0;
        float const away = SHADE_REACH * placed->scale * 0.5f * ring, angle = (float)i * 2.0f * (float)M_PI / SHADE_SIDES;
        float const x = away * cosf(angle), y = away * sinf(angle);
        out[i] = (vertex_t){
            .position = { placed->at.x + x, placed->at.y + y, placed->at.z + SHADE_LIFT + x * placed->dx + y * placed->dy },
            .normal = { 0, 0, 1 }, .color = { 0, 0, 0, ring == 2 ? 0 : ring ? dark / 2 : dark }, .boneWeight = { 255 },
        };
    }
    FOR_LOOP(i, SHADE_SIDES) {
        uint32_t const a = first + 1 + i, b = first + 1 + (i + 1) % SHADE_SIDES;
        uint32_t const corners[] = { first, a, b, a, a + SHADE_SIDES, b + SHADE_SIDES, a, b + SHADE_SIDES, b };
        memcpy(index + i * 9, corners, sizeof(corners));
    }
}

/* From the north to the south, the order in which the game's camera sees one before the other. */
static int R_PlantOrder(void const *a, void const *b) {
    float const ya = ((placed_t const *)a)->at.y, yb = ((placed_t const *)b)->at.y;
    return (ya < yb) - (ya > yb);
}

/* On a worker. */
static void R_WritePatch(void *ud) {
    growth_t *growth = ud;
    uint32_t v = 0, e = 0;
    qsort(growth->placed, growth->num_placed, sizeof(*growth->placed), R_PlantOrder);
    growth->vertices = ri.MemAlloc((long)(growth->verts * sizeof(*growth->vertices)));
    growth->indices = ri.MemAlloc((long)(growth->elems * sizeof(*growth->indices)));
    FOR_LOOP(i, growth->num_placed) {
        R_WriteShade(growth->placed + i, growth->vertices + v, growth->indices + e, v);
        v += SHADE_VERTS, e += SHADE_TRIANGLES * 3;
    }
    if (e) growth->runs[growth->num_runs++] = (plantRun_t){ .set = SHADE_SET, .first = 0, .count = e };
    FOR_LOOP(set, growth->num_sets) {
        uint32_t const first = e;
        FOR_LOOP(i, growth->num_placed) {
            mdxGeoset_t const *mesh = growth->placed[i].plant->mesh;
            if (growth->placed[i].plant->set != set) continue;
            FOR_LOOP(t, mesh->num_triangles) growth->indices[e++] = v + (uint16_t)mesh->triangles[t];
            v += R_WritePlant(growth->placed + i, growth->vertices + v);
        }
        if (e != first) growth->runs[growth->num_runs++] = (plantRun_t){ .set = set, .first = first, .count = e - first };
    }
}

/* Finds where the plants stand and leaves the rest to a worker. */
static void R_GrowPatch(war3map_t const *map, patch_t *patch, uint32_t signature, foundation_t const *built, uint32_t num_built) {
    growth_t *growth = ri.MemAlloc(sizeof(*growth));
    uint64_t const start = SDL_GetPerformanceCounter();
    foliage.num_placed = 0;
    FOR_LOOP(y, PATCH_CELLS) FOR_LOOP(x, PATCH_CELLS) {
        uint32_t const cx = patch->x * PATCH_CELLS + x, cy = patch->y * PATCH_CELLS + y;
        if (cx + 1 < map->width && cy + 1 < map->height) R_GrowTile(map, cx, cy, built, num_built);
    }
    *growth = (growth_t){ .work = { .run = R_WritePatch, .ud = growth }, .signature = signature, .num_placed = foliage.num_placed,
                          .num_sets = foliage.num_sets, .verts = foliage.num_placed * SHADE_VERTS,
                          .elems = foliage.num_placed * SHADE_TRIANGLES * 3 };
    FOR_LOOP(i, foliage.num_placed)
        growth->verts += foliage.placed[i].plant->mesh->num_vertices, growth->elems += foliage.placed[i].plant->mesh->num_triangles;
    growth->placed = ri.MemAlloc((long)(MAX(foliage.num_placed, 1) * sizeof(*growth->placed)));
    if (foliage.num_placed) memcpy(growth->placed, foliage.placed, foliage.num_placed * sizeof(*growth->placed));
    patch->growth = growth;
    if (growth->elems) R_QueueWork(&growth->work);
    else growth->work.state = R_WORK_DONE;
    foliage.starts += SDL_GetPerformanceCounter() - start;
}

/* What a worker made ready takes the place of what the patch had. */
static void R_TakeGrowth(patch_t *patch) {
    growth_t *growth = patch->growth;
    if (patch->buffer) R_ReleaseVertexArrayObject(patch->buffer);
    patch->buffer = growth->elems ? R_MakeIndexedVertexArrayObject(growth->vertices, growth->verts, growth->indices, growth->elems) : NULL;
    memcpy(patch->runs, growth->runs, sizeof(patch->runs));
    patch->num_runs = growth->num_runs, patch->signature = growth->signature;
    foliage.uploads += growth->elems != 0;
    R_FreeGrowth(patch);
}

/* Whether this frame may still begin a patch. */
static bool R_MayGrow(void) {
    return !foliage.starts || (float)foliage.starts * 1000.0f / (float)SDL_GetPerformanceFrequency() < PATCH_STARTS_MS;
}

static void R_SeePlot(war3map_t const *map, uint32_t px, uint32_t py, uint32_t share, plot_t *plot) {
    uint32_t const x0 = px * PATCH_CELLS, y0 = py * PATCH_CELLS;
    box3_t box = { .min = { map->center.x + x0 * TILE_SIZE, map->center.y + y0 * TILE_SIZE, FLT_MAX }, .max = { 0, 0, -FLT_MAX } };
    uint32_t signature = share;
    box.max.x = box.min.x + PATCH_CELLS * TILE_SIZE, box.max.y = box.min.y + PATCH_CELLS * TILE_SIZE;
    FOR_LOOP(y, PATCH_CELLS + 1) FOR_LOOP(x, PATCH_CELLS + 1) {
        uint32_t const cx = MIN(x0 + x, map->width - 1), cy = MIN(y0 + y, map->height - 1);
        float const z = R_CornerHeight(map, cx, cy);
        box.min.z = MIN(box.min.z, z), box.max.z = MAX(box.max.z, z + PLANT_HEIGHT);
        signature = R_FoliageHash(R_FoliageHash(signature, (uint32_t)(int)(z / 2.0f)), R_CornerKind(map, cx, cy));
    }
    *plot = (plot_t){ .box = box, .ground = signature, .visible = Frustum_ContainsAABox(&tr.viewDef.frustum, &box) };
}

/* Once a frame: each patch looked through all entities of the view for them. */
static void R_FindFoundations(void) {
    if (foliage.max_built < tr.viewDef.num_entities) {
        SAFE_DELETE(foliage.built, ri.MemFree);
        foliage.max_built = tr.viewDef.num_entities;
        foliage.built = ri.MemAlloc((long)(foliage.max_built * sizeof(*foliage.built)));
    }
    foliage.num_built = 0;
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        if (!R_ShouldRenderUberSplat(entity)) continue;
        foliage.built[foliage.num_built++] = (foundation_t){ { entity->origin.x, entity->origin.y }, entity->splatsize * FOUNDATION_SHARE };
    }
}

/* The patch as it stands now, or NULL when it is out of view or every slot is wanted. `ahead`: it is wanted for the next
 * frames, and may lie as far as its own length from the view. */
static patch_t *R_FoliagePatch(war3map_t const *map, plot_t const *plot, uint32_t px, uint32_t py, bool ahead) {
    box3_t const box = plot->box;
    uint32_t signature = plot->ground, num_built = 0;
    foundation_t built[PATCH_FOUNDATIONS];
    patch_t *slot = NULL;
    if (plot->visible == ahead) return NULL;
    if (ahead) {
        float const more = PATCH_CELLS * TILE_SIZE;
        box3_t const wide = { .min = { box.min.x - more, box.min.y - more, box.min.z }, .max = { box.max.x + more, box.max.y + more, box.max.z } };
        if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &wide)) return NULL;
    }
    FOR_LOOP(i, foliage.num_built) {
        foundation_t const *of = foliage.built + i;
        if (num_built == PATCH_FOUNDATIONS) break;
        if (of->at.x + of->reach < box.min.x || of->at.x - of->reach > box.max.x ||
            of->at.y + of->reach < box.min.y || of->at.y - of->reach > box.max.y) continue;
        built[num_built++] = *of;
        signature = R_FoliageHash(R_FoliageHash(signature, (uint32_t)(int)of->at.x), (uint32_t)(int)of->at.y);
    }
    FOR_LOOP(i, PATCHES) {
        patch_t *patch = foliage.patches + i;
        if (patch->seen && patch->x == px && patch->y == py) { slot = patch; break; }
        if (!slot || patch->seen < slot->seen) slot = patch;
    }
    bool const same = slot->seen && slot->x == px && slot->y == py;
    if (!same && slot->seen == foliage.pass) return NULL;
    bool const first = foliage.pass == 1; /* of a map: nothing moves yet, and the grass is there from the start */
    if (!same) {
        if (!first && !R_MayGrow()) return NULL;
        R_FreePatch(slot);
        slot->x = px, slot->y = py, slot->signature = ~signature;
    }
    slot->seen = foliage.pass;
    if (slot->growth && R_WorkDone(&slot->growth->work) && foliage.uploads < PATCH_UPLOADS) R_TakeGrowth(slot);
    if (!slot->growth && slot->signature != signature && (first || R_MayGrow()))
        R_GrowPatch(map, slot, signature, built, num_built);
    return slot;
}

static void R_FoliageWind(modelProg_t *shader) {
    shader->state.boneCount = WIND_BONES + 1;
    FOR_LOOP(i, WIND_BONES + 1) {
        mat4_t *bone = shader->state.bones + i;
        Matrix4_identity(bone);
        if (!i) continue;
        float const turn = (float)(tr.viewDef.time % WIND_PERIOD) / WIND_PERIOD - (float)i / WIND_BONES;
        float const lean = sinf(turn * 2.0f * (float)M_PI) * WIND_REACH;
        bone->v[12] = lean, bone->v[13] = lean * 0.5f;
    }
}

/* The units nearest to the camera's target, up to the shader's limit, push the plants they stand in. */
static void R_FoliagePushers(modelProg_t *shader) {
    vec4_t pushers[BZ_PLANT_PUSHERS + 1] = { 0 };
    float far[BZ_PLANT_PUSHERS];
    uint32_t count = 0;
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *unit = tr.viewDef.entities + i;
        if (!(unit->flags & RF_UNIT) || (unit->flags & (RF_BUILDING | RF_HIDDEN)) || unit->radius <= 0.0f ||
            unit->ground_offset > PUSH_HEIGHT) continue;
        float const dx = unit->origin.x - tr.viewDef.target.x, dy = unit->origin.y - tr.viewDef.target.y, d = dx * dx + dy * dy;
        uint32_t at = MIN(count, BZ_PLANT_PUSHERS - 1);
        if (count == BZ_PLANT_PUSHERS && far[at] <= d) continue;
        for (; at && far[at - 1] > d; at--) far[at] = far[at - 1], pushers[at] = pushers[at - 1];
        far[at] = d;
        pushers[at] = (vec4_t){ unit->origin.x, unit->origin.y, unit->origin.z, unit->radius * PUSH_REACH };
        count = MIN(count + 1, BZ_PLANT_PUSHERS);
    }
    memcpy(shader->state.bones + BZ_PLANT_PUSHERS_AT, pushers, BZ_PLANT_PUSHERS * sizeof(*pushers));
    shader->state.boneCount = BZ_PLANT_PUSHERS_AT + BZ_PLANT_PUSHERS / 4;
}
_Static_assert(WIND_BONES < BZ_PLANT_PUSHERS_AT, "the wind's bones come before the pushers");

static void R_DrawPlantRuns(patch_t *const *patches, uint32_t count, uint32_t set) {
    FOR_LOOP(i, count) FOR_LOOP(r, patches[i]->num_runs) {
        plantRun_t const *run = patches[i]->runs + r;
        if (run->set == set)
            R_DrawIndexedBuffer32(patches[i]->buffer, &(drawElements_t){ .count = run->count, .offset = run->first * sizeof(uint32_t) });
    }
}

/* Blended over the ground: the model's own cut-out leaves a blade steps for edges. */
static bool R_PlantState(modelProg_t *shader, plantSet_t const *of, float cut) {
    if (!MDLX_ApplyLayerState(&(mdxLayerState_t){ .shader = shader, .model = of->model, .layer = of->layer })) return false;
    R_SetAlphaKeyState(false);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_Call(glDepthMask, GL_FALSE);
    shader->state.alphaKey = false;
    shader->state.alphaCutoff = cut;
    shader->state.geosetColor = (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
    shader->state.uvMatrix = (mat3_t){ .v = { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
    return true;
}

/* Below every plant, those of the patches next to it too. The classic program draws it: there is nothing to light. */
static void R_DrawPlantShade(modelProg_t *shader, patch_t *const *patches, uint32_t count) {
    if (!R_PlantState(shader, foliage.sets, 0.0f)) return;
    shader->state.material = 0;
    shader->state.unshaded = true;
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    R_ApplyShader(shader);
    R_DrawPlantRuns(patches, count, SHADE_SET);
    shader->state.unshaded = false;
}

/* After the ground and before all that lies or stands on it. The plants leave no depth, so that no blade hides a selection
 * ring, a foundation or a shadow drawn later; they are drawn from the back to the front instead. */
void R_DrawFoliage(void) {
    war3map_t const *map = tr.world;
    if (!map || tr.render_phase != RENDER_PHASE_SOLID || (tr.viewDef.rdflags & RDF_NOWORLDMODEL) || R_FoliageShare() <= 0.0f)
        return;
    if (!foliage.read) R_RegisterFoliage(map);
    if (!foliage.num_sets) return;
    if (!++foliage.pass) foliage.pass = 1;

    float const size = PATCH_CELLS * TILE_SIZE;
    int const at_x = (int)floorf((tr.viewDef.target.x - map->center.x) / size);
    int const at_y = (int)floorf((tr.viewDef.target.y - map->center.y) / size);
    int const columns = (int)((map->width - 1 + PATCH_CELLS - 1) / PATCH_CELLS), rows = (int)((map->height - 1 + PATCH_CELLS - 1) / PATCH_CELLS);
    patch_t *drawn[PATCHES];
    uint32_t const share = R_FoliageHash(2166136261u, (uint32_t)(R_FoliageShare() * 64.0f));
    uint32_t num_drawn = 0, num_ready = 0;
    foliage.starts = foliage.uploads = 0;
    R_FindFoundations();
    for (int y = MIN(at_y + PATCH_REACH, rows - 1); y >= MAX(at_y - PATCH_REACH, 0); y--)
        for (int x = MAX(at_x - PATCH_REACH, 0); x <= MIN(at_x + PATCH_REACH, columns - 1); x++) {
            plot_t *plot = &foliage.plots[y - at_y + PATCH_REACH][x - at_x + PATCH_REACH];
            R_SeePlot(map, (uint32_t)x, (uint32_t)y, share, plot);
            patch_t *patch = R_FoliagePatch(map, plot, (uint32_t)x, (uint32_t)y, false);
            if (patch && num_drawn < PATCHES) drawn[num_drawn++] = patch;
        }
    for (int y = MAX(at_y - PATCH_REACH, 0); y <= MIN(at_y + PATCH_REACH, rows - 1) && foliage.pass > 1 && R_MayGrow(); y++)
        for (int x = MAX(at_x - PATCH_REACH, 0); x <= MIN(at_x + PATCH_REACH, columns - 1); x++)
            R_FoliagePatch(map, &foliage.plots[y - at_y + PATCH_REACH][x - at_x + PATCH_REACH], (uint32_t)x, (uint32_t)y, true);
    FOR_LOOP(i, num_drawn) {
        if (foliage.pass == 1 && drawn[i]->growth) R_FinishWork(&drawn[i]->growth->work), R_TakeGrowth(drawn[i]);
        if (drawn[i]->buffer) drawn[num_ready++] = drawn[i];
    }
    if (!(num_drawn = num_ready)) return;

    modelProg_t *shader = mdlx.shader;
    mat4_t still;
    Matrix4_identity(&still);
    shader->state.model = still;
    Matrix3_normal(&shader->state.normalMatrix, &still);
    shader->state.boundary = 0.0f;
    MDLX_UseView(shader);
    MDLX_SetLighting(shader, NULL);
    R_FoliageWind(shader);
    R_FoliagePushers(shader);
    R_DrawPlantShade(shader, drawn, num_drawn);
    FOR_LOOP(set, foliage.num_sets) {
        plantSet_t const *of = foliage.sets + set;
        texture_t const *color = of->model->textures[of->layer->textureId].resolved;
        mdxHdLayer_t hd;
        if (!color) color = R_FindTextureByID(of->id);
        if (!R_PlantState(shader, of, PLANT_CUT)) continue;
        MDLX_HdLayer(&(mdxHdSource_t){ .model = of->model, .layer = of->layer }, &color, &hd);
        hd.normal = NULL; /* the patch has no tangents */
        MDLX_BindHdLayer(shader, &hd);
        shader->state.material |= BZ_HD_PLANT;
        R_BindTexture(color, 0);
        R_ApplyShader(shader);
        R_DrawPlantRuns(drawn, num_drawn, set);
    }
    MDLX_ResetGeosetState(shader, false);
}
