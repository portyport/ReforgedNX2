#include <stdlib.h> // atoi()
#include <math.h> // isfinite()
#include <limits.h> // USHRT_MAX

#include "client.h"
#include "cl_ground.h"
#include "cl_configstrings.h"
#include "cl_replay.h"
#include "cl_input_local.h"
#include "cl_peers.h"
#include "cl_occluders.h"
#include "cl_voice.h"
#include "sound/s_local.h"
#include "tr_public.h"
#include "common/map_load_debug.h"
#ifdef DEBUG_MAP_LOAD
extern void CL_ResetModelLoadDebug(void);
extern void CL_ReportModelLoadDebug(cstring_t phase, cstring_t map);
#endif

#define CURSOR_AREA_ALPHA 180 // 0..255; the area of the player's own armed spell, a little above another player's
                              // (PEER_AREA_ALPHA, client/cl_peers.c)

/* A scene entity whose render fields CL_AddEntities refreshes every frame between snapshots, while the rest are
 * reused: one that moves, turns or scales, and one on the frame clock (EF_FRAME_CLOCK), whose two frame samples the
 * renderer overwrites with the frame it draws. */
typedef struct {
    uint16_t entity_index;
    uint16_t render_slot;
    bool has_model2;
} viewMovingEntity_t;

static struct {
    renderEntity_t entities[MAX_CLIENT_ENTITIES];
    renderDecal_t decals[MAX_RENDER_DECALS];
    renderSplatRect_t splat_rects[MAX_RENDER_SPLAT_RECTS];
    viewMovingEntity_t moving[MAX_CLIENT_ENTITIES];
    uint16_t sound_entities[MAX_CLIENT_ENTITIES];
    uint32_t cached_generation;
    uint32_t cached_num_active;
    uint32_t num_moving;
    uint32_t num_sound_entities;
    int base_num_entities;
    bool had_indicators;
    int num_entities;
    int num_decals;
    int num_splat_rects;
    int own_entities, own_decals; /* the scene without what other players show, which V_RefreshPeers adds */
} view_state;

/* cl_debug_entities prints paused construction's render inputs once per second,
 * even when no entity delta arrives. This distinguishes a moving server frame
 * from renderer animation that advances with fixed entity frames. */
static int debug_paused_building_time[MAX_CLIENT_ENTITIES];

#ifdef BZ_TESTS
static uint32_t test_entity_debug_cvar_samples;
static bool test_last_entity_debug_enabled;
#endif

/* Snapshot the diagnostic switch once for an entire scene entity batch.
 * Query by name again on the next build so runtime console changes remain
 * effective without keeping a cvar pointer across config/alias changes. */
static bool V_EntityDebugEnabled(void) {
    bool const enabled = Cvar_Integer("cl_debug_entities", 0) != 0;
#ifdef BZ_TESTS
    test_entity_debug_cvar_samples++;
    test_last_entity_debug_enabled = enabled;
#endif
    return enabled;
}

static bool world_loaded = false;
static bool world_view_built = false;
static bool begin_sent = false;
static uint32_t begin_sent_time; /* SDL ticks when begin went out */
static double client_map_load_debug_start;

void CL_MapLoadDebugBegin(void) {
    client_map_load_debug_start = MAP_LOAD_NOW();
}

/* Optional CS_MODELS indices become handles here. Games that do not publish
 * CS_TERRAIN_LIGHT_MODEL / CS_ENTITY_LIGHT_MODEL leave the slots empty. */
static model_t const *V_ConfigLightModel(uint32_t configstring) {
    cstring_t value;
    char *end = NULL;
    unsigned long index;

    if (configstring >= MAX_CONFIGSTRINGS) return NULL;
    value = cl.configstrings[configstring];
    if (!value || !*value) return NULL;
    index = strtoul(value, &end, 10);
    if (end == value || !end || *end || index == 0 || index >= MAX_MODELS) return NULL;
    return CL_Model((uint32_t)index);
}

static model_t const *V_ConfigSkyModel(void) {
    char *end = NULL;
    unsigned long index = strtoul(cl.configstrings[CS_SKY], &end, 10);
    if (!*cl.configstrings[CS_SKY] || end == cl.configstrings[CS_SKY] || *end || index == 0 || index >= MAX_MODELS)
        return NULL;
    return CL_Model((uint32_t)index);
}

/* CS_SCENE_FOG is a generic server-authored distance-fog contract. Games may
 * leave the slot empty. Positive styles share the renderer's linear start/end
 * path until a producer proves and exposes additional equations. */
/* CS_SCENE_WATER_COLOR is a generic server-authored water tint. Games that
 * do not publish it keep the neutral white multiplier. */
/* What follows the tint in CS_SCENE_WATER_COLOR: colour (0..255), whether it replaces the picture's, rise in world
 * units, then percent: least and most opacity, mirror, glow, edge, relief, strength of what it mirrors. */
static void V_ReadWaterSurface(waterSurface_t *water, cstring_t text) {
    float v[12];
    int used;
    memset(water, 0, sizeof(*water));
    FOR_LOOP(i, sizeof(v) / sizeof(*v)) {
        if (sscanf(text, "%f%n", &v[i], &used) != 1) return;
        text += used;
    }
    water->valid = true;
    water->tint = (vec4_t){ v[0] / 255.0f, v[1] / 255.0f, v[2] / 255.0f, v[3] };
    water->shape = (vec4_t){ v[5] / 100.0f, v[6] / 100.0f, v[7] / 100.0f, v[8] / 100.0f };
    water->waves = (vec4_t){ v[9] / 100.0f, v[10] / 100.0f, v[11] / 100.0f, v[4] };
}

