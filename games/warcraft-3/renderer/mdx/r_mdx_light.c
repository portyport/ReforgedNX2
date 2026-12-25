#include "r_mdx.h"
#include "renderer/r_local.h"
#include "games/warcraft-3/renderer/w3m/r_war3map.h"

/* The Reforged art's fires peak at an intensity of 1 to 1.4 where the classic ones have 10 to 14: hd_shade takes the
 * former, BZ_OMNI_GAIN the latter. A light of Reforged that is no model's fire says that it begins at 0, not 80. */
#define MDLX_CLASSIC_OMNI_INTENSITY 0.1f
#define MDLX_HD_OMNI_FALLOFF 0.0005f // per squared unit; of every light but those a map changed
#define MDLX_HD_OMNI_END 0.00001f    // the same in the exponent
#define MDLX_HD_OMNI_HEIGHT 48.0f // world units over its model's foot at least; the fire pit's light lies on the ground,
                                  // which gets nothing from it there, where torches have theirs 67 and more above

bool MDLX_EvaluateLight(mdxModel_t const *model,
                        mdxLight_t const *light,
                        mat4_t const *modelMatrix,
                        uint32_t frame,
                        bool useVisibility,
                        rModelLight_t *output)
{
    float visibility = 1.0f;
    vec3_t color, ambc;
    float intensity, ambIntensity, astart;
    vec3_t pivot = { 0, 0, 0 };
    vec3_t localPos, localDirTarget, worldPos, worldDirTarget, worldDir;

    if (!model || !light || !modelMatrix || !output) return false;

    color = light->Color;
    ambc = light->AmbColor;
    intensity = light->Intensity;
    ambIntensity = light->AmbIntensity;
    astart = light->AttenuationStart;

    if (useVisibility && light->keytracks.Visibility)
        MDLX_GetModelKeytrackValue(model, light->keytracks.Visibility, frame, &visibility);
    if (useVisibility && visibility < EPSILON)
        return false;
    if (light->keytracks.Color)
        MDLX_GetAnimatedColorTrackValue(model, light->keytracks.Color, frame, &color);
    if (light->keytracks.Intensity)
        MDLX_GetModelKeytrackValue(model, light->keytracks.Intensity, frame, &intensity);
    if (light->keytracks.AmbColor)
        MDLX_GetAnimatedColorTrackValue(model, light->keytracks.AmbColor, frame, &ambc);
    if (light->keytracks.AmbIntensity)
        MDLX_GetModelKeytrackValue(model, light->keytracks.AmbIntensity, frame, &ambIntensity);
    if (light->keytracks.AttenuationStart)
        MDLX_GetModelKeytrackValue(model, light->keytracks.AttenuationStart, frame, &astart);

    if (light->node.node_id < (uint32_t)model->num_pivots)
        pivot = model->pivots[light->node.node_id];
    localPos = pivot;
    localDirTarget = (vec3_t){ pivot.x, pivot.y, pivot.z - 1.0f };
    if (light->node.node_id < MDX_MAX_NODES && model->nodes[light->node.node_id]) {
        localPos = Matrix4_multiply_vector3(&node_matrices[light->node.node_id], &pivot);
        localDirTarget = Matrix4_multiply_vector3(&node_matrices[light->node.node_id], &localDirTarget);
    }

    worldPos = Matrix4_multiply_vector3(modelMatrix, &localPos);
    worldDirTarget = Matrix4_multiply_vector3(modelMatrix, &localDirTarget);
    worldDir = Vector3_sub(&worldDirTarget, &worldPos);
    if (Vector3_lengthsq(&worldDir) < EPSILON)
        worldDir = (vec3_t){ 0, 0, -1 };
    else
        Vector3_normalize(&worldDir);

    if (light->type == MODELLIGHTTYPE_OMNI && model->has_hd_material)
        worldPos.z = MAX(worldPos.z, modelMatrix->v[14] + MDLX_HD_OMNI_HEIGHT);
    else if (light->type == MODELLIGHTTYPE_OMNI && tr.scene.mode == LIGHTING_HD && astart > 0.0f)
        intensity *= MDLX_CLASSIC_OMNI_INTENSITY;

    float falloff[3] = { 0 };
    if (light->type == MODELLIGHTTYPE_OMNI && tr.scene.mode == LIGHTING_HD) {
        uint32_t number = 0;
        FOR_EACH_LIST(mdxLight_t, other, model->lights) { if (other == light) break; number++; }
        falloff[0] = MDLX_HD_OMNI_FALLOFF, falloff[1] = MDLX_HD_OMNI_END;
        if (!(tr.viewDef.rdflags & RDF_NOWORLDMODEL))
            R_W3SetPlacedLight((vec2_t){ modelMatrix->v[12], modelMatrix->v[13] }, number, &color, &intensity, falloff);
    }

    *output = (rModelLight_t){
        .pos = worldPos,
        .dir = Vector3_unm(&worldDir),
        .color = color,
        .ambient = ambc,
        .atten_start = astart,
        .falloff = { falloff[0], falloff[1], falloff[2] },
        .shade = light->shade,
        .intensity = intensity * visibility,
        .ambient_intensity = ambIntensity * visibility,
        .type = (RMODELLIGHTTYPE)light->type,
    };
    return true;
}

