/* r_shadow.c — the shadow setting and the real-time shadow map.
 *
 * r_unit_shadows picks one of three looks (shadowMode_t). Classic is Warcraft III 1.29.2's: per-entity shadow
 * textures (r_ents.c) and the map's baked terrain shadows (the game renderer). Real-time draws every model's
 * opaque and alpha-keyed layers, and the game's cliffs, into a depth map seen from the scene's first directional
 * light; the terrain and model shaders remove that light where the map says it is blocked. The depth map covers
 * the ground the camera sees, refitted every frame; see docs/architecture/model-shader.md#real-time-shadows. */

#include "r_local.h"
#include "r_game.h"
#include "r_shader.h"
#include "r_hd_glsl.h"

#define SHADOW_MIN_ELEVATION 0.42f // sin of the lowest sun (25 degrees); DNC dawn and dusk lights sit near the
                                   // horizon, where a footman's shadow would cross the whole screen
#define SHADOW_GROUND_MARGIN 384.0f // world units around the visible ground at the camera target's height; hills
                                    // above or below that plane stay inside the map
#define SHADOW_CASTER_REACH 2048.0f // world units toward the light kept in the depth range; taller than any
                                    // caster (Lordaeron Summer's tallest trees and towers are under 900)
#define SHADOW_VIEW_REACH 6000.0f // world units; ground farther from the camera target than this gets no shadow,
                                  // for camera rays that never reach the ground (looking at the horizon)
#define SHADOW_EXTENT_STEP 256.0f // world units; the fitted extent grows in these steps so panning keeps the
                                  // texel size and the map does not shimmer

/* The archived cvar, clamped: an out-of-range value from a hand-edited config means the default look. */
shadowMode_t R_ShadowMode(void) {
    int mode = ri.CvarString ? atoi(ri.CvarString("r_unit_shadows", "1")) : SHADOWS_CLASSIC;
    /* The Reforged art has no shadow pictures to lay under a unit: its shadows are cast, or off. */
    if (mode == SHADOWS_CLASSIC && ri.CvarString && atoi(ri.CvarString("fs_graphics", "0"))) mode = SHADOWS_REALTIME;
    if (mode == SHADOWS_FINE || mode == SHADOWS_COARSE) return SHADOWS_REALTIME;
    return mode >= SHADOWS_OFF && mode < SHADOWS_COUNT ? (shadowMode_t)mode : SHADOWS_CLASSIC;
}

uint32_t R_ShadowSize(void) {
#ifdef BZ_GLSL_120
    return SHADOW_TEXSIZE;
#else
    int const mode = ri.CvarString ? atoi(ri.CvarString("r_unit_shadows", "1")) : SHADOWS_REALTIME;
    return mode == SHADOWS_FINE ? SHADOW_TEXSIZE * 2 : mode == SHADOWS_COARSE ? SHADOW_TEXSIZE / 2 : SHADOW_TEXSIZE;
#endif
}

/* Where the four corners of the view meet the plane at height z: the ground the camera shows. A corner whose ray
 * never comes down to z (a tilted camera looking at the sky) is pulled to SHADOW_VIEW_REACH. The ray ends are
 * front/back because Windows headers define near and far as macros (the MinGW build failed on them). */
