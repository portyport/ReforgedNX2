#include "r_local.h"
#include "r_game.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>

/* The Warcraft III native model basis is identity. Skip the full 4x4
 * multiplication when a game supplies that basis, while leaving rotated,
 * translated or axis-converted native bases on the original composition path.
 * Checking all 16 coefficients avoids assuming anything about the current
 * game module or model/attachment type. */
static mat4_t const r_identity_entity_basis = { .v = {
    1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
} };

/* With no pitch or roll, the generic orientation quaternion reduces to
 * (0, 0, sin(yaw/2), cos(yaw/2)). Construct the same column-major scaled
 * placement directly instead of evaluating four unused trig functions and
 * converting a general quaternion. Keep the half-angle convention: sin(yaw)
 * and cos(yaw) do not round identically to the original quaternion path.
 * The rotation origin supplied by R_GetEntityMatrix is always zero. */
static void R_YawEntityPlacement(mat4_t *out, modelPose_t const *pose) {
    float const scale = pose->scale;
    if (pose->angles.yaw == 0.0f) {
        *out = (mat4_t){ .v = {
            scale, 0, 0, 0,
            0, scale, 0, 0,
            0, 0, scale, 0,
            pose->origin.x, pose->origin.y, pose->origin.z, 1,
        } };
        return;
    }
    float const half = pose->angles.yaw * 0.5f;
    float const sine = sinf(half), cosine = cosf(half);
    float const doubled_sine = sine + sine;
    /* Round the product before subtraction, as the generic matrix's zz
     * temporary does; contracting this expression changes culling at edges. */
    float const squared_sine = sine * doubled_sine;
    float const diagonal = 1.0f - squared_sine;
    float const off_diagonal = cosine * doubled_sine;

    *out = (mat4_t){ .v = {
        diagonal * scale, off_diagonal * scale, 0, 0,
        -off_diagonal * scale, diagonal * scale, 0, 0,
        0, 0, scale, 0,
        pose->origin.x, pose->origin.y, pose->origin.z, 1,
    } };
}

void R_GetEntityMatrix(renderEntity_t const *entity, mat4_t *matrix) {
    modelPose_t pose = { .origin = entity->origin, .angles.yaw = entity->angle, .scale = entity->scale };
    mat4_t const *basis = R_EntityPose(entity, &pose);
    mat4_t placement;

    /* R_EntityPose can author pitch/roll or non-finite data (e.g. authored
     * doodads). Preserve the generic path for those cases, including its
     * NaN/Inf propagation, rather than changing culling in invalid poses. */
    if (pose.angles.pitch == 0.0f && pose.angles.roll == 0.0f &&
        isfinite(pose.angles.yaw) && isfinite(pose.scale) &&
        isfinite(pose.origin.x) && isfinite(pose.origin.y) &&
        isfinite(pose.origin.z)) {
        R_YawEntityPlacement(&placement, &pose);
    } else {
        quaternion_t rotation = Quaternion_fromOrientation(&pose.angles);
        Matrix4_from_rotation_translation_scale_origin(&placement, &rotation, &pose.origin,
            &MAKE(vec3_t, pose.scale, pose.scale, pose.scale), &MAKE(vec3_t, 0, 0, 0));
    }
    /* Native skinning precedes this basis. All world-space consumers use this
     * same composition. An identity basis leaves the placement unchanged;
     * don't run 16 four-term dot products during every entity cull. */
    if (!memcmp(basis, &r_identity_entity_basis, sizeof(r_identity_entity_basis))) {
        *matrix = placement;
    } else {
        Matrix4_multiply(&placement, basis, matrix);
    }
}

/* A socket already includes the parent's model basis. Apply only the child's local pose. */
void R_GetAttachmentMatrix(renderEntity_t const *entity, mat4_t const *socket, mat4_t *matrix) {
    quaternion_t rotation = Quaternion_fromOrientation(&entity->attachment.angles);
    *matrix = *socket;
    Matrix4_rotateQuat(matrix, &rotation);
}

static int R_DebugEntities(void) {
    return atoi(ri.CvarString ? ri.CvarString("r_debug_entities", "0") : "0");
}