/* Warcraft DNC instances are held on sequence 0 and scrubbed by a normalized
 * game-time ratio. Warsmash consumes the first light from each DNC instance
 * directly; its DNC world-light manager does not filter that light through the
 * normal scene-light visibility list. */
bool MDLX_SampleFirstLight(model_t const *model, float ratio, rModelLight_t *output) {
    mdxModel_t const *mdx;
    mdxSequence_t const *seq;
    mat4_t identity;
    uint32_t length, offset, frame;

    if (!model || model->modeltype != ID_MDLX || !model->mdx || !output)
        return false;
    mdx = model->mdx;
    if (!mdx->lights || !mdx->sequences || mdx->num_sequences < 1)
        return false;

    if (!isfinite(ratio)) ratio = 0.0f;
    ratio = MAX(0.0f, MIN(ratio, 1.0f));
    seq = &mdx->sequences[0];
    length = seq->interval[1] - seq->interval[0];
    if (length == 0) length = 1;
    offset = (uint32_t)floorf(ratio * (float)length);
    if (offset >= length) offset = length - 1;
    frame = seq->interval[0] + offset;

    /* A unit DNC is shared by every unit in the view. Avoid rebinding the same
     * tiny MDX hierarchy once per entity while keeping the cache render-frame
     * local so resource reloads cannot leave a stale cross-frame result. */
    {
        typedef struct {
            model_t const *model;
            uint32_t frame;
            uint32_t viewTime;
            rModelLight_t light;
        } dncSampleCache_t;
        static dncSampleCache_t cache[2];
        static uint32_t nextCache;

        FOR_LOOP(i, 2) {
            if (cache[i].model == model && cache[i].frame == frame &&
                cache[i].viewTime == tr.viewDef.time) {
                *output = cache[i].light;
                return true;
            }
        }

        Matrix4_identity(&identity);
        MDLX_BindBoneMatrices(mdx, &identity, frame, frame);
        if (!MDLX_EvaluateLight(mdx, mdx->lights, &identity, frame, false, output))
            return false;

        cache[nextCache] = (dncSampleCache_t){
            .model = model,
            .frame = frame,
            .viewTime = tr.viewDef.time,
            .light = *output,
        };
        nextCache = (nextCache + 1) % 2;
        return true;
    }
}

/* Omni lights collected for the current world view (via R_W3CollectSceneLights before terrain draws, eliminating
 * 1-frame lag and off-edge frustum cutoffs, #2799), or from the previous view when driven through MDLX_SceneLightsBegin
 * alone (unit tests). Per-chunk terrain selection ranks lights by peak share on each chunk's AABB. */
#define MDLX_LIGHT_DEDUP_DIST_SQ 0.0625f // world units^2 (0.25^2); merges pre-pass and entity-pass copies of one light

static struct {
    rModelLight_t lights[MDLX_SCENE_LIGHTS_MAX];
    int count;
} scene_lights[2];
static int scene_cur;
static bool scene_view_collected;

static int MDLX_SceneLightsReadSlot(void) { return scene_view_collected ? scene_cur : (scene_cur ^ 1); }

void MDLX_SceneLightsBegin(void) {
    scene_cur ^= 1;
    scene_lights[scene_cur].count = 0;
    scene_view_collected = false;
}

void MDLX_SceneLightsBeginView(void) {
    scene_cur ^= 1;
    scene_lights[scene_cur].count = 0;
    scene_view_collected = true;
}

int MDLX_SceneLightsCount(void) { return scene_lights[MDLX_SceneLightsReadSlot()].count; }

/* Add omni lights into the active view buffer, deduplicating by position and evicting the light farthest
 * from the camera target when the 256-slot buffer is full so nearby towers are never silently dropped (#2799). */
