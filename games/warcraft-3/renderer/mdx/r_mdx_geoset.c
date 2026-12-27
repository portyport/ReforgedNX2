#include "r_mdx.h"
#include "r_mdx_classic.h"
#include "../w3m/r_war3map.h"
#include "renderer/r_emit.h"
#include "renderer/r_game.h"
#include "renderer/r_local.h"
#include "renderer/r_shader.h"
#include <float.h>
#include <stdlib.h>
#include <string.h>

texture_t const *MDLX_GetTexture(mdxModel_t const *model,
                                 uint32_t teamID,
                                 uint32_t textureID,
                                 uint32_t replaceableID,
                                 texture_t const *overrideTexture, uint32_t overrideSlot) {
    mdxTexture_t const *modeltex = &model->textures[textureID];
    switch (replaceableID) {
        case TEXREPL_TEAMCOLOR: return tr.texture[TEX_TEAM_COLOR + teamID];
        case TEXREPL_TEAMGLOW: return tr.texture[TEX_TEAM_GLOW + teamID];
        default:
            if (replaceableID != TEXREPL_NONE && overrideTexture &&
                (!overrideSlot || replaceableID == overrideSlot)) {
                return overrideTexture;
            }
            return modeltex->resolved ? modeltex->resolved : R_FindTextureByID(modeltex->texid);
    }
}

bool MDLX_SetLayerBlend(mdxMaterialLayer_t const *layer, uint32_t layerID) {
    R_SetAlphaKeyState(false);
    /* Blended layers (glows, smoke, water sheets) cast no shadow; opaque and alpha-keyed ones do. */
    switch (tr.render_phase == RENDER_PHASE_LIGHTS ? (int)layer->blendMode : -1) {
        case BLEND_MODE_BLEND:
        case BLEND_MODE_ADD:
        case BLEND_MODE_ADDALPHA:
        case BLEND_MODE_MODULATE:
        case BLEND_MODE_MODULATE_2X:
            return false;
    }
    switch (layer->blendMode) {
        case BLEND_MODE_NONE:
            R_Call(glDisable, GL_BLEND);
            if (layerID == 0) {
                R_Call(glBlendFunc, GL_ONE, GL_ZERO);
            } else {
                R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            }
            R_Call(glDepthMask, GL_TRUE);
            break;
        case BLEND_MODE_ALPHAKEY:
            /* The caller sets its shader's alphaKey; this sets only GL state. */
            R_SetAlphaKeyState(true);
            break;
        case BLEND_MODE_BLEND:
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            R_Call(glDepthMask, GL_FALSE);
            break;
        case BLEND_MODE_ADD: /* Additive and AddAlpha are one to 1.29.2 (#3162): both add the colour by its alpha */
        case BLEND_MODE_ADDALPHA:
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE);
            R_Call(glDepthMask, GL_FALSE);
            break;
        case BLEND_MODE_MODULATE:
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_DST_COLOR, GL_ZERO);
            R_Call(glDepthMask, GL_FALSE);
            break;
        case BLEND_MODE_MODULATE_2X:
            R_Call(glEnable, GL_BLEND);
            R_Call(glBlendFunc, GL_DST_COLOR, GL_SRC_COLOR);
            R_Call(glDepthMask, GL_FALSE);
            break;
        default:
            R_Call(glDisable, GL_BLEND);
            R_Call(glBlendFunc, GL_ONE, GL_ZERO);
            R_Call(glDepthMask, GL_TRUE);
            break;
    }
    return true;
}

void MDLX_ApplyLayerFlags(mdxMaterialLayer_t const *layer) {
    if (layer->flags & MODEL_GEO_TWOSIDED) {
        R_Call(glDisable, GL_CULL_FACE);
    }
    if (layer->flags & MODEL_GEO_NO_DEPTH_TEST) {
        R_Call(glDisable, GL_DEPTH_TEST);
    }
    if (layer->flags & MODEL_GEO_NO_DEPTH_SET) {
        R_Call(glDepthMask, GL_FALSE);
    }
}

bool MDLX_IsBlendedLayer(mdxMaterialLayer_t const *layer) {
    return layer->blendMode >= BLEND_MODE_BLEND;
}

mdxMaterial_t *MDLX_GetMaterialAtIndex(mdxGeoset_t const *geoset, mdxModel_t const *model) {
    mdxMaterial_t *material;
    uint32_t id;
    if (geoset && geoset->material) return geoset->material;
    /* Manually assembled/test models and legacy callers may not have passed
     * through R_LoadModelMDLX's post-parse pointer resolution. */
    material = model ? model->materials : NULL;
    id = geoset ? (uint32_t)geoset->materialID : 0;
    for (; material && id > 0; id--)
        material = material->next;
    return material;
}

bool MDLX_IsGeosetVisible(mdxModel_t const *model,
                          mdxGeoset_t const *geoset,
                          uint32_t frame)
{
    if (geoset->geosetAnim) {
        vec4_t geosetColor = MDLX_EvaluateGeosetColor(model, geoset, frame);
        if (geosetColor.w < EPSILON) {
            return false;
        }
    }
    return true;
}