static void R_ViewGroundQuad(viewDef_t const *view, float z, vec3_t quad[4]) {
    static vec2_t const corners[4] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
    mat4_t inverse;
    Matrix4_inverse(&view->viewProjectionMatrix, &inverse);
    FOR_LOOP(i, 4) {
        vec3_t const ndc_near = { corners[i].x, corners[i].y, -1 }, ndc_far = { corners[i].x, corners[i].y, 1 };
        vec3_t const front = Matrix4_multiply_vector3(&inverse, &ndc_near);
        vec3_t const back = Matrix4_multiply_vector3(&inverse, &ndc_far);
        vec3_t ray = Vector3_sub(&back, &front), flat;
        float t = front.z > z && back.z < front.z ? (front.z - z) / (front.z - back.z) : -1.0f;
        quad[i] = t >= 0.0f ? (vec3_t){ front.x + ray.x * t, front.y + ray.y * t, z } : back;
        flat = (vec3_t){ quad[i].x - view->target.x, quad[i].y - view->target.y, 0 };
        if (t < 0.0f || Vector3_len(&flat) > SHADOW_VIEW_REACH) {
            if (Vector3_lengthsq(&flat) < EPSILON) flat = (vec3_t){ ray.x, ray.y, 0 };
            Vector3_normalize(&flat);
            quad[i] = (vec3_t){ view->target.x + flat.x * SHADOW_VIEW_REACH,
                                view->target.y + flat.y * SHADOW_VIEW_REACH, z };
        }
    }
}

/* Unit vector toward the light the shadows come from: the scene's directional light that lights units, else the
 * one that lights terrain, else the client's fixed sun in lightMatrix (the rows MDLX_SetLighting also reads for
 * its fallback). The elevation is raised to SHADOW_MIN_ELEVATION; the direction around the compass is kept. */
static vec3_t R_ShadowLightDir(void) {
    environLight_t const *lights[] = { &tr.viewDef.entityLight, &tr.viewDef.terrainLight };
    vec3_t dir = { -tr.viewDef.lightMatrix.v[2], -tr.viewDef.lightMatrix.v[6], -tr.viewDef.lightMatrix.v[10] };
    float flat;
    FOR_LOOP(i, 2) {
        if (lights[i]->valid && lights[i]->type == R_MODEL_LIGHT_DIRECT) {
            dir = lights[i]->dir;
            break;
        }
    }
    if (Vector3_lengthsq(&dir) < EPSILON) dir = (vec3_t){ 0, 0, 1 };
    Vector3_normalize(&dir);
    if (dir.z >= SHADOW_MIN_ELEVATION) return dir;
    flat = sqrtf(dir.x * dir.x + dir.y * dir.y);
    if (flat < EPSILON) return (vec3_t){ 0, 0, 1 };
    flat = sqrtf(1.0f - SHADOW_MIN_ELEVATION * SHADOW_MIN_ELEVATION) / flat;
    return (vec3_t){ dir.x * flat, dir.y * flat, SHADOW_MIN_ELEVATION };
}

/* Orthographic light view over the visible ground. The extent grows in SHADOW_EXTENT_STEP steps and the
 * window snaps to whole texels, so a pan moves the map by exact texels instead of resampling it. */
static void R_FitShadowMatrix(viewDef_t const *view, vec3_t const *to_light, mat4_t *out) {
    vec3_t quad[4], lo = { 1e30f, 1e30f, 1e30f }, hi = { -1e30f, -1e30f, -1e30f };
    vec3_t const look = Vector3_unm(to_light), origin = { 0, 0, 0 };
    vec3_t const up = fabsf(to_light->z) > 0.99f ? (vec3_t){ 0, 1, 0 } : (vec3_t){ 0, 0, 1 };
    mat4_t light_view, proj;
    float width, height, texel_x, texel_y, texels = (float)R_ShadowSize();
    Matrix4_lookAt(&light_view, &origin, &look, &up);
    R_ViewGroundQuad(view, view->target.z, quad);
    FOR_LOOP(i, 8) {
        vec3_t const corner = { quad[i & 3].x, quad[i & 3].y,
                                quad[i & 3].z + (i < 4 ? -SHADOW_GROUND_MARGIN : SHADOW_GROUND_MARGIN) };
        vec3_t const p = Matrix4_multiply_vector3(&light_view, &corner);
        lo = (vec3_t){ MIN(lo.x, p.x), MIN(lo.y, p.y), MIN(lo.z, p.z) };
        hi = (vec3_t){ MAX(hi.x, p.x), MAX(hi.y, p.y), MAX(hi.z, p.z) };
    }
    lo.x -= SHADOW_GROUND_MARGIN; lo.y -= SHADOW_GROUND_MARGIN;
    hi.x += SHADOW_GROUND_MARGIN; hi.y += SHADOW_GROUND_MARGIN;
    width = ceilf((hi.x - lo.x) / SHADOW_EXTENT_STEP) * SHADOW_EXTENT_STEP;
    height = ceilf((hi.y - lo.y) / SHADOW_EXTENT_STEP) * SHADOW_EXTENT_STEP;
    texel_x = width / texels; texel_y = height / texels;
    lo.x = floorf(lo.x / texel_x) * texel_x; lo.y = floorf(lo.y / texel_y) * texel_y;
    /* View space looks down -z: the receivers' far side is -lo.z, and casters reach toward the light from -hi.z. */
    Matrix4_ortho(&proj, lo.x, lo.x + width, lo.y, lo.y + height, -hi.z - SHADOW_CASTER_REACH, -lo.z + 1.0f);
    Matrix4_multiply(&proj, &light_view, out);
}