void MDLX_SceneLightsAdd(rModelLight_t const *lights, int count) {
    vec3_t const cam = tr.viewDef.camerastate[0].origin;
    FOR_LOOP(i, count) {
        int *kept = &scene_lights[scene_cur].count;
        rModelLight_t *dst = scene_lights[scene_cur].lights;
        bool duplicate = false;
        if (lights[i].type != R_MODEL_LIGHT_OMNI || lights[i].intensity <= 0.0f) continue;
        FOR_LOOP(k, *kept) {
            vec3_t const d = Vector3_sub(&dst[k].pos, &lights[i].pos);
            if (Vector3_lengthsq(&d) <= MDLX_LIGHT_DEDUP_DIST_SQ) { duplicate = true; break; }
        }
        if (duplicate) continue;
        if (*kept < MDLX_SCENE_LIGHTS_MAX) {
            dst[(*kept)++] = lights[i];
            continue;
        }
        /* Buffer full: replace the entry farthest from the camera target if this light is closer. */
        int far_idx = -1;
        float far_d2 = Vector3_lengthsq(&(vec3_t){
            lights[i].pos.x - cam.x, lights[i].pos.y - cam.y, lights[i].pos.z - cam.z });
        FOR_LOOP(k, *kept) {
            vec3_t const d = Vector3_sub(&dst[k].pos, &cam);
            float const d2 = Vector3_lengthsq(&d);
            if (d2 > far_d2) { far_d2 = d2; far_idx = k; }
        }
        if (far_idx >= 0) dst[far_idx] = lights[i];
    }
}

/* Keep a world model's omni lights for the terrain; the shadow pass and no-world views (portraits) add none. A model
 * sets its lights once per geoset and pass, so a light already kept at the same place is skipped: each copy lit the
 * ground again, 2.4 times as bright as 1.29.2 on Sheep Tag. */
static void MDLX_KeepSceneLights(rModelLight_t const *lights, int count) {
    if (tr.render_phase == RENDER_PHASE_LIGHTS || (tr.viewDef.rdflags & RDF_NOWORLDMODEL)) return;
    MDLX_SceneLightsAdd(lights, count);
}

#define MDLX_SHADOW_REACH 1800.0f // world units from the view's target; a light past it lights the picture's edge at most
#define MDLX_SHADOW_FADE 250.0f // world units over which a light's shadows come and go as the view moves

/* Marks the lights nearest to centre as casting, tiles in that order, and copies them out. How near counts alone: a
 * torch's flickering strength would make the choice jump. A light about to lose its place to the next has faint
 * shadows already, so none vanishes at once. */
uint32_t MDLX_SceneLightsShadow(vec3_t const *centre, rModelLight_t *out, uint32_t max) {
    rModelLight_t *lights = scene_lights[MDLX_SceneLightsReadSlot()].lights;
    int const n = scene_lights[MDLX_SceneLightsReadSlot()].count;
    int chosen[8];
    float dist[9];
    uint32_t count = 0;
    max = MIN(max, 8);
    FOR_LOOP(i, n) lights[i].shadow_tile = 0;
    while (max && count <= max) { /* one more than asked: it sets how far the last fades */
        int best = -1;
        float nearest = MDLX_SHADOW_REACH;
        FOR_LOOP(i, n) {
            vec3_t const flat = { lights[i].pos.x - centre->x, lights[i].pos.y - centre->y, 0 };
            float const away = Vector3_len(&flat);
            if (!lights[i].shadow_tile && away < nearest) nearest = away, best = i;
        }
        dist[count] = nearest;
        if (best < 0 || count == max) break;
        chosen[count++] = best;
        lights[best].shadow_tile = (int)count;
    }
    FOR_LOOP(i, count) {
        rModelLight_t *light = lights + chosen[i];
        light->shadow_strength = MIN((dist[count] - dist[i]) / MDLX_SHADOW_FADE, 1.0f);
        out[i] = *light;
    }
    return count;
}

/* Up to max of the view's omni lights by their place in the buffer, nearest to centre first; returns how many. A light
 * lighting centre by less than `share` (0 takes every one) is left out. */