static mdxTextureAnim_t *MDLX_GetTextureAnimAtIndex(mdxModel_t const *model, uint32_t textureAnimId) {
    mdxTextureAnim_t *textureAnim = model->textureAnims;
    if (textureAnimId == 0xFFFFFFFF) {
        return NULL;
    }
    for (uint32_t id = textureAnimId; textureAnim && id > 0; id--) {
        textureAnim = textureAnim->next;
    }
    return textureAnim;
}

/* Resolve the texture slot used by a layer at the current frame.  Layers with
 * a flipbook (KMTF) track animate their TEXS index over time (e.g. the menu
 * ocean cycling ocean_h.01..30); without evaluating it the layer is stuck on
 * its static base texture and renders wrong (white). */
static uint32_t MDLX_EvaluateLayerTextureId(mdxModel_t const *model,
                                         mdxMaterialLayer_t const *layer,
                                         uint32_t frame) {
    uint32_t textureId = layer->textureId;
    if (layer->flipbook) {
        int value = (int)textureId;
        MDLX_GetModelKeytrackValue(model, layer->flipbook, frame, &value);
        if (value >= 0 && value < model->num_textures) {
            textureId = (uint32_t)value;
        }
    }
    return textureId;
}

mat3_t MDLX_LayerUVMatrix(mdxModel_t const *model, mdxMaterialLayer_t const *layer, uint32_t frame) {
    vec3_t translation = { 0, 0, 0 };
    quaternion_t rotation = { 0, 0, 0, 1 };
    vec3_t scale = { 1, 1, 1 };
    mdxTextureAnim_t const *textureAnim = MDLX_GetTextureAnimAtIndex(model, layer->transformId);

    if (textureAnim) {
        if (textureAnim->translation) {
            MDLX_GetModelKeytrackValue(model, textureAnim->translation, frame, &translation);
        }
        if (textureAnim->rotation) {
            MDLX_GetModelKeytrackValue(model, textureAnim->rotation, frame, &rotation);
        }
        if (textureAnim->scale) {
            MDLX_GetModelKeytrackValue(model, textureAnim->scale, frame, &scale);
        }
    }

    if (!isfinite(translation.x) || !isfinite(translation.y)) {
        translation = (vec3_t){ 0, 0, 0 };
    }
    if (!isfinite(rotation.z) || !isfinite(rotation.w)) {
        rotation = (quaternion_t){ 0, 0, 0, 1 };
    }
    if (!isfinite(scale.x) || !isfinite(scale.y)) {
        scale = (vec3_t){ 1, 1, 1 };
    }

    {
        /* Build the UV affine matrix.  Operations applied in order:
             1. translate by (T.x, T.y)
             2. rotate around UV centre (0.5,0.5) using quaternion zw components
             3. scale around UV centre
           Combined as a mat3: uv_out = (M * vec3(uv, 1)).xy
           Column-major for glUniformMatrix3fv. */
        float c = rotation.w * rotation.w - rotation.z * rotation.z;
        float s = 2.0f * rotation.z * rotation.w;
        float tx = scale.x * (c * (translation.x - 0.5f) - s * (translation.y - 0.5f)) + 0.5f;
        float ty = scale.y * (s * (translation.x - 0.5f) + c * (translation.y - 0.5f)) + 0.5f;
        GLfloat m[9] = { scale.x*c, scale.y*s, 0, -scale.x*s, scale.y*c, 0, tx, ty, 1 };
        mat3_t uv;
        memcpy(&uv, m, sizeof(uv));
        return uv;
    }
}

/* The mean of some nodes' bound matrices, as 1.29.2 moves a vertex by its whole matrix group; identity for no node. */
void MDLX_MeanMatrix(mdxModel_t const *model, int const *nodes, uint32_t count, mat4_t *out) {
    uint32_t valid = 0;
    FOR_LOOP(i, count) {
        if (nodes[i] < 0 || nodes[i] >= MDX_MAX_NODES || !model->nodes[nodes[i]]) continue;
        if (!valid++) *out = node_matrices[nodes[i]];
        else FOR_LOOP(k, 16) out->v[k] += node_matrices[nodes[i]].v[k];
    }
    if (!valid) Matrix4_identity(out);
    if (valid > 1) FOR_LOOP(k, 16) out->v[k] /= (float)valid;
}

/* A geoset without a palette still reads one matrix, at skin index 0: identity. */
void MDLX_PaletteMatrix(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t index, mat4_t *out) {
    mdxPaletteEntry_t const *entry = index < (uint32_t)geoset->num_matrixPalette ? geoset->matrixPalette + index : NULL;
    MDLX_MeanMatrix(model, entry ? MDX_PaletteNodes(geoset, entry) : NULL, entry ? entry->count : 0, out);
}

/* Copy the bound pose's matrices that a geoset's skin refers to and return how many (BZ_BONE_PALETTE_MAX at most). */
uint32_t MDLX_GeosetPalette(mdxModel_t const *model, mdxGeoset_t const *geoset, mat4_t *bones) {
    /* Skin indices are geoset-local (0..num_matrixPalette-1), so only the
     * palette entries the geoset actually references need to reach the shader.
     * Uploading the full BZ_BONE_PALETTE_MAX per geoset was wasted uniform
     * traffic for every draw. */
    uint32_t const count = MIN((uint32_t)geoset->num_matrixPalette, BZ_BONE_PALETTE_MAX);

    FOR_LOOP(i, count) MDLX_PaletteMatrix(model, geoset, i, &bones[i]);
    return count;
}

