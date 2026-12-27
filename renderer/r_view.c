#include "r_local.h"
#include "r_game.h"
#include "r_post.h"
#include "r_render_scale.h"
#include "r_shader.h"
#include <limits.h>

typedef struct {
    uintptr_t instance_id;
    model_t const *model;
    uint32_t generation;
    uint32_t time; /* tr.viewDef.time of this scene's last draw, 0 before the first */
    particleScene_t particles;
} entityCameraParticleState_t;

static entityCameraParticleState_t *entity_camera_particle_states;
static size_t entity_camera_particle_count, entity_camera_particle_capacity;

/* Fix (#2034): the HUD portrait and the menu's model views zero their viewDef, so deltaTime stayed 0 and their
 * emitters never emitted or aged: the Wisp portrait drew none of the cyan dust that covers its face in 1.29.2. A view
 * that brings no step of its own takes the time since this scene last drew (emission clamps long gaps itself). */
static particleScene_t *R_ClockParticleScene(entityCameraParticleState_t *state) {
    if (!tr.viewDef.deltaTime && state->time && tr.viewDef.time > state->time)
        tr.viewDef.deltaTime = tr.viewDef.time - state->time;
    state->time = tr.viewDef.time;
    return &state->particles;
}

static particleScene_t *R_EntityCameraParticleScene(renderEntity_t const *entity) {
    uintptr_t const instance_id = entity->instance_id;
    if (!instance_id) {
        fprintf(stderr, "Renderer: isolated entity camera has no instance ID; using transient particles\n");
        return NULL;
    }
    FOR_LOOP(i, entity_camera_particle_count) {
        entityCameraParticleState_t *state = entity_camera_particle_states + i;
        if (state->instance_id != instance_id) continue;
        if (state->model != entity->model || state->generation != entity->generation) {
            /* A retained instance may be rebound to a new model; discard its old emitters. */
            R_ClearParticleScene(&state->particles);
            state->model = entity->model;
            state->generation = entity->generation;
        }
        return R_ClockParticleScene(state);
    }
    if (entity_camera_particle_count == entity_camera_particle_capacity) {
        size_t capacity = entity_camera_particle_capacity ? entity_camera_particle_capacity * 2 : 16;
        if (capacity < entity_camera_particle_capacity || capacity > (size_t)LONG_MAX / sizeof(*entity_camera_particle_states)) {
            fprintf(stderr, "Renderer: entity-camera particle-state capacity overflow\n");
            return NULL;
        }
        if (!ri.MemAlloc || !ri.MemFree) {
            fprintf(stderr, "Renderer: isolated entity cameras require paired MemAlloc and MemFree imports\n");
            return NULL;
        }
        entityCameraParticleState_t *states = ri.MemAlloc((long)(capacity * sizeof(*states)));
        if (!states) {
            fprintf(stderr, "Renderer: failed to grow entity-camera particle states to %zu entries\n", capacity);
            return NULL;
        }
        memset(states, 0, capacity * sizeof(*states));
        if (entity_camera_particle_count)
            memcpy(states, entity_camera_particle_states,
                   entity_camera_particle_count * sizeof(*states));
        if (entity_camera_particle_states) {
            ri.MemFree(entity_camera_particle_states);
        }
        entity_camera_particle_states = states;
        entity_camera_particle_capacity = capacity;
    }
    entityCameraParticleState_t *state = entity_camera_particle_states + entity_camera_particle_count++;
    /* A release may leave a duplicate of the compacted tail in this slot. */
    *state = (entityCameraParticleState_t){ .instance_id = instance_id, .model = entity->model, .generation = entity->generation };
    return R_ClockParticleScene(state);
}

void R_ClearEntityCameraParticleScenes(void) {
    FOR_LOOP(i, entity_camera_particle_count)
        R_ClearParticleScene(&entity_camera_particle_states[i].particles);
    if (entity_camera_particle_states) {
        if (ri.MemFree) {
            ri.MemFree(entity_camera_particle_states);
            entity_camera_particle_states = NULL;
            entity_camera_particle_count = entity_camera_particle_capacity = 0;
        } else {
            fprintf(stderr, "Renderer: retaining entity-camera particle-state table because MemFree is unavailable\n");
            entity_camera_particle_count = 0;
        }
    } else {
        entity_camera_particle_count = entity_camera_particle_capacity = 0;
    }
}

void R_ReleaseEntityCameraEvents(uintptr_t instance_id) {
    FOR_LOOP(i, entity_camera_particle_count) {
        if (entity_camera_particle_states[i].instance_id != instance_id) continue;
        R_ClearParticleScene(&entity_camera_particle_states[i].particles);
        entity_camera_particle_count--;
        if (i != entity_camera_particle_count)
            entity_camera_particle_states[i] = entity_camera_particle_states[entity_camera_particle_count];
        break;
    }
    R_ReleaseGameEntityCameraEvents(instance_id);
}

