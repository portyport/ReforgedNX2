#include "r_weather.h"
#include "r_weather_cells.h"
#include "r_hd.h"
#include "mdx/r_mdx_popcorn.h"
#include "common/stb_slk.h"
#include "renderer/r_emit.h"
#include "games/warcraft-3/common/weather.h"

#define MAX_RENDER_WEATHER_EFFECTS 256
#define WEATHER_MIN_EMIT_RADIUS 1024.0f
#define WEATHER_DEG2RAD 0.01745329251994329577f
#define WEATHER_PRIORITY INT32_MAX // particle priority; above every authored plane, so weather draws last (world-layers.py)

/* Tagged so r_weather_cells.h can point a cell's emitter at its row without the schema. */
typedef struct w3WeatherArt_s {
    uint32_t id;
    cstring_t name;
    cstring_t texDir;
    cstring_t texFile;
    uint32_t alphaMode;
    bool useFog;
    float height;
    float angleX;
    float angleY;
    float emissionRate;
    float lifespan;
    uint32_t particles;
    float velocity;
    float acceleration;
    float variation;
    uint32_t rows;
    uint32_t columns;
    bool head;
    bool tail;
    float tailLength;
    float latitude;
    float longitude;
    float midTime;
    uint32_t redStart, greenStart, blueStart;
    uint32_t redMid, greenMid, blueMid;
    uint32_t redEnd, greenEnd, blueEnd;
    uint32_t alphaStart, alphaMid, alphaEnd;
    float scaleStart, scaleMid, scaleEnd;
    uint32_t headUVStart, headUVMid, headUVEnd;
    uint32_t tailUVStart, tailUVMid, tailUVEnd;
    cstring_t ambientSound;
    uint32_t version;
    cstring_t modelFile; /* what the Reforged and Definitive graphics play in each cell instead */
    model_t *model;      /* it, once R_WeatherModel has looked for it; NULL: none */
    bool looked;
} w3WeatherArt_t;

typedef struct {
    bool inuse;
    bool enabled;
    bool joined; /* holds a reference on the emitters of the cells its bounds cover */
    uint32_t handle;
    uint32_t effect_id;
    box2_t bounds;
    w3WeatherArt_t const *art;
    texture_t const *texture;
    uint32_t seen;
} renderWeatherEffect_t;

/* The JASS weather calls R_WeatherSync replays on the cell emitters of an effect (R_WeatherApply). */
typedef enum {
    WEATHER_JOIN,   /* AddWeatherEffect */
    WEATHER_ENABLE, /* EnableWeatherEffect with the effect's enabled flag */
    WEATHER_LEAVE,  /* RemoveWeatherEffect */
} weatherOp_t;

/* What every cell of one R_WeatherEmit frame shares: the terrain grid and the frame time. */
typedef struct {
    box2_t grid;
    float seconds;
} weatherFrame_t;