static bool R_EntityNeedsSupportedOverlay(renderEntity_t const *entity) {
    return !!(entity->flags & (RF_SELECTION_CIRCLE_ON_WATER | RF_GROUND_SURFACE_SUPPORT));
}

static float R_EntitySupportRingZ(renderEntity_t const *entity) {
    /* WC3 supplies the water/deck support height in origin.z-ground_offset.
     * Lift the overlay slightly to pass the support surface's depth test. */
    return entity->origin.z - entity->ground_offset + 1.0f;
}

static bool R_EntityInView(renderEntity_t const *entity) {
    box3_t bounds;
    mat4_t matrix;
    float radius;

    if (!entity || (entity->flags & RF_HIDDEN) || !entity->model) {
        return false;
    }
    if (tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) {
        return true;
    }

    /* Model bounds cover tall map art whose gameplay selection radius is only
     * the ground footprint; keep the radius path for models without bounds. */
    if (R_GetEntityBoundsAndMatrix(entity, &bounds, &matrix)) {
        return Frustum_ContainsBox(&tr.viewDef.frustum, &bounds, &matrix);
    }

    radius = MAX(entity->radius * MAX(entity->scale, 1.0f), 16.0f);
    return Frustum_ContainsSphere(&tr.viewDef.frustum, &(sphere3_t){
        .center = entity->origin,
        .radius = radius,
    });
}

/* WC3's alpha pass can reuse the outer opaque pass's frustum result rather
 * than revisiting offscreen models. Store by SCENE SLOT, never entity number:
 * transient model children can carry the same number as their parent.
 * The generation avoids clearing 16,000 bytes on every view (including UI
 * portraits); a second view or an interrupted pass cannot reuse old results. */
static struct {
    bool active;
    uint16_t generation;
    uint16_t slot_generation[MAX_GAME_ENTITIES];
    uint8_t slot_visible[MAX_GAME_ENTITIES];
    renderEntity_t const *scene;
    uint32_t count, time, rdflags;
    mat4_t view_projection;
    frustum3_t frustum;
} solid_visibility;

void R_SolidVisibilityBegin(void) {
    if (++solid_visibility.generation == 0) {
        memset(solid_visibility.slot_generation, 0, sizeof(solid_visibility.slot_generation));
        solid_visibility.generation = 1;
    }
    solid_visibility.active = true;
    solid_visibility.scene = tr.viewDef.entities;
    solid_visibility.count = tr.viewDef.num_entities;
    solid_visibility.time = tr.viewDef.time;
    solid_visibility.rdflags = tr.viewDef.rdflags;
    solid_visibility.view_projection = tr.viewDef.viewProjectionMatrix;
    solid_visibility.frustum = tr.viewDef.frustum;
}

void R_SolidVisibilityEnd(void) {
    solid_visibility.active = false;
}

/* Check the view only once at the start of the alpha pass; no matrix memcmp
 * or pointer arithmetic is needed per alpha entity. A negative status means
 * unknown (e.g. a camera-only view or r_entities=0) and must NOT be culled. */
bool R_SolidVisibilityMatchesView(void) {
    return solid_visibility.active &&
           solid_visibility.scene == tr.viewDef.entities &&
           solid_visibility.count == tr.viewDef.num_entities &&
           solid_visibility.time == tr.viewDef.time &&
           solid_visibility.rdflags == tr.viewDef.rdflags &&
           !memcmp(&solid_visibility.view_projection, &tr.viewDef.viewProjectionMatrix,
                   sizeof(solid_visibility.view_projection)) &&
           !memcmp(&solid_visibility.frustum, &tr.viewDef.frustum,
                   sizeof(solid_visibility.frustum));
}

int R_SolidVisibilityAt(uint32_t index) {
    if (index >= MAX_GAME_ENTITIES ||
        solid_visibility.slot_generation[index] != solid_visibility.generation)
        return -1;
    return solid_visibility.slot_visible[index] != 0;
}