static void V_UpdateSceneWaterColor(viewDef_t *view, bool world) {
    float red = 1.0f, green = 1.0f, blue = 1.0f, alpha = 1.0f;
    int used = 0;

    if (!view) return;
    view->waterBaseColor = (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
    view->water.valid = false;
    if (!world || !*cl.configstrings[CS_SCENE_WATER_COLOR]) return;
    if (sscanf(cl.configstrings[CS_SCENE_WATER_COLOR], "%f %f %f %f%n",
               &red, &green, &blue, &alpha, &used) != 4) return;
    V_ReadWaterSurface(&view->water, cl.configstrings[CS_SCENE_WATER_COLOR] + used);
    view->waterBaseColor = (vec4_t){
        MAX(0.0f, MIN(1.0f, red)),
        MAX(0.0f, MIN(1.0f, green)),
        MAX(0.0f, MIN(1.0f, blue)),
        MAX(0.0f, MIN(1.0f, alpha)),
    };
}

/* Client copies sampling inputs and the light-phase stat, which the game may hold apart from the clock it shows. The
 * game renderer evaluates those into viewDef.terrainLight / entityLight; this path must not include a game header or
 * compile-guard the clock slot. */
static void V_UpdateEnvironmentLighting(viewDef_t *view, bool world) {
    if (!view) return;
    view->terrainLight = (environLight_t){0};
    view->entityLight = (environLight_t){0};
    V_UpdateSceneFog(view, world);
    V_UpdateSceneWaterColor(view, world);
    view->minimapWorld = (rect_t){0};
    if (world && *cl.configstrings[CS_MINIMAP_WORLD] && strcmp(cl.configstrings[CS_MINIMAP_WORLD], "default")) {
        rect_t area;
        if (sscanf(cl.configstrings[CS_MINIMAP_WORLD], "%f %f %f %f", &area.x, &area.y, &area.w, &area.h) == 4 &&
            isfinite(area.x) && isfinite(area.y) && isfinite(area.w) && isfinite(area.h) && area.w > 0 && area.h > 0)
            view->minimapWorld = area;
        else
            fprintf(stderr, "Invalid minimap world rectangle: %s\n", cl.configstrings[CS_MINIMAP_WORLD]);
    }
    if (!world) {
        view->terrainLightModel = NULL;
        view->entityLightModel = NULL;
        view->skyModel = NULL;
        view->environmentPhase = 0.0f;
        return;
    }
    view->terrainLightModel = V_ConfigLightModel(CS_TERRAIN_LIGHT_MODEL);
    view->entityLightModel = V_ConfigLightModel(CS_ENTITY_LIGHT_MODEL);
    view->skyModel = V_ConfigSkyModel();
    view->environmentPhase =
        (float)cl.playerstate.stats[UI_PLAYERSTAT_LIGHT_PHASE] / (float)USHRT_MAX;
}

vec3_t lightAngles = {-40,0,60};

/* A reconnect receives a fresh configstring table; reset only the refresh
 * lifecycle flags so CL_PrepRefresh performs one registration pass. */
void CL_RestartRefresh(void) {
    world_loaded = false, CL_GroundMap(false);
    world_view_built = false;
    begin_sent = false;
    cl.loading_waiting = false;
    cl.loading_alternate = false;
    cl.loading_ready_time = 0;
    cl.refresh_prepped = false;
    cl.viewDef.camerastate[0] = (viewCamera_t){0};
    cl.viewDef.camerastate[1] = (viewCamera_t){0};
    view_state.cached_generation = 0;
}

static void CL_LoadingStage(float progress) {
    /* CL_PrepRefresh may still be entered after the first active frame.
     * Progress is loading-screen presentation state, so ignore later passes. */
    if (cl.playerstate.client_ui_state != CLIENT_UI_LOADING) return;
    CL_SetLoadingProgress(progress);
}

static void CL_SendBegin(void) {
    fprintf(stderr,
            "CL_SendBegin: sending begin world=\"%s\" state=%d player=%u team=%u race=%u color=%u\n",
            cl.configstrings[CS_WORLD],
            cls.state,
            (unsigned)cl.playerstate.number,
            (unsigned)cl.playerstate.team,
            (unsigned)cl.playerstate.race,
            (unsigned)cl.playerstate.color);
    CL_SendCameraPreference();
    CL_SendUserText();
    CL_SendUserinfo(true);
    CL_CanvasWriteHud();
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    MSG_WriteString(&cls.netchan.message, "begin");
    /* As one reliable message, so what goes before begin stays before it. Sent once, a lost packet left the host waiting
     * for this player and everyone on the loading screen (#2997). */
    Netchan_MessageToReliable(&cls.netchan);
}

/* A server that holds the start until everyone has loaded sends no snapshot yet. Half a second without one after
 * begin means waiting for other players; a single-player start arrives sooner and never shows the text. */
#define LOADING_OTHERS_DELAY_MS 500

bool CL_LoadingShowsAlternateText(uint32_t now) {
    if (cl.loading_waiting) return true;
    return begin_sent && cls.state != ca_active && SDL_TICKS_PASSED(now, begin_sent_time + LOADING_OTHERS_DELAY_MS);
}

bool CL_ContinueLoading(uint32_t timestamp) {
    if (!cl.loading_waiting || !cl.refresh_prepped || cls.state != ca_connected ||
        !SDL_TICKS_PASSED(timestamp, cl.loading_ready_time)) return false;
    cl.loading_waiting = false;
    CL_SendBegin();
    begin_sent = true;
    begin_sent_time = timestamp;
    fprintf(stderr, "Loading: acknowledged, entering mission\n");
    return true;
}

static void Matrix4_getLightMatrix(vec3_t const *sunangles, float scale, mat4_t *output) {
    mat4_t proj, view, tmp1, tmp2;
    vec3_t const target = cl.viewDef.target;
    Matrix4_ortho(&proj, -scale, scale, -scale, scale, -1000.0, 3000.0);
    Matrix4_identity(&tmp1);
    Matrix4_rotate(&tmp1, &(vec3_t){0,0,45}, ROTATE_XYZ);
    Matrix4_fromViewAngles(&target, sunangles, 1000, &tmp2);
    Matrix4_multiply(&tmp1, &tmp2, &view);
    Matrix4_translate(&view, &(vec3_t){0,-500,0});
    Matrix4_multiply(&proj, &view, output);
}

static void Matrix4_getPreviewCameraMatrix(vec3_t const *target, mat4_t *output) {
    mat4_t proj, view;
    size2_t windowSize = re.GetWindowSize();
    vec3_t eye = { 520.0f, -420.0f, 220.0f };
    vec3_t dir = Vector3_sub(target, &eye);
    float aspect = (float)windowSize.width / (float)windowSize.height;

    Matrix4_perspective(&proj, 35.0f, aspect, 10.0f, 4000.0f);
    Matrix4_lookAt(&view, &eye, &dir, &(vec3_t){0, 0, 1});
    Matrix4_multiply(&proj, &view, output);
}

static void Matrix4_getPreviewLightMatrix(vec3_t const *sunangles, vec3_t const *target, float scale, mat4_t *output) {
    mat4_t proj, view;
    Matrix4_ortho(&proj, -scale, scale, -scale, scale, -1000.0, 3000.0);
    Matrix4_fromViewAngles(target, sunangles, 1000, &view);
    Matrix4_multiply(&proj, &view, output);
}

/* playerState_t.viewlocal: the eye stays and the picture turns about it, whatever aimed the camera. */
static void V_TurnCamera(viewCamera_t const *a, viewCamera_t const *b, mat4_t *view) {
    float const t = cl.viewDef.lerpfrac;
    vec3_t const local = { CL_GameLerpDegrees(a->viewlocal.x, b->viewlocal.x, t),
                           CL_GameLerpDegrees(a->viewlocal.y, b->viewlocal.y, t),
                           CL_GameLerpDegrees(a->viewlocal.z, b->viewlocal.z, t) };
    if (Vector3_lengthsq(&local) == 0.0f) return;
    mat4_t const aimed = *view;
    mat4_t turn;
    Matrix4_identity(&turn); /* the inverse of yaw, then pitch, then roll in the camera's own axes: x right, y up */
    Matrix4_rotate(&turn, &(vec3_t){ 0, 0, local.z }, ROTATE_XYZ);
    Matrix4_rotate(&turn, &(vec3_t){ -local.x, 0, 0 }, ROTATE_XYZ);
    Matrix4_rotate(&turn, &(vec3_t){ 0, -local.y, 0 }, ROTATE_XYZ);
    Matrix4_multiply(&turn, &aimed, view);
}

void Matrix4_getCameraMatrix(mat4_t *output) {
    if (!world_loaded) {
        Matrix4_identity(output);
        return;
    }
    mat4_t proj, view, inverse;
    size2_t windowSize = re.GetWindowSize();
    viewCamera_t *a = cl.viewDef.camerastate+1;
    viewCamera_t *b = cl.viewDef.camerastate+0;
    vec3_t origin = Vector3_lerp(&a->origin, &b->origin, cl.viewDef.lerpfrac);
    if (re.CameraUsesTerrainHeight() && !(cl.playerstate.rdflags & RDF_CAMERA_ABSOLUTE) && (a->origin.x != b->origin.x || a->origin.y != b->origin.y)) {
        /* Samples already include the camera's terrain base. Replace its linear interpolation with
         * the base at the rendered XY, leaving the authored offsets interpolated. */
        float const old_ground = re.GetCameraHeightAtPoint(a->origin.x, a->origin.y);
        float const new_ground = re.GetCameraHeightAtPoint(b->origin.x, b->origin.y);
        origin.z += re.GetCameraHeightAtPoint(origin.x, origin.y) - LerpNumber(old_ground, new_ground, cl.viewDef.lerpfrac);
    }
    cl.viewDef.target = origin;
    quaternion_t qa = Quaternion_fromEuler(&a->viewangles, ROTATE_ZYX);
    quaternion_t qb = Quaternion_fromEuler(&b->viewangles, ROTATE_ZYX);
    quaternion_t quat = Quaternion_slerp(&qa, &qb, cl.viewDef.lerpfrac);
    float distance = LerpNumber(a->distance, b->distance, cl.viewDef.lerpfrac);
    float fov = LerpNumber(a->fov, b->fov, cl.viewDef.lerpfrac);
    float viewport_width = cl.viewDef.viewport.w * windowSize.width;
    float viewport_height = cl.viewDef.viewport.h * windowSize.height;
    float aspect = viewport_height > 0.0f
        ? viewport_width / viewport_height
        : (float)windowSize.width / (float)windowSize.height;
    float znear = LerpNumber(a->znear, b->znear, cl.viewDef.lerpfrac);
    float zfar = LerpNumber(a->zfar, b->zfar, cl.viewDef.lerpfrac);
    
    Matrix4_perspective(&proj, fov, aspect, znear, zfar);
    Matrix4_fromViewQuat(&origin, &quat, distance, &view);
    Matrix4_inverse(&view, &inverse);
    cl.viewDef.camerastate[0].eye = (vec3_t){ inverse.v[12], inverse.v[13], inverse.v[14] };
    /* The game evaluates view offsets (camera shake) once per server frame, as Quake 2 does for kick angles;
     * the client only interpolates the two samples and re-aims, so it needs no game-specific waveform.
     * The samples arrive at the 10 Hz server tick, so this lerp is all the motion there is: nothing faster
     * than 5 Hz. That is the accepted cost of keeping the waveform in the game module. */
    vec3_t viewoffset = Vector3_lerp(&a->viewoffset, &b->viewoffset, cl.viewDef.lerpfrac);
    vec3_t eyeoffset = Vector3_lerp(&a->eyeoffset, &b->eyeoffset, cl.viewDef.lerpfrac);
    if (Vector3_lengthsq(&viewoffset) > 0.0f || Vector3_lengthsq(&eyeoffset) > 0.0f) {
        vec3_t target = Vector3_add(&origin, &viewoffset);
        vec3_t eye = Vector3_add(&cl.viewDef.camerastate[0].eye, &eyeoffset);
        vec3_t direction = Vector3_sub(&target, &eye);
        cl.viewDef.target = target;
        cl.viewDef.camerastate[0].eye = eye;
        Matrix4_lookAt(&view, &eye, &direction, &(vec3_t){0, 0, 1});
    } else if (distance > 0.0f && CL_GameCameraUsesWorldUp()) {
        /* Some game cameras orbit a target and require a world-up basis to keep low shots upright. Looking straight
         * down (angle of attack 270) leaves that basis no horizontal direction, and the eye's float noise picked
         * the facing, often turned 180 degrees (#957); there the orbit's own rotation already holds the facing. */
        vec3_t direction = Vector3_sub(&origin, &cl.viewDef.camerastate[0].eye);
        float const level = sqrtf(direction.x * direction.x + direction.y * direction.y);
        if (level > 1e-3f * distance) {
            Matrix4_lookAt(&view, &cl.viewDef.camerastate[0].eye, &direction, &(vec3_t){0, 0, 1});
        }
    }
    V_TurnCamera(a, b, &view);
    Matrix4_multiply(&proj, &view, output);
}

float LerpRotation(float a, float b, float t) {
    if (a == b) return a;
    float const two_pi = (float)(2.0 * M_PI);
    if (b < 0.0f) b += two_pi;
    float const apos = a + two_pi, aneg = a - two_pi;
    float const d0 = fabsf(a - b), dp = fabsf(apos - b), dn = fabsf(aneg - b);
    if (d0 < dp && d0 < dn) return a + (b - a) * t;
    if (dp < dn) return apos + (b - apos) * t;
    return aneg + (b - aneg) * t;
}

static vec3_t V_LerpOrigin(centity_t const *ent, float frac) {
    vec3_t const *p0 = &ent->prev.origin, *p1 = &ent->current.origin;
    if (p0->x == p1->x && p0->y == p1->y && p0->z == p1->z) return *p1;
    return (vec3_t){ p0->x + (p1->x - p0->x) * frac, p0->y + (p1->y - p0->y) * frac, p0->z + (p1->z - p0->z) * frac };
}

/* Where entityState_t.look_at is this frame: the place the named entity is drawn at, so that what points at it follows
 * smoothly between two snapshots, or the ground point itself. An entity the snapshot does not hold (its removal cleared
 * the model) is no target. */
static void V_ResolveLookAt(renderEntity_t *re, uint32_t look_at, float frac) {
    re->look_at_target = look_at;
    if (look_at & LOOK_AT_POINT) {
        re->look_at = LookAtPoint(look_at);
        return;
    }
    centity_t const *target = look_at && look_at < MAX_CLIENT_ENTITIES ? &cl.ents[look_at] : NULL;
    if (!target || !target->current.model) {
        re->look_at_target = 0;
        return;
    }
    vec3_t const at = V_LerpOrigin(target, frac);
    re->look_at = (vec2_t){ at.x, at.y };
}

/* Rebuild from both samples on cache hits too, so presentation offsets never accumulate or disappear. */
static void V_PositionEntity(renderEntity_t *re, centity_t const *ent, float frac) {
    re->origin = V_LerpOrigin(ent, frac);
    re->ground_origin = (vec2_t){ re->origin.x, re->origin.y };
    CL_GamePositionModel(&ent->current, &re->origin);
    if (ent->current.look_at) V_ResolveLookAt(re, ent->current.look_at, frac);
    re->angle = LerpRotation(ent->prev.angle, ent->current.angle, frac);
    float const s0 = ent->prev.scale, s1 = ent->current.scale;
    /* Entity scale defaults to one; an omitted replacement delta must not
     * collapse the rendered model and its collision shape to zero. */
    re->scale = cl_normalize_entity_scale(s0 == s1 ? s1 : s0 + (s1 - s0) * frac);
}

static void V_AddClientEntity(centity_t const *ent, bool debug_entities) {
    if (view_state.num_entities >= MAX_CLIENT_ENTITIES) return;
    renderEntity_t *re = &view_state.entities[view_state.num_entities++];
    memset(re, 0, sizeof(*re));
    V_PositionEntity(re, ent, cl.viewDef.lerpfrac);
    re->frame = ent->current.frame;
    re->owner = ent->current.player;
    re->oldframe = ent->prev.frame;
    re->health = ent->current.stats[ENT_HEALTH];
    re->effect_flags = ent->current.effect_flags;
    re->effect_model = CL_Model(ent->current.effect);
    re->model = CL_Model(ent->current.model);
    re->skin = CL_Pic(ent->current.image);
    re->name = CL_EntityName(ent->current.name);
    {
        uint32_t const encoded_color = (ent->current.effect_flags & EFX_TEAM_COLOR_MASK) >> EFX_TEAM_COLOR_SHIFT;
        re->team = encoded_color ? encoded_color - 1 : ent->current.player;
    }
    uint32_t const ef = ent->current.flags;
    uint32_t rf = ent->current.renderfx;
    if (ef & EF_GROUND_ANCHOR) rf |= RF_GROUND_ANCHOR;
    if (ef & EF_FOW_BLOCKER) rf |= RF_FOW_BLOCKER;
    if (ef & EF_FOW_REVEALER) rf |= RF_FOW_REVEALER;
    if (ef & EF_RING_ALOFT) rf |= RF_RING_ALOFT;
    if (ef & EF_QUEST_COMPLETE) rf |= RF_QUEST_COMPLETE;
    if (ef & EF_HOSTILE) rf |= RF_HOSTILE;
    if (ef & EF_NEUTRAL) rf |= RF_NEUTRAL;
    if (ef & EF_NOT_SELECTABLE) rf |= RF_NOT_SELECTABLE;
    if (ef & EF_BUILDING) rf |= RF_BUILDING;
    if (ef & EF_UNIT) rf |= RF_UNIT;
    if (ef & EF_ALLIED) rf |= RF_ALLIED;
    if (ef & EF_GROUND_CONFORM) rf |= RF_GROUND_CONFORM;
    if (ef & EF_GROUND_SURFACE) rf |= RF_GROUND_SURFACE;
    if (ef & EF_SELECTION_CIRCLE_ON_WATER) rf |= RF_SELECTION_CIRCLE_ON_WATER;
    if (ef & EF_MDX_EMISSION_PAUSED) rf |= RF_MDX_EMISSION_PAUSED;
    if (ef & EF_MDX_ANIMATION_PAUSED) rf |= RF_MDX_ANIMATION_PAUSED;
    if (ef & EF_FRAME_CLOCK) rf |= RF_FRAME_CLOCK;
    if (ef & EF_ADDITIVE) rf |= RF_ADDITIVE;
    if (ef & EF_NO_BOUNDARY_TINT) rf |= RF_NO_BOUNDARY_TINT;
    re->flags = rf;
    if (debug_entities && (ef & EF_MDX_EMISSION_PAUSED) && ent->current.number < MAX_CLIENT_ENTITIES) {
        int *last = &debug_paused_building_time[ent->current.number];
        if (!*last || cl.time < *last || cl.time - *last >= 1000) {
            *last = cl.time;
            fprintf(stderr, "CL_BUILD paused-render ent=%u model=%u time=%d frame=%u oldframe=%u lerp=%.3f flags=0x%08x\n",
                    (unsigned)ent->current.number, (unsigned)ent->current.model,
                    cl.time, re->frame, re->oldframe, cl.viewDef.lerpfrac, ef);
        }
    }
    re->radius = ent->current.radius;
    re->ground_offset = ent->current.ground_offset;
    re->ground_snapshot_z = ent->current.origin.z;
    re->ground_snapshot_valid = true;
    re->tint_valid = ent->tint_valid;
    re->tint = ent->tint_valid ? ent->tint : COLOR32_WHITE;
    re->fade_shadow = ef & EF_FADE_SHADOW;
    re->number = ent->current.number;
    re->pointed = CL_EntityAllowsWorldHover(&ent->current);
    re->hover_bar = ef & EF_HOVER_HEALTH;
    re->hover_value = ent->current.hover_value;
    if ((ef & EF_NAMED_ATTACHMENT) && ent->current.hover_value && ent->current.name) {
        re->attachment_entity = ent->current.hover_value - 1;
        re->attachment_name = CL_EntityName(ent->current.name);
    }
    re->generation = ent->presentation_generation;
    re->splat = CL_Pic(ent->current.splat & 0xffff);
    re->splatsize = ent->current.splat >> 16;
    re->shadow = CL_Pic(ent->current.shadow);
    uint32_t const sr = ent->current.shadow_rect;
    if (sr) {
        re->shadow_rect = MAKE(rect_t,
                               ShadowUnpackRectComponent((uint8_t)(sr & 0xff)),
                               ShadowUnpackRectComponent((uint8_t)((sr >> 8) & 0xff)),
                               ShadowUnpackRectComponent((uint8_t)((sr >> 16) & 0xff)),
                               ShadowUnpackRectComponent((uint8_t)((sr >> 24) & 0xff)));
    }

    if (CL_HasActiveIndicators()) CL_ApplyIndicator(re);
    re->voice = CL_EntityVoice(ent->current.number, SDL_GetTicks());

    if (ent->current.model2 > 0 && ent->current.model2 < MAX_MODELS) {
        if (view_state.num_entities >= MAX_CLIENT_ENTITIES) return;
        renderEntity_t *re2 = &view_state.entities[view_state.num_entities++];
        *re2 = *re;
        re2->model = CL_Model(ent->current.model2);
        re2->skin = 0; re2->frame = 0; re2->oldframe = 0; re2->scale = 1;
        re2->name = NULL; re2->number = 0; re2->health = 0; re2->look_at_target = 0; re2->voice = NULL;
        re2->indicator = (color32_t){ 0 };
        re2->flags &= ~RF_BUILDING;
        re2->flags |= RF_NO_SHADOW;
        if (ent->current.renderfx & RF_ATTACH_OVERHEAD) re2->origin.z += re2->radius * 2.5f;
    }
}

static int32_t cursor_decal_slot = -1;

static void V_ClearScene(void) {
    cursor_decal_slot = -1;
    cl.viewDef.cursor_area_radius = 0.0f;
    view_state.num_entities = 0;
    view_state.num_decals = 0;
    view_state.num_splat_rects = 0;
    cl.viewDef.num_entities = 0;
    cl.viewDef.num_marks = 0;
    cl.viewDef.num_decals = 0;
    cl.viewDef.num_splat_rects = 0;
    cl.viewDef.splat_before_entity = 0;
}

/* A cursor without pathing predicates is a structure built on another one (WC3's Haunted Gold Mine): the ground does
 * not matter, only the structure under the pointer. */
static bool CL_CursorNeedsParent(void) {
    return cl.cursorEntity && !EntityPathingPreviewPrevented(cl.cursorEntity->pathing_preview) &&
           !EntityPathingPreviewRequired(cl.cursorEntity->pathing_preview);
}

/* The structure under the pointer that the held one goes on, or NULL. 1.29.2 asks what the pointer is over, as a hover
 * does, not how near the ground point is (docs/games/warcraft-3/building-construction/placement-grid-preview.md). */
static entityState_t const *CL_PlacementParentIn(viewDef_t const *view, float x, float y) {
    uint32_t number = 0;
    if (!CL_CursorNeedsParent() || !re.TraceEntity(view, x, y, &number) || number >= MAX_CLIENT_ENTITIES) return NULL;
    entityState_t const *const state = &cl.ents[number].current;
    return CL_GameCursorFitsOn(state) ? state : NULL;
}

/* Where a click at (x, y) puts the held structure: on the structure it goes on, else on the ground there. */
bool CL_PlacementPoint(float x, float y, vec3_t *point) {
    entityState_t const *const parent = CL_PlacementParentIn(&cl.viewDef, x, y);
    if (!parent) return re.TraceLocation(&cl.viewDef, x, y, point);
    *point = parent->origin;
    return true;
}

static bool CL_CircleOverlapsSplatRect(entityState_t const *state, renderSplatRect_t const *rect) {
    float const x = MAX(rect->mins.x, MIN(rect->maxs.x, state->origin.x));
    float const y = MAX(rect->mins.y, MIN(rect->maxs.y, state->origin.y));
    float const dx = x - state->origin.x;
    float const dy = y - state->origin.y;
    return dx * dx + dy * dy < state->collision * state->collision;
}

static void CL_AddBuildingPlacementGrid(vec3_t const *origin, entityState_t const *parent) {
    uint32_t const width = cl.cursorEntity->pathing_width;
    uint32_t const height = cl.cursorEntity->pathing_height;
    uint32_t const preview = cl.cursorEntity->pathing_preview;
    uint8_t const prevented = EntityPathingPreviewPrevented(preview);
    uint8_t const required = EntityPathingPreviewRequired(preview);
    uint16_t const ignore_entity = EntityPathingPreviewIgnore(preview);
    float const cell_size = 32.0f;
    float const half_width = width * cell_size * 0.5f;
    float const half_height = height * cell_size * 0.5f;
    uint32_t const first_rect = view_state.num_splat_rects;
    uint32_t const remaining = MAX_RENDER_SPLAT_RECTS - first_rect;
    bool const needs_parent = CL_CursorNeedsParent();
    bool const all_blocked = needs_parent ? !parent : CL_GameBuildCursorBlocked(origin);
    color32_t const red = {255, 0, 0, 76}, green = {0, 255, 0, 76};

    if (!width || !height || height > remaining || width > remaining / height) return;

    FOR_LOOP(x, width) {
        FOR_LOOP(y, height) {
            renderSplatRect_t rect;
            vec2_t sample;
            uint8_t pathing = 0;
            bool blocked;

            rect.mins.x = origin->x - half_width + x * cell_size;
            rect.mins.y = origin->y - half_height + y * cell_size;
            rect.maxs.x = rect.mins.x + cell_size;
            rect.maxs.y = rect.mins.y + cell_size;
            sample = (vec2_t){
                (rect.mins.x + rect.maxs.x) * 0.5f,
                (rect.mins.y + rect.maxs.y) * 0.5f,
            };
            blocked = !CM_GetPathingFlagsAt(&sample, &pathing);
            if (!blocked) CL_GameModifyBuildPathing(&sample, &pathing);
            blocked = blocked || CL_GameBuildPathingBlocked(&sample, pathing, prevented, required);
            rect.color = all_blocked || (blocked && !needs_parent) ? red : green;
            view_state.splat_rects[view_state.num_splat_rects++] = rect;
        }
    }

    if (all_blocked || needs_parent) return;

    /* Only visit cells in the overlap. Published footprints include corners the old circle
     * missed. Use half-open bounds so an abutting edge never paints the next cell. */
    FOR_LOOP(i, cl.num_active) {
        uint32_t const number = cl.active_entities[i];
        entityState_t const *state;
        int32_t x0, y0, x1, y1;

        if (!number || number >= MAX_CLIENT_ENTITIES ||
            number == ignore_entity) {
            continue;
        }
        state = &cl.ents[number].current;
        bool const box = state->pathing_width && state->pathing_height;
        if ((!box && state->collision <= 0.0f) || (state->flags & EF_NOT_SELECTABLE)) continue;
        /* Units of the builder's own player step aside: 1.29.2 keeps the squares under them green, a paused one's too,
         * and turns those under another player's red (#2769). */
        if (!box && !(state->flags & EF_BUILDING) && state->player == cl.cursorEntity->player) continue;
        float const rx = box ? state->pathing_width * cell_size * 0.5f : state->collision;
        float const ry = box ? state->pathing_height * cell_size * 0.5f : state->collision;
        float const dx = state->origin.x - origin->x + half_width;
        float const dy = state->origin.y - origin->y + half_height;
        x0 = (int32_t)floorf((dx - rx) / cell_size);
        y0 = (int32_t)floorf((dy - ry) / cell_size);
        x1 = (int32_t)ceilf((dx + rx) / cell_size) - 1;
        y1 = (int32_t)ceilf((dy + ry) / cell_size) - 1;
        x0 = MAX(0, x0); y0 = MAX(0, y0);
        x1 = MIN((int32_t)width - 1, x1); y1 = MIN((int32_t)height - 1, y1);
        if (x0 > x1 || y0 > y1) continue;

        for (int32_t x = x0; x <= x1; x++) {
            for (int32_t y = y0; y <= y1; y++) {
                renderSplatRect_t *rect = &view_state.splat_rects[first_rect + (uint32_t)x * height + (uint32_t)y];
                if (box || CL_CircleOverlapsSplatRect(state, rect)) rect->color = red;
            }
        }
    }
}

static void CL_AddBuilding(void) {
    if (!cl.cursorEntity)
        return;
    if (view_state.num_entities >= MAX_CLIENT_ENTITIES)
        return;
    if (!cl.cursorEntity->model)  /* 0 = no model registered */
        return;

    vec2_t at;
    if (!CL_PlacementPointer(&at))
        return;

    renderEntity_t ent;
    memset(&ent, 0, sizeof(renderEntity_t));
    /* This frame's entities are not in cl.viewDef yet. */
    viewDef_t view = cl.viewDef;
    view.entities = view_state.entities;
    view.num_entities = view_state.num_entities;
    entityState_t const *const parent = CL_PlacementParentIn(&view, at.x, at.y);

    if (parent) {
        ent.origin = parent->origin;
    } else {
        if (!re.TraceLocation(&cl.viewDef, at.x, at.y, &ent.origin)) return;
        CL_GameSnapBuildCursor(&ent.origin, cl.cursorEntity->pathing_width, cl.cursorEntity->pathing_height);
    }
    ent.origin.z = CM_GetHeightAtPoint(ent.origin.x, ent.origin.y);
    ent.scale = cl.cursorEntity->scale;
    ent.angle = cl.cursorEntity->angle;
    {
        uint32_t const encoded_color =
            (cl.cursorEntity->effect_flags & EFX_TEAM_COLOR_MASK) >> EFX_TEAM_COLOR_SHIFT;
        ent.team = encoded_color ? encoded_color - 1u : cl.cursorEntity->player;
    }
    ent.frame = cl.cursorEntity->frame;
    ent.oldframe = cl.cursorEntity->frame;
    ent.model = CL_Model(cl.cursorEntity->model);
    if (ent.model && re.PrepareModelParts) re.PrepareModelParts(ent.model);
    ent.tint = MAKE(color32_t, 255, 255, 255, 255);
    /* 1.29.2 holds the ghost still: three shots over 1.1 s were alike. The Haunted Gold Mine's spirits flew here. */
    ent.flags = RF_MDX_EMISSION_PAUSED | RF_MDX_ANIMATION_PAUSED;

    CL_AddBuildingPlacementGrid(&ent.origin, parent);
    cl.viewDef.splat_before_entity = view_state.num_entities;
    view_state.entities[view_state.num_entities++] = ent;
}

/* Keep one reusable generic cursor decal in each scene, and refresh its
 * position at presentation rate even when gameplay simulation is paused. */
static void CL_AddCursorSplat(void) {
    renderDecal_t decal = { 0 };
    if (view_state.num_decals >= MAX_RENDER_DECALS) return;
    cursor_decal_slot = (int32_t)view_state.num_decals;
    V_AddDecal(&decal);
}

static void CL_RefreshCursorSplat(void) {
    texture_t const *const picture = CL_Pic(cl.cursor_splat.image);
    vec3_t point;
    renderDecal_t *decal;
    cl.viewDef.cursor_area_radius = 0.0f;
    if (cursor_decal_slot < 0 || (uint32_t)cursor_decal_slot >= view_state.num_decals) return;
    decal = &view_state.decals[cursor_decal_slot];
    decal->radius = 0.0f;
    if (!picture || !isfinite(cl.cursor_splat.radius) || cl.cursor_splat.radius <= 0.0f || CL_MouseOverGameplayUI() ||
        !re.TraceLocation(&cl.viewDef, mouse.origin.x, mouse.origin.y, &point)) return;

    decal->origin = (vec2_t){ point.x, point.y };
    decal->radius = cl.cursor_splat.radius;
    decal->texture = picture;
    decal->color = (color32_t){ 255, 255, 255, CURSOR_AREA_ALPHA };
    cl.viewDef.cursor_area_origin = decal->origin;
    cl.viewDef.cursor_area_radius = decal->radius;
}

/* What the other players show goes into the scene last, and anew every frame: they plan on while the game is paused,
 * when the rest of the scene stays as it was (V_AdvanceSceneTime). */
static void V_RefreshPeers(void) {
    view_state.num_entities = view_state.own_entities, view_state.num_decals = view_state.own_decals;
    CL_AddPeers();
    cl.viewDef.num_entities = view_state.num_entities, cl.viewDef.num_decals = view_state.num_decals;
    CL_MarkPeers(&cl.viewDef);
}

static void CL_UpdateMovingEntity(viewMovingEntity_t const *m, float frac) {
    centity_t const *ent = &cl.ents[m->entity_index];
    renderEntity_t *re = &view_state.entities[m->render_slot];
    /* R_AdvanceFrameClocks wrote last frame's drawn frame into both samples; without them again a clock doodad
     * stayed on the frame of the first render after each snapshot (#1317). */
    re->frame = ent->current.frame, re->oldframe = ent->prev.frame;
    V_PositionEntity(re, ent, frac);
    if (m->has_model2) {
        renderEntity_t *re2 = &view_state.entities[m->render_slot + 1];
        re2->origin = re->origin;
        re2->ground_origin = re->ground_origin;
        re2->angle = re->angle;
        if (ent->current.renderfx & RF_ATTACH_OVERHEAD) re2->origin.z += re2->radius * 2.5f;
    }
}

/* The sound an entity makes as long as it is there; false without one. With an event the sound is a single one, which
 * CL_EntityEvent plays. */
static bool CL_UpdateEntitySound(entityState_t const *state) {
    cstring_t const path = state->event ? "" : CL_SoundName(state->sound);
    if (!*path) return false;
    S_UpdateLoopingSound(state->number, path, state->flags & EF_SOUND_EVERYWHERE ? NULL : &state->origin2,
                         (255 - state->sound_damp) / 255.0f, DEFAULT_SOUND_PACKET_ATTENUATION,
                         state->flags & EF_SOUND_AMBIENT ? S_BUS_AMBIENT : S_BUS_EFFECTS);
    return true;
}

static void CL_AddEntities(void) {
    bool const debug_entities = V_EntityDebugEnabled();
    bool const has_indicators = CL_HasActiveIndicators();
    bool const can_reuse = !debug_entities && cl.entities_generation != 0 &&
        view_state.cached_generation == cl.entities_generation &&
        view_state.cached_num_active == cl.num_active;

    S_BeginLoopingSounds();
    if (can_reuse) {
        float const frac = cl.viewDef.lerpfrac;
        view_state.num_entities = view_state.base_num_entities;
        FOR_LOOP(i, view_state.num_sound_entities) CL_UpdateEntitySound(&cl.ents[view_state.sound_entities[i]].current);
        FOR_LOOP(i, view_state.num_moving) CL_UpdateMovingEntity(&view_state.moving[i], frac);
        if (has_indicators || view_state.had_indicators) {
            FOR_LOOP(i, view_state.base_num_entities) {
                renderEntity_t *re = &view_state.entities[i];
                re->indicator = (color32_t){ 0 };
                if (has_indicators) CL_ApplyIndicator(re);
            }
        }
        view_state.had_indicators = has_indicators;
    } else {
        view_state.num_moving = 0;
        view_state.num_sound_entities = 0;
        FOR_LOOP(i, cl.num_active) {
            uint32_t const ent_idx = cl.active_entities[i];
            centity_t *cent = &cl.ents[ent_idx];
            entityState_t const *state = &cent->current;
            if (CL_UpdateEntitySound(state))
                view_state.sound_entities[view_state.num_sound_entities++] = (uint16_t)ent_idx;
            int const slot_before = view_state.num_entities;
            V_AddClientEntity(cent, debug_entities);
            if (view_state.num_entities > slot_before && ((state->flags & EF_FRAME_CLOCK) ||
                cent->prev.origin.x != state->origin.x || cent->prev.origin.y != state->origin.y ||
                cent->prev.origin.z != state->origin.z || cent->prev.angle != state->angle ||
                cent->prev.scale != state->scale || state->look_at)) { /* a still tower aims at a moving target */
                view_state.moving[view_state.num_moving++] = (viewMovingEntity_t){
                    .entity_index = (uint16_t)ent_idx,
                    .render_slot = (uint16_t)slot_before,
                    .has_model2 = (view_state.num_entities - slot_before) > 1,
                };
            }
        }
        view_state.base_num_entities = view_state.num_entities;
        view_state.cached_generation = debug_entities ? 0 : cl.entities_generation;
        view_state.cached_num_active = cl.num_active;
        view_state.had_indicators = has_indicators;
    }
    S_EndLoopingSounds();
    
    CL_AddTEnts();
    
    CL_AddBuilding();
    CL_AddCursorSplat();
    view_state.own_entities = view_state.num_entities, view_state.own_decals = view_state.num_decals;

    cl.viewDef.num_entities = view_state.num_entities;
    cl.viewDef.entities = view_state.entities;
    cl.viewDef.num_decals = view_state.num_decals;
    cl.viewDef.decals = view_state.decals;
    cl.viewDef.num_splat_rects = view_state.num_splat_rects;
    cl.viewDef.splat_rects = view_state.splat_rects;
}

void CL_PrepRefresh(void) {
    if (!cl.precache_ready || !cl.layout[LAYER_LOADING]) return;
    if (!*cl.configstrings[CS_WORLD]) {
        world_loaded = false, CL_GroundMap(false);
        world_view_built = false;
        begin_sent = false;
        return;
    }

    bool const report_load = !cl.refresh_prepped;
    double const refresh_start = MAP_LOAD_NOW();
    double stage_start;
#ifdef DEBUG_MAP_LOAD
    if (report_load) CL_ResetModelLoadDebug();
#endif
    CL_LoadingStage(0.10f);

    if (!world_loaded) {
        if (!CM_IsMapLoaded(cl.configstrings[CS_WORLD])) {
            stage_start = MAP_LOAD_NOW();
            CM_LoadMap(cl.configstrings[CS_WORLD], CL_LoadingFrame);
            if (report_load)
                MAP_LOAD_LOG("map=%s phase=client-CM_LoadMap ms=%.3f\n",
                                 cl.configstrings[CS_WORLD], MAP_LOAD_NOW() - stage_start);
        }
        stage_start = MAP_LOAD_NOW();
        re.RegisterMap(cl.configstrings[CS_WORLD]);
        CL_GroundMap(true);
        if (report_load)
            MAP_LOAD_LOG("map=%s phase=client-register-map ms=%.3f\n",
                             cl.configstrings[CS_WORLD], MAP_LOAD_NOW() - stage_start);
        world_loaded = true;
    }
    CL_LoadingStage(0.40f);

    bool register_sounds = !cl.refresh_prepped;
    if (register_sounds) S_BeginRegistration();


    uint32_t registered_models = 0;
    stage_start = MAP_LOAD_NOW();
    for (uint32_t i = 1; i < MAX_MODELS; i++) {
        if (!*cl.configstrings[CS_MODELS + i]) continue;
        registered_models++;
        CL_RegisterConfigString(CS_MODELS + i);
    }
    CL_RegisterConfigString(CS_ORDER_MARKER);
    if (report_load) CL_RegisterConfigString(CS_MINIMAP);
    CL_FlushAsyncAssets();
    if (report_load)
        MAP_LOAD_LOG("map=%s phase=client-refresh-models count=%u ms=%.3f\n",
                         cl.configstrings[CS_WORLD], registered_models, MAP_LOAD_NOW() - stage_start);
#ifdef DEBUG_MAP_LOAD
    if (report_load) CL_ReportModelLoadDebug("client-refresh-model-detail", cl.configstrings[CS_WORLD]);
#endif
    CL_LoadingStage(0.60f);

    uint32_t registered_images = 0;
    stage_start = MAP_LOAD_NOW();
    for (uint32_t i = 1; i < MAX_IMAGES; i++) {
        if (!*cl.configstrings[CS_IMAGES + i]) continue;
        registered_images++;
        CL_RegisterConfigString(CS_IMAGES + i);
    }
    CL_FlushAsyncAssets();
    if (report_load)
        MAP_LOAD_LOG("map=%s phase=client-refresh-images count=%u ms=%.3f\n",
                         cl.configstrings[CS_WORLD], registered_images, MAP_LOAD_NOW() - stage_start);
    CL_LoadingStage(0.75f);

    uint32_t registered_sounds = 0;
    stage_start = MAP_LOAD_NOW();
    if (register_sounds) {
        for (uint32_t i = 1; i < MAX_SOUNDS; i++)
            if (*cl.configstrings[CS_SOUNDS + i]) {
                registered_sounds++;
                S_RegisterSound(cl.configstrings[CS_SOUNDS + i]);
            }
    }
    if (report_load)
        MAP_LOAD_LOG("map=%s phase=client-refresh-sounds count=%u ms=%.3f\n",
                         cl.configstrings[CS_WORLD], registered_sounds, MAP_LOAD_NOW() - stage_start);
    CL_LoadingStage(0.87f);

    uint32_t registered_fonts = 0;
    stage_start = MAP_LOAD_NOW();
    for (uint32_t i = 1; i < MAX_FONTSTYLES; i++) {
        if (!*cl.configstrings[CS_FONTS + i]) continue;
        registered_fonts++;
        CL_RegisterConfigString(CS_FONTS + i);
    }
    if (report_load)
        MAP_LOAD_LOG("map=%s phase=client-refresh-fonts count=%u ms=%.3f\n",
                         cl.configstrings[CS_WORLD], registered_fonts, MAP_LOAD_NOW() - stage_start);
    CL_LoadingStage(0.94f);

    CL_LoadingStage(0.98f);

    if (world_loaded && !cl.refresh_prepped) {
        stage_start = MAP_LOAD_NOW();
        S_EndRegistration();
        if (report_load)
            MAP_LOAD_LOG("map=%s phase=client-sound-finalize ms=%.3f\n",
                             cl.configstrings[CS_WORLD], MAP_LOAD_NOW() - stage_start);
        cl.refresh_prepped = true;
    }
    if (cl.refresh_prepped) CL_LoadingStage(1.0f);
    if (world_loaded && !begin_sent && !cl.loading_waiting) {
        if (Cvar_Integer("cl_loading_wait", 0) && cls.state == ca_connected) {
            cl.loading_waiting = true;
            cl.loading_ready_time = SDL_GetTicks();
            /* The plaque freezes ordinary refreshes; publish the ready label now. */
            SCR_UpdateLoadingPlaque();
            fprintf(stderr, "Loading: ready, waiting for acknowledgement\n");
        } else {
            CL_SendBegin();
            begin_sent = true;
            begin_sent_time = SDL_GetTicks();
        }
    }
    if (report_load) {
        MAP_LOAD_LOG("map=%s phase=client-refresh-total ms=%.3f\n",
                         cl.configstrings[CS_WORLD], MAP_LOAD_NOW() - refresh_start);
        if (client_map_load_debug_start > 0.0)
            MAP_LOAD_LOG("map=%s phase=client-load-cycle ms=%.3f\n",
                             cl.configstrings[CS_WORLD], MAP_LOAD_NOW() - client_map_load_debug_start);
    }
#ifndef DEBUG_MAP_LOAD
    (void)stage_start;
    (void)refresh_start;
#endif
}

/* The HUD's clock over one frame: `hud` is where it stood, `msec` the real time since. With the scene it moves as
 * `time` does; while a pause holds the scene it goes on in real time, as 1.29.2 keeps the portrait, the minimap's
 * signals and camps and the autocast border moving under a script dialog and the game menu (#2108). They all read the
 * scene's clock and froze with it, so a signal stayed on the minimap for as long as the dialog was open. */
static void V_AdvanceHudClock(viewDef_t *view, uint32_t hud, uint32_t msec, bool paused) {
    view->hud_step = paused ? msec : 0;
    if (paused) view->hud_ahead = hud + msec - view->time;
}

void V_RenderView(void) {
    static uint32_t lastTime = 0, last_real = 0;
    uint32_t const real = CL_RealTime(), real_step = last_real ? real - last_real : 0;
    bool const paused = Cvar_Integer("paused", 0);
    bool rebuild;
    last_real = real;
    cl.viewDef.weather_effects = cl.weather_effects;
    cl.viewDef.num_weather_effects = cl.num_weather_effects;
    cl.viewDef.fow_width = cl.fow.width;
    cl.viewDef.fow_height = cl.fow.height;
    cl.viewDef.fow_data = cl.fow.texture;
    cl.viewDef.fow_generation = cl.fow.generation;
    cl.viewDef.terrain_mask = cl.terrain_mask;
    if (!world_loaded || cls.state != ca_active) {
        vec3_t target = { 0, 0, 90 };
        uint32_t const elapsed = lastTime && cl.time >= lastTime ? cl.time - lastTime : 0;

        world_view_built = false;

        cl.viewDef.target = target;
        cl.viewDef.viewport = (rect_t) { 0, 0, 1, 1 };
        cl.viewDef.scissor = (rect_t) { 0, 0, 1, 1 };
        cl.viewDef.time = cl.time;
        cl.viewDef.deltaTime = elapsed;
        cl.viewDef.hud_ahead = cl.viewDef.hud_step = 0;
        cl.viewDef.rdflags = RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_NOFOG;
        cl.viewDef.player = cl.playerstate.number;
        cl.viewDef.game_variant = cl.playerstate.stats[UI_PLAYERSTAT_GAME_VARIANT];
        cl.viewDef.hover_entity = cl.hover_entity;

        V_ClearScene();
        Matrix4_getPreviewCameraMatrix(&target, &cl.viewDef.viewProjectionMatrix);
        Matrix4_getPreviewLightMatrix(&lightAngles, &target, VIEW_SHADOW_SIZE, &cl.viewDef.lightMatrix);
        Matrix4_identity(&cl.viewDef.textureMatrix);
        V_UpdateEnvironmentLighting(&cl.viewDef, false);

        re.RenderFrame(&cl.viewDef);
        lastTime = cl.time;
        return;
    }

    /* Scale real elapsed time within the current snapshot tick onto game time [0, FRAMETIME] so Normal (125 ms)
     * and Slow (167 ms) ticks never overshoot the next servertime and rewind viewDef.time, which wiped ribbon trails
     * and underflowed particle ages on every server tick (#2763). */
    float lerp = 0.0f;
    uint32_t scene_time = cl.time;
    if (cl.frame.valid) {
        uint32_t const tick_msec = Com_ParseTickMsec(cl.configstrings[CS_TICK_MSEC]);
        uint32_t const elapsed_frame = cl.time >= (uint32_t)cl.frame.servertime
            ? cl.time - (uint32_t)cl.frame.servertime : 0u;
        lerp = MIN(1.0f, (float)elapsed_frame / (float)tick_msec);
        scene_time = (uint32_t)cl.frame.servertime + (uint32_t)(lerp * (float)FRAMETIME);
    }
    uint32_t const hud = cl.viewDef.time + cl.viewDef.hud_ahead;
    rebuild = V_AdvanceSceneTime(&cl.viewDef, scene_time, &lastTime, paused);
    V_AdvanceHudClock(&cl.viewDef, hud, real_step, paused);
    /* A map that pauses before the first active frame (e.g. a startup dialog calling
     * PauseGameOn) reaches ca_active with no world viewDef built yet. Build the
     * initial scene once while keeping deltaTime at zero. */
    if (!world_view_built)
        rebuild = true;
    /* Local presentation state can change while simulation snapshots are paused. */
    cl.viewDef.game_variant = cl.playerstate.stats[UI_PLAYERSTAT_GAME_VARIANT];
    if (rebuild) {
        world_view_built = true;
        cl.viewDef.lerpfrac = lerp;
        /* Project into the same band as the view blend. The rounded window fractions shifted the target up. */
        cl.viewDef.viewport = (rect_t){ 0, 1.0f - UI_VIEW_BLEND_BOTTOM / UI_BASE_HEIGHT, 1,
                                        (UI_VIEW_BLEND_BOTTOM - UI_VIEW_BLEND_TOP) / UI_BASE_HEIGHT };
        /* The world still fills the whole window with that framing, so a window wider than the HUD root shows the
         * map beside the console; SCR_DrawWorldMask keeps the HUD root's own bands black. */
        cl.viewDef.scissor = (rect_t) { 0, 0, 1, 1 };
        cl.viewDef.rdflags = cl.playerstate.rdflags | RDF_FILL_SCISSOR | CL_ReplayViewFlags(); /* full vision: no fog */
        if (cl.playerstate.client_ui_state == CLIENT_UI_CINEMATIC) cl.viewDef.rdflags |= RDF_CINEMATIC;
        cl.viewDef.player = cl.playerstate.number;
        cl.viewDef.hover_entity = cl.hover_entity;
    
        {
            float yaw_rad = (float)DEG2RAD(cl.playerstate.viewangles.z);
            vec2_t listener_origin = { cl.playerstate.vieworigin.x, cl.playerstate.vieworigin.y };
            vec2_t listener_right = { cosf(yaw_rad), sinf(yaw_rad) };
            S_SetListener(&listener_origin, &listener_right);
            S_SetEnvironment(Cvar_Integer("s_environment", 1) ? cl.configstrings[CS_SOUND_ENVIRONMENT] : NULL);
        }
        Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);
        Matrix4_getLightMatrix(&lightAngles, VIEW_SHADOW_SIZE, &cl.viewDef.lightMatrix);

        V_ClearScene();
        CL_AddEntities();
        CL_FadeOccluders(view_state.entities, view_state.num_entities, &cl.viewDef.camerastate[0].eye);
    }

    V_RefreshPeers();
    CL_RefreshCursorSplat();
    V_UpdateEnvironmentLighting(&cl.viewDef, true);
    SCR_SetupViewBlend(&cl.viewDef, &cl.playerstate, cl.pics);
    re.RenderFrame(&cl.viewDef);
    CL_DrawTEnts();
    
//    re.DrawPic(tex1, 0, 0);
//    re.DrawPic(tex2, 512, 0);

    if (cl.selection.in_progress) {
        re.DrawSelectionRect(&cl.selection.rect, (color32_t){0,255,0,255});
    }
}