static int MDLX_NearestLights(vec3_t const *centre, float share, int *out, int max) {
    int const slot = MDLX_SceneLightsReadSlot(), n = scene_lights[slot].count;
    float dist[MDLX_SCENE_LIGHTS_MAX];
    bool used[MDLX_SCENE_LIGHTS_MAX];
    int count = 0;
    FOR_LOOP(i, n) {
        used[i] = R_OmniLightShare(&scene_lights[slot].lights[i], centre) < share;
        dist[i] = used[i] ? 0 : Vector3_distance(&scene_lights[slot].lights[i].pos, centre);
    }
    while (count < max) {
        int best = -1;
        FOR_LOOP(i, n) if (!used[i] && (best < 0 || dist[i] < dist[best])) best = i;
        if (best < 0) break;
        used[best] = true;
        out[count++] = best;
    }
    return count;
}

int MDLX_SceneLightsNear(vec3_t const *centre, float share, rModelLight_t *out, int max) {
    int chosen[MDLX_SCENE_LIGHTS_MAX];
    int const count = MDLX_NearestLights(centre, share, chosen, MIN(max, MDLX_SCENE_LIGHTS_MAX));
    FOR_LOOP(i, count) out[i] = scene_lights[MDLX_SceneLightsReadSlot()].lights[chosen[i]];
    return count;
}

/* Up to max omni lights that illuminate `box` by at least `min_share`, strongest contribution to the box first
 * (tie-breaking by distance to box center). Chunk-space selection prevents lights from snapping off when panning
 * the camera or dropping center/outer towers in dense grids (#2799). */
int MDLX_SceneLightsForBox(box3_t const *box, float min_share, rModelLight_t *out, int max) {
    int const slot = MDLX_SceneLightsReadSlot(), n = scene_lights[slot].count;
    vec3_t const centre = Box3_Center(box);
    float shares[MDLX_SCENE_LIGHTS_MAX], dist[MDLX_SCENE_LIGHTS_MAX];
    bool used[MDLX_SCENE_LIGHTS_MAX] = { 0 };
    int count = 0;

    if (!box || !out || max <= 0 || n <= 0) return 0;
    FOR_LOOP(i, n) {
        shares[i] = R_OmniLightBoxShare(&scene_lights[slot].lights[i], box);
        used[i] = shares[i] < min_share;
        dist[i] = Vector3_distance(&scene_lights[slot].lights[i].pos, &centre);
    }
    while (count < max) {
        int best = -1;
        FOR_LOOP(i, n) {
            if (used[i]) continue;
            if (best < 0 || shares[i] > shares[best] + EPSILON ||
                (fabsf(shares[i] - shares[best]) <= EPSILON && dist[i] < dist[best]))
                best = i;
        }
        if (best < 0) break;
        used[best] = true;
        out[count++] = scene_lights[slot].lights[best];
    }
    return count;
}

/* The groups of lights that models of this view take, so that those of one group are drawn as one batch. */
static struct {
    uint32_t count;
    struct {
        int num, places[BZ_MODEL_LIGHT_MAX]; /* in the buffer, ascending */
        rModelLight_t lights[BZ_MODEL_LIGHT_MAX];
    } sets[MDLX_LIGHT_SETS];
} light_sets;

void MDLX_LightSetsBegin(void) { light_sets.count = 0; }

/* The number of the group of lights that reach a world model without its own, from 1; 0 for none and MDLX_LIGHT_NO_SET
 * when the view has no room for another group. */
uint32_t MDLX_LightSet(mat4_t const *transform) {
    vec3_t const origin = { transform->v[12], transform->v[13], transform->v[14] };
    int places[BZ_MODEL_LIGHT_MAX] = { 0 };
    int const num = MDLX_NearestLights(&origin, MDLX_MODEL_LIGHT_SHARE, places, BZ_MODEL_LIGHT_MAX - 1); /* one is the sun */
    if (!num) return 0;
    for (int i = 1; i < num; i++) for (int k = i; k > 0 && places[k] < places[k - 1]; k--) {
        int const swap = places[k];
        places[k] = places[k - 1], places[k - 1] = swap;
    }
    FOR_LOOP(i, light_sets.count)
        if (light_sets.sets[i].num == num && !memcmp(light_sets.sets[i].places, places, num * sizeof(*places))) return i + 1;
    if (light_sets.count == MDLX_LIGHT_SETS) return MDLX_LIGHT_NO_SET;
    light_sets.sets[light_sets.count].num = num;
    memcpy(light_sets.sets[light_sets.count].places, places, sizeof(places));
    FOR_LOOP(i, num) light_sets.sets[light_sets.count].lights[i] = scene_lights[MDLX_SceneLightsReadSlot()].lights[places[i]];
    return ++light_sets.count;
}

