#include "r_mdx.h"
#include "renderer/r_local.h"
#include "renderer/r_shader.h"
#include "../w3m/r_war3map.h"
#include <stdlib.h>
#include <string.h>

/* Crowd rendering: one glDrawElementsInstanced per (model, geoset, layer, texture) instead of one
 * glDrawElements per entity per layer.
 *
 * Instance texture (RGBA32F, BZ_INSTANCE_ROW_TEXELS texels per row, one texel array folded into rows):
 *   instance  = model matrix (3 texels)
 *   palette   = bone palette (palette_size matrices, 3 texels each), one per instance or shared by every
 *               instance of a pose sample (MDLX_BindPoseSample)
 *   record    = colour multiplier, then (instance texel, palette texel, boundary weight) (MDX_INSTANCE_RECORD_TEXELS)
 * Instances and palettes are written while entities are submitted; records are appended, in batch order,
 * when the queued draws flush. A batch passes the index of its first record and its geoset's palette
 * offset. The instanced vertex shader (BZ_USE_INSTANCING in sd_model) does the rest.
 *
 * The view's first pass writes every eligible entity's pose and remembers it by scene slot: the shadow pass with
 * real-time shadows (its opaque and alpha-keyed layers into the depth map), else the solid pass. The later passes
 * draw from that pose, so a pose is evaluated at most once per view for any crowd size. */

#define MDX_INSTANCE_TEXTURES 3 // textures; ring, so a view's upload never waits on the GPU reading the last frame's
#define MDX_INSTANCE_MAX_ROWS 2048 // rows; 2M texels (32 MB staging) caps one view, about 10,000 footman-sized poses
#define MDX_INSTANCE_DRAWS_MIN 1024 // draw entries; first allocation of the per-view queue, doubled when full
#define MDX_INSTANCE_TEXELS_MIN (64 * BZ_INSTANCE_ROW_TEXELS) // texels; first staging allocation, doubled when full
#define MDX_INSTANCE_TEXTURE_UNIT 3 // texture unit of u_instances: sd_model's fourth sampler after diffuse, shadow, FOW

/* One geoset layer of one entity, waiting for its batch. */
typedef struct mdxInstanceDraw_s {
    mdxModel_t const *model;
    mdxGeoset_t const *geoset, *mesh; /* mesh: the geoset or its coarse one */
    mdxMaterial_t const *material;
    texture_t const *texture;
    uint32_t layer, base, palette, seq, lights; /* lights: MDLX_LightSet */
    bool unshaded;
    bool whole; /* an alpha-keyed layer whose picture has no holes (MDLX_IsWhole): drawn as a solid one */
    float boundary; /* R_W3BoundaryObject: the record's second texel carries it to v_boundary */
    vec4_t color;
    mdxHdLayer_t hd;
} mdxInstanceDraw_t;

/* Per-view crowd state, owned by the WC3 world view (R_DrawWorld .. R_DrawAlphaSurfaces). */
typedef struct {
    uint32_t head, tail, count;
} mdxInstanceBatch_t;

#define MDX_BATCH_HASH_SLOTS 512u // slots; open-addressed batch table for O(N) grouping of queued instanced draws

static struct {
    bool active, full_logged, queried; /* queried: max_rows read from this GL context */
    render_phase_t phase; /* phase of the queued draws */
    uint16_t epoch;
    uint16_t scene_epoch[MAX_GAME_ENTITIES];
    uint32_t scene_base[MAX_GAME_ENTITIES]; /* texel index of the scene slot's instance this view */
    uint32_t scene_palette[MAX_GAME_ENTITIES]; /* texel index of its bone palette */
    uint16_t light_epoch[MAX_GAME_ENTITIES];
    uint32_t scene_lights[MAX_GAME_ENTITIES]; /* its MDLX_LightSet, once a pass with light asked */
    uint32_t lit; /* the light set the shader holds */
    vec4_t *texels;
    uint32_t count, capacity, uploaded, reserved; /* reserved: record texels the queued draws will need */
    mdxInstanceDraw_t *draws;
    uint32_t *draw_next; /* per-draw singly linked list within its batch, same capacity as draws */
    uint32_t ndraws, draw_capacity, seq;
    uint32_t textures[MDX_INSTANCE_TEXTURES], rows[MDX_INSTANCE_TEXTURES], current, max_rows;
    mdxInstanceStats_t stats;
} inst;