void V_AddEntity(renderEntity_t *ent) {
    if (view_state.num_entities >= MAX_CLIENT_ENTITIES) {
        return;
    }
    view_state.entities[view_state.num_entities++] = *ent;
}

bool V_FindEntity(uint32_t number, renderEntity_t *out) {
    if (!number || !out) return false;
    FOR_LOOP(i, view_state.num_entities) {
        if (view_state.entities[i].number != number) continue;
        *out = view_state.entities[i];
        return true;
    }
    return false;
}

void V_AddDecal(renderDecal_t *decal) {
    if (view_state.num_decals >= MAX_RENDER_DECALS) {
        return;
    }
    view_state.decals[view_state.num_decals++] = *decal;
}

void V_Shutdown(void) {
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(client_cursor, clearing_scene_disables_cursor_area) {
    float const old_radius = cl.viewDef.cursor_area_radius;
    int32_t const old_slot = cursor_decal_slot;
    int const old_entities = view_state.num_entities;
    int const old_decals = view_state.num_decals;
    int const old_rects = view_state.num_splat_rects;
    uint32_t const old_view_entities = cl.viewDef.num_entities;
    uint32_t const old_view_decals = cl.viewDef.num_decals;
    uint32_t const old_view_rects = cl.viewDef.num_splat_rects;
    cl.viewDef.cursor_area_radius = 150.0f;
    cursor_decal_slot = 7;
    V_ClearScene();
    T_FEQ(cl.viewDef.cursor_area_radius, 0.0f, 0.0001f);
    T_EQ(cursor_decal_slot, -1);
    cursor_decal_slot = old_slot;
    cl.viewDef.cursor_area_radius = old_radius;
    view_state.num_entities = old_entities;
    view_state.num_decals = old_decals;
    view_state.num_splat_rects = old_rects;
    cl.viewDef.num_entities = old_view_entities;
    cl.viewDef.num_decals = old_view_decals;
    cl.viewDef.num_splat_rects = old_view_rects;
}
/* After begin, a multiplayer start held by the server shows "WAITING FOR OTHER PLAYERS"; a quick single-player
 * start never does. */
TEST(client_loading, waiting_text_appears_only_when_the_first_snapshot_is_late) {
    int old_state = cls.state;
    bool old_waiting = cl.loading_waiting, old_begin = begin_sent;
    uint32_t old_time = begin_sent_time;
    cls.state = ca_connected; cl.loading_waiting = false;
    begin_sent = false;
    T_ASSERT(!CL_LoadingShowsAlternateText(5000));
    begin_sent = true; begin_sent_time = 1000;
    T_ASSERT(!CL_LoadingShowsAlternateText(1200));
    T_ASSERT(CL_LoadingShowsAlternateText(1600));
    cls.state = ca_active;
    T_ASSERT(!CL_LoadingShowsAlternateText(1600));
    cls.state = ca_connected; begin_sent = false; cl.loading_waiting = true;
    T_ASSERT(CL_LoadingShowsAlternateText(0)); /* the press-a-key prompt */
    cls.state = old_state; cl.loading_waiting = old_waiting; begin_sent = old_begin; begin_sent_time = old_time;
}

TEST(client_loading, acknowledgement_rejects_stale_input_and_sends_begin_once) {
    sizeBuf_t old_message = cls.netchan.message;
    int old_state = cls.state;
    bool old_waiting = cl.loading_waiting, old_prepped = cl.refresh_prepped, old_begin = begin_sent;
    uint32_t old_ready = cl.loading_ready_time;
    uint8_t bytes[128];
    SZ_Init(&cls.netchan.message, bytes, sizeof(bytes));
    cls.state = ca_connected;
    cl.loading_waiting = true; cl.refresh_prepped = true; cl.loading_ready_time = 100;
    T_ASSERT(!CL_ContinueLoading(99)); T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(CL_ContinueLoading(100)); T_ASSERT(!cl.loading_waiting); T_ASSERT(begin_sent);
    uint32_t count = cls.netchan.message.cursize;
    T_ASSERT(count > 0);
    T_ASSERT(!CL_ContinueLoading(101)); T_EQ(cls.netchan.message.cursize, count);
    cl.loading_waiting = true; cl.refresh_prepped = false;
    T_ASSERT(!CL_ContinueLoading(102));
    cl.loading_waiting = old_waiting; cl.refresh_prepped = old_prepped;
    cl.loading_ready_time = old_ready; begin_sent = old_begin;
    cls.state = old_state; cls.netchan.message = old_message;
}

static size2_t v_test_window(void) { return (size2_t){ 1024, 768 }; }
static bool v_test_terrain(void) { return true; }
static bool v_test_absolute(void) { return false; }
static float v_test_exact(float x, float y) { (void)y; return x; }
static float v_test_blurred(float x, float y) { (void)x; (void)y; return 50.0f; }

#include "../tests/test_client_footprint.inc"
#include "../tests/test_client_build_grid.inc"

TEST(client_entities, effect_model_over_255_is_independent_of_model2_and_bounded) {
    model_t model = { 0 }, effect = { 0 }, attachment = { 0 };
    centity_t cent = { .prev = { .number = 7, .model = 1 },
        .current = { .number = 7, .model = 1, .model2 = 3,
                     .effect = 387, .effect_flags = EFX_MODEL } };
    model_t *saved_primary = cl.models[1], *saved_effect = cl.models[387];
    model_t *saved_attachment = cl.models[3];
    viewDef_t saved_view = cl.viewDef;
    int const saved_count = view_state.num_entities;
    renderEntity_t saved_first = { 0 }, saved_second = { 0 };
    if (saved_count > 0) saved_first = view_state.entities[0];
    if (saved_count > 1) saved_second = view_state.entities[1];
    cl.models[1] = &model;
    cl.models[3] = &attachment;
    cl.models[387] = &effect;
    cl.viewDef.lerpfrac = 0.5f;
    view_state.num_entities = 0;
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 2);
    T_ASSERT(view_state.entities[0].model == &model);
    T_ASSERT(view_state.entities[0].effect_model == &effect);
    T_ASSERT(view_state.entities[1].model == &attachment);
    cent.current.effect = UINT16_MAX;
    cent.current.model = UINT16_MAX;
    cent.current.model2 = UINT16_MAX;
    view_state.num_entities = 0;
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 1);
    T_NULL(view_state.entities[0].effect_model);
    T_NULL(view_state.entities[0].model);
    if (saved_count > 0) view_state.entities[0] = saved_first;
    if (saved_count > 1) view_state.entities[1] = saved_second;
    view_state.num_entities = saved_count;
    cl.models[1] = saved_primary;
    cl.models[3] = saved_attachment;
    cl.models[387] = saved_effect;
    cl.viewDef = saved_view;
}