vec4_t MDLX_EvaluateGeosetColor(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t frame) {
    vec4_t color = { 1.0f, 1.0f, 1.0f, 1.0f };

    if (!geoset->geosetAnim) {
        return color;
    }
    color.w = geoset->geosetAnim->staticAlpha;
    if (!isfinite(color.w)) {
        color.w = 1.0f;
    }
    if (geoset->geosetAnim->alphas) {
        MDLX_GetViewKeytrackValue(model, geoset->geosetAnim->alphas, frame, &color.w);
    }
    if (geoset->geosetAnim->flags & 0x2) {
        vec3_t geosetColor = { 1.0f, 1.0f, 1.0f };

        /* Static GEOA is RGB; animated KGAC is BGR. Normalize before the shared RGB shader upload. */
        MDLX_GetGeosetAnimationStaticColor(geoset->geosetAnim, &geosetColor);
        if (geoset->geosetAnim->colors)
            MDLX_GetAnimatedColorTrackValue(model, geoset->geosetAnim->colors, frame, &geosetColor);
        color.x = geosetColor.x;
        color.y = geosetColor.y;
        color.z = geosetColor.z;
    }
    color.x = MIN(MAX(color.x, 0.0f), 1.0f);
    color.y = MIN(MAX(color.y, 0.0f), 1.0f);
    color.z = MIN(MAX(color.z, 0.0f), 1.0f);
    color.w = MIN(MAX(color.w, 0.0f), 1.0f);
    return color;
}

float MDLX_EvaluateLayerAlpha(mdxModel_t const *model, mdxMaterial_t const *material,
                              mdxMaterialLayer_t const *layer, uint32_t frame) {
    float alpha = layer->staticAlpha;

    if (!isfinite(alpha)) {
        alpha = 1.0f;
    }
    if (layer->alpha) {
        MDLX_GetViewKeytrackValue(model, layer->alpha, frame, &alpha);
    }
    if (material->alpha) {
        float materialAlpha = 1.0f;
        MDLX_GetViewKeytrackValue(model, material->alpha, frame, &materialAlpha);
        alpha *= materialAlpha;
    }
    if (!isfinite(alpha)) {
        alpha = 1.0f;
    }
    if (alpha < 0.0f) {
        alpha = 0.0f;
    } else if (alpha > 1.0f) {
        alpha = 1.0f;
    }
    return alpha;
}

/* Depth, cull, blend, fog and lighting state of one layer, before its draw. The single and the instanced
 * geoset paths share it so that a batch looks exactly like the draws it replaces. False skips the layer
 * (blended layers in the shadow-map pass). */
bool MDLX_ApplyLayerState(mdxLayerState_t const *state) {
    modelProg_t *shader = state->shader;
    mdxMaterialLayer_t const *layer = state->layer;

    R_Call(glEnable, GL_DEPTH_TEST);
    /* Fix (#1876): back faces are culled unless the layer is authored TwoSided (MDLX_ApplyLayerFlags). A model
     * without cameras was drawn two-sided, a rule kept from the glue menus' models; the HUD's day/night dial has no
     * cameras, and its one-sided NoDepthTest sky sphere showed its far hemisphere through the near one: half sun,
     * half night at noon and at midnight, where 1.29.2 shows the sun and the moon. */
    R_Call(glEnable, GL_CULL_FACE);
    R_Call(glCullFace, GL_BACK);
    R_Call(glDepthMask, GL_TRUE);
    /* An additive entity (a dissipating Hero, an ethereal unit) only adds light, so a Modulate layer, which can only
     * darken what lies under it, is left out. */
    if (state->additive && (layer->blendMode == BLEND_MODE_MODULATE || layer->blendMode == BLEND_MODE_MODULATE_2X))
        return false;
    if (!MDLX_SetLayerBlend(layer, state->layerID))
        return false;
    shader->state.alphaKey = layer->blendMode == BLEND_MODE_ALPHAKEY;
    shader->state.alphaCutoff = R_AlphaCutoff(layer->blendMode);
    /* Fix (#2177, #2215): 1.29.2 draws a dissipating Hero and an ethereal unit as light added onto the scene: under
     * them the ground only ever brightens and their dark texels vanish (ghost-units.j, ghost-two.j). We faded the
     * lit model with SRC_ALPHA, ONE_MINUS_SRC_ALPHA instead, so it showed dark and team-coloured. */
    if (state->additive) {
        shader->state.alphaKey = false;
        shader->state.alphaCutoff = ALPHA_CUT_BLEND;
        R_SetAlphaKeyState(false);
        R_Call(glEnable, GL_BLEND);
        R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE);
        R_Call(glDepthMask, GL_FALSE);
    }
    /* Instance tint alpha is presentation opacity, not authored material
     * alpha. Opaque and alpha-key layers therefore need a real blend path
     * when the caller supplies a translucent instance; multiplying the
     * shader alpha alone would otherwise leave opaque layers fully opaque. */
    if (state->translucent && !state->additive &&
        (layer->blendMode == BLEND_MODE_NONE ||
         layer->blendMode == BLEND_MODE_ALPHAKEY)) {
        /* Front-first overlapping quads at vertex alpha 128 read 0.50 in retail, rear-first 0.75.
         * Keep depth writes unless NoDepthSet overrides them. A faded cutout rejects only holes (#2335), as Blend does:
         * 1.29.2 draws both alike (alpha-cuts.py). */
        bool const colour = tr.render_phase != RENDER_PHASE_LIGHTS;
        shader->state.alphaKey = false;
        shader->state.alphaCutoff = colour ? ALPHA_CUT_BLEND : 0.0f;
        R_SetAlphaKeyState(false);
        R_Call(glEnable, GL_BLEND);
        R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (colour) {
            R_Call(glDepthMask, GL_TRUE);
        } else {
            R_Call(glDepthMask, GL_FALSE);
        }
    }
    if (tr.early_depth && shader->state.alphaCutoff > 0.0f) shader->state.alphaCutoff = ALPHA_FULL; /* the rest blends */
    MDLX_ApplyLayerFlags(layer);
    shader->state.unshaded = state->unshaded;
    shader->state.fogEnable = tr.viewDef.fogEnable && !state->additive &&
        !(layer->flags & MODEL_GEO_UNFOGGED) && MDLX_BlendTakesFog(layer->blendMode);
    return true;
}