static bool view_scaled; /* the view being drawn is one of R_BeginScaledView */

/* r_lighting, r_water and what Enhanced lighting reads of the view in tr.viewDef, into tr.scene and the renderer's lit
 * programs (models copy it in MDLX_SetViewState). The eye is where every camera ray meets: the clip-space point
 * (0, 0, 1, 0) taken back through inverse(viewProjection), column 2 of the inverse; an orthographic view has no such
 * point and keeps the origin. The sun is the terrain light when it is directional (its dir points at the light). */
static void R_SetSceneLight(void) {
    static waterSurface_t const still_water = { .shape = { 0, 1, 0.1f, 0 }, .waves = { 0.1f, 1, 1, 20 } }; /* 3.0.1's usual */
    environLight_t const *sun = &tr.viewDef.terrainLight;
    int const mode = ri.CvarString ? atoi(ri.CvarString("r_lighting", "0")) : LIGHTING_CLASSIC;
    int const water = ri.CvarString ? atoi(ri.CvarString("r_water", "0")) : WATER_CLASSIC;
    /* The boundary tint needs the world and its fog grid, and the game may turn it off (RDF_NOFOGBOUNDARY). */
    bool const edge = !(tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_NOFOGBOUNDARY)) && tr.viewDef.fow_width &&
                      tr.viewDef.fow_height;
    mat4_t inv;
    tr.scene = (sceneLight_t){
        .hdr = tr.hdr && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL),
        .mode = mode > LIGHTING_CLASSIC && mode < LIGHTING_COUNT ? mode : LIGHTING_CLASSIC,
        .water = water > WATER_CLASSIC && water < WATER_COUNT ? water : WATER_CLASSIC,
        .waterLook = { (float)R_HdWater(), fmodf(tr.viewDef.time * 0.001f, 3600.0f) },
        .surface = tr.viewDef.water.valid ? tr.viewDef.water : still_water,
        .waterArea = { tr.viewDef.viewport.x, tr.viewDef.viewport.y, tr.viewDef.viewport.w, tr.viewDef.viewport.h },
        .fogMask = R_FogMaskMode(tr.viewDef.rdflags),
        .fogBounds = edge ? R_FogBoundary() : (vec4_t){ 0 },
        .fogTexels = { (float)tr.viewDef.fow_width, (float)tr.viewDef.fow_height },
        /* The level that suits the size the picture is shown in: what a small one leaves out no scaling brings back. */
        .texelBias = view_scaled ? R_TexelBias(R_ViewShown()) : 0.0f,
    };
    /* Set when the storage is mounted (FS_AddDataDirectory): the graphics the loaded files are for. */
    if (ri.CvarString && atoi(ri.CvarString("fs_graphics", "0"))) tr.scene.mode = LIGHTING_HD;
    /* The mod's looks go with its day and night, which only the world is lit by: portraits and the menu's scenes are not. */
    int const look = ri.CvarString ? atoi(ri.CvarString("fs_quenching", "0")) : 0;
    if (tr.scene.mode == LIGHTING_HD && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL) && look > 0 && look < QUENCHING_LOOKS) tr.scene.look = look;
    if (tr.scene.look > QUENCHING_VERSUS) R_BindClouds();
    tr.scene.clouds = (float)(tr.viewDef.time * 0.001);
    /* The mod's ground is dark and mostly shown by a strong sun's highlight, which Definitive's weak one does not give. */
    bool const definitive = ri.CvarString && atoi(ri.CvarString("fs_graphics", "0")) == 2;
    tr.scene.groundGain = !definitive ? (vec2_t){ 1, 0 } : look == QUENCHING_VERSUS ? (vec2_t){ 4, 0.015f } : (vec2_t){ 6, 0.025f };
    Matrix4_inverse(&tr.viewDef.viewProjectionMatrix, &inv);
    if (fabsf(inv.v[11]) > 1e-6f)
        tr.scene.eye = (vec3_t){ inv.v[8] / inv.v[11], inv.v[9] / inv.v[11], inv.v[10] / inv.v[11] };
    if (sun->valid) tr.scene.ambient = Vector3_scale(&sun->ambient, sun->ambient_intensity);
    if (sun->valid && sun->type == R_MODEL_LIGHT_DIRECT && Vector3_lengthsq(&sun->dir) > 0.0f) {
        tr.scene.toSun = sun->dir, Vector3_normalize(&tr.scene.toSun);
        tr.scene.sunColor = Vector3_scale(&sun->color, sun->intensity);
    }
    tr.shader_default.state.scene = tr.shader_splat.state.scene = tr.shader_shadowSplat.state.scene =
        tr.shader_minimapFog.state.scene = tr.scene;
}