/* GL_MAX_TEXTURE_SIZE bounds the rows. GLSL 1.20 has neither texelFetch nor gl_InstanceID, so builds for
 * it (GLSL=120) keep every model on the single path. */
static uint32_t MDLX_InstanceMaxRows(void) {
#ifdef BZ_GLSL_120
    return 0;
#else
    GLint size = 0;
    R_Call(glGetIntegerv, GL_MAX_TEXTURE_SIZE, &size);
    if (size < BZ_INSTANCE_ROW_TEXELS) {
        fprintf(stderr, "MDX instances: GL_MAX_TEXTURE_SIZE %d is below %d; instancing off\n", size,
                BZ_INSTANCE_ROW_TEXELS);
        return 0;
    }
    return MIN((uint32_t)size, (uint32_t)MDX_INSTANCE_MAX_ROWS);
#endif
}

/* World views only: portraits, cursors and UI sprites draw a handful of models through the single path.
 * r_mdx_instancing 0 draws every model one by one (comparison runs). */
void MDLX_InstanceBegin(void) {
    if (!inst.queried) {
        inst.max_rows = MDLX_InstanceMaxRows();
        inst.queried = true;
    }
    if (++inst.epoch == 0) {
        memset(inst.scene_epoch, 0, sizeof(inst.scene_epoch));
        memset(inst.light_epoch, 0, sizeof(inst.light_epoch));
        inst.epoch = 1;
    }
    inst.active = inst.max_rows && R_CvarEnabled("r_mdx_instancing", "1") &&
        !(tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_USE_ENTITY_CAMERA | RDF_UI_SPRITE));
    inst.count = inst.uploaded = inst.reserved = inst.ndraws = inst.seq = 0;
    if (inst.active) inst.current = (inst.current + 1) % MDX_INSTANCE_TEXTURES; /* portraits upload nothing */
    inst.stats = (mdxInstanceStats_t){0};
    MDLX_LightSetsBegin();
}

void MDLX_InstanceEnd(void) {
    static uint32_t stats_start, frames;
    static mdxInstanceStats_t sum;
    if (inst.ndraws) MDLX_InstanceFlush(); /* a view that skipped its alpha flush still draws */
    if (inst.active) {
        uint32_t const now = SDL_GetTicks();
        frames++;
        sum.instances += inst.stats.instances; sum.shared += inst.stats.shared; sum.reused += inst.stats.reused;
        sum.records += inst.stats.records; sum.batches += inst.stats.batches; sum.refused += inst.stats.refused;
        if (!stats_start) stats_start = now;
        if (now - stats_start >= 1000) {
            if (ri.CvarString && atoi(ri.CvarString("r_stats", "0")))
                fprintf(stderr, "[MDX_INSTANCES] frames=%u instances=%.1f shared=%.1f reused=%.1f records=%.1f "
                        "batches=%.1f refused=%.1f\n", frames, (double)sum.instances / frames,
                        (double)sum.shared / frames, (double)sum.reused / frames,
                        (double)sum.records / frames, (double)sum.batches / frames, (double)sum.refused / frames);
            stats_start = now; frames = 0; sum = (mdxInstanceStats_t){0};
        }
    }
    inst.active = false;
}

mdxInstanceStats_t MDLX_InstanceStats(void) { return inst.stats; }

void MDLX_InstanceShutdown(void) {
    FOR_LOOP(i, MDX_INSTANCE_TEXTURES) {
        if (inst.textures[i]) R_DeleteGLTextures(1, &inst.textures[i]);
    }
    if (inst.texels) ri.MemFree(inst.texels);
    if (inst.draws) ri.MemFree(inst.draws);
    if (inst.draw_next) ri.MemFree(inst.draw_next);
    memset(&inst, 0, sizeof(inst));
    MDLX_ReleasePoseSamples();
}