static slkField_t const weather_schema[] = {
    { "", offsetof(w3WeatherArt_t, id), STB_SLK_FOURCC },
    { "name", offsetof(w3WeatherArt_t, name), STB_SLK_STR },
    { "texDir", offsetof(w3WeatherArt_t, texDir), STB_SLK_STR },
    { "texFile", offsetof(w3WeatherArt_t, texFile), STB_SLK_STR },
    { "alphaMode", offsetof(w3WeatherArt_t, alphaMode), STB_SLK_INT },
    { "useFog", offsetof(w3WeatherArt_t, useFog), STB_SLK_BOOL },
    { "height", offsetof(w3WeatherArt_t, height), STB_SLK_FLOAT },
    { "angx", offsetof(w3WeatherArt_t, angleX), STB_SLK_FLOAT },
    { "angy", offsetof(w3WeatherArt_t, angleY), STB_SLK_FLOAT },
    { "emrate", offsetof(w3WeatherArt_t, emissionRate), STB_SLK_FLOAT },
    { "lifespan", offsetof(w3WeatherArt_t, lifespan), STB_SLK_FLOAT },
    { "particles", offsetof(w3WeatherArt_t, particles), STB_SLK_INT },
    { "veloc", offsetof(w3WeatherArt_t, velocity), STB_SLK_FLOAT },
    { "accel", offsetof(w3WeatherArt_t, acceleration), STB_SLK_FLOAT },
    { "var", offsetof(w3WeatherArt_t, variation), STB_SLK_FLOAT },
    { "texr", offsetof(w3WeatherArt_t, rows), STB_SLK_INT },
    { "texc", offsetof(w3WeatherArt_t, columns), STB_SLK_INT },
    { "head", offsetof(w3WeatherArt_t, head), STB_SLK_BOOL },
    { "tail", offsetof(w3WeatherArt_t, tail), STB_SLK_BOOL },
    { "taillen", offsetof(w3WeatherArt_t, tailLength), STB_SLK_FLOAT },
    { "lati", offsetof(w3WeatherArt_t, latitude), STB_SLK_FLOAT },
    { "long", offsetof(w3WeatherArt_t, longitude), STB_SLK_FLOAT },
    { "midTime", offsetof(w3WeatherArt_t, midTime), STB_SLK_FLOAT },
    { "redStart", offsetof(w3WeatherArt_t, redStart), STB_SLK_INT },
    { "greenStart", offsetof(w3WeatherArt_t, greenStart), STB_SLK_INT },
    { "blueStart", offsetof(w3WeatherArt_t, blueStart), STB_SLK_INT },
    { "redMid", offsetof(w3WeatherArt_t, redMid), STB_SLK_INT },
    { "greenMid", offsetof(w3WeatherArt_t, greenMid), STB_SLK_INT },
    { "blueMid", offsetof(w3WeatherArt_t, blueMid), STB_SLK_INT },
    { "redEnd", offsetof(w3WeatherArt_t, redEnd), STB_SLK_INT },
    { "greenEnd", offsetof(w3WeatherArt_t, greenEnd), STB_SLK_INT },
    { "blueEnd", offsetof(w3WeatherArt_t, blueEnd), STB_SLK_INT },
    { "alphaStart", offsetof(w3WeatherArt_t, alphaStart), STB_SLK_INT },
    { "alphaMid", offsetof(w3WeatherArt_t, alphaMid), STB_SLK_INT },
    { "alphaEnd", offsetof(w3WeatherArt_t, alphaEnd), STB_SLK_INT },
    { "scaleStart", offsetof(w3WeatherArt_t, scaleStart), STB_SLK_FLOAT },
    { "scaleMid", offsetof(w3WeatherArt_t, scaleMid), STB_SLK_FLOAT },
    { "scaleEnd", offsetof(w3WeatherArt_t, scaleEnd), STB_SLK_FLOAT },
    { "hUVStart", offsetof(w3WeatherArt_t, headUVStart), STB_SLK_INT },
    { "hUVMid", offsetof(w3WeatherArt_t, headUVMid), STB_SLK_INT },
    { "hUVEnd", offsetof(w3WeatherArt_t, headUVEnd), STB_SLK_INT },
    { "tUVStart", offsetof(w3WeatherArt_t, tailUVStart), STB_SLK_INT },
    { "tUVMid", offsetof(w3WeatherArt_t, tailUVMid), STB_SLK_INT },
    { "tUVEnd", offsetof(w3WeatherArt_t, tailUVEnd), STB_SLK_INT },
    { "AmbientSound", offsetof(w3WeatherArt_t, ambientSound), STB_SLK_STR },
    { "version", offsetof(w3WeatherArt_t, version), STB_SLK_INT },
    { "modelFile", offsetof(w3WeatherArt_t, modelFile), STB_SLK_STR },
    { NULL, 0, 0 },
};

/* Weather.slk alphaMode -> the blend retail 1.29.2 draws the row with, traced in its OpenGL path
 * (docs/games/warcraft-3/weather.md, Retail Weather Alpha): 0 is GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA (RLhr); 1 is
 * GL_SRC_ALPHA, GL_ONE (RAlr, LRaa, FDwh), which the shared particle path names BLEND_MODE_ADD. Shipped rows use only
 * these two values. */
static BLEND_MODE const weather_blends[] = {
    BLEND_MODE_BLEND,
    BLEND_MODE_ADD,
};

static w3WeatherArt_t *weather_rows;
static uint32_t weather_count;
static slkIndex_t weather_index;
static renderWeatherEffect_t weather_effects[MAX_RENDER_WEATHER_EFFECTS];
static uint32_t weather_rng = 0x7f4a7c15u;
static uint32_t weather_sync;