/* Tower 7 stands still and points at unit 8 (#2900). Its head follows the unit's drawn place in every frame between two
 * snapshots, also on the frames that reuse the scene; a target outside the snapshot is no target; a ground point needs
 * no unit. */
TEST(client_entities, look_at_follows_the_target_between_snapshots) {
    model_t model = { 0 };
    viewDef_t const saved_view = cl.viewDef;
    static renderEntity_t saved_entities[2];
    centity_t const saved_tower = cl.ents[7], saved_foe = cl.ents[8];
    model_t *saved_model = cl.models[1];
    entityState_t *const saved_cursor = cl.cursorEntity;
    uint32_t const saved_active[] = { cl.num_active, cl.active_entities[0], cl.active_entities[1] };
    uint32_t const saved_generation = cl.entities_generation, saved_image = cl.cursor_splat.image;
    vec2_t const spot = { -640.0f, 1282.0f };
    int const saved_count = view_state.num_entities;
    memcpy(saved_entities, view_state.entities, sizeof(saved_entities));
    cl.models[1] = &model, cl.cursorEntity = NULL, cl.cursor_splat.image = 0;
    cl.ents[7] = (centity_t){ .current = { .number = 7, .model = 1, .look_at = 8 }, .prev = { .number = 7, .model = 1 } };
    cl.ents[8] = (centity_t){ .current = { .number = 8, .model = 1, .origin = { 300, 40, 0 } },
                              .prev = { .number = 8, .model = 1, .origin = { 100, 80, 0 } } };
    cl.active_entities[0] = 7, cl.active_entities[1] = 8, cl.num_active = 2;
    cl.entities_generation = saved_generation + 1 ? saved_generation + 1 : 1;
    FOR_LOOP(i, 5) {
        float const frac = 0.25f * i;
        cl.viewDef.lerpfrac = frac;
        view_state.num_entities = 0;
        CL_AddEntities();
        T_EQ(view_state.entities[0].look_at_target, 8u);
        T_FEQ(view_state.entities[0].look_at.x, 100.0f + 200.0f * frac, 0.001f);
        T_FEQ(view_state.entities[0].look_at.y, 80.0f - 40.0f * frac, 0.001f);
        T_EQ(view_state.entities[1].look_at_target, 0u);
    }
    cl.ents[8].current = cl.ents[8].prev = (entityState_t){ 0 }; /* removed from the snapshot, as CL_ClearEntity does */
    cl.num_active = 1;
    if (++cl.entities_generation == 0) cl.entities_generation = 1;
    view_state.num_entities = 0;
    CL_AddEntities();
    T_EQ(view_state.entities[0].look_at_target, 0u);
    cl.ents[7].current.look_at = LookAtPackPoint(&spot);
    if (++cl.entities_generation == 0) cl.entities_generation = 1;
    view_state.num_entities = 0;
    CL_AddEntities();
    T_EQ(view_state.entities[0].look_at_target, cl.ents[7].current.look_at);
    T_FEQ(view_state.entities[0].look_at.x, spot.x, 0.001f);
    T_FEQ(view_state.entities[0].look_at.y, spot.y, 0.001f);
    cl.ents[7] = saved_tower, cl.ents[8] = saved_foe;
    cl.models[1] = saved_model, cl.cursorEntity = saved_cursor, cl.cursor_splat.image = saved_image;
    cl.num_active = saved_active[0], cl.active_entities[0] = saved_active[1], cl.active_entities[1] = saved_active[2];
    cl.entities_generation = saved_generation, cl.viewDef = saved_view;
    memcpy(view_state.entities, saved_entities, sizeof(saved_entities));
    view_state.num_entities = saved_count, view_state.num_moving = 0, view_state.cached_generation = 0;
}