/* Depth-only target: sized 24-bit depth (valid on GL 3 and GLES 3), nearest filtering (GLES 3 cannot filter
 * depth textures) and no colour buffer. A driver that refuses it is reported once; the view then has no
 * real-time shadows rather than wrong ones. */
static rendertarget_t *R_MakeShadowTarget(GLsizei side) {
    static bool refused;
    GLenum const none = GL_NONE;
    rendertarget_t *rt;
    GLenum status;
    if (refused) return NULL;
    rt = ri.MemAlloc(sizeof(*rt));
    R_Call(glGenFramebuffers, 1, &rt->buffer);
    R_Call(glGenTextures, 1, &rt->texture);
    R_BindGLTexture(GL_TEXTURE_2D, rt->texture);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    R_Call(glTexImage2D, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, side, side, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER, rt->buffer);
    R_Call(glFramebufferTexture2D, GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, rt->texture, 0);
    R_Call(glDrawBuffers, 1, &none);
    R_Call(glReadBuffer, GL_NONE);
    status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    R_BindDefaultFramebuffer();
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "Real-time shadows: depth target refused (status 0x%04x); drawing without them\n", status);
        R_ReleaseRenderTexture(rt);
        refused = true;
        return NULL;
    }
    return rt;
}

static bool R_EnsureShadowTarget(void) {
    static uint32_t made; /* the size of the target there is */
    uint32_t const side = R_ShadowSize();
    if (tr.rt[RT_DEPTHMAP] && made != side) SAFE_DELETE(tr.rt[RT_DEPTHMAP], R_ReleaseRenderTexture);
    if (!tr.rt[RT_DEPTHMAP]) tr.rt[RT_DEPTHMAP] = R_MakeShadowTarget((GLsizei)side), made = side;
    return tr.rt[RT_DEPTHMAP] != NULL;
}

#define PORTRAIT_SHADOW_SIDE 1024 // texels of the map of a face, which a console's picture shows some 170 pixels wide
static rendertarget_t *portrait_map;
static bool portrait_open; /* the map in use is a portrait's, not the world's */

GLuint R_ShadowTexture(void) {
    return !tr.shadow_ready ? tr.texture[TEX_WHITE]->texid : portrait_open ? portrait_map->texture : tr.rt[RT_DEPTHMAP]->texture;
}

static rendertarget_t *point_map;
static uint32_t point_tile; /* the light being drawn, from 1; 0: the sun */

void R_BeginShadowTarget(void) {
    GLsizei const side = point_tile ? POINT_SHADOW_SIDE / 2 : portrait_open ? PORTRAIT_SHADOW_SIDE : (GLsizei)R_ShadowSize();
    GLint const x = point_tile ? (GLint)((point_tile - 1) % 2) * side : 0, y = point_tile ? (GLint)((point_tile - 1) / 2) * side : 0;
    R_Call(glBindFramebuffer, GL_FRAMEBUFFER,
           (point_tile ? point_map : portrait_open ? portrait_map : tr.rt[RT_DEPTHMAP])->buffer);
    R_Call(glViewport, x, y, side, side);
    R_Call(glEnable, GL_SCISSOR_TEST);
    R_Call(glScissor, x, y, side, side);
    R_Call(glClear, GL_DEPTH_BUFFER_BIT);
}