static float R_WeatherRandom01(void) {
    weather_rng ^= weather_rng << 13;
    weather_rng ^= weather_rng >> 17;
    weather_rng ^= weather_rng << 5;
    return (float)(weather_rng & 0x00ffffffu) / 16777216.0f;
}

/* A cell's emitter is a plane that angy turns about the y axis and then angx about the x axis, and its particles leave it
 * upright (tools/parity/probes/weather-rows.py): the snow of SNbs, at 40 and 40, starts up to 270 above or below the
 * middle of its cell. */
static vec3_t R_WeatherTurn(w3WeatherArt_t const *art, vec3_t const *v) {
    float const ax = art->angleX * WEATHER_DEG2RAD, ay = art->angleY * WEATHER_DEG2RAD;
    float const x = v->x * cosf(ay) + v->z * sinf(ay), z = v->z * cosf(ay) - v->x * sinf(ay);
    return (vec3_t){ x, v->y * cosf(ax) - z * sinf(ax), v->y * sinf(ax) + z * cosf(ax) };
}

/* Which way a particle leaves, in its emitter's space: up to the latitude away from upright on either side, in a plane
 * turned up to the longitude about the upright (180, a full cone, in every shipped row). Renderer-local random numbers:
 * cosmetic randomness never consumes gameplay RNG. */
static vec3_t R_WeatherDirection(w3WeatherArt_t const *art) {
    float const phi = (R_WeatherRandom01() * 2.0f - 1.0f) * art->latitude * WEATHER_DEG2RAD;
    float const theta = (R_WeatherRandom01() * 2.0f - 1.0f) * art->longitude * WEATHER_DEG2RAD;
    return (vec3_t){ sinf(phi) * cosf(theta), sinf(phi) * sinf(theta), cosf(phi) };
}

static renderWeatherEffect_t *R_WeatherFind(uint32_t handle) {
    FOR_LOOP(i, MAX_RENDER_WEATHER_EFFECTS)
        if (weather_effects[i].inuse && weather_effects[i].handle == handle) return weather_effects + i;
    return NULL;
}

static texture_t const *R_WeatherTexture(w3WeatherArt_t const *art) {
    PATHSTR path;

    if (!art || !art->texFile || !*art->texFile) return NULL;
    if (art->texDir && *art->texDir)
        snprintf(path, sizeof(path), "%s\\%s.blp", art->texDir, art->texFile);
    else
        snprintf(path, sizeof(path), "%s.blp", art->texFile);
    return R_LoadTexture(path);
}

static void R_WeatherResolve(renderWeatherEffect_t *effect) {
    if (!effect || !effect->inuse) return;
    effect->art = FS_SLKLookup(&weather_index, effect->effect_id);
    if (!effect->art) {
        /* MAKEFOURCC keeps the first character in the low byte; printing the high byte first logged RLhr as rhLR. */
        fprintf(stderr, "R_WeatherResolve: unresolved Weather.slk row '%.4s' (0x%08x)\n", (cstring_t)&effect->effect_id, effect->effect_id);
        effect->texture = NULL;
        return;
    }
    if (!effect->art->head && !effect->art->tail)
        fprintf(stderr, "R_WeatherResolve: Weather.slk row '%.4s' has neither head nor tail; effect will not render\n", (cstring_t)&effect->effect_id);
    if (effect->art->alphaMode >= sizeof(weather_blends) / sizeof(*weather_blends))
        fprintf(stderr, "R_WeatherResolve: Weather.slk row '%.4s' has untraced alphaMode %u; drawn with alphaMode 0's blend\n", (cstring_t)&effect->effect_id, effect->art->alphaMode);
    effect->texture = R_WeatherTexture(effect->art);
}

static uint32_t R_WeatherLoadSlk(cstring_t filename, void **dest) {
    PATHSTR scoped;
    uint32_t count = 0;

    if (R_MapAssetCandidate(filename, scoped, sizeof(scoped)))
        count = ri.LoadSlk(scoped, weather_schema, dest, sizeof(w3WeatherArt_t));
    if (!count) count = ri.LoadSlk(filename, weather_schema, dest, sizeof(w3WeatherArt_t));
    return count;
}