TEST(client_entities, omitted_scale_defaults_to_one_in_render_path) {
    model_t model = { 0 };
    centity_t cent = { .prev = { .number = 7, .model = 1 }, .current = { .number = 7, .model = 1 } };
    viewDef_t saved_view = cl.viewDef;
    renderEntity_t saved_entity;
    model_t *saved_model = cl.models[1];
    int const saved_count = view_state.num_entities;
    bool const had_entity = saved_count > 0;

    if (had_entity) saved_entity = view_state.entities[0];
    cl.models[1] = &model;
    cl.viewDef.lerpfrac = 0.5f;
    view_state.num_entities = 0;
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 1);
    T_FEQ(view_state.entities[0].scale, 1.0f, 0.0001f);

    cent.prev.scale = cent.current.scale = -1.0f;
    view_state.num_entities = 0;
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 1);
    T_FEQ(view_state.entities[0].scale, 1.0f, 0.0001f);

    cent.prev.scale = cent.current.scale = 1.25f;
    view_state.num_entities = 0;
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 1);
    T_FEQ(view_state.entities[0].scale, 1.25f, 0.0001f);

    if (had_entity) view_state.entities[0] = saved_entity;
    view_state.num_entities = saved_count;
    cl.models[1] = saved_model;
    cl.viewDef = saved_view;
}