void R_ShutdownShadows(void) {
    R_ShutdownLowestGround();
    R_ReleaseRenderTexture(point_map);
    R_ReleaseRenderTexture(portrait_map);
    point_map = portrait_map = NULL;
    R_ReleaseRenderTexture(tr.rt[RT_DEPTHMAP]);
    tr.rt[RT_DEPTHMAP] = NULL;
    tr.shadow_ready = false;
}

static shownCasters_t shown;

bool R_CasterCounts(shownCasters_t const *by, sphere3_t const *caster) {
    if (by->reach > 0.0f) {
        vec3_t const away = Vector3_sub(&caster->center, &by->lamp);
        float const far = by->reach + caster->radius;
        return Vector3_lengthsq(&away) < far * far;
    }
    float const down = MAX(caster->center.z + caster->radius - by->floor, 0.0f);
    vec3_t const foot = { caster->center.x + by->way.x * down, caster->center.y + by->way.y * down, caster->center.z - down };
    FOR_LOOP(i, FRUSTUM_NUM_PLANES) {
        plane3_t const *p = by->camera.planes + i;
        float const from = p->a * caster->center.x + p->b * caster->center.y + p->c * caster->center.z + p->d;
        float const to = p->a * foot.x + p->b * foot.y + p->c * foot.z + p->d;
        if (MAX(from, to) <= -caster->radius) return false;
    }
    return true;
}

bool R_CasterBoxCounts(shownCasters_t const *by, vec3_t const corners[8]) {
    FOR_LOOP(i, FRUSTUM_NUM_PLANES) {
        plane3_t const *p = by->camera.planes + i;
        float const along = p->a * by->way.x + p->b * by->way.y + p->c * by->way.z;
        float most = -1e30f;
        FOR_LOOP(k, 8) {
            float const from = p->a * corners[k].x + p->b * corners[k].y + p->c * corners[k].z + p->d;
            most = MAX(most, from + MAX(along * MAX(corners[k].z - by->floor, 0.0f), 0.0f));
        }
        if (most <= 0.0f) return false;
    }
    return true;
}

/* The ground that a box and its shadow lie over. */
static box2_t R_ShadowGround(vec3_t const corners[8], vec3_t const *way, float floor) {
    box2_t area = { { 1e30f, 1e30f }, { -1e30f, -1e30f } };
    FOR_LOOP(k, 8) FOR_LOOP(foot, 2) {
        float const down = foot ? MAX(corners[k].z - floor, 0.0f) : 0.0f;
        vec2_t const at = { corners[k].x + way->x * down, corners[k].y + way->y * down };
        area.min = (vec2_t){ MIN(area.min.x, at.x), MIN(area.min.y, at.y) };
        area.max = (vec2_t){ MAX(area.max.x, at.x), MAX(area.max.y, at.y) };
    }
    return area;
}

bool R_CasterShows(sphere3_t const *caster, box3_t const *bounds, mat4_t const *transform) {
    if (!R_CasterCounts(&shown, caster)) return false;
    if (shown.reach > 0.0f) return true;
    vec3_t corners[8];
    FOR_LOOP(i, 8) {
        vec3_t const corner = { i & 1 ? bounds->max.x : bounds->min.x, i & 2 ? bounds->max.y : bounds->min.y, i & 4 ? bounds->max.z : bounds->min.z };
        corners[i] = Matrix4_multiply_vector3(transform, &corner);
    }
    /* The lowest ground that the shadow would reach, were there none higher; it ends there at the latest. */
    shownCasters_t by = shown;
    FOR_LOOP(i, 2) {
        box2_t const under = R_ShadowGround(corners, &by.way, by.floor);
        by.floor = MAX(by.floor, R_LowestGround(&under));
    }
    if (!R_CasterBoxCounts(&by, corners)) return false;
    box2_t const under = R_ShadowGround(corners, &by.way, by.floor);
    return !R_AreaMasked(&under);
}