static void R_WeatherFreeRows(void) {
    FOR_LOOP(i, weather_count) R_ReleaseModel(weather_rows[i].model);
    FS_SLKFreeIndex(&weather_index);
    FS_SLKFreeRows(weather_schema, weather_rows, weather_count, sizeof(w3WeatherArt_t));
    weather_rows = NULL;
    weather_count = 0;
}

/* The row's effect in the Reforged and Definitive graphics; NULL where its particles are the classic ones: the rays of
 * light name none. */
static mdxModel_t const *R_WeatherModel(w3WeatherArt_t *art) {
    if (!art->looked && art->modelFile && *art->modelFile) art->model = R_LoadModel(art->modelFile);
    art->looked = true;
    return art->model && art->model->mdx && art->model->mdx->plays_popcorn ? art->model->mdx : NULL;
}

void R_WeatherInit(void) {
    memset(weather_effects, 0, sizeof(weather_effects));
    weather_sync = 0;
    R_WeatherCellsReset();
}

void R_WeatherShutdown(void) {
    memset(weather_effects, 0, sizeof(weather_effects));
    weather_sync = 0;
    R_WeatherCellsReset();
    R_WeatherFreeRows();
}

void R_WeatherRegisterMap(void) {
    R_WeatherFreeRows();
    weather_count = R_WeatherLoadSlk("TerrainArt\\Weather.slk", (void **)&weather_rows);
    FS_SLKBuildIndex(&weather_index, weather_rows, weather_count, sizeof(w3WeatherArt_t));
    memset(weather_effects, 0, sizeof(weather_effects));
    weather_rng = 0x7f4a7c15u;
    weather_sync = 0;
    R_WeatherCellsReset();
}

/* Retail's AddWeatherEffect (VA 0x00795670), EnableWeatherEffect (VA 0x00795ad0) and RemoveWeatherEffect
 * (VA 0x007959b0) on each cell an effect covers. The first effect of a category to join a cell makes its emitter,
 * disabled; later ones only add a reference. Enabling and removing act only on an emitter of the effect's own rawcode,
 * so an emitter outlives its creator while effects of another rawcode hold references, still drawing the creator's row. */
static void R_WeatherApply(box2_t const *grid, renderWeatherEffect_t *effect, weatherOp_t op) {
    uint32_t category = R_WeatherCategory(effect->effect_id);
    weatherCellRange_t cells;

    R_WeatherCellRange(grid, &effect->bounds, &cells);
    for (int32_t y = cells.y0; y <= cells.y1; y++)
        for (int32_t x = cells.x0; x <= cells.x1; x++) {
            weatherEmitter_t *e = R_WeatherCellEmitters(grid, x, y);
            if (!e) continue;
            e += category;
            if (op == WEATHER_JOIN) {
                if (!e->refs) *e = (weatherEmitter_t){ .effect_id = effect->effect_id, .handle = effect->handle, .art = effect->art, .texture = effect->texture };
                e->refs++;
            } else if (e->refs && e->effect_id == effect->effect_id) {
                if (op == WEATHER_ENABLE) e->enabled = effect->enabled;
                else if (!--e->refs) memset(e, 0, sizeof(*e));
            }
        }
    effect->joined = op != WEATHER_LEAVE;
}

/* The resolved, unjoined effect with the smallest handle above prev's: handles grow with creation, so joining in
 * this order replays the script's AddWeatherEffect order whatever slots the snapshot used. */
static renderWeatherEffect_t *R_WeatherNextToJoin(renderWeatherEffect_t const *prev) {
    renderWeatherEffect_t *next = NULL;

    FOR_LOOP(i, MAX_RENDER_WEATHER_EFFECTS) {
        renderWeatherEffect_t *e = weather_effects + i;
        if (e->inuse && !e->joined && e->art && (!prev || e->handle > prev->handle) && (!next || e->handle < next->handle))
            next = e;
    }
    return next;
}

/* Reconcile the renderer's effects and the cell emitters they hold with the latest client view. The client sees
 * states, not calls: a change of rawcode or rectangle under one handle is a removed effect whose handle came back. */