int R_SolidVisibilityForEntity(renderEntity_t const *entity) {
    uintptr_t const base = (uintptr_t)solid_visibility.scene;
    uintptr_t const address = (uintptr_t)entity;
    size_t const bytes = (size_t)solid_visibility.count * sizeof(*solid_visibility.scene);
    uintptr_t offset;
    if (!entity || !R_SolidVisibilityMatchesView() || address < base) return -1;
    offset = address - base;
    if (offset >= bytes || offset % sizeof(*solid_visibility.scene)) return -1;
    return R_SolidVisibilityAt((uint32_t)(offset / sizeof(*solid_visibility.scene)));
}

static void R_SolidVisibilityRecord(uint32_t index, bool visible) {
    if (!solid_visibility.active || tr.render_phase != RENDER_PHASE_SOLID ||
        index >= MAX_GAME_ENTITIES ||
        solid_visibility.scene != tr.viewDef.entities ||
        solid_visibility.count != tr.viewDef.num_entities) return;
    solid_visibility.slot_generation[index] = solid_visibility.generation;
    solid_visibility.slot_visible[index] = visible;
}

static void R_DrawUberSplats(void);
static void R_DrawEntityShadows(bool shad);

void R_DrawEntities(void) {
    static uint8_t prev_state[MAX_GAME_ENTITIES];
    static uint8_t state[MAX_GAME_ENTITIES]; /* static: avoid a 16 KB stack frame on every entity pass */
    static bool initialized = false;
    int debug_entities = R_DebugEntities();
    uint32_t const overlay = tr.render_phase == RENDER_PHASE_SOLID && tr.viewDef.num_splat_rects
        ? tr.viewDef.splat_before_entity : 0;
    uint32_t drawn = 0;
    uint32_t culled = 0;

    if (!R_CvarEnabled("r_entities", "1")) {
        R_SolidVisibilityEnd(); /* alpha must treat unrecorded entries as unknown */
        return;
    }
    if (debug_entities) {
        memset(state, 0, sizeof(state));
    } else {
        initialized = false;
    }

    /* Classic draws each entity's shadow texture; real-time casts every model into the depth map instead.
     * Both at once gave every object two shadows pointing different ways (see model-shader.md). */
    shadowMode_t const shadows = R_ShadowMode();
    bool shad = shadows != SHADOWS_OFF;

    if (tr.render_phase == RENDER_PHASE_SOLID) {
        R_DrawUberSplats();
        R_DrawEntityShadows(shadows == SHADOWS_CLASSIC);
    }

    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *ent = tr.viewDef.entities+i;
        /* Ground feedback used to disappear under solid models. Overlay those already
         * drawn, keeping depth intact for the opaque cursor model that follows. */
        if (overlay && i == overlay) {
            /* Units wait in instanced batches until here; drawn after the overlay, they covered it (#2769). */
            R_FinishEntities();
            R_Call(glDisable, GL_DEPTH_TEST);
            R_DrawSplatRects();
            R_Call(glEnable, GL_DEPTH_TEST);
        }
        R_UpdateEntityPresentation(ent);
        bool in_view = R_EntityInView(ent);
        R_SolidVisibilityRecord(i, in_view);

        if (debug_entities && ent->number < MAX_GAME_ENTITIES) {
            state[ent->number] = in_view ? 2 : 1;
        }
        if (in_view) {
            drawn++;
            R_DrawEntity(ent, shad);
        } else {
            culled++;
        }
    }
    R_FinishEntities();

    if (debug_entities) {
        if (initialized) {
            FOR_LOOP(i, MAX_GAME_ENTITIES) {
                if (prev_state[i] == state[i]) {
                    continue;
                }
                if (!prev_state[i] && state[i]) {
                    fprintf(stderr,
                            "R entity entered frame_time=%u ent=%u state=%s\n",
                            (unsigned)tr.viewDef.time,
                            (unsigned)i,
                            state[i] == 2 ? "drawn" : "culled");
                } else if (prev_state[i] && !state[i]) {
                    fprintf(stderr,
                            "R entity left frame_time=%u ent=%u prev=%s\n",
                            (unsigned)tr.viewDef.time,
                            (unsigned)i,
                            prev_state[i] == 2 ? "drawn" : "culled");
                } else {
                    fprintf(stderr,
                            "R entity cull-change frame_time=%u ent=%u %s->%s\n",
                            (unsigned)tr.viewDef.time,
                            (unsigned)i,
                            prev_state[i] == 2 ? "drawn" : "culled",
                            state[i] == 2 ? "drawn" : "culled");
                }
            }
        }
        if (debug_entities > 1) {
            fprintf(stderr,
                    "R entity summary frame_time=%u view=%u drawn=%u culled=%u\n",
                    (unsigned)tr.viewDef.time,
                    (unsigned)tr.viewDef.num_entities,
                    (unsigned)drawn,
                    (unsigned)culled);
        }
        memcpy(prev_state, state, sizeof(prev_state));
        initialized = true;
    }
}