/* Casters only (models, and whatever terrain the game renderer's R_DrawWorld casts); only the colour pass emits
 * particles and events. Casters are culled against what the light sees, so an off-screen tree still shades the
 * ground in view. The game renderer opens its per-view pose and instance caches here; the colour pass reuses them. */
static void R_DrawCasters(void) {
    frustum3_t const camera = tr.viewDef.frustum;
    Frustum_Calculate(&tr.viewDef.lightMatrix, &tr.viewDef.frustum);
    tr.render_phase = RENDER_PHASE_LIGHTS;
    R_SetupGL(true);
    /* Bias depth writes away from receivers; unbiased, every model shadowed itself in stripes. */
    R_Call(glEnable, GL_POLYGON_OFFSET_FILL);
    R_Call(glPolygonOffset, 2.0f, 4.0f);
    if (!portrait_open) R_DrawWorld();
    R_DrawEntities();
    R_Call(glDisable, GL_POLYGON_OFFSET_FILL);
    R_Call(glPolygonOffset, 0.0f, 0.0f);
    tr.viewDef.frustum = camera;
    tr.render_phase = RENDER_PHASE_SOLID;
}

/* r_early_depth: what hides the ground and other models is drawn into the depth buffer first, so that the chip shades few
 * pixels that something covers later; the light of the Reforged graphics is most of what a pixel costs. Only what is sure
 * to be drawn solid counts: instanced models, and of a cutout its full texels. It lies a little behind the surface that
 * the colour pass draws, which decides alone how the picture looks. */