/* Add the last view's lights that reach a model after its own (#1421): 1.29.2 lit Sheep Tag's crates with the lightning
 * bolts and torches beside them. A light at the place of one of the model's own is that light again. */
static int MDLX_AddSceneLights(mat4_t const *transform, rModelLight_t *own, int count, int max) {
    rModelLight_t near[BZ_MODEL_LIGHT_MAX];
    vec3_t const origin = { transform->v[12], transform->v[13], transform->v[14] };
    int const found = MDLX_SceneLightsNear(&origin, MDLX_MODEL_LIGHT_SHARE, near, BZ_MODEL_LIGHT_MAX);
    int total = count;
    FOR_LOOP(i, found) {
        int k = 0;
        while (k < count && memcmp(&own[k].pos, &near[i].pos, sizeof(vec3_t))) k++;
        if (k == count && total < max) own[total++] = near[i];
    }
    return total;
}

static int MDLX_CollectModelLights(mdxModel_t const *model,
                                   mat4_t const *modelMatrix,
                                   uint32_t frame,
                                   rModelLight_t *lights,
                                   int maxLights)
{
    int count = 0;

    FOR_EACH_LIST(mdxLight_t, light, model->lights) {
        rModelLight_t evaluated;
        if (!MDLX_EvaluateLight(model, light, modelMatrix, frame, true, &evaluated))
            continue;
        if (count < maxLights)
            lights[count] = evaluated;
        count++;
    }

    return MIN(count, maxLights);
}

/* This pass's use of the real-time shadow map: write it, read it, or (portraits, UI, classic) ignore it. */
int MDLX_ShadowMode(void) {
    if (tr.render_phase == RENDER_PHASE_LIGHTS) return BZ_SHADOW_CAST;
    return tr.shadow_ready ? BZ_SHADOW_RECEIVE : BZ_SHADOW_NONE;
}

/* View uniforms shared by every model draw of one pass: camera (or light) projection, fog-of-war texture
 * matrix and scene fog. */
void MDLX_SetViewState(modelProg_t *shader) {
    shader->state.viewProjection = *R_PassMatrix();
    shader->state.shadowMode = MDLX_ShadowMode();
    shader->state.textureMatrix = tr.viewDef.textureMatrix;
    shader->state.lightMatrix = tr.viewDef.lightMatrix;
    shader->state.scene = tr.scene;
    shader->state.fogEnable = tr.viewDef.fogEnable ? 1 : 0;
    MDLX_SetHdView(shader);
    if (tr.viewDef.fogEnable) {
        shader->state.fogColor = (vec3_t){ tr.viewDef.fogColor.x, tr.viewDef.fogColor.y, tr.viewDef.fogColor.z };
        shader->state.fogParams = R_SceneFogParams(&tr.viewDef);
        shader->state.fogShape = R_SceneFogShape(&tr.viewDef);
    }
}

/* A HUD portrait's light in 1.29.2, fitted to a white sphere's pixels within 0.004 (#2890). It is fixed in the model's
 * space whatever camera the model has, is the same at noon and midnight, and a model's own lights add to it. */
static rModelLight_t const portrait_light = {
    .dir = { 0.616f, -0.484f, 0.622f }, // unit vector toward the light
    .color = { 1.0f, 1.0f, 1.0f }, .intensity = 1.0f,
    .ambient = { 0.33f, 0.33f, 0.33f }, .ambient_intensity = 1.0f, // the side facing away draws at 84 of 255
    .type = R_MODEL_LIGHT_DIRECT,
};

/* The Reforged graphics' own: DNCLordaeronPortrait.mdx of _hd.w3mod and, half as strong, of _de.w3mod. */
#define PORTRAIT_SUN_REFORGED 2.0f
#define PORTRAIT_SUN_DEFINITIVE 1.0f
static rModelLight_t const portrait_light_hd = {
    .dir = { 0.667f, 0.623f, 0.410f }, // unit vector toward the light
    .color = { 1.0f, 1.0f, 1.0f }, .intensity = PORTRAIT_SUN_REFORGED,
    .ambient = { 0.5f, 0.5f, 0.8f }, .ambient_intensity = 0.2f, .shade = 0.1f,
    .type = R_MODEL_LIGHT_DIRECT,
};

static rModelLight_t MDLX_PortraitLight(void) {
    if (tr.scene.mode != LIGHTING_HD) return portrait_light;
    rModelLight_t light = portrait_light_hd;
    if (ri.CvarString && atoi(ri.CvarString("fs_graphics", "0")) == 2) light.intensity = PORTRAIT_SUN_DEFINITIVE;
    return light;
}

