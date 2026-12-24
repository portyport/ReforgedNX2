#include "r_war3map.h"
#include "games/warcraft-3/renderer/mdx/r_mdx.h"
#include "renderer/r_game.h"

#define W3I_MARGINS_AFTER_STRINGS (8 * 4) // bytes; the camera bounds' four corners
#define W3I_FLAGS_AFTER_MARGINS (4 * 4 + 2 * 4) // bytes; the margins and the playable size
#define W3I_GAME_VERSION_FORMAT 28 // w3i format; the first (1.31) with four game-version words before the strings
#define W3I_GAME_VERSION_SIZE (4 * 4) // bytes; major, minor, patch, build
#define W3I_WAVES_ON_CLIFF_SHORES 0x0800
#define W3I_WAVES_ON_ROLLING_SHORES 0x1000
#define SHORE_WAVES_DEPTH (25.0f / 128) // tiles; the Game.dll "WavesDepth" threshold, as used by Warsmash
#define SHORE_WAVE_CULL_RADIUS (TILE_SIZE * 2) // world units; covers the emitters' spread around the tile
#define SHORE_WAVE_MAX_STANDS 4 // stands caught up with in one draw; a longer hitch, or one without length, starts over

/* One shore tile's wave: a particle model that no entity of the snapshot stands for. Owned by this file, rebuilt with
 * the water; the fields after angle are its animation, which is the renderer's alone as a doodad's is in 1.29.2. */
typedef struct {
    model_t const *model;
    vec3_t origin;
    float angle;
    uint32_t pass;       /* shore_pass of its last draw; 0, never drawn */
    uint32_t generation; /* counts its appearances: the emission's identity, so each starts from nothing */
    uint32_t stand;      /* the sequence it plays */
    uint32_t start;      /* ms, viewDef.time at which that sequence began */
} w3ShoreWave_t;

static w3ShoreWave_t *shore_waves;
static uint32_t shore_wave_count;
static uint32_t shore_pass, shore_time; /* world views drawn with waves since they were built, and the last one's time */

/* war3map.w3i's margins and flags, past its four strings; false, info untouched, when the file ends first. Formats 28
 * and later (1.31+) put the game version before the strings, which the flags-only reader this replaced did not skip. */
bool R_W3ParseMapInfo(uint8_t const *data, size_t size, w3MapInfo_t *info) {
    uint32_t format = 0;
    if (!data || size < sizeof(format)) return false;
    memcpy(&format, data, sizeof(format));
    size_t offset = 12 + (format >= W3I_GAME_VERSION_FORMAT ? W3I_GAME_VERSION_SIZE : 0); /* format, saves, editor */
    FOR_LOOP(i, 4) { /* name, author, description, recommended players */
        uint8_t const *end = offset < size ? memchr(data + offset, 0, size - offset) : NULL;
        if (!end) return false;
        offset = (size_t)(end - data) + 1;
    }
    size_t const margins = offset + W3I_MARGINS_AFTER_STRINGS, flags = margins + W3I_FLAGS_AFTER_MARGINS;
    if (flags > size || size - flags < sizeof(info->flags)) return false;
    memcpy(info->margins, data + margins, sizeof(info->margins));
    memcpy(&info->flags, data + flags, sizeof(info->flags));
    return true;
}

/* Corners run counter-clockwise from the tile's minimum corner. One deep corner is a bay (inside corner),
 * three are a headland (outside corner), and two adjacent ones a straight shore. Diagonal pairs and tiles
 * entirely deep or shallow have no model. Rotations are the ones retail's models are authored for. */
bool R_W3ShoreWavePlacement(float const depth[4], w3ShoreKind_t *kind, float *angle) {
    bool const a = depth[0] > SHORE_WAVES_DEPTH, b = depth[1] > SHORE_WAVES_DEPTH;
    bool const c = depth[2] > SHORE_WAVES_DEPTH, d = depth[3] > SHORE_WAVES_DEPTH;
    switch (a + b + c + d) {
        case 1:
            *kind = W3_SHORE_INSIDE_CORNER;
            *angle = (a ? -3 * M_PI / 4 : b ? -M_PI / 4 : c ? M_PI / 4 : 3 * M_PI / 4) - 3 * M_PI / 4;
            return true;
        case 2:
            *kind = W3_SHORE_LINE;
            if (a && b) *angle = -M_PI / 2;
            else if (b && c) *angle = 0;
            else if (c && d) *angle = M_PI / 2;
            else if (a && d) *angle = M_PI;
            else return false;
            return true;
        case 3:
            *kind = W3_SHORE_OUTSIDE_CORNER;
            *angle = (!a ? -3 * M_PI / 4 : !b ? -M_PI / 4 : !c ? M_PI / 4 : 3 * M_PI / 4) + 5 * M_PI / 4;
            return true;
        default:
            return false;
    }
}

void R_W3ClearShoreWaves(void) {
    if (shore_waves) ri.MemFree(shore_waves);
    shore_waves = NULL;
    shore_wave_count = 0;
    shore_pass = 0;
}

static bool R_W3ShoreTileShowsWaves(war3mapVertex_t const *tile, uint32_t map_flags) {
    return map_flags & (IsTileCliff(tile) ? W3I_WAVES_ON_CLIFF_SHORES : W3I_WAVES_ON_ROLLING_SHORES);
}