/* The debug mode is refreshed for each scene build but never queried while
 * converting individual entities. This retains console toggling and keeps a
 * linear cvar-name lookup out of the per-entity hot path. */
TEST(client_entities, debug_mode_samples_once_per_batch_and_tracks_runtime_toggle) {
    cstring_t const previous = Cvar_String("cl_debug_entities", "0");
    size_t const previous_len = strlen(previous) + 1;
    char *saved = malloc(previous_len);
    centity_t cent = { .prev = { .number = 7 }, .current = { .number = 7 } };
    int const previous_count = view_state.num_entities;
    uint32_t const previous_active = cl.num_active;
    uint32_t const previous_image = cl.cursor_splat.image;
    int const previous_decals = view_state.num_decals;
    int const previous_splats = view_state.num_splat_rects;
    entityState_t *const previous_cursor = cl.cursorEntity;
    viewDef_t const previous_view = cl.viewDef;
    renderEntity_t previous_entities[8];

    memcpy(previous_entities, view_state.entities, sizeof(previous_entities));
    T_NOT_NULL(saved);
    if (!saved) return;
    memcpy(saved, previous, previous_len);
    /* The batch test uses no active entities or placement cursor. */
    cl.num_active = 0;
    cl.cursorEntity = NULL;
    cl.cursor_splat.image = 0;
    test_entity_debug_cvar_samples = 0;
    Cvar_Set("cl_debug_entities", "0");
    CL_AddEntities();
    T_EQ(test_entity_debug_cvar_samples, 1u);
    T_ASSERT(!test_last_entity_debug_enabled);

    Cvar_Set("cl_debug_entities", "1");
    CL_AddEntities();
    T_EQ(test_entity_debug_cvar_samples, 2u);
    T_ASSERT(test_last_entity_debug_enabled);

    /* One render converter may process many entities without re-reading the
     * CVar. The switch is passed in, not looked up from within the loop. */
    view_state.num_entities = 0;
    FOR_LOOP(i, 8) V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 8);
    T_EQ(test_entity_debug_cvar_samples, 2u);

    Cvar_Set("cl_debug_entities", "0");
    CL_AddEntities();
    T_EQ(test_entity_debug_cvar_samples, 3u);
    T_ASSERT(!test_last_entity_debug_enabled);

    cl.num_active = previous_active;
    cl.cursorEntity = previous_cursor;
    cl.cursor_splat.image = previous_image;
    view_state.num_entities = previous_count;
    memcpy(view_state.entities, previous_entities, sizeof(previous_entities));
    view_state.num_decals = previous_decals;
    view_state.num_splat_rects = previous_splats;
    cl.viewDef = previous_view;
    Cvar_Set("cl_debug_entities", saved);
    free(saved);
}