void R_DrawSplatRects(void) {
    static renderSplatRect_t merged[MAX_RENDER_SPLAT_RECTS];
    vec2_t const uv0 = { 0, 0 }, uv1 = { 1, 1 };
    uint32_t const count = MIN(tr.viewDef.num_splat_rects, (uint32_t)MAX_RENDER_SPLAT_RECTS);
    uint32_t num_merged = 0;

    if (!count || !tr.viewDef.splat_rects) {
        return;
    }

    /* Coalesce adjacent same-color placement grid cells into maximal rectangles
     * (vertical runs first, then matching horizontal spans) so a 12x12 footprint
     * submits a handful of terrain splats instead of 144 per-cell quads. */
    uint32_t i = 0;
    while (i < count) {
        renderSplatRect_t run = tr.viewDef.splat_rects[i++];
        if (run.maxs.x <= run.mins.x || run.maxs.y <= run.mins.y) continue;
        while (i < count) {
            renderSplatRect_t const *next = tr.viewDef.splat_rects + i;
            if (next->mins.x != run.mins.x || next->maxs.x != run.maxs.x ||
                next->mins.y != run.maxs.y ||
                memcmp(&next->color, &run.color, sizeof(run.color)) != 0)
                break;
            run.maxs.y = next->maxs.y;
            i++;
        }
        bool combined = false;
        FOR_LOOP(p, num_merged) {
            renderSplatRect_t *prev = merged + p;
            if (prev->maxs.x == run.mins.x && prev->mins.y == run.mins.y &&
                prev->maxs.y == run.maxs.y &&
                memcmp(&prev->color, &run.color, sizeof(run.color)) == 0) {
                prev->maxs.x = run.maxs.x;
                combined = true;
                break;
            }
        }
        if (!combined) merged[num_merged++] = run;
    }

    R_BeginSplatBatch(R_SPLAT_SHADER(&tr.shader_splat));
    FOR_LOOP(m, num_merged) {
        renderSplatRect_t const *rect = merged + m;
        box3_t bounds;

        if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL)) {
            bounds = (box3_t){
                .min = { rect->mins.x, rect->mins.y, -4096.0f },
                .max = { rect->maxs.x, rect->maxs.y, 4096.0f },
            };
            if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &bounds)) {
                continue;
            }
        }
        R_AddRectSplatUV(&MAKE(rectSplatParams_t, .mins = &rect->mins, .maxs = &rect->maxs,
            .uv_mins = &uv0, .uv_maxs = &uv1, .texture = tr.texture[TEX_WHITE],
            .shader = R_SPLAT_SHADER(&tr.shader_splat), .color = rect->color, .transient = true));
    }
    R_EndSplatBatch();
}

