/* r_mdx_hd.c - a layer's textures and terms in the Reforged graphics (docs/nx/hd-graphics.md). A layer of a 3.0 model
 * names up to six textures (MDX_SLOT_*); one of a classic model has its colour only and is lit as a rough surface. */
#include "r_mdx.h"
#include "../r_hd.h"
#include "renderer/r_shader.h"

/* The texture in a slot, or NULL for an empty one. A slot for a skin takes that skin's own picture of its kind. */
static texture_t const *MDLX_HdSlot(mdxHdSource_t const *from, uint32_t slot) {
    mdxModel_t const *model = from->model;
    uint32_t const id = from->layer->slots[slot];
    if (id >= (uint32_t)model->num_textures) return NULL;
    mdxTexture_t const *texture = model->textures + id;
    if (texture->replaceableID == TEXREPL_TEAMCOLOR) return tr.texture[TEX_TEAM_COLOR + from->team];
    if (texture->replaceableID != TEXREPL_NONE && from->skin && (!from->skin_slot || texture->replaceableID == from->skin_slot)) {
        hdTextures_t set;
        if (!R_HdTextures(from->skin, &set)) return NULL;
        return slot == MDX_SLOT_NORMAL ? set.normal : slot == MDX_SLOT_ORM ? set.orm : NULL;
    }
    texture_t const *own = texture->resolved ? texture->resolved : R_FindTextureByID((uint32_t)texture->texid);
    return own == tr.texture[TEX_PLACEHOLDER] ? NULL : own;
}

static float MDLX_HdTerm(mdxHdSource_t const *from, mdxKeyTrack_t const *track, float value) {
    if (track) MDLX_GetModelKeytrackValue(from->model, track, from->frame, &value);
    return isfinite(value) ? MAX(value, 0.0f) : 0.0f;
}

void MDLX_HdLayer(mdxHdSource_t const *from, texture_t const **color, mdxHdLayer_t *out) {
    mdxMaterialLayer_t const *layer = from->layer;
    hdTextures_t set;
    *out = (mdxHdLayer_t){ 0 };
    if (!R_HdView()) return;
    out->team = tr.texture[TEX_TEAM_COLOR + from->team];
    if (from->skin && *color == from->skin && R_HdTextures(from->skin, &set)) {
        *color = set.color, out->normal = set.normal, out->orm = set.orm;
        if (layer->shader != MDX_SHADER_HD) return;
    }
    if (layer->shader != MDX_SHADER_HD) return;
    out->glossy = layer->blendMode < BLEND_MODE_ADD;
    out->unit = from->unit && out->glossy && tr.scene.look == QUENCHING_VERSUS;
    out->normal = MDLX_HdSlot(from, MDX_SLOT_NORMAL);
    out->orm = MDLX_HdSlot(from, MDX_SLOT_ORM);
    out->emissive = MDLX_HdSlot(from, MDX_SLOT_EMISSIVE);
    out->gain = MDLX_HdTerm(from, layer->emissiveTrack, layer->emissive);
    if (out->gain <= 0.0f) out->emissive = NULL;
    vec3_t rim = layer->fresnelColor;
    if (layer->fresnelColorTrack) MDLX_GetModelKeytrackValue(from->model, layer->fresnelColorTrack, from->frame, &rim);
    out->rim = (vec4_t){ rim.x, rim.y, rim.z, MDLX_HdTerm(from, layer->fresnelOpacityTrack, layer->fresnelOpacity) };
    out->rim_team = MDLX_HdTerm(from, layer->fresnelTeamColorTrack, layer->fresnelTeamColor);
}

/* A term with a track is an entity's own, so such a model's draws cannot be one batch. */
bool MDLX_HdLayerMoves(mdxMaterialLayer_t const *layer) {
    return layer->emissiveTrack || layer->fresnelColorTrack || layer->fresnelOpacityTrack || layer->fresnelTeamColorTrack;
}

void MDLX_BindHdLayer(modelProg_t *shader, mdxHdLayer_t const *hd) {
    modelState_t *state = &shader->state;
    state->material = 0;
    if (!R_HdView()) return;
    state->material = (hd->normal ? BZ_HD_HAS_NORMAL : 0) | (hd->orm ? BZ_HD_HAS_ORM : 0) | (hd->emissive ? BZ_HD_HAS_EMISSIVE : 0) |
                      (hd->glossy ? BZ_HD_GLOSSY : 0) | (hd->unit ? BZ_HD_UNIT : 0) | (hd->orm && hd->orm->no_alpha ? BZ_HD_NO_TEAM : 0);
    state->emissiveGain = hd->gain, state->fresnel = hd->rim, state->fresnelTeam = hd->rim_team;
    if (hd->normal) R_BindTexture(hd->normal, HD_UNIT_NORMAL);
    if (hd->orm) R_BindTexture(hd->orm, HD_UNIT_ORM);
    if (hd->emissive) R_BindTexture(hd->emissive, HD_UNIT_EMISSIVE);
    R_BindTexture(hd->team, HD_UNIT_TEAM);
    R_ActiveTexture(GL_TEXTURE0);
}

void MDLX_SetHdView(modelProg_t *shader) {
    if (!R_HdView()) return;
    R_HdBindEnvironment(false, &shader->state.environmentLevels, &shader->state.night);
    R_ActiveTexture(GL_TEXTURE0);
}