/* Recover camera Z from the actual projection with a zero-angle, zero-distance test camera. */
static float v_test_camera_z(void) {
    mat4_t inv;
    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);
    Matrix4_inverse(&cl.viewDef.viewProjectionMatrix, &inv);
    return Matrix4_multiply_vector3(&inv, &(vec3_t){ 0, 0, -1 }).z + 1.0f;
}

#include "cl_camera_height_test.inc"

/* Local angles turn the camera where it stands: what was in the middle goes down when it looks up, and to the right when
 * it looks left. 359 to 1 is two degrees, not a whole turn. */
TEST(client_camera, local_angles_turn_the_camera_about_its_eye) {
    viewDef_t saved = cl.viewDef;
    refExport_t api = re;
    bool loaded = world_loaded;
    vec3_t const target = { 100, 200, 300 };
    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    world_loaded = true;
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1] = (viewCamera_t){
        .origin = target, .viewangles = { -35, 0, 25 }, .distance = 1650, .fov = 60, .znear = 1, .zfar = 5000
    };
    cl.viewDef.lerpfrac = 0.5f;
    mat4_t m;
    Matrix4_getCameraMatrix(&m);
    vec3_t const eye = cl.viewDef.camerastate[0].eye, plain = Matrix4_multiply_vector3(&m, &target);
    T_FEQ(plain.x, 0.0f, 0.001f);
    T_FEQ(plain.y, 0.0f, 0.001f);

    cl.viewDef.camerastate[1].viewlocal.x = 5, cl.viewDef.camerastate[0].viewlocal.x = 15;
    Matrix4_getCameraMatrix(&m);
    vec3_t const up = Matrix4_multiply_vector3(&m, &target);
    T_FEQ(up.x, 0.0f, 0.001f);
    T_FEQ(up.y, -tanf(DEG2RAD(10)) / tanf(DEG2RAD(30)), 0.001f);
    T_FEQ(Vector3_distance(&eye, &cl.viewDef.camerastate[0].eye), 0.0f, 0.001f);

    cl.viewDef.camerastate[0].viewlocal = cl.viewDef.camerastate[1].viewlocal = (vec3_t){ 0, 10, 0 };
    Matrix4_getCameraMatrix(&m);
    vec3_t const left = Matrix4_multiply_vector3(&m, &target);
    T_ASSERT(left.x > 0.05f);
    T_FEQ(left.y, 0.0f, 0.001f);

    cl.viewDef.camerastate[1].viewlocal = (vec3_t){ 359, 0, 0 }, cl.viewDef.camerastate[0].viewlocal = (vec3_t){ 1, 0, 0 };
    Matrix4_getCameraMatrix(&m);
    T_FEQ(Matrix4_multiply_vector3(&m, &target).y, 0.0f, 0.001f);
    cl.viewDef = saved; re = api; world_loaded = loaded;
}