void R_DrawDecals(void) {
    vec2_t const uv0 = { 0, 0 }, uv1 = { 1, 1 };
    /* Consecutive decals preserve array order and share texture/shader state. */
    R_BeginSplatBatch(R_SPLAT_SHADER(&tr.shader_splat));
    FOR_LOOP(i, tr.viewDef.num_decals) {
        renderDecal_t const *decal = tr.viewDef.decals + i;
        box3_t bounds;

        if (!decal->texture || decal->radius <= 0.0f || decal->supported) {
            continue;
        }
        if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL)) {
            bounds = (box3_t){
                .min = { decal->origin.x - decal->radius, decal->origin.y - decal->radius, -4096.0f },
                .max = { decal->origin.x + decal->radius, decal->origin.y + decal->radius, 4096.0f },
            };
            if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &bounds)) {
                continue;
            }
        }
        vec2_t const mins = { decal->origin.x - decal->radius, decal->origin.y - decal->radius };
        vec2_t const maxs = { decal->origin.x + decal->radius, decal->origin.y + decal->radius };
        R_AddRectSplatUV(&(rectSplatParams_t){ .mins = &mins, .maxs = &maxs, .uv_mins = &uv0, .uv_maxs = &uv1,
                                               .texture = decal->texture, .shader = R_DecalShader(decal), .color = decal->color });
    }
    R_EndSplatBatch();
}

uint32_t selCircles[NUM_SELECTION_CIRCLES] = { 100, 300, 100000 };

/* Building ground textures (ubersplats) are ground: they take the shadows of the ground (R_ShadeGround) and go down
 * before the Classic shadows that lie on them.
 * Drawn per entity after the batched shadows (34a556f2), each one covered the part of its own building's shadow and
 * of every unit shadow lying on it: a building's shadow then started at the edge of its ground texture. */
static void R_DrawUberSplats(void) {
    bool const shaded = R_ShadeGround(true);
    tr.shader_default.state.scene.groundGain = (vec2_t){ 1, 0 }; /* the game's own pictures, as bright as its own ground */
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *ent = tr.viewDef.entities + i;
        if (R_ShouldRenderUberSplat(ent) && R_EntityInView(ent)) {
            R_SetSplatLighting(&ent->origin, ent->splatsize);
            R_RenderSplat((vec2_t const *)&ent->origin, ent->splatsize, ent->splat,
                          R_SPLAT_SHADER(&tr.shader_default), COLOR32_WHITE);
        }
    }
    tr.shader_default.state.scene.groundGain = tr.scene.groundGain;
    if (shaded) R_ShadeGround(false);
}

/* 0..255; how much a classic shadow texture darkens the ground, dst * (1 - a). Shadow.blp is 191 of 255 opaque at most,
 * and 1.29.2's ground keeps 0.51 of its light there (#3188). It was 128, a guess, which left 0.62. */
#define R_SHADOW_ALPHA 167

/* The colour every classic shadow splat darkens the ground with. Fix (#2278): an entity the game marks fade_shadow
 * (an invisible unit, for its owner) weighs it by its tint's alpha too; it used to stay whole whatever the tint. */
color32_t R_ShadowColor(renderEntity_t const *entity) {
    uint32_t const a = entity->fade_shadow && entity->tint_valid ? entity->tint.a : 255;
    return MAKE(color32_t, 0, 0, 0, (uint8_t)((R_SHADOW_ALPHA * a + 127) / 255));
}

static void R_DrawEntityShadow(renderEntity_t const *entity, vec2_t const *origin, bool shad) {
    texture_t const *shadow = entity->shadow;
    box3_t bounds;

    vec2_t mins = {0}, maxs = {0};
    if (!shad || (entity->flags & RF_NO_SHADOW)) return;
    if (shadow) {
        if (entity->shadow_rect.w > 0 && entity->shadow_rect.h > 0) {
            mins = (vec2_t){origin->x - entity->shadow_rect.x, origin->y - entity->shadow_rect.y};
            maxs = (vec2_t){mins.x + entity->shadow_rect.w, mins.y + entity->shadow_rect.h};
        } else {
            int pivot_x = (int)(shadow->width * 0.3f + 0.5f);
            int pivot_y = (int)(shadow->height * 0.7f + 0.5f);
            mins = (vec2_t){origin->x - pivot_x * 32.0f, origin->y - (shadow->height - pivot_y) * 32.0f};
            maxs = (vec2_t){mins.x + shadow->width * 32.0f, mins.y + shadow->height * 32.0f};
        }
    }
    if (R_RenderShadow(entity, origin, &(rect_t){mins.x, mins.y, maxs.x-mins.x, maxs.y-mins.y})) return;
    if (!shadow || !tr.world) return;

    if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL)) {
        bounds = (box3_t){
            .min = { mins.x, mins.y, entity->origin.z - 32.0f },
            .max = { maxs.x, maxs.y, entity->origin.z + 32.0f },
        };
        if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &bounds)) {
            return;
        }
    }
    R_AddRectSplat(&mins, &maxs, shadow, R_ShadowColor(entity));
}