/* Submit one evaluated layer of the model whose matrix, bones and lights the shader holds. */
void MDLX_DrawLayer(mdxLayerDraw_t const *draw) {
    modelProg_t *shader = draw->state.shader;
    mdxGeoset_t const *geoset = draw->geoset;
    if (!MDLX_ApplyLayerState(&draw->state)) return;
    shader->state.geosetColor = draw->color;
    shader->state.uvMatrix = draw->uv;
    shader->state.manyGroups = geoset->num_matrixGroupSizes > 1;
    MDLX_BindHdLayer(shader, &draw->hd);
    R_BindTexture(draw->texture, 0);
    R_Call(glBindVertexArray, draw->vao);
    /* The geoset VAO already binds the model-owned index buffer. */
    R_StatsDraw(GL_TRIANGLES, geoset->num_triangles, 1);
    R_ApplyShader(shader);
    R_Call(glDrawElements, GL_TRIANGLES, geoset->num_triangles, GL_UNSIGNED_SHORT, (void *)(uintptr_t)geoset->indexofs);
}

/* One geoset of an entity: what all its layers share. */
typedef struct mdxGeosetDraw_s {
    mdxModel_t const *model;
    mdxGeoset_t const *geoset;
    mdxMaterial_t const *material;
    texture_t const *skin; /* of the replaceable texture slot `skin_slot`, or NULL */
    uint16_t effect_flags; /* the entity's EFX_* */
    uint32_t skin_slot, team, frame;
    bool unit;
    vec4_t tint;
    bool unshaded, additive, coarse; /* coarse: MDLX_DrawsCoarse */
} mdxGeosetDraw_t;

/* Evaluate a geoset's layers at the entity's frame and draw them; the alpha pass only adds them to its list. */
static void MDLX_RenderGeoset(mdxGeosetDraw_t const *geo) {
    mdxModel_t const *model = geo->model;
    mdxGeoset_t const *mesh = MDX_DetailMesh(geo->geoset, geo->coarse);
    mdxMaterial_t const *material = geo->material;
    modelProg_t *shader = mdlx.shader;
    vec4_t color = MDLX_EvaluateGeosetColor(model, geo->geoset, geo->frame);
    bool const later = tr.render_phase == RENDER_PHASE_ALPHA;
    float *component = &color.x;
    float const *factor = &geo->tint.x;

    FOR_LOOP(i, 4) component[i] *= factor[i];
    if (geo->tint.w == 0 && !geo->additive && tr.render_phase != RENDER_PHASE_LIGHTS) return;
    if (!later) shader->state.boneCount = MDLX_GeosetPalette(model, geo->geoset, shader->state.bones);
    FOR_LOOP(layerID, material->num_layers) {
        mdxMaterialLayer_t const *layer = &material->layers[layerID];
        float const alpha = MDLX_EvaluateLayerAlpha(model, material, layer, geo->frame);
        if (alpha < EPSILON) continue;
        uint32_t const textureId = MDLX_EvaluateLayerTextureId(model, layer, geo->frame);
        if (MDLX_GlowOff(geo->effect_flags, model->textures + textureId)) continue;
        mdxLayerDraw_t draw = {
            .state = { .shader = shader, .model = model, .layer = layer, .layerID = layerID,
                       .translucent = geo->tint.w < 1.0f - EPSILON, .additive = geo->additive,
                       .unshaded = geo->unshaded || (layer->flags & MODEL_GEO_UNSHADED) },
            .geoset = mesh, .boned = geo->geoset, .color = color, .vao = MDX_GeosetArray(mesh, layer->coordId),
            .texture = MDLX_GetTexture(model, geo->team, textureId, model->textures[textureId].replaceableID, geo->skin,
                                       geo->skin_slot),
            .uv = MDLX_LayerUVMatrix(model, layer, geo->frame),
        };
        MDLX_HdLayer(&(mdxHdSource_t){ .model = model, .layer = layer, .frame = geo->frame, .team = geo->team, .skin = geo->skin,
                                       .skin_slot = geo->skin_slot, .unit = geo->unit }, &draw.texture, &draw.hd);
        /* Fix (#959, #3162): only the alpha takes the layer's, and the blend weighs the colour by it. 1.29.2 so leaves
         * None and the modulating modes as they are at any layer alpha; we faded their colour. */
        draw.color.w *= alpha;
        if (!draw.vao) {
            fprintf(stderr, "MDX model '%s': layer references unavailable UV channel %d\n", model->info.name, layer->coordId);
            continue;
        }
        if (!later) {
            MDLX_DrawLayer(&draw);
            continue;
        }
        mdxScenePlace_t const place = MDLX_LayerPlace(geo->geoset, material, layerID, &shader->state.model);
        MDLX_SceneAddLayer(&draw, &place);
    }
}