/* View offsets are server samples: the client lerps them and moves the target and eye, nothing more. */
TEST(client_camera, server_view_offsets_interpolate_onto_target_and_eye) {
    viewDef_t saved = cl.viewDef;
    refExport_t api = re;
    bool loaded = world_loaded;
    vec3_t steady_eye;
    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    world_loaded = true;
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };
    cl.viewDef.camerastate[1] = (viewCamera_t){
        .origin = { 100, 200, 300 }, .viewangles = { -35, 0, 25 },
        .distance = 1650, .fov = 60, .znear = 1, .zfar = 5000
    };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1];
    cl.viewDef.lerpfrac = 0.5f;
    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);
    steady_eye = cl.viewDef.camerastate[0].eye;

    cl.viewDef.camerastate[1].viewoffset = (vec3_t){ 0, 0, 10 };
    cl.viewDef.camerastate[0].viewoffset = (vec3_t){ 0, 0, 30 };
    cl.viewDef.camerastate[0].eyeoffset = (vec3_t){ 8, -4, 0 };
    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);

    T_FEQ(cl.viewDef.target.x, 100.0f, 0.001f);
    T_FEQ(cl.viewDef.target.y, 200.0f, 0.001f);
    T_FEQ(cl.viewDef.target.z, 320.0f, 0.001f);
    T_FEQ(cl.viewDef.camerastate[0].eye.x, steady_eye.x + 4.0f, 0.01f);
    T_FEQ(cl.viewDef.camerastate[0].eye.y, steady_eye.y - 2.0f, 0.01f);
    T_FEQ(cl.viewDef.camerastate[0].eye.z, steady_eye.z, 0.01f);
    cl.viewDef = saved; re = api; world_loaded = loaded;
}

/* Sky and particles consume the same interpolated eye used to build the final view. */
TEST(client_camera, rendered_eye_tracks_orbit_distance) {
    viewDef_t saved = cl.viewDef;
    refExport_t api = re;
    bool loaded = world_loaded;
    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    world_loaded = true;
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };
    cl.viewDef.camerastate[1] = (viewCamera_t){
        .origin = { 100, 200, 300 }, .viewangles = { -35, 0, 25 },
        .distance = 1650, .fov = 60, .znear = 1, .zfar = 5000
    };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1];
    cl.viewDef.lerpfrac = 0.5f;

    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);

    T_FEQ(Vector3_distance(&cl.viewDef.target, &cl.viewDef.camerastate[0].eye), 1650.0f, 0.01f);
    cl.viewDef = saved; re = api; world_loaded = loaded;
}

/* Where 500 units north and east of the target land on screen (NDC) for the game's `angles` at 2600. */
static void v_test_facing(vec3_t angles, vec3_t *north, vec3_t *east) {
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };
    cl.viewDef.camerastate[1] = (viewCamera_t){
        .viewangles = angles, .distance = 2600, .fov = 60, .znear = 100, .zfar = 6000
    };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1];
    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);
    *north = Matrix4_multiply_vector3(&cl.viewDef.viewProjectionMatrix, &(vec3_t){ 0, 500, 0 });
    *east = Matrix4_multiply_vector3(&cl.viewDef.viewProjectionMatrix, &(vec3_t){ 500, 0, 0 });
}

/* 1.29.2 at angle of attack 270 looks straight down with the rotation's facing up: rotation 90, north (#957, probe
 * tg1). The game sends pitch -90 - AoA and yaw 450 - rotation; looking along the world's up left the world-up basis
 * without a direction, and float noise turned the view 180 degrees. */
TEST(client_camera, straight_down_keeps_the_rotation_facing_up) {
    viewDef_t saved = cl.viewDef;
    refExport_t api = re;
    bool loaded = world_loaded;
    vec3_t const views[] = { { -90 - 300, 0, 450 - 90 }, { -90 - 270, 0, 450 - 90 }, { 0, 0, 0 }, { 0, 0, 90 } };
    vec3_t north, east;

    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    world_loaded = true;
    FOR_LOOP(i, 3) {
        v_test_facing(views[i], &north, &east);
        T_ASSERT(north.y > 0.1f && fabsf(north.x) < 0.01f);
        T_ASSERT(east.x > 0.1f && fabsf(east.y) < 0.01f);
    }
    v_test_facing(views[3], &north, &east); /* rotation 0: east up, north to the left */
    T_ASSERT(east.y > 0.1f && north.x < -0.1f);
    cl.viewDef = saved; re = api; world_loaded = loaded;
}

/* No-world/UI views must not retain the previous map's sky handle. */
TEST(client_environment, no_world_clears_sky_model) {
    model_t sentinel = { 0 };
    viewDef_t view = { .skyModel = &sentinel };
    V_UpdateEnvironmentLighting(&view, false);
    T_NULL(view.skyModel);
}

/* Terrain follows current XY, but authored height offsets still interpolate at render frequency. */
TEST(client_camera, terrain_offsets_interpolate) {
    viewDef_t saved = cl.viewDef;
    refExport_t api = re;
    bool loaded = world_loaded;
    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_terrain;
    re.GetHeightAtPoint = v_test_exact; re.GetCameraHeightAtPoint = v_test_blurred;
    world_loaded = true;
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };
    cl.viewDef.camerastate[1] = (viewCamera_t){ .origin = { 0, 0, 70 }, .fov = 60, .znear = 1, .zfar = 1000 };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1];
    cl.viewDef.camerastate[0].origin = (vec3_t){ 100, 0, 90 };
    FOR_LOOP(i, 3) {
        cl.viewDef.lerpfrac = i * 0.5f;
        T_FEQ(v_test_camera_z(), 70.0f + i * 10.0f, 0.001f);
        T_FEQ(cl.viewDef.target.z, 70.0f + i * 10.0f, 0.001f);
    }
    re.CameraUsesTerrainHeight = v_test_absolute;
    cl.viewDef.camerastate[1].origin.z = 20;
    cl.viewDef.camerastate[0].origin.z = 140;
    cl.viewDef.lerpfrac = 0.25f;
    T_FEQ(v_test_camera_z(), 50.0f, 0.001f);
    world_loaded = false, CL_GroundMap(false);
    Matrix4_getCameraMatrix(&cl.viewDef.viewProjectionMatrix);
    mat4_t identity;
    Matrix4_identity(&identity);
    T_EQ(memcmp(&cl.viewDef.viewProjectionMatrix, &identity, sizeof(identity)), 0);
    cl.viewDef = saved; re = api; world_loaded = loaded;
}

static viewDef_t v_test_rendered_view;
static void v_test_capture_frame(viewDef_t const *view) { v_test_rendered_view = *view; }

/* A map that pauses before the first active frame must still build its initial world viewDef once. */
TEST(client_camera, first_paused_world_frame_builds_initial_view) {
    viewDef_t saved = cl.viewDef;
    player_t saved_ps = cl.playerstate;
    refExport_t api = re;
    connstate_t saved_state = cls.state;
    bool loaded = world_loaded, built = world_view_built;
    uint32_t saved_active = cl.num_active;
    cstring_t saved_paused = Cvar_String("paused", "0");
    char paused_copy[16];
    strlcpy(paused_copy, saved_paused ? saved_paused : "0", sizeof(paused_copy));

    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    re.RenderFrame = v_test_capture_frame;
    world_loaded = true; world_view_built = false; cls.state = ca_active; cl.num_active = 0;
    cl.viewDef = (viewDef_t){ .rdflags = RDF_NOWORLDMODEL };
    cl.playerstate = (player_t){ .rdflags = RDF_NOFOG | RDF_NOFOGMASK };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1] = (viewCamera_t){
        .origin = { 0, 0, 0 }, .viewangles = { 326, 0, 0 }, .distance = 1650, .fov = 50, .znear = 100, .zfar = 5000
    };
    Cvar_Set("paused", "1");
    v_test_rendered_view = (viewDef_t){0};
    V_RenderView();

    T_ASSERT(world_view_built);
    T_ASSERT(!(v_test_rendered_view.rdflags & RDF_NOWORLDMODEL));
    T_ASSERT(v_test_rendered_view.rdflags & RDF_NOFOG);
    T_ASSERT(v_test_rendered_view.viewport.w > 0.0f && v_test_rendered_view.viewport.h > 0.0f);
    T_EQ(v_test_rendered_view.deltaTime, 0u);
    T_FEQ(Vector3_distance(&v_test_rendered_view.target, &v_test_rendered_view.camerastate[0].eye), 1650.0f, 0.1f);

    Cvar_Set("paused", paused_copy);
    cl.viewDef = saved; cl.playerstate = saved_ps; cl.num_active = saved_active;
    re = api; cls.state = saved_state; world_loaded = loaded; world_view_built = built;
}
#include "cl_peers_scene_test.inc"

/* The renderer writes the frame it draws into both samples of an EF_FRAME_CLOCK entity (R_AdvanceFrameClocks). A
 * frame between snapshots reuses the scene entities, so the client hands such an entity its two samples again; a
 * still entity off the clock keeps what it has (#1317). */
TEST(client_entities, a_frame_clock_entity_gets_its_two_samples_every_frame) {
    model_t model = { 0 };
    uint16_t const clock = 41, still = 42;
    centity_t const saved_clock = cl.ents[clock], saved_still = cl.ents[still];
    uint32_t const saved_active = cl.num_active, saved_generation = cl.entities_generation;
    uint32_t saved_list[2];
    model_t *saved_model = cl.models[1];
    viewDef_t const saved_view = cl.viewDef;
    entityState_t *const saved_cursor = cl.cursorEntity;

    memcpy(saved_list, cl.active_entities, sizeof(saved_list));
    cl.models[1] = &model, cl.cursorEntity = NULL;
    cl.ents[clock] = (centity_t){ .prev = { .number = clock, .model = 1, .frame = 533, .flags = EF_FRAME_CLOCK },
                                  .current = { .number = clock, .model = 1, .frame = 333, .flags = EF_FRAME_CLOCK } };
    cl.ents[still] = (centity_t){ .prev = { .number = still, .model = 1, .frame = 433 },
                                  .current = { .number = still, .model = 1, .frame = 533 } };
    cl.active_entities[0] = clock, cl.active_entities[1] = still, cl.num_active = 2;
    cl.entities_generation = saved_generation + 1 ? saved_generation + 1 : 1; /* a new snapshot: rebuild */
    CL_AddEntities();
    T_EQ(view_state.entities[0].frame, 333);
    T_EQ(view_state.entities[0].oldframe, 533);
    view_state.entities[0].frame = view_state.entities[0].oldframe = 583; /* what the renderer drew */
    view_state.entities[1].frame = view_state.entities[1].oldframe = 7;
    CL_AddEntities(); /* the next frame, same snapshot: reused */
    T_EQ(view_state.entities[0].frame, 333);
    T_EQ(view_state.entities[0].oldframe, 533);
    T_EQ(view_state.entities[1].frame, 7);

    cl.ents[clock] = saved_clock, cl.ents[still] = saved_still;
    memcpy(cl.active_entities, saved_list, sizeof(saved_list));
    cl.num_active = saved_active, cl.entities_generation = saved_generation;
    view_state.cached_generation = 0; /* the next real frame rebuilds */
    cl.models[1] = saved_model, cl.viewDef = saved_view, cl.cursorEntity = saved_cursor;
}
#include "cl_projectile_interp_test.inc"
#include "cl_hud_clock_test.inc"
#include "cl_host_numbers_test.inc"
#endif