static void R_WeatherSync(box2_t const *grid) {
    uint32_t sync = ++weather_sync;
    renderWeatherEffect_t *next;

    if (!grid) R_WeatherCellsReset();
    if (!grid || !R_WeatherCellsFit(grid)) FOR_LOOP(i, MAX_RENDER_WEATHER_EFFECTS) weather_effects[i].joined = false;
    FOR_LOOP(i, tr.viewDef.num_weather_effects) {
        wc3WeatherEffect_t const *state = tr.viewDef.weather_effects + i;
        renderWeatherEffect_t *effect = R_WeatherFind(state->handle);
        if (!effect) FOR_LOOP(j, MAX_RENDER_WEATHER_EFFECTS) if (!weather_effects[j].inuse) {
            effect = weather_effects + j;
            memset(effect, 0, sizeof(*effect));
            effect->inuse = true;
            break;
        }
        if (!effect) continue;
        effect->seen = sync;
        if (effect->joined && (effect->effect_id != state->effect_id || memcmp(&effect->bounds, &state->bounds, sizeof(box2_t))))
            R_WeatherApply(grid, effect, WEATHER_LEAVE);
        if (effect->effect_id != state->effect_id) {
            effect->effect_id = state->effect_id;
            R_WeatherResolve(effect);
        }
        effect->handle = state->handle;
        effect->bounds = state->bounds;
        if (effect->enabled != !!state->enabled && (effect->enabled = !!state->enabled, effect->joined))
            R_WeatherApply(grid, effect, WEATHER_ENABLE);
    }
    FOR_LOOP(i, MAX_RENDER_WEATHER_EFFECTS) {
        renderWeatherEffect_t *effect = weather_effects + i;
        if (!effect->inuse || effect->seen == sync) continue;
        if (effect->joined) R_WeatherApply(grid, effect, WEATHER_LEAVE);
        memset(effect, 0, sizeof(*effect));
    }
    for (next = NULL; grid && (next = R_WeatherNextToJoin(next));) {
        R_WeatherApply(grid, next, WEATHER_JOIN);
        if (next->enabled) R_WeatherApply(grid, next, WEATHER_ENABLE);
    }
}

static box2_t R_WeatherEmissionBounds(void) {
    float radius = MAX(WEATHER_MIN_EMIT_RADIUS, tr.viewDef.camerastate[0].distance * 1.25f);
    vec3_t center = tr.viewDef.camerastate[0].origin;
    return (box2_t){
        .min = { center.x - radius, center.y - radius },
        .max = { center.x + radius, center.y + radius },
    };
}

static bool R_WeatherIntersect(box2_t const *a, box2_t const *b, box2_t *out) {
    if (!a || !b || !out) return false;
    out->min.x = MAX(a->min.x, b->min.x);
    out->min.y = MAX(a->min.y, b->min.y);
    out->max.x = MIN(a->max.x, b->max.x);
    out->max.y = MIN(a->max.y, b->max.y);
    return out->min.x < out->max.x && out->min.y < out->max.y;
}

static uint8_t R_WeatherByte(uint32_t value) {
    return (uint8_t)MIN(value, 255u);
}

/* One particle of a cell's emitter: anywhere on its plane, which is as large as the cell and stands over its middle at
 * the cell's emitter height (base) plus the row's.
 * Fix (#3163): the size was kept in a byte of sixteenths, at most 15.9, and as the whole width where 1.29.2 takes the
 * scale to each side, so dungeon fog (100) and wind (250) hardly showed and rain, snow and rays were half as wide. The
 * plane lay flat whatever the angles, var was added to the speed instead of being a share of it, and accel ran along
 * the particle's path instead of down. */