/* Staging grows by doubling up to the texture's capacity; false means the view is full. */
static bool MDLX_InstanceReserve(uint32_t texels) {
    uint32_t const limit = inst.max_rows * BZ_INSTANCE_ROW_TEXELS;
    uint32_t need = inst.count + inst.reserved + texels, capacity;
    vec4_t *grown;
    if (need > limit) return false;
    if (need <= inst.capacity) return true;
    for (capacity = MAX(inst.capacity, MDX_INSTANCE_TEXELS_MIN); capacity < need; capacity *= 2) {}
    capacity = MIN(capacity, limit);
    grown = ri.MemAlloc((long)(capacity * sizeof(*grown)));
    if (!grown) {
        fprintf(stderr, "MDX instances: cannot allocate %u texels of staging\n", capacity);
        return false;
    }
    if (inst.texels) {
        memcpy(grown, inst.texels, inst.count * sizeof(*grown));
        ri.MemFree(inst.texels);
    }
    inst.texels = grown;
    inst.capacity = capacity;
    return true;
}

static void MDLX_InstanceWriteMatrix(vec4_t *out, mat4_t const *m) {
    FOR_LOOP(row, MDX_INSTANCE_MATRIX_TEXELS)
        out[row] = (vec4_t){ m->v[row], m->v[4 + row], m->v[8 + row], m->v[12 + row] };
}

/* Write an affine 3x4 copy of the instance's matrix, then bind its pose through the sample table (the pose
 * stays bound for particles and attachments) and write its palette unless the sample shares one. The palette
 * mirrors MDLX_BindGeosetMatrixPalette for every geoset in turn. */
static void MDLX_InstanceWritePose(mdxEntityDraw_t const *draw, uint32_t *base, uint32_t *palette) {
    mdxModel_t const *model = draw->model;
    mdxPose_t const pose = { .model = model, .transform = draw->transform,
                             .frame = draw->entity->frame, .oldframe = draw->entity->oldframe };
    mat4_t bone;
    vec4_t *out;
    *base = inst.count;
    MDLX_InstanceWriteMatrix(inst.texels + inst.count, draw->transform);
    inst.count += MDX_INSTANCE_MATRIX_TEXELS;
    inst.stats.instances++;
    if (MDLX_BindPoseSample(&pose, palette) == MDLX_SAMPLE_SHARED) {
        inst.stats.shared++;
        return;
    }
    *palette = inst.count;
    out = inst.texels + inst.count;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        uint32_t const count = MAX(1u, MIN((uint32_t)MAX(geoset->num_matrixPalette, 0), (uint32_t)BZ_BONE_PALETTE_MAX));
        FOR_LOOP(i, count) {
            MDLX_PaletteMatrix(model, geoset, i, &bone);
            MDLX_InstanceWriteMatrix(out, &bone);
            out += MDX_INSTANCE_MATRIX_TEXELS;
        }
    }
    inst.count += MDX_INSTANCE_MATRIX_TEXELS * model->palette_size;
    MDLX_SetPoseSamplePalette(*palette);
}

/* Whether an alpha key leaves out nothing of a picture. The Reforged art marks nearly every material as a cutout, also the
 * walls of a tower, and the chip does more for one: it asks each pixel's alpha before it knows the depth, and blends. A
 * shadow needs only what the key keeps, the picture itself texels that hide all behind them. */
static bool MDLX_IsWhole(texture_t const *texture, bool shadow) {
    return texture && texture->least_alpha >= (shadow ? 192 : 255);
}