/* UI scenes borrow the renderer view; retaining a portrait hid the later minimap camera outline. */
static void R_RenderFrameNative(viewDef_t const *viewDef) {
    viewDef_t saved = tr.viewDef;
    tr.viewDef = *viewDef;
    tr.view_open = false;
    tr.shadow_ready = false; /* a depth map belongs to the world view that drew it, never to portraits or UI */
    /* Shadows used to darken the fog itself; give their colour blend the same scene fog as terrain. */
    tr.shader_shadowSplat.state.fogEnable = viewDef->fogEnable && !(viewDef->rdflags & RDF_NOWORLDMODEL);
    tr.shader_shadowSplat.state.fogColor = viewDef->fogColor;
    tr.shader_shadowSplat.state.fogParams = R_SceneFogParams(viewDef);
    tr.shader_shadowSplat.state.fogShape = R_SceneFogShape(viewDef);
    tr.shader_splat.state.fogEnable = tr.shader_shadowSplat.state.fogEnable;
    tr.shader_splat.state.fogColor = tr.shader_shadowSplat.state.fogColor;
    tr.shader_splat.state.fogParams = tr.shader_shadowSplat.state.fogParams;
    tr.shader_splat.state.fogShape = tr.shader_shadowSplat.state.fogShape;

    /* UI scene and portrait callers zero-initialise their viewDef, leaving
     * time == 0, which would freeze model animations (MDLX_SetEntityAnimationFrame
     * uses tr.viewDef.time to compute the current frame).  Fall back to the
     * wall clock so the menu background and portraits animate. */
    if (tr.viewDef.time == 0) {
        tr.viewDef.time = SDL_GetTicks();
    }
    R_SetupEnvironmentLighting();
    R_AdvanceFrameClocks(&tr.viewDef); /* before anything reads a frame: every pass draws the same one */
    R_HideUnplacedArt(&tr.viewDef);
    R_ConformGroundSurfaces(&tr.viewDef);

    if (!tr.viewDef.scissor.w && !tr.viewDef.scissor.h) {
        tr.viewDef.scissor = (rect_t){0, 0, 1, 1};
    }

    if ((tr.viewDef.rdflags & RDF_USE_ENTITY_CAMERA) && tr.viewDef.num_entities > 0) {
        render_phase_t const saved_phase = tr.render_phase;
        renderEntity_t const *entity = &tr.viewDef.entities[0];
        float aspect = (tr.viewDef.viewport.w * tr.drawableSize.width) > 0.0f
            ? (tr.viewDef.viewport.w * tr.drawableSize.width) / (tr.viewDef.viewport.h * tr.drawableSize.height)
            : 1.0f;
        /* Retail 1.29.2 draws nothing in a portrait when the model has no CAMS chunk; an identity
         * fallback used to splat origin vertices across the portrait box. */
        if (!R_ExtractEntityCamera(entity, aspect, &tr.viewDef)) {
            tr.render_phase = saved_phase;
            if (viewDef->rdflags & RDF_NOWORLDMODEL) tr.viewDef = saved;
            return;
        }
        Frustum_Calculate(&tr.viewDef.viewProjectionMatrix, &tr.viewDef.frustum);
        R_SetSceneLight();
        R_BeginPortraitShadow();
        R_SetupViewport(&tr.viewDef.viewport);
        R_SetupScissor(&tr.viewDef.scissor);
        R_SetupGL(false);
        R_Call(glClear, GL_DEPTH_BUFFER_BIT);
        particleScene_t temporary_particles = {0};
        bool const isolated_particles = (tr.viewDef.rdflags & RDF_ISOLATED_PARTICLES) != 0;
        particleScene_t *particle_scene = isolated_particles
            ? R_EntityCameraParticleScene(entity) : NULL;
        if (!particle_scene) particle_scene = &temporary_particles;
        bool const temporary_particle_scene = particle_scene == &temporary_particles;
        cparticle_t *previous_particles = R_BeginParticleScene(particle_scene);
        tr.render_phase = RENDER_PHASE_SOLID;
        R_ProfileStage(RP_ENTITIES);
        R_DrawEntityCameraEventSpawns(entity->model, entity->instance_id);
        R_DrawEntities();
        bool const particles = isolated_particles && !(tr.viewDef.rdflags & RDF_NOPARTICLES);
        tr.render_phase = RENDER_PHASE_ALPHA;
        R_ProfileStage(RP_ALPHA);
        if (particles) R_OpenParticlePass(); /* the alpha pass may draw the particles behind its blended layers */
        R_DrawAlphaSurfaces();
        if (particles) {
            R_ProfileStage(RP_PARTICLES);
            R_DrawParticles();
        }
        R_EndParticleScene(particle_scene, previous_particles);
        if (temporary_particle_scene || (tr.viewDef.rdflags & RDF_NOPARTICLES))
            R_ClearParticleScene(particle_scene);
        R_RevertSettings();
        R_EndPortraitShadow();
        tr.render_phase = saved_phase;
        if (viewDef->rdflags & RDF_NOWORLDMODEL) tr.viewDef = saved;
        return;
    }

    Frustum_Calculate(&tr.viewDef.viewProjectionMatrix, &tr.viewDef.frustum);
    R_SetSceneLight();

    R_ProfileStage(RP_FOG);
    R_RenderFogOfWar();
    R_ActiveTexture(GL_TEXTURE2);
    R_BindGLTexture(GL_TEXTURE_2D, R_GetFogOfWarTexture());
    R_ActiveTexture(GL_TEXTURE0);
    /* Layout-provided model cameras have no world shadow pass either. */
    if (!(tr.viewDef.rdflags & (RDF_USE_ENTITY_CAMERA | RDF_NOWORLDMODEL)) && R_ShadowMode() == SHADOWS_REALTIME)
        R_RenderShadowMap();
    R_RenderPointShadows();
    particleScene_t temporary_particles = {0};
    bool const retain_camera_particles = (tr.viewDef.rdflags & RDF_ISOLATED_PARTICLES) != 0;
    bool const discard_suppressed_particles =
        (tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_NOPARTICLES)) ==
        (RDF_NOWORLDMODEL | RDF_NOPARTICLES);
    bool const manage_camera_particles = tr.viewDef.num_entities > 0 &&
        (retain_camera_particles || discard_suppressed_particles);
    particleScene_t *particle_scene = NULL;
    bool temporary_particle_scene = false;
    cparticle_t *previous_particles = NULL;
    if (manage_camera_particles) {
        particle_scene = retain_camera_particles
            ? R_EntityCameraParticleScene(&tr.viewDef.entities[0]) : NULL;
        if (!particle_scene) {
            particle_scene = &temporary_particles;
            temporary_particle_scene = true;
        }
        previous_particles = R_BeginParticleScene(particle_scene);
    }
    R_RenderView();
    tr.view_open = tr.shadow_ready = false;
    if (manage_camera_particles) {
        R_EndParticleScene(particle_scene, previous_particles);
        if (temporary_particle_scene || (tr.viewDef.rdflags & RDF_NOPARTICLES))
            R_ClearParticleScene(particle_scene);
    }
    if (viewDef->rdflags & RDF_NOWORLDMODEL) tr.viewDef = saved;
}