/* One shadow to draw: its texture is the sort key, the scene slot keeps the order inside a texture. */
typedef struct { uintptr_t texture; uint32_t slot; } shadowOrder_t;

static int R_CompareShadowOrder(void const *a, void const *b) {
    shadowOrder_t const *lhs = a, *rhs = b;
    if (lhs->texture != rhs->texture) return lhs->texture < rhs->texture ? -1 : 1;
    return lhs->slot < rhs->slot ? -1 : lhs->slot > rhs->slot;
}

/* Unit shadows are ground decals that share one shader and differ only by
 * texture and rect.  Drawing each in isolation re-uploaded the vertex buffer
 * and re-issued all splat GL state per unit; batching them across the scene
 * collapses runs of same-texture shadows into one upload + draw (flushing on
 * texture change or buffer capacity), instead of one per unit.
 * Shadows draw grouped by texture: a mixed crowd in scene order changed
 * texture at almost every unit, which made the batch one draw per unit (2,000
 * draws for 2,000 footmen, grunts, ghouls and archers). A shadow darkens with a
 * constant colour and alpha (dst * (1 - a)), so overlapping shadows give the
 * same image in any order. */
#define R_SHADOW_BUCKETS 64 // textures; distinct visible shadow textures grouped in O(N) without qsort

static void R_DrawEntityShadows(bool shad) {
    static shadowOrder_t overflow[MAX_GAME_ENTITIES];
    static uint32_t next_slot[MAX_GAME_ENTITIES];
    struct { texture_t const *tex; uint32_t head, tail; } buckets[R_SHADOW_BUCKETS];
    uint32_t nbuckets = 0, noverflow = 0;
    uint32_t const limit = MIN(tr.viewDef.num_entities, (uint32_t)MAX_GAME_ENTITIES);
    if (!shad) return;
    FOR_LOOP(i, limit) {
        renderEntity_t const *ent = tr.viewDef.entities + i;
        if ((ent->flags & (RF_HIDDEN | RF_NO_SHADOW)) || !ent->model || !ent->shadow) continue;
        uint32_t b = 0;
        for (; b < nbuckets; b++) if (buckets[b].tex == ent->shadow) break;
        if (b < nbuckets) {
            next_slot[buckets[b].tail] = i;
            buckets[b].tail = i;
            next_slot[i] = UINT32_MAX;
        } else if (nbuckets < R_SHADOW_BUCKETS) {
            buckets[nbuckets++] = (__typeof__(*buckets)){ .tex = ent->shadow, .head = i, .tail = i };
            next_slot[i] = UINT32_MAX;
        } else {
            overflow[noverflow++] = (shadowOrder_t){ .texture = (uintptr_t)ent->shadow, .slot = i };
        }
    }
    if (!nbuckets && !noverflow) return;
    R_BeginSplatBatch(R_SPLAT_SHADER(&tr.shader_shadowSplat));
    FOR_LOOP(b, nbuckets) {
        for (uint32_t slot = buckets[b].head; slot != UINT32_MAX; slot = next_slot[slot]) {
            renderEntity_t const *ent = tr.viewDef.entities + slot;
            R_DrawEntityShadow(ent, (vec2_t const *)&ent->origin, shad);
        }
    }
    if (noverflow) {
        qsort(overflow, noverflow, sizeof(*overflow), R_CompareShadowOrder);
        FOR_LOOP(i, noverflow) {
            renderEntity_t const *ent = tr.viewDef.entities + overflow[i].slot;
            R_DrawEntityShadow(ent, (vec2_t const *)&ent->origin, shad);
        }
    }
    R_EndSplatBatch();
}