void R_DrawEarlyDepth(void) {
    if (tr.scene.mode != LIGHTING_HD || (tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL)) ||
        !R_CvarEnabled("r_early_depth", "1")) return;
    R_ProfileStage(RP_DEPTH);
    tr.render_phase = RENDER_PHASE_LIGHTS, tr.early_depth = true;
    R_Call(glEnable, GL_POLYGON_OFFSET_FILL);
    R_Call(glPolygonOffset, 1.0f, 2.0f);
    R_Call(glColorMask, GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    R_DrawEntities();
    R_Call(glColorMask, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    R_Call(glDisable, GL_POLYGON_OFFSET_FILL);
    R_Call(glPolygonOffset, 0.0f, 0.0f);
    tr.render_phase = RENDER_PHASE_SOLID, tr.early_depth = false;
    R_ProfileStage(RP_WORLD);
}

void R_RenderShadowMap(void) {
    vec3_t to_light;
    if (!R_EnsureShadowTarget()) return;
    R_ProfileStage(RP_SHADOW);
    to_light = R_ShadowLightDir();
    R_FitShadowMatrix(&tr.viewDef, &to_light, &tr.viewDef.lightMatrix);
    shown.camera = tr.viewDef.frustum, shown.reach = 0.0f;
    shown.way = (vec3_t){ -to_light.x / to_light.z, -to_light.y / to_light.z, -1.0f };
    shown.floor = tr.viewDef.target.z - SHADOW_GROUND_MARGIN;
    R_LowestGroundBegin();
    R_DrawCasters();
    tr.shadow_ready = true;
}

/* The shadows of a face in the HUD on itself, in the Reforged graphics. Its camera came with the light's view. */
void R_BeginPortraitShadow(void) {
    if (!(tr.viewDef.rdflags & RDF_PORTRAIT) || tr.scene.mode != LIGHTING_HD || R_ShadowMode() != SHADOWS_REALTIME) return;
    if (!portrait_map && !(portrait_map = R_MakeShadowTarget(PORTRAIT_SHADOW_SIDE))) return;
    renderEntity_t face = tr.viewDef.entities[0]; /* the client says that it casts none: upon the ground, that is */
    renderEntity_t *const shown_as = tr.viewDef.entities;
    uint32_t const count = tr.viewDef.num_entities;
    face.flags &= ~RF_NO_SHADOW;
    tr.viewDef.entities = &face, tr.viewDef.num_entities = 1;
    portrait_open = true;
    R_DrawCasters();
    tr.viewDef.entities = shown_as, tr.viewDef.num_entities = count;
    tr.shadow_ready = true;
}

void R_EndPortraitShadow(void) { portrait_open = tr.shadow_ready = false; }

/* Straight down from a light, with a wide angle: nearly all it lights in this game is the ground around its foot. */
static mat4_t R_PointShadowMatrix(vec3_t const *at) {
    float const n = POINT_SHADOW_NEAR, f = POINT_SHADOW_FAR, s = 1.0f / POINT_SHADOW_SPREAD;
    mat4_t m = { 0 };
    m.v[0] = s, m.v[12] = -s * at->x;
    m.v[5] = s, m.v[13] = -s * at->y;
    m.v[10] = -(f + n) / (f - n), m.v[14] = (f + n) / (f - n) * at->z - 2.0f * f * n / (f - n);
    m.v[11] = -1.0f, m.v[15] = at->z;
    return m;
}

/* r_point_shadows: the shadows of the omni lights nearest the view's target, in the Reforged graphics. Each light has
 * a quarter of one depth map. The model a light hangs on does not cast in it: its light often sits inside it. */
void R_RenderPointShadows(void) {
    static uint32_t const lights_of_level[] = { 0, 1, 2, 4 };
    int const level = ri.CvarString ? atoi(ri.CvarString("r_point_shadows", "1")) : 0;
    uint32_t const most = lights_of_level[MAX(0, MIN(level, 3))];
    mat4_t const sun = tr.viewDef.lightMatrix;
    rModelLight_t lights[4];
    if (tr.scene.mode != LIGHTING_HD) return;
    R_ActiveTexture(GL_TEXTURE0 + HD_UNIT_POINT_SHADOWS);
    R_BindGLTexture(GL_TEXTURE_2D, tr.texture[TEX_WHITE]->texid);
    R_ActiveTexture(GL_TEXTURE0);
    if (!most || (tr.viewDef.rdflags & (RDF_USE_ENTITY_CAMERA | RDF_NOWORLDMODEL)) || R_ShadowMode() == SHADOWS_OFF) return;
    if (!point_map && !(point_map = R_MakeShadowTarget(POINT_SHADOW_SIDE))) return;
    R_ProfileStage(RP_LAMPS);
    uint32_t const count = R_ShadowPointLights(lights, most);
    FOR_LOOP(i, count) {
        int const owner = lights[i].owner;
        renderEntity_t *const holder = owner < (int)tr.viewDef.num_entities ? tr.viewDef.entities + owner : NULL;
        uint32_t const flags = holder ? holder->flags : 0;
        if (holder) holder->flags |= RF_HIDDEN;
        point_tile = i + 1;
        tr.viewDef.lightMatrix = R_PointShadowMatrix(&lights[i].pos);
        shown.lamp = lights[i].pos;
        shown.reach = lights[i].falloff[0] > 0.0f ? MAX(R_OmniLightReachRadius(lights + i, HD_LAMP_DARK), 1.0f) : 1e9f;
        R_DrawCasters();
        if (holder) holder->flags = flags;
    }
    point_tile = 0;
    tr.viewDef.lightMatrix = sun;
    if (!count) return;
    R_ActiveTexture(GL_TEXTURE0 + HD_UNIT_POINT_SHADOWS);
    R_BindGLTexture(GL_TEXTURE_2D, point_map->texture);
    R_ActiveTexture(GL_TEXTURE0);
}