/* RDF_FILL_SCISSOR: draw into the whole scissor rect with the viewport's framing.  The clip-space remap maps the
 * viewport's NDC onto the scissor's, so a world point lands on the same pixel as with the plain view, and the
 * pair (viewport = scissor, remapped projection) keeps every renderer trace and frustum consistent. */
static void R_FillScissor(viewDef_t *view) {
    rect_t const f = view->viewport, r = view->scissor;
    mat4_t remap, vp = view->viewProjectionMatrix;
    if (r.w <= 0.0f || r.h <= 0.0f || f.w <= 0.0f || f.h <= 0.0f) return;
    Matrix4_identity(&remap);
    remap.v[0] = f.w / r.w;
    remap.v[5] = f.h / r.h;
    remap.v[12] = (2.0f * (f.x - r.x) + f.w - r.w) / r.w;
    remap.v[13] = (2.0f * (f.y - r.y) + f.h - r.h) / r.h;
    Matrix4_multiply(&remap, &vp, &view->viewProjectionMatrix);
    view->viewport = r;
}

void R_RenderFrame(viewDef_t const *viewDef) {
    viewDef_t view = *viewDef;
    /* Fix: the binding caches were only reset per frame, so a view after another owner's GL drew with its state */
    R_ForgetGLBindings();
    if (!(view.rdflags & RDF_NOWORLDMODEL)) tr.view_image = view.viewport;
    if (view.rdflags & RDF_FILL_SCISSOR) R_FillScissor(&view);
    R_ProfileStage(RP_SCALE);
    bool const portrait = R_BeginPortrait(&view), scaled = !portrait && R_BeginScaledView(&view);
    view_scaled = scaled;
    R_ProfileStage(RP_WORLD);
    R_RenderFrameNative(&view);
    R_ProfileStage(RP_SCALE);
    if (scaled) R_EndScaledView(&view);
    if (portrait) R_EndPortrait();
    if (tr.hdr && !(view.rdflags & RDF_NOWORLDMODEL)) R_HDRCaptureScene();
    R_ProfileStage(RP_UI);
}