static bool R_WeatherSpawn(weatherEmitter_t const *effect, box2_t const *area, float base) {
    w3WeatherArt_t const *art = effect->art;
    cparticle_t *p, *tail_particle = NULL;
    vec3_t offset, direction;
    float speed, scales[3];
    bool draw_head, draw_tail;

    if (!art || !area || art->lifespan <= 0.0f || (!art->head && !art->tail)) return false;
    p = R_SpawnParticle();
    if (!p) return false;
    p->emitter_id = effect->handle;
    memset(p->color, 0, sizeof(p->color));
    p->texture = effect->texture;
    offset = (vec3_t){ (area->max.x - area->min.x) * (R_WeatherRandom01() - 0.5f), (area->max.y - area->min.y) * (R_WeatherRandom01() - 0.5f), 0.0f };
    offset = R_WeatherTurn(art, &offset);
    p->org = (vec3_t){ (area->min.x + area->max.x) * 0.5f + offset.x, (area->min.y + area->max.y) * 0.5f + offset.y, base + art->height + offset.z };
    direction = R_WeatherDirection(art);
    direction = R_WeatherTurn(art, &direction);
    speed = art->velocity * (1.0f + (R_WeatherRandom01() * 2.0f - 1.0f) * art->variation);
    p->vel = Vector3_scale(&direction, speed);
    p->accel = (vec3_t){ 0.0f, 0.0f, -art->acceleration };

    p->color[0] = (color32_t){ R_WeatherByte(art->redStart), R_WeatherByte(art->greenStart), R_WeatherByte(art->blueStart), R_WeatherByte(art->alphaStart) };
    p->color[1] = (color32_t){ R_WeatherByte(art->redMid), R_WeatherByte(art->greenMid), R_WeatherByte(art->blueMid), R_WeatherByte(art->alphaMid) };
    p->color[2] = (color32_t){ R_WeatherByte(art->redEnd), R_WeatherByte(art->greenEnd), R_WeatherByte(art->blueEnd), R_WeatherByte(art->alphaEnd) };
    p->midtime = (uint8_t)MIN(MAX((int32_t)lroundf(art->midTime * 255.0f), 1), 254);
    p->rows = (uint8_t)MIN(MAX(art->rows, 1u), 255u);
    p->columns = (uint8_t)MIN(MAX(art->columns, 1u), 255u);
    p->use_uv_curve = true;
    /* alphaMode picks the traced retail blend. Every row used to draw with normal blending, so alphaMode 1's textures
     * on black (LRaa's rays of light, the FD dungeon fogs) showed their background as dark streaks (issue #420).
     * TODO: an alphaMode no shipped row has is untraced; it keeps mode 0's blend, which R_WeatherResolve reports. */
    p->blend_mode = art->alphaMode < sizeof(weather_blends) / sizeof(*weather_blends) ? weather_blends[art->alphaMode] : BLEND_MODE_BLEND;
    p->fogged = art->useFog; /* additive rows too, as 1.29.2 draws them in black fog (#3131) */
    /* Fix (#2942): weather took a model emitter's plane 0 and went under every blended layer; 1.29.2's snow falls over
     * them all, those of plane 1 too. */
    p->priority = WEATHER_PRIORITY;
    p->time = 0.0f;
    p->lifespan = art->lifespan;
    scales[0] = art->scaleStart * 2.0f;
    scales[1] = art->scaleMid * 2.0f;
    scales[2] = art->scaleEnd * 2.0f;
    R_EncodeParticleSize(p, scales);

    draw_tail = art->tail;
    draw_head = art->head;
    if (draw_head) {
        p->uv_start = (uint16_t)MIN(art->headUVStart, 0xffffu);
        p->uv_mid = (uint16_t)MIN(art->headUVMid, 0xffffu);
        p->uv_end = (uint16_t)MIN(art->headUVEnd, 0xffffu);
    } else {
        p->uv_start = (uint16_t)MIN(art->tailUVStart, 0xffffu);
        p->uv_mid = (uint16_t)MIN(art->tailUVMid, 0xffffu);
        p->uv_end = (uint16_t)MIN(art->tailUVEnd, 0xffffu);
        p->tail = Vector3_scale(&p->vel, art->tailLength);
    }

    if (draw_head && draw_tail) {
        tail_particle = R_SpawnParticle();
        if (!tail_particle) {
            R_DiscardParticle(p);
            return false;
        }
        {
            cparticle_t *next = tail_particle->next;
            *tail_particle = *p;
            tail_particle->next = next;
            tail_particle->uv_start = (uint16_t)MIN(art->tailUVStart, 0xffffu);
            tail_particle->uv_mid = (uint16_t)MIN(art->tailUVMid, 0xffffu);
            tail_particle->uv_end = (uint16_t)MIN(art->tailUVEnd, 0xffffu);
            tail_particle->tail = Vector3_scale(&tail_particle->vel, art->tailLength);
            tail_particle->emitter_id = 0; /* one authored particle may draw two primitives */
        }
    }
    return true;
}

/* Retail updates only the cells in view (Prologue01's trace: 23 of the rain's 64 cells emitted). Its exact test is not
 * traced: a cell emits here when the box from its ground to its highest emitter meets the camera frustum. */