/* Every geoset layer sets its draw state before submitting geometry. Restore
 * the shared MDX baseline once after the model's opaque and ordered alpha
 * submissions, instead of repeating five GL state calls after every geoset. */
void MDLX_ResetGeosetState(modelProg_t *shader, bool forceUnshaded) {
    R_Call(glEnable, GL_DEPTH_TEST);
    R_Call(glEnable, GL_CULL_FACE);
    R_SetAlphaKeyState(false);
    R_Call(glCullFace, GL_BACK);
    R_Call(glDepthMask, GL_TRUE);
    shader->state.unshaded = forceUnshaded;
    shader->state.geosetColor = (vec4_t){ 1.0f, 1.0f, 1.0f, 1.0f };
}

uint32_t MDLX_RemapAnimation(mdxModel_t const *model, uint32_t frame, cstring_t str) {
    mdxSequence_t const *seq = R_FindSequenceAtTime(model, frame);
    size_t seq_name_len;

    if (!seq) return frame;
    seq_name_len = strlen(seq->name);
    FOR_LOOP(i, model->num_sequences) {
        mdxSequence_t const *other = &model->sequences[i];
        if (!strncmp(other->name, seq->name, seq_name_len) &&
            other->name[seq_name_len] == ' ' &&
            !strcmp(other->name + seq_name_len + 1, str)) {
            return frame + other->interval[0] - seq->interval[0];
        }
    }
    return frame;
}

/* The texture that replaceable texture slots resolve to for this entity, and the slot it replaces. */
texture_t const *MDLX_EntitySkin(renderEntity_t const *entity, mdxModel_t const *model, uint32_t *slot) {
    *slot = entity->skin_slot;
    if (entity->skin) return entity->skin;
    /* Cliff/cave meshes usually have an empty TEXS path for replacement ID 11.
     * Resolve their map-specific image only when an explicit skin is absent. */
    FOR_LOOP(i, model->num_textures) {
        if (model->textures[i].replaceableID == 11) {
            *slot = 11;
            return R_W3CliffReplacementAt(entity->origin.x, entity->origin.y);
        }
    }
    return NULL;
}

/* Draw the geosets of this pass. An instance that is translucent as a whole has its solids in the alpha pass, where
 * 1.29.2 sorts them with the blended layers and the particles in every view: the backdrop and the smoke show through an
 * invisible Shade's head (#2943, #2942). */
static void MDLX_RenderGeosets(renderEntity_t const *entity, mdxModel_t const *model) {
    color32_t const color = (entity->tint_valid || entity->tint.a) ? entity->tint : COLOR32_WHITE;
    mdxGeosetDraw_t draw = {
        .model = model, .team = TEAM_INDEX(entity->team), .frame = entity->frame, .unit = entity->flags & RF_UNIT,
        .tint = { BYTE2FLOAT(color.r), BYTE2FLOAT(color.g), BYTE2FLOAT(color.b), BYTE2FLOAT(color.a) },
        .unshaded = (entity->flags & RF_NO_LIGHTING) != 0, .effect_flags = entity->effect_flags,
        /* The shadow pass keeps its depth-only draw: 1.29.2 still shadows an additive unit. */
        .additive = (entity->flags & RF_ADDITIVE) && tr.render_phase != RENDER_PHASE_LIGHTS,
    };
    bool const translucent = draw.tint.w < 1.0f - EPSILON || draw.additive;

    draw.coarse = MDLX_DrawsCoarse(model, &mdlx.shader->state.model);
    draw.skin = MDLX_EntitySkin(entity, model, &draw.skin_slot);
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        draw.geoset = geoset;
        draw.material = MDLX_GetMaterialAtIndex(geoset, model);
        if (draw.material && MDLX_IsGeosetVisible(model, geoset, entity->frame) &&
            MDLX_RenderPhaseIncludesPass(tr.render_phase, MDLX_IsBlendedMaterial(draw.material), translucent))
            MDLX_RenderGeoset(&draw);
    }
    if (tr.render_phase != RENDER_PHASE_ALPHA) MDLX_ResetGeosetState(mdlx.shader, draw.unshaded);
}