static bool MDLX_InstanceQueue(mdxInstanceDraw_t const *draw) {
    if (inst.ndraws == inst.draw_capacity) {
        uint32_t const capacity = MAX(inst.draw_capacity * 2, MDX_INSTANCE_DRAWS_MIN);
        mdxInstanceDraw_t *grown = ri.MemAlloc((long)(capacity * sizeof(*grown)));
        uint32_t *grown_next = ri.MemAlloc((long)(capacity * sizeof(*grown_next)));
        if (!grown || !grown_next) {
            if (grown) ri.MemFree(grown);
            if (grown_next) ri.MemFree(grown_next);
            fprintf(stderr, "MDX instances: cannot allocate %u queued draws\n", capacity);
            return false;
        }
        if (inst.draws) {
            memcpy(grown, inst.draws, inst.ndraws * sizeof(*grown));
            ri.MemFree(inst.draws);
        }
        if (inst.draw_next) ri.MemFree(inst.draw_next);
        inst.draws = grown;
        inst.draw_next = grown_next;
        inst.draw_capacity = capacity;
    }
    inst.draws[inst.ndraws++] = *draw;
    inst.reserved += MDX_INSTANCE_RECORD_TEXELS;
    inst.stats.records++;
    return true;
}

/* The lights beside an entity (#1421), chosen once a view. A shadow map has none. */
static uint32_t MDLX_InstanceLights(uint32_t index, mat4_t const *transform) {
    if (tr.render_phase == RENDER_PHASE_LIGHTS) return 0;
    if (inst.light_epoch[index] != inst.epoch) {
        inst.light_epoch[index] = inst.epoch;
        inst.scene_lights[index] = MDLX_LightSet(transform);
    }
    return inst.scene_lights[index];
}

/* Queue an entity's layers for this pass, or return false for the single-draw path. Opaque instance tint
 * only (a translucent instance moves opaque layers to the alpha pass) and the scene's own model (terrain-fitted
 * replacements are map-owned meshes). */