static bool R_WeatherCellVisible(box2_t const *cell, float lo, float hi) {
    box3_t box = { { cell->min.x, cell->min.y, lo }, { cell->max.x, cell->max.y, hi } };
    return (tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) || Frustum_ContainsAABox(&tr.viewDef.frustum, &box);
}

/* The model of one emitter over the middle of its cell. The splashes of rain have the rain's height in their rows, but
 * are drawn on the ground. */
static void R_WeatherPlayCell(weatherEmitter_t const *e, mdxModel_t const *model, box2_t const *cell, uint32_t key, uint32_t enabled, float base) {
    float const height = strcasestr(e->art->modelFile, "Splash") ? 0.0f : e->art->height;
    MDLX_PlayPopcornAt(&(popcornSpot_t){ .model = model, .key = key, .side = WEATHER_CELL_SIZE, .density = 1.0f / enabled, .on = true,
        .origin = { (cell->min.x + cell->max.x) / 2, (cell->min.y + cell->max.y) / 2, base + height } });
}

/* One cell's emitters for this frame. Retail (VA 0x00795b50) gives each enabled emitter of a cell the rate
 * emrate / (enabled emitters in the cell); a disabled emitter still holds its category against later effects. */
static void R_WeatherEmitCell(weatherFrame_t const *frame, int32_t x, int32_t y) {
    weatherEmitter_t *emitters = R_WeatherCellEmitters(&frame->grid, x, y);
    uint32_t enabled = 0;
    float lo = 0.0f, hi = 0.0f, base;
    box2_t cell;

    if (!emitters) return;
    FOR_LOOP(c, WEATHER_CELL_CATEGORIES)
        if (emitters[c].enabled) enabled++, lo = MIN(lo, emitters[c].art->height), hi = MAX(hi, emitters[c].art->height);
    if (!enabled) return;
    cell = R_WeatherCellRect(&frame->grid, x, y);
    base = R_WeatherCellHeight(&frame->grid, x, y);
    if (!R_WeatherCellVisible(&cell, base + lo, base + hi)) return;
    FOR_LOOP(c, WEATHER_CELL_CATEGORIES) {
        weatherEmitter_t *e = emitters + c;
        uint32_t emit;
        mdxModel_t const *model = e->enabled && R_HdView() ? R_WeatherModel((w3WeatherArt_t *)e->art) : NULL;
        if (model) {
            R_WeatherPlayCell(e, model, &cell, 1 + c + WEATHER_CELL_CATEGORIES * ((uint32_t)x + ((uint32_t)y << 14)), enabled, base);
            continue;
        }
        if (!e->enabled || !e->texture || e->art->emissionRate <= 0.0f || e->art->lifespan <= 0.0f) continue;
        e->accum += e->art->emissionRate / enabled * frame->seconds;
        emit = (uint32_t)e->accum;
        e->accum -= (float)emit;
        while (emit--)
            if (!R_WeatherSpawn(e, &cell, base)) break;
    }
}

/* Weather emits from retail's 512-unit terrain cells (docs/games/warcraft-3/weather-cells.md). It used to emit each
 * effect from one emitter at the row's per-emitter emrate, capped by the row's particles, which the game never reads,
 * so sparse rows such as LRaa almost vanished (issue #473). Only cells in the camera-local window and in view emit. */
void R_WeatherEmit(void) {
    weatherFrame_t frame = { .seconds = (float)tr.viewDef.deltaTime / 1000.0f };
    bool terrain;
    weatherCellRange_t cells;
    box2_t visible, window;

    if (tr.viewDef.rdflags & RDF_NOWORLDMODEL) return;
    terrain = R_WeatherGrid(&frame.grid);
    R_WeatherSync(terrain ? &frame.grid : NULL);
    if (!terrain) return; /* a frame without time still draws the models' particles */
    visible = R_WeatherEmissionBounds();
    if (!R_WeatherIntersect(&visible, &frame.grid, &window)) return;
    R_WeatherCellRange(&frame.grid, &window, &cells);
    for (int32_t y = cells.y0; y <= cells.y1; y++)
        for (int32_t x = cells.x0; x <= cells.x1; x++)
            R_WeatherEmitCell(&frame, x, y);
}