void R_W3BuildShoreWaves(war3map_t const *map, uint32_t map_flags) {
    wc3WaterStyle_t const *style = R_WaterStyle();
    model_t const *models[W3_SHORE_COUNT] = { NULL };
    uint32_t const capacity = (map->width - 1) * (map->height - 1);

    R_W3ClearShoreWaves();
    if (!(map_flags & (W3I_WAVES_ON_CLIFF_SHORES | W3I_WAVES_ON_ROLLING_SHORES))) return;
    FOR_LOOP(kind, W3_SHORE_COUNT) {
        if (style->shore_models[kind][0]) models[kind] = R_LoadRegisteredModel(style->shore_models[kind]);
    }
    shore_waves = ri.MemAlloc(capacity * sizeof(*shore_waves));
    FOR_LOOP(y, map->height - 1) FOR_LOOP(x, map->width - 1) {
        struct War3MapVertex tile[4];
        w3ShoreKind_t kind;
        float angle;
        GetTileVertices(x, y, map, tile);
        if (!IsTileWater(tile) || !R_W3ShoreTileShowsWaves(tile, map_flags)) continue;
        /* GetTileVertices orders (x+1,y+1), (x,y+1), (x+1,y), (x,y). */
        war3mapVertex_t const *const corner[4] = { &tile[3], &tile[2], &tile[0], &tile[1] };
        uint32_t const corner_x[4] = { x, x + 1, x + 1, x }, corner_y[4] = { y, y, y + 1, y + 1 };
        float depth[4], surface = 0;
        FOR_LOOP(i, 4) {
            float const level = GetWar3MapVertexWaterLevel(corner[i]);
            depth[i] = corner[i]->water ?
                (level - R_GetVertexPosition(map, corner_x[i], corner_y[i], true).z) / TILE_SIZE : 0;
            surface += level / 4;
        }
        if (!R_W3ShoreWavePlacement(depth, &kind, &angle)) continue;
        if (!models[kind] || models[kind]->modeltype != ID_MDLX || !models[kind]->mdx ||
            models[kind]->mdx->num_sequences < 1) continue;
        shore_waves[shore_wave_count++] = (w3ShoreWave_t){
            .model = models[kind],
            .origin = { map->center.x + (x + 0.5f) * TILE_SIZE, map->center.y + (y + 0.5f) * TILE_SIZE, surface + 1 },
            .angle = angle,
        };
    }
}

uint32_t R_W3ShoreWaveCount(void) {
    return shore_wave_count;
}

/* The stand a wave plays next, for a draw of 0 to 1. Each step of a sequence's rarity halves its chance: in 1.29.2
 * "Stand 3" of Shoreline0.mdx, the white burst, came once in nine stands at its stock rarity 3 and once in three at
 * rarity 1, beside "Stand 2" of rarity 0 (docs/games/warcraft-3/terrain-tiles-and-water.md). */
static uint32_t R_W3PickShoreStand(mdxModel_t const *model, float roll) {
    float total = 0;
    FOR_LOOP(i, model->num_sequences) total += exp2f(-model->sequences[i].rarity);
    roll *= total;
    FOR_LOOP(i, model->num_sequences) {
        roll -= exp2f(-model->sequences[i].rarity);
        if (roll < 0) return i;
    }
    return model->num_sequences - 1;
}

static void R_W3StartShoreStand(w3ShoreWave_t *wave, uint32_t time) {
    wave->stand = R_W3PickShoreStand(wave->model->mdx, (float)rand() / (float)RAND_MAX);
    wave->start = time;
}

/* The model's frame at a time, moving on to the next stand when one ends. */
static uint32_t R_W3ShoreWaveFrame(w3ShoreWave_t *wave, uint32_t time) {
    FOR_LOOP(i, SHORE_WAVE_MAX_STANDS) {
        mdxSequence_t const *sequence = &wave->model->mdx->sequences[wave->stand];
        uint32_t const length = sequence->interval[1] - sequence->interval[0];
        if (time - wave->start < length) return sequence->interval[0] + (time - wave->start);
        R_W3StartShoreStand(wave, length ? wave->start + length : time);
    }
    wave->start = time;
    return wave->model->mdx->sequences[wave->stand].interval[0];
}

/* The models are particle emitters; MDLX_RenderParticleEmitters only enqueues outside the alpha phase.
 * Fix (#2945): all waves drew as one entity, and emission counts per entity (#2799), so whichever tile came next in the
 * list poured the foam of every tile on screen: clumps with bare shore between. Each wave is an instance of its own now.
 * 1.29.2 begins a wave's emission and its stand anew when it comes into view, and pours no foam in the fog of war. */
void R_W3DrawShoreWaves(void) {
    uint32_t const time = tr.viewDef.time;
    bool const in_fog = R_WaterStyle()->shore_in_fog;
    if (tr.render_phase != RENDER_PHASE_SOLID) return;
    if (!shore_pass || time != shore_time) shore_pass++;
    shore_time = time;
    FOR_LOOP(i, shore_wave_count) {
        w3ShoreWave_t *wave = &shore_waves[i];
        if (!Frustum_ContainsSphere(&tr.viewDef.frustum,
                                    &(sphere3_t){ .center = wave->origin, .radius = SHORE_WAVE_CULL_RADIUS }) ||
            (!in_fog && !R_PointSeen(wave->origin.x, wave->origin.y)))
            continue;
        if (!wave->pass || wave->pass + 1 < shore_pass) {
            wave->generation++;
            R_W3StartShoreStand(wave, time);
        }
        wave->pass = shore_pass;
        renderEntity_t entity = {
            .origin = wave->origin,
            .model = wave->model,
            .number = MAX_GAME_ENTITIES, /* no pause clock or snapshot identity */
            .generation = wave->generation,
            .instance_id = (uintptr_t)wave,
            .angle = wave->angle,
            .scale = 1.0f,
            .flags = RF_NO_SHADOW,
        };
        entity.frame = R_W3ShoreWaveFrame(wave, time);
        entity.oldframe = entity.frame;
        R_RenderModel(&entity);
    }
}