bool MDLX_InstanceSubmit(mdxEntityDraw_t const *draw) {
    renderEntity_t const *entity = draw->entity;
    mdxModel_t const *model = draw->model;
    bool const solid = tr.render_phase != RENDER_PHASE_ALPHA; /* the shadow and solid passes draw opaque layers */
    bool const casts = tr.render_phase == RENDER_PHASE_LIGHTS;
    uint32_t index, base, palette, worst, skin_slot, lights;
    color32_t const color = (entity->tint_valid || entity->tint.a) ? entity->tint : COLOR32_WHITE;

    if (!inst.active || !model->instanced || color.a != 255 || (entity->flags & RF_ADDITIVE) ||
        (entity->flags & (RF_NO_FOGOFWAR | RF_PORTRAIT_LIGHTING)) ||
        !draw->scene->model || draw->scene->model->mdx != model ||
        (index = MDLX_SceneIndex(draw->scene)) == UINT32_MAX ||
        (lights = MDLX_InstanceLights(index, draw->transform)) == MDLX_LIGHT_NO_SET)
        return false;
    if (inst.ndraws && inst.phase != tr.render_phase) MDLX_InstanceFlush();
    inst.phase = tr.render_phase;
    /* Worst case: a new pose plus one record per layer. Refusing here keeps every queued draw drawable. */
    if (model->flags_baked) {
        worst = model->instance_worst_texels;
    } else {
        worst = MDX_INSTANCE_MATRIX_TEXELS * (1 + model->palette_size);
        FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
            mdxMaterial_t const *material = MDLX_GetMaterialAtIndex(geoset, model);
            worst += material ? MDX_INSTANCE_RECORD_TEXELS * (uint32_t)material->num_layers : 0;
        }
    }
    if (!MDLX_InstanceReserve(worst)) {
        if (!inst.full_logged)
            fprintf(stderr, "MDX instances: instance texture full (%u rows); further units draw one by one\n",
                    inst.max_rows);
        inst.full_logged = true;
        inst.stats.refused++;
        return false;
    }
    /* The view's first pass writes the pose (the shadow pass when real-time shadows are on); later passes reuse it. */
    if (inst.scene_epoch[index] == inst.epoch) {
        base = inst.scene_base[index];
        palette = inst.scene_palette[index];
        inst.stats.reused++;
        if (tr.render_phase == RENDER_PHASE_SOLID && MDLX_ParticlesNeedPose(model)) {
            uint32_t shared; /* another model's nodes are bound since the shadow pass */
            MDLX_BindPoseSample(&(mdxPose_t){ .model = model, .transform = draw->transform, .frame = entity->frame,
                                              .oldframe = entity->oldframe }, &shared);
        }
    } else {
        MDLX_InstanceWritePose(draw, &base, &palette);
        inst.scene_epoch[index] = inst.epoch;
        inst.scene_base[index] = base;
        inst.scene_palette[index] = palette;
    }

    texture_t const *skin = MDLX_EntitySkin(entity, model, &skin_slot);
    bool const force_unshaded = (entity->flags & RF_NO_LIGHTING) != 0;
    float const boundary = R_W3BoundaryObject(entity);
    bool const coarse = MDLX_DrawsCoarse(model, draw->transform);
    vec4_t const tint = { BYTE2FLOAT(color.r), BYTE2FLOAT(color.g), BYTE2FLOAT(color.b), 1.0f };
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        mdxMaterial_t const *material = MDLX_GetMaterialAtIndex(geoset, model);
        vec4_t geoset_color;
        if (!material || MDLX_IsBlendedMaterial(material) == solid) continue;
        if (geoset->geosetAnim) {
            geoset_color = MDLX_EvaluateGeosetColor(model, geoset, entity->frame);
            if (geoset_color.w < EPSILON) continue; /* MDLX_IsGeosetVisible */
            geoset_color = (vec4_t){ geoset_color.x * tint.x, geoset_color.y * tint.y, geoset_color.z * tint.z,
                                     geoset_color.w * tint.w };
        } else {
            geoset_color = tint;
        }
        FOR_LOOP(layerID, material->num_layers) {
            mdxMaterialLayer_t const *layer = &material->layers[layerID];
            float alpha;
            /* A layer blended over a solid one casts nothing (MDLX_SetLayerBlend). */
            if (casts && MDLX_IsBlendedLayer(layer)) continue;
            if (tr.early_depth && (layerID || (layer->flags & (MODEL_GEO_NO_DEPTH_TEST | MODEL_GEO_NO_DEPTH_SET)))) continue;
            if (layer->alpha || material->alpha) {
                alpha = MDLX_EvaluateLayerAlpha(model, material, layer, entity->frame);
            } else {
                alpha = isfinite(layer->staticAlpha) ? MIN(MAX(layer->staticAlpha, 0.0f), 1.0f) : 1.0f;
            }
            if (alpha < EPSILON) continue;
            mdxTexture_t const *modeltex = &model->textures[layer->textureId];
            if (MDLX_GlowOff(entity->effect_flags, modeltex)) continue;
            texture_t const *texture = MDLX_GetTexture(model, TEAM_INDEX(entity->team), layer->textureId, modeltex->replaceableID,
                                                       skin, skin_slot);
            mdxHdLayer_t hd;
            MDLX_HdLayer(&(mdxHdSource_t){ .model = model, .layer = layer, .frame = entity->frame, .skin = skin,
                                           .team = TEAM_INDEX(entity->team), .skin_slot = skin_slot, .unit = entity->flags & RF_UNIT },
                         &texture, &hd);
            float const opacity = geoset_color.w * alpha;
            bool const whole = layer->blendMode == BLEND_MODE_ALPHAKEY && opacity >= ALPHA_FULL && MDLX_IsWhole(texture, casts && !tr.early_depth);
            if (casts) { /* what does not reach the depth map must not split a batch */
                hd = (mdxHdLayer_t){ .team = tr.texture[TEX_WHITE] };
                if (whole || R_AlphaCutoff(layer->blendMode) <= 0.0f) texture = tr.texture[TEX_WHITE];
            }
            if (!MDLX_InstanceQueue(&MAKE(mdxInstanceDraw_t, .model = model, .geoset = geoset, .mesh = MDX_DetailMesh(geoset, coarse),
                    .material = material, .layer = layerID, .base = base, .palette = palette, .lights = lights, .seq = inst.seq++,
                    .unshaded = !casts && (force_unshaded || (layer->flags & MODEL_GEO_UNSHADED)), .whole = whole,
                    .boundary = boundary, .texture = texture, .hd = hd,
                    .color = { geoset_color.x, geoset_color.y, geoset_color.z, opacity })))
                return true; /* allocation failure is logged; the entity's remaining layers are lost */
            if (solid) continue;
            mdxScenePlace_t const place = MDLX_LayerPlace(geoset, material, layerID, draw->transform);
            MDLX_SceneAddInstance(inst.ndraws - 1, &place);
        }
    }
    return true;
}