static buffer_t ribbon_buf;
static bool ribbon_buf_ready;
static vertex_t ribbon_verts[TRAIL_MAX_EDGES * 6];

static void MDLX_EnsureRibbonBuffer(void) {
    static const struct { GLuint attr; GLint size; GLenum type; GLboolean norm; size_t ofs; } attrs[] = {
        { attrib_position, 3, GL_FLOAT, GL_FALSE, offsetof(vertex_t, position) },
        { attrib_texcoord, 2, GL_FLOAT, GL_FALSE, offsetof(vertex_t, texcoord) },
        { attrib_normal, 3, GL_FLOAT, GL_FALSE, offsetof(vertex_t, normal) },
        { attrib_color, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(vertex_t, color) },
        { attrib_skin1, 4, GL_UNSIGNED_BYTE, GL_FALSE, offsetof(vertex_t, skin) },
        { attrib_boneWeight1, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(vertex_t, boneWeight) },
    };
    if (ribbon_buf_ready) return;
    R_Call(glGenVertexArrays, 1, &ribbon_buf.vao);
    R_Call(glGenBuffers, 1, &ribbon_buf.vbo);
    R_Call(glBindVertexArray, ribbon_buf.vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, ribbon_buf.vbo);
    FOR_LOOP(i, sizeof(attrs) / sizeof(*attrs)) {
        R_Call(glEnableVertexAttribArray, attrs[i].attr);
        R_Call(glVertexAttribPointer, attrs[i].attr, attrs[i].size, attrs[i].type, attrs[i].norm,
               sizeof(vertex_t), (void *)attrs[i].ofs);
    }
    ribbon_buf_ready = true;
}

/* Upload one strip and run it through the material's layer stack. Shared by live
 * trails and detached (entity-less) orphans so both execute identical GL. */