/* The game authored the relation per viewer; its renderer loaded the colours from the game's data. */
static color32_t R_RingColor(renderEntity_t const *entity, int kind) {
    int const rel = entity->flags & RF_HOSTILE ? RING_HOSTILE : entity->flags & RF_NEUTRAL ? RING_NEUTRAL : RING_FRIEND;
    return tr.ring_color[kind][rel];
}

/* A flat ring lies on water or a walkable destructable or hangs in the air under a flyer. */
static bool R_EntityRingIsFlat(renderEntity_t const *entity) {
    return R_EntityNeedsSupportedOverlay(entity) || R_EntityRingLift(entity) > 0;
}

/* The square of a ring around an entity; one that is not flat follows the terrain. The viewer's own ring and the marks
 * outside it (r_marks.c) both come here, so they always lie at one height. */
void R_RenderRing(renderEntity_t const *entity, ringDraw_t const *ring) {
    vec2_t const at = { entity->origin.x, entity->origin.y };
    if (R_EntityRingIsFlat(entity)) {
        vec2_t const mins = { at.x - ring->radius, at.y - ring->radius };
        vec2_t const maxs = { at.x + ring->radius, at.y + ring->radius };
        R_RenderFlatRectSplat(&mins, &maxs, R_EntitySupportRingZ(entity) + R_EntityRingLift(entity), ring->texture,
                              ring->shader, ring->color);
    } else {
        R_RenderSplat(&at, ring->radius, ring->texture, ring->shader, ring->color);
    }
}

/* One of the viewer's own rings under an entity, from the texture of its size. */
static void R_RenderEntityRing(renderEntity_t const *entity, color32_t color) {
    float const radius = R_SelectionRadius(entity);
    FOR_LOOP(i, NUM_SELECTION_CIRCLES) {
        if ((radius * 2) > selCircles[i]) continue;
        R_RenderRing(entity, &(ringDraw_t){ .radius = radius, .texture = tr.texture[TEX_SELECTION_CIRCLE+i],
                                            .shader = R_SPLAT_SHADER(&tr.shader_splat), .color = color });
        break;
    }
}

static void R_RenderSelectedCircle(renderEntity_t const *entity) {
    if (entity->flags & RF_SELECTED) R_RenderEntityRing(entity, R_RingColor(entity, RING_SELECTED));
}

static void R_RenderEntityIndicator(renderEntity_t const *entity) {
    if (entity->indicator.a) R_RenderEntityRing(entity, entity->indicator);
}

/* Subtle highlight circle for the entity under the mouse cursor; a selected one shows its selection circle instead. */
static void R_RenderHoverHighlight(renderEntity_t const *entity) {
    if (entity->number != tr.viewDef.hover_entity || entity->number == 0 || (entity->flags & RF_SELECTED)) return;
    R_RenderEntityRing(entity, R_RingColor(entity, RING_HOVER));
}

void R_DrawEntity(renderEntity_t const *entity, bool shad) {
    if ((entity->flags & RF_HIDDEN) || !entity->model)
        return;

    /* The depth pass draws casters only. */
    if (tr.render_phase == RENDER_PHASE_LIGHTS) {
        if (tr.early_depth || (shad && !(entity->flags & RF_NO_SHADOW)))
            R_RenderModel(entity);
        return;
    }

    R_RenderModel(entity);
}

/* Every ring under an entity and the decals on a raised surface, after the water and all blended model layers.
 * Fix (#3130): a ring on the ground used to draw with its model, so water hid the ring of a unit on the bed and a blended
 * layer tinted it. In 1.29.2 both show in their own colour, hidden by solid models alone. */
void R_DrawEntityOverlays(void) {
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        if ((entity->flags & RF_HIDDEN) || !entity->model) continue;
        R_RenderSelectedCircle(entity);
        R_RenderHoverHighlight(entity);
        R_RenderEntityIndicator(entity);
    }
    R_DrawAirMarks();
    R_DrawMarks();
    FOR_LOOP(i, tr.viewDef.num_decals) {
        renderDecal_t const *decal = tr.viewDef.decals + i;
        if (!decal->texture || decal->radius <= 0.0f || !decal->supported) continue;
        R_RenderSupportedDecal(decal);
    }
}