/* Batch order of the solid and shadow passes: geoset, then layer, the order one entity draws them (team-colour layer
 * under its texture), then texture, so a batch is one key run, and submission order inside a batch. */
static int MDLX_CompareInstanceDraws(void const *a, void const *b) {
    mdxInstanceDraw_t const *lhs = a, *rhs = b;
    if (lhs->model != rhs->model) return (uintptr_t)lhs->model < (uintptr_t)rhs->model ? -1 : 1;
    if (lhs->geoset->index != rhs->geoset->index) return lhs->geoset->index < rhs->geoset->index ? -1 : 1;
    if (lhs->mesh != rhs->mesh) return lhs->mesh == lhs->geoset ? -1 : 1;
    if (lhs->layer != rhs->layer) return lhs->layer < rhs->layer ? -1 : 1;
    if (lhs->texture != rhs->texture) return (uintptr_t)lhs->texture < (uintptr_t)rhs->texture ? -1 : 1;
    if (lhs->hd.team != rhs->hd.team) return (uintptr_t)lhs->hd.team < (uintptr_t)rhs->hd.team ? -1 : 1;
    if (lhs->lights != rhs->lights) return lhs->lights < rhs->lights ? -1 : 1;
    if (lhs->whole != rhs->whole) return lhs->whole ? -1 : 1;
    if (lhs->unshaded != rhs->unshaded) return lhs->unshaded < rhs->unshaded ? -1 : 1;
    return lhs->seq < rhs->seq ? -1 : lhs->seq > rhs->seq;
}

static bool MDLX_SameBatch(mdxInstanceDraw_t const *a, mdxInstanceDraw_t const *b) {
    return a->model == b->model && a->mesh == b->mesh && a->layer == b->layer &&
           a->texture == b->texture && a->hd.team == b->hd.team && a->lights == b->lights && a->unshaded == b->unshaded &&
           a->whole == b->whole;
}