#define PORTRAIT_SHADOW_DEPTH 4.0f // times what the camera shows, toward the light and away from it

/* What the portrait's light sees of a place the camera shows `reach` around: a head's own shadow on its neck. */
void MDLX_FitPortraitLight(vec3_t const *at, float reach, mat4_t *out) {
    vec3_t const look = Vector3_unm(&portrait_light_hd.dir), up = { 0, 0, 1 };
    mat4_t view, box;
    Matrix4_lookAt(&view, at, &look, &up);
    Matrix4_ortho(&box, -reach, reach, -reach, reach, -reach * PORTRAIT_SHADOW_DEPTH, reach * PORTRAIT_SHADOW_DEPTH);
    Matrix4_multiply(&box, &view, out);
}

/* The fixed lighting of a world without a day/night model, or a model-only view without authored lights. */
static void MDLX_DefaultSun(modelLighting_t *lighting, bool portrait) {
    float const ambient = portrait ? 0.58f : 0.35f, direct = portrait ? 0.62f : 0.75f;
    float const *m = tr.viewDef.lightMatrix.v;
    lighting->ambient = (vec3_t){ ambient, ambient, ambient };
    lighting->lights[0] = (rModelLight_t){
        .dir = { -m[2], -m[6], -m[10] }, .color = { direct, direct, direct },
        .intensity = 1.0f, .shade = MDLX_LIGHT_SHADE, .type = R_MODEL_LIGHT_DIRECT,
    };
    lighting->count = 1;
}

/* An instanced batch (draw NULL) has world lighting and the lights of its `set`, no portrait and no light nodes: such
 * models are never instanced. The pose of a draw must be bound first, light nodes read it. */
static void MDLX_Light(modelProg_t *shader, mdxEntityDraw_t const *draw, uint32_t set) {
    modelLighting_t lighting;
    bool const portrait = draw && (draw->entity->flags & RF_PORTRAIT_LIGHTING);
    bool const hud = portrait && (tr.viewDef.rdflags & RDF_PORTRAIT);
    environLight_t const *env = tr.viewDef.entityLight.valid ? &tr.viewDef.entityLight : &tr.viewDef.terrainLight;

    /* A local light adds to daylight. Choosing the sun after collecting lights let a single nearby torch
     * replace both sun and ambient in a world without DNC, turning the sides facing away from it black. */
    if (!R_LightingFromEnviron(portrait ? NULL : env, &lighting) && !portrait && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL))
        MDLX_DefaultSun(&lighting, false);
    /* A portrait took its model's own lights instead of this one, so Lego Wars' Magic Tower drew black around its flame. */
    if (hud) lighting.lights[lighting.count++] = MDLX_PortraitLight();
    /* The faces of the Reforged art carry up to five lights that 3.0.1 does not draw them with: they burnt out to white. */
    if (draw && !(hud && tr.scene.mode == LIGHTING_HD)) {
        rModelLight_t *more = &lighting.lights[lighting.count];
        int const room = BZ_MODEL_LIGHT_MAX - (int)lighting.count;
        int const own = MDLX_CollectModelLights(draw->model, draw->transform, draw->entity->frame, more, room);
        if (!portrait) MDLX_KeepSceneLights(more, own);
        lighting.count += portrait ? own : MDLX_AddSceneLights(draw->transform, more, own, room);
    }
    if (set) FOR_LOOP(i, light_sets.sets[set - 1].num)
        if (lighting.count < BZ_MODEL_LIGHT_MAX) lighting.lights[lighting.count++] = light_sets.sets[set - 1].lights[i];
    if (!lighting.count) MDLX_DefaultSun(&lighting, portrait);
    else if (portrait && !hud) lighting.ambient = (vec3_t){ 0.22f, 0.22f, 0.22f };
    R_SetModelLighting(shader, &lighting);
    /* Enhanced reads relief off the texture at the battlefield's scale. A head filling the view came out in grey blotches
     * (#2889). The view's other uniforms are cached between draws, so the mode is set for every draw. */
    shader->state.scene.mode = hud && tr.scene.mode == LIGHTING_ENHANCED ? LIGHTING_CLASSIC : tr.scene.mode;
}

void MDLX_SetLighting(modelProg_t *shader, mdxEntityDraw_t const *draw) { MDLX_Light(shader, draw, 0); }
void MDLX_SetBatchLighting(modelProg_t *shader, uint32_t set) { MDLX_Light(shader, NULL, set); }