void MDLX_DrawRibbonVerts(mdxModel_t const *model, vertex_t *verts, uint32_t nverts,
                          mdxMaterial_t const *material, uint32_t team)
{
    modelProg_t *shader = mdlx.shader;
    mat4_t identity;

    if (!shader || !model || !verts || !nverts || !material) return;
    MDLX_EnsureRibbonBuffer();
    Matrix4_identity(&identity);
    shader->state.model = identity;
    shader->state.boundary = 0.0f; /* trails keep their colour outside the playable area, as particles: not measured */
    shader->state.bones[0] = identity;
    shader->state.boneCount = 1;
    shader->state.geosetColor = (vec4_t){ 1, 1, 1, 1 };
    /* Fix (#3162): a ribbon took the texture matrix of whatever layer was drawn before it, and its picture slid along. */
    shader->state.uvMatrix = (mat3_t){ .v = { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
    R_Call(glBindVertexArray, ribbon_buf.vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, ribbon_buf.vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, nverts * sizeof(vertex_t), verts, GL_STREAM_DRAW);
    FOR_LOOP(layerID, material->num_layers) {
        mdxMaterialLayer_t const *layer = &material->layers[layerID];
        uint32_t textureId = layer->textureId;
        mdxTexture_t const *modeltex;
        texture_t const *texture;

        if (textureId >= (uint32_t)model->num_textures) continue;
        R_Call(glEnable, GL_DEPTH_TEST);
        R_Call(glDisable, GL_CULL_FACE);
        if (!MDLX_SetLayerBlend(layer, layerID)) continue;
        shader->state.alphaKey = layer->blendMode == BLEND_MODE_ALPHAKEY;
        shader->state.alphaCutoff = R_AlphaCutoff(layer->blendMode);
        MDLX_ApplyLayerFlags(layer);
        shader->state.unshaded = (layer->flags & MODEL_GEO_UNSHADED) ? 1 : 0;
        shader->state.fogEnable = tr.viewDef.fogEnable && !(layer->flags & MODEL_GEO_UNFOGGED) &&
            MDLX_BlendTakesFog(layer->blendMode);
        modeltex = &model->textures[textureId];
        texture = MDLX_GetTexture(model, TEAM_INDEX(team), textureId, modeltex->replaceableID, NULL, 0);
        MDLX_BindHdLayer(shader, &(mdxHdLayer_t){ .team = tr.texture[TEX_WHITE] });
        R_BindTexture(texture, 0);
        R_StatsDraw(GL_TRIANGLES, nverts, 1);
        R_ApplyShader(shader);
        R_Call(glDrawArrays, GL_TRIANGLES, 0, (GLsizei)nverts);
    }
}

/* Advance the trails of a drawn entity and add their strips to the alpha pass's list, each as far as its emitter. */
void MDLX_RenderRibbonEmitters(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix) {
    if (!entity || !model || !model->ribbons || !model_matrix || (model->muted & MUTE_RIBBONS)) return;
    if ((entity->flags & RF_NOT_SELECTABLE) && MDLX_FrameHeld(entity)) return;
    if (!mdlx.shader) return;
    FOR_EACH_LIST(mdxRibbonEmitter_t, ribbon, model->ribbons) {
        uint32_t const nverts = MDLX_EmitRibbonVertices((mdxModel_t *)model, entity, model_matrix, ribbon, ribbon_verts,
                                                        TRAIL_MAX_EDGES * 6);
        vec3_t const at = MDLX_OrderPivot(model, ribbon->node.node_id);
        MDLX_SceneAddRibbon(&MAKE(mdxSceneRibbon_t, .model = model, .verts = ribbon_verts, .nverts = nverts,
                                  .material = MDLX_MaterialAt(model, ribbon->materialId), .team = entity->team),
                            MDLX_SceneDistance(model_matrix, &at), true);
    }
}

/* The alpha pass revisits every visible MDX entity, including models
 * consisting only of opaque and alpha-key geosets. Such models have no own
 * alpha work, so avoid another full bone evaluation (and shader setup).
 *
 * Inspect materials rather than the current animation's geoset visibility:
 * animated visibility can change, and a material unused by visible geosets
 * merely causes a conservative false positive. This is per-call derived data,
 * not a cache that could survive asset reloads or material changes.
 *
 * R_RenderModel still processes child attachments and building-fire overlays
 * after MDX_RenderModel returns, even when the parent itself has no alpha work. */
bool MDLX_ModelHasAlphaWork(renderEntity_t const *entity, mdxModel_t const *model) {
    color32_t color;
    if (!entity || !model) return false;
    color = (entity->tint_valid || entity->tint.a) ? entity->tint : COLOR32_WHITE;
    if (model->ribbons) return true; /* Alpha pass advances and draws ribbons. */
    if (color.a != 255 || (entity->flags & RF_ADDITIVE)) {
        /* A translucent instance's opaque/alpha-key layers move to alpha.
         * No geosets means that the fast path remains safe either way. */
        return model->geosets != NULL;
    }
    if (model->flags_baked) return model->has_alpha_material;
    FOR_EACH_LIST(mdxMaterial_t, material, model->materials) {
        if (MDLX_IsBlendedMaterial(material)) return true;
    }
    return false;
}

/* uViewProjection/uTextureMatrix/uLightMatrix/fog uniforms are the same for every entity drawn within one
 * R_DrawEntities pass (one view). Re-uploading them per-instance was pure overhead; skip when unchanged. */
void MDLX_UseView(modelProg_t *shader) {
    GLfloat const *viewProjectionMatrix = R_PassMatrix()->v;
    static struct {
        GLfloat vp[16];
        mat4_t tex, light;
        sceneLight_t scene;
        bool fogEnable;
        vec3_t fogColor;
        vec4_t fogParams, fogShape;
    } last;
    static bool last_valid = false;
    vec4_t const fog = R_SceneFogParams(&tr.viewDef), shape = R_SceneFogShape(&tr.viewDef);
    bool const view_changed = !last_valid
        || memcmp(last.vp, viewProjectionMatrix, sizeof(last.vp)) != 0
        || memcmp(&last.tex, &tr.viewDef.textureMatrix, sizeof(last.tex)) != 0
        || memcmp(&last.light, &tr.viewDef.lightMatrix, sizeof(last.light)) != 0
        || memcmp(&last.scene, &tr.scene, sizeof(last.scene)) != 0
        || last.fogEnable != tr.viewDef.fogEnable
        || (tr.viewDef.fogEnable &&
            (memcmp(&last.fogColor, &tr.viewDef.fogColor, sizeof(last.fogColor)) != 0
             || memcmp(&last.fogParams, &fog, sizeof(fog)) != 0
             || memcmp(&last.fogShape, &shape, sizeof(shape)) != 0));
    if (view_changed) {
        MDLX_SetViewState(shader);
        shader->state.firstBoneLookupIndex = 0.0f;
        memcpy(last.vp, viewProjectionMatrix, sizeof(last.vp));
        last.tex = tr.viewDef.textureMatrix;
        last.light = tr.viewDef.lightMatrix;
        last.scene = tr.scene;
        last.fogEnable = tr.viewDef.fogEnable;
        last.fogColor = tr.viewDef.fogColor;
        last.fogParams = fog;
        last.fogShape = shape;
        last_valid = true;
    } else {
        MDLX_SetHdView(shader); /* the hour moves on under a still camera */
    }
    /* Not part of the cached view key: a portrait can share the world camera's matrices but never its depth map. */
    shader->state.shadowMode = MDLX_ShadowMode();
}

void MDX_RenderModel(renderEntity_t const *entity,
                     mdxModel_t const *model,
                     mat4_t const *transform)
{
    /* Observe pause transitions even when this entity is culled. Otherwise a
     * complete held interval outside the view is invisible to the per-entity
     * global-sequence clock and causes a phase jump when it returns. */
    MDLX_UpdateEntityAnimationPause(entity);
    if (tr.render_phase == RENDER_PHASE_ALPHA && !MDLX_ModelHasAlphaWork(entity, model))
        return;
    /* The outer WC3 entity pass already tested this exact scene entity with
     * the resolved model bounds and transform. Keep local culling for nested,
     * transient, or otherwise unrecorded models. */
    if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) && R_SolidVisibilityForEntity(entity) != 1) {
        vec3_t const center = Box3_Center(&model->bounds.box);
        sphere3_t const sphere = {
            .center = Matrix4_multiply_vector3(transform, &center),
            .radius = model->bounds.radius * entity->scale,
        };
        if (!Frustum_ContainsSphere(&tr.viewDef.frustum, &sphere))
            return;
        if (!Frustum_ContainsBox(&tr.viewDef.frustum, &model->bounds.box, transform))
            return;
        box3_t reach = model->bounds.box;
        if (tr.render_phase == RENDER_PHASE_LIGHTS) MDLX_MotionBox(model, entity->frame, &reach);
        if (tr.early_depth ? !R_AreaExplored(&sphere.center, sphere.radius)
                           : tr.render_phase == RENDER_PHASE_LIGHTS && !R_CasterShows(&sphere, &reach, transform)) return;
    }

    /* Retain the stable scene identity when animation remapping substitutes
     * a stack-local draw entity. The cache key uses remapped frame values. */
    renderEntity_t const *scene_entity = entity;
    renderEntity_t remappedEntity;
    if (entity->flags & RF_HAS_LUMBER) {
        remappedEntity = *entity;
        remappedEntity.frame = MDLX_RemapAnimation(model, remappedEntity.frame, "Lumber");
        remappedEntity.oldframe = MDLX_RemapAnimation(model, remappedEntity.oldframe, "Lumber");
        entity = &remappedEntity;
    } else if (entity->flags & RF_HAS_GOLD) {
        remappedEntity = *entity;
        remappedEntity.frame = MDLX_RemapAnimation(model, remappedEntity.frame, "Gold");
        remappedEntity.oldframe = MDLX_RemapAnimation(model, remappedEntity.oldframe, "Gold");
        entity = &remappedEntity;
    }

    mdxAnimationTimeScope_t animation_time_scope;
    MDLX_PushEntityAnimationTime(entity, &animation_time_scope);
    mdxEntityDraw_t const draw = { .scene = scene_entity, .entity = entity, .model = model, .transform = transform };
    if (tr.render_phase == RENDER_PHASE_ALPHA) MDLX_SceneNextModel((entity->flags & RF_NO_FOGOFWAR) != 0);
    if (MDLX_InstanceSubmit(&draw) || tr.early_depth) {
        /* The instance's pose is bound in the solid pass; particles read it. Ribbons are never instanced. */
        if (tr.render_phase == RENDER_PHASE_SOLID)
            MDLX_RenderParticleEmitters(entity, model, transform);
        MDLX_PopEntityAnimationTime(&animation_time_scope);
        return;
    }

    modelProg_t *shader = mdlx.shader;
    mat3_t normalMatrix;
    Matrix3_normal(&normalMatrix, transform);

    shader->state.model = *transform;
    shader->state.normalMatrix = normalMatrix;
    shader->state.boundary = R_W3BoundaryObject(entity);
    shader->state.unshaded = (entity->flags & RF_NO_LIGHTING) != 0;

    MDLX_UseView(shader);

    /* Environment light is already on viewDef from R_SetupEnvironmentLighting.
     * Rebind this entity before evaluating its local lights or rendering. */
    if (!MDLX_ViewPoseRestore(scene_entity, model, transform, entity->frame, entity->oldframe)) {
        MDLX_BindBoneMatrices(model, transform, entity->frame, entity->oldframe);
        /* Only models that actually render an alpha contribution justify a
         * saved pose; opaque-only models retain the existing one-pass path. */
        if (tr.render_phase == RENDER_PHASE_SOLID && MDLX_ModelHasAlphaWork(entity, model))
            MDLX_ViewPoseStore(scene_entity, model, transform, entity->frame, entity->oldframe);
    }
    MDLX_SetLighting(shader, &draw);

    bool const no_fogofwar = (entity->flags & RF_NO_FOGOFWAR) && tr.render_phase != RENDER_PHASE_ALPHA; /* drawn later */
    if (no_fogofwar) {
        R_ActiveTexture(GL_TEXTURE2);
        R_BindGLTexture(GL_TEXTURE_2D, tr.texture[TEX_WHITE]->texid);
        R_ActiveTexture(GL_TEXTURE0);
    }
    MDLX_RenderGeosets(entity, model);

    if (tr.render_phase == RENDER_PHASE_ALPHA) {
        MDLX_RenderRibbonEmitters(entity, model, transform);
    } else if (tr.render_phase == RENDER_PHASE_SOLID) {
        /* Particle emitters enqueue particles; the particle renderer draws
         * them after water. Do not enqueue a second copy in the alpha or shadow pass. */
        MDLX_RenderParticleEmitters(entity, model, transform);
    }

    if (no_fogofwar && tr.world) {
        R_ActiveTexture(GL_TEXTURE2);
        R_BindGLTexture(GL_TEXTURE_2D, R_GetFogOfWarTexture());
        R_ActiveTexture(GL_TEXTURE0);
    }
    MDLX_PopEntityAnimationTime(&animation_time_scope);
}