/* Upload the texels written since the last flush. Rows are whole, so the first one may be sent again. */
static void MDLX_InstanceUpload(void) {
    uint32_t *texture = &inst.textures[inst.current], *rows = &inst.rows[inst.current];
    uint32_t const used = (inst.count + BZ_INSTANCE_ROW_TEXELS - 1) / BZ_INSTANCE_ROW_TEXELS;
    uint32_t first;

    R_ActiveTexture(GL_TEXTURE0 + MDX_INSTANCE_TEXTURE_UNIT);
    if (!*texture) {
        R_Call(glGenTextures, 1, texture);
        R_BindGLTexture(GL_TEXTURE_2D, *texture);
        /* texelFetch reads only level 0; an incomplete mip chain would read zeros. */
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        R_Call(glTexParameteri, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    }
    R_BindGLTexture(GL_TEXTURE_2D, *texture);
    if (used > *rows) {
        uint32_t grow = MAX(*rows, 16u);
        while (grow < used) grow *= 2;
        *rows = MIN(grow, inst.max_rows);
        R_Call(glTexImage2D, GL_TEXTURE_2D, 0, GL_RGBA32F, BZ_INSTANCE_ROW_TEXELS, (GLsizei)*rows, 0, GL_RGBA,
               GL_FLOAT, NULL);
        inst.uploaded = 0; /* a new image starts empty */
    }
#ifdef BZ_VULKAN
    if (!inst.uploaded) VKR_TextureGrows(); /* from here on the view writes each texel once, or again as it was */
#endif
    first = inst.uploaded / BZ_INSTANCE_ROW_TEXELS;
    if (used > first) {
        /* Staging past inst.count is uninitialised but never addressed by a record. */
        R_Call(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, (GLint)first, BZ_INSTANCE_ROW_TEXELS, (GLsizei)(used - first),
               GL_RGBA, GL_FLOAT, inst.texels + first * BZ_INSTANCE_ROW_TEXELS);
    }
    inst.uploaded = inst.count;
    R_ActiveTexture(GL_TEXTURE0);
}

static uint32_t MDLX_BatchHash(mdxInstanceDraw_t const *d) {
    uintptr_t h = (uintptr_t)d->model ^ ((uintptr_t)d->mesh * 2654435761u) ^ ((uintptr_t)d->texture >> 4);
    h ^= (uintptr_t)d->layer * 2246822519u ^ ((uintptr_t)d->hd.team >> 5) ^ (uintptr_t)d->unshaded ^ (uintptr_t)d->lights * 3266489917u;
    return (uint32_t)((h ^ (h >> 16)) & (MDX_BATCH_HASH_SLOTS - 1u));
}

static int MDLX_CompareBatches(void const *a, void const *b) {
    mdxInstanceBatch_t const *lhs = a, *rhs = b;
    return MDLX_CompareInstanceDraws(&inst.draws[lhs->head], &inst.draws[rhs->head]);
}

/* Write a queued draw's record. Draws that follow each other and share a batch go out together. */
void MDLX_InstanceRecord(uint32_t draw) {
    mdxInstanceDraw_t const *d = &inst.draws[draw];
    inst.texels[inst.count++] = d->color;
    inst.texels[inst.count++] = (vec4_t){ (float)d->base, (float)d->palette, d->boundary, 0.0f };
}

/* Once a pass has written the records of all its queued draws. */
void MDLX_InstanceUploadRecords(void) {
    modelProg_t *shader;
    if (!inst.ndraws) return;
    inst.reserved = 0;
    MDLX_InstanceUpload(); /* leaves inst.textures[inst.current] bound on MDX_INSTANCE_TEXTURE_UNIT */
    shader = R_ModelShaderInstanced();
    MDLX_SetViewState(shader);
    MDLX_SetBatchLighting(shader, inst.lit = 0);
    shader->state.geosetColor = (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
}

/* Draw `count` uploaded records of one batch, the first of them the `record`th of the pass. */
void MDLX_InstanceDraw(uint32_t first, uint32_t record, uint32_t count) {
    mdxInstanceDraw_t const *draw = &inst.draws[first];
    mdxMaterialLayer_t const *layer = &draw->material->layers[draw->layer];
    modelProg_t *shader = R_ModelShaderInstanced();
    uint32_t const vao = MDX_GeosetArray(draw->mesh, layer->coordId);
    uint32_t const start = inst.count - inst.ndraws * MDX_INSTANCE_RECORD_TEXELS;
    if (!vao) {
        fprintf(stderr, "MDX model '%s': layer references unavailable UV channel %d\n", draw->model->info.name,
                layer->coordId);
        return;
    }
    if (!MDLX_ApplyLayerState(&MAKE(mdxLayerState_t, .shader = shader, .model = draw->model, .layer = layer,
            .layerID = draw->layer, .unshaded = draw->unshaded)))
        return;
    if (draw->whole) {
        shader->state.alphaCutoff = 0.0f;
        R_SetAlphaKeyState(false);
        R_Call(glDisable, GL_BLEND);
    }
    if (draw->lights != inst.lit) MDLX_SetBatchLighting(shader, inst.lit = draw->lights);
    shader->state.uvMatrix = MDLX_LayerUVMatrix(draw->model, layer, 0); /* no texture animation */
    shader->state.firstBoneLookupIndex = (float)draw->geoset->palette_ofs;
    shader->state.manyGroups = draw->geoset->num_matrixGroupSizes > 1;
    shader->state.instanceBase = (int)(start + record * MDX_INSTANCE_RECORD_TEXELS);
    R_ActiveTexture(GL_TEXTURE0 + MDX_INSTANCE_TEXTURE_UNIT); /* particles between two batches use the unit too */
    R_BindGLTexture(GL_TEXTURE_2D, inst.textures[inst.current]);
    R_ActiveTexture(GL_TEXTURE0);
    MDLX_BindHdLayer(shader, &draw->hd);
    R_BindTexture(draw->texture, 0);
    R_Call(glBindVertexArray, vao);
    R_StatsDraw(GL_TRIANGLES, draw->mesh->num_triangles, count);
    R_ApplyShader(shader);
    R_Call(glDrawElementsInstanced, GL_TRIANGLES, draw->mesh->num_triangles, GL_UNSIGNED_SHORT,
           (void *)(uintptr_t)draw->mesh->indexofs, (GLsizei)count);
    inst.stats.batches++;
}

bool MDLX_InstanceSameBatch(uint32_t a, uint32_t b) { return MDLX_SameBatch(&inst.draws[a], &inst.draws[b]); }

/* The queued draws are drawn. */
void MDLX_InstanceDrop(void) {
    if (inst.ndraws) MDLX_ResetGeosetState(R_ModelShaderInstanced(), false);
    inst.ndraws = 0;
}

/* Draw the solids queued, one instanced draw per batch, then leave GL as a single model draw would.
 * Group into distinct batches in O(N) via a hash table so qsort orders ~tens of batches instead of
 * thousands of draw records; falls back to full qsort if distinct batches exceed the table. */
void MDLX_InstanceFlush(void) {
    if (!inst.ndraws) return;

    mdxInstanceBatch_t batches[MDX_BATCH_HASH_SLOTS / 2];
    uint16_t table[MDX_BATCH_HASH_SLOTS];
    uint32_t nbatches = 0;
    bool grouped = true;
    memset(table, 0, sizeof(table));
    FOR_LOOP(i, inst.ndraws) {
        mdxInstanceDraw_t const *d = &inst.draws[i];
        uint32_t slot = MDLX_BatchHash(d), probes = 0;
        for (; probes < MDX_BATCH_HASH_SLOTS; probes++, slot = (slot + 1u) & (MDX_BATCH_HASH_SLOTS - 1u)) {
            uint16_t const idx = table[slot];
            if (!idx) {
                if (nbatches >= MDX_BATCH_HASH_SLOTS / 2) { grouped = false; break; }
                batches[nbatches] = (mdxInstanceBatch_t){ .head = i, .tail = i, .count = 1 };
                inst.draw_next[i] = UINT32_MAX;
                table[slot] = (uint16_t)(++nbatches);
                break;
            }
            mdxInstanceBatch_t *b = &batches[idx - 1u];
            if (MDLX_SameBatch(&inst.draws[b->head], d)) {
                inst.draw_next[b->tail] = i;
                b->tail = i;
                inst.draw_next[i] = UINT32_MAX;
                b->count++;
                break;
            }
        }
        if (!grouped || probes == MDX_BATCH_HASH_SLOTS) { grouped = false; break; }
    }

    if (grouped) {
        uint32_t record = 0;
        if (nbatches > 1) qsort(batches, nbatches, sizeof(*batches), MDLX_CompareBatches);
        FOR_LOOP(bi, nbatches)
            for (uint32_t d = batches[bi].head; d != UINT32_MAX; d = inst.draw_next[d]) MDLX_InstanceRecord(d);
        MDLX_InstanceUploadRecords();
        FOR_LOOP(bi, nbatches) {
            MDLX_InstanceDraw(batches[bi].head, record, batches[bi].count);
            record += batches[bi].count;
        }
    } else {
        if (inst.ndraws > 1) qsort(inst.draws, inst.ndraws, sizeof(*inst.draws), MDLX_CompareInstanceDraws);
        FOR_LOOP(i, inst.ndraws) MDLX_InstanceRecord(i);
        MDLX_InstanceUploadRecords();
        for (uint32_t i = 0, next; i < inst.ndraws; i = next) {
            for (next = i + 1; next < inst.ndraws && MDLX_InstanceSameBatch(i, next); next++) {}
            MDLX_InstanceDraw(i, i, next - i);
        }
    }
    MDLX_InstanceDrop();
}
