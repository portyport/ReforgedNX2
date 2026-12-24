/*
 * r_mdx_glow.c -- The team-coloured light on the ground under a hero of the Reforged art.
 *
 * Classic's heroes carry it as a mesh: three flat squares of the team glow texture above each other. Reforged's name a
 * PopcornFX program instead (CORN, SharedFX/Hero_Glow/Hero_Glow.pkfx) with the sequences it is on in. A model whose
 * programs are not played (r_mdx_popcorn.c) gets the squares while it is loaded, so that everything that knows a hero's
 * glow knows this one too: the team's colour, the selection's order, a unit that has it taken away (EFX_NO_TEAM_GLOW).
 */
#include "r_mdx_classic.h"

#define GLOW_SQUARES 3
#define GLOW_STRENGTH 0.2f // opacity; the retail picture shows a hint of the colour between the feet

static struct { float z, half; } const glow_squares[GLOW_SQUARES] = { { 7, 113 }, { 16, 127 }, { 25, 95 } };

/* The state a list such as "Always=On, Death=Off, Portrait=Off" gives a sequence: that of the longest name it starts
 * with, else that of Always. */
bool MDLX_PopcornPlays(cstring_t states, cstring_t sequence) {
    bool on = true;
    size_t best = 0;
    for (cstring_t at = states; *at;) {
        at += strspn(at, ", ");
        size_t const all = strcspn(at, ","), name = strcspn(at, "=,");
        if (name < all) {
            bool const value = !strncasecmp(at + name + 1, "on", 2);
            if (name == 6 && !strncasecmp(at, "Always", 6)) { if (!best) on = value; }
            else if (name > best && !strncasecmp(at, sequence, name)) on = value, best = name;
        }
        at += all;
    }
    return on;
}

/* Opaque in the sequences the glow is on in, a key at the start of each; between them nothing changes. */
static mdxKeyTrack_t *MDLX_GlowTrack(mdxModel_t const *model, cstring_t states) {
    size_t const stride = sizeof(mdxKeyFrame_t) + sizeof(float);
    mdxKeyTrack_t *track = ri.MemAlloc(sizeof(*track) + model->num_sequences * stride);
    char *key = (char *)track->values;
    track->keyframeCount = model->num_sequences;
    track->datatype = TDATA_FLOAT1;
    track->linetype = TRACK_NO_INTERP;
    track->globalSeqId = UINT32_MAX;
    FOR_LOOP(i, model->num_sequences) {
        float const alpha = MDLX_PopcornPlays(states, model->sequences[i].name) ? GLOW_STRENGTH : 0.0f;
        int const time = (int)model->sequences[i].interval[0];
        memcpy(key, &time, sizeof(time));
        memcpy(key + sizeof(mdxKeyFrame_t), &alpha, sizeof(alpha));
        key += stride;
    }
    return track;
}

static uint32_t MDLX_GlowMaterial(mdxModel_t *model) {
    uint32_t id = 0;
    mdxTexture_t *textures = ri.MemAlloc((model->num_textures + 1) * sizeof(*textures));
    if (model->num_textures) memcpy(textures, model->textures, model->num_textures * sizeof(*textures));
    SAFE_DELETE(model->textures, ri.MemFree);
    model->textures = textures;
    textures[model->num_textures] = (mdxTexture_t){ .replaceableID = TEXREPL_TEAMGLOW, .texid = -1 };

    mdxMaterial_t *material = ri.MemAlloc(sizeof(*material));
    material->num_layers = 1;
    material->layers = ri.MemAlloc(sizeof(*material->layers));
    mdxMaterialLayer_t *layer = material->layers;
    memset(layer->slots, 0xff, sizeof(layer->slots));
    layer->blendMode = BLEND_MODE_ADD;
    layer->flags = MODEL_GEO_UNSHADED | MODEL_GEO_TWOSIDED | MODEL_GEO_UNFOGGED;
    layer->textureId = layer->slots[MDX_SLOT_COLOR] = (uint32_t)model->num_textures++;
    layer->transformId = UINT32_MAX;
    layer->staticAlpha = layer->emissive = 1;
    FOR_EACH_LIST(mdxMaterial_t, it, model->materials) id++;
    PUSH_BACK(mdxMaterial_t, material, model->materials);
    return id;
}

#define GLOW_ARRAY(FIELD, COUNT) geoset->FIELD = ri.MemAlloc((geoset->num_##FIELD = (COUNT)) * sizeof(*geoset->FIELD))

/* The squares lie about the emitter's pivot and move with what it hangs from. */
void MDLX_AddHeroGlow(mdxModel_t *model) {
    mdxNode_t *node = &model->hero_glow->node;
    static short const corners[6] = { 0, 1, 2, 2, 1, 3 };
    uint32_t id = 0;
    vec3_t const at = node->node_id < (uint32_t)model->num_pivots ? model->pivots[node->node_id] : (vec3_t){ 0 };
    mdxGeoset_t *geoset = ri.MemAlloc(sizeof(*geoset));
    geoset->num_texcoordChannels = 1;
    geoset->selectable = 4; /* not by a click */
    GLOW_ARRAY(vertices, GLOW_SQUARES * 4);
    GLOW_ARRAY(normals, GLOW_SQUARES * 4);
    GLOW_ARRAY(texcoord, GLOW_SQUARES * 4);
    GLOW_ARRAY(vertexGroups, GLOW_SQUARES * 4);
    GLOW_ARRAY(triangles, GLOW_SQUARES * 6);
    GLOW_ARRAY(primitiveTypes, 1);
    GLOW_ARRAY(primitiveCounts, 1);
    GLOW_ARRAY(matrixGroupSizes, 1);
    GLOW_ARRAY(matrices, 1);
    FOR_LOOP(i, GLOW_SQUARES * 4) {
        float const half = glow_squares[i / 4].half, x = i & 1 ? 1 : 0, y = i & 2 ? 1 : 0;
        geoset->vertices[i] = (vec3_t){ at.x + (2 * x - 1) * half, at.y + (2 * y - 1) * half, at.z + glow_squares[i / 4].z };
        geoset->normals[i] = (vec3_t){ 0, 0, 1 };
        geoset->texcoord[i] = (vec2_t){ x, y };
    }
    FOR_LOOP(i, GLOW_SQUARES * 6) geoset->triangles[i] = (short)(corners[i % 6] + i / 6 * 4);
    geoset->primitiveTypes[0] = 4; /* triangles */
    geoset->primitiveCounts[0] = GLOW_SQUARES * 6;
    geoset->matrixGroupSizes[0] = 1;
    geoset->matrices[0] = (int)node->node_id;
    geoset->materialID = (int)MDLX_GlowMaterial(model);

    mdxBone_t *bone = ri.MemAlloc(sizeof(*bone));
    bone->node = *node;
    node->translation = node->rotation = node->scale = NULL;
    bone->node.flags = MDLXNODE_Bone;
    bone->geoset_id = bone->geoset_animation_id = UINT32_MAX;
    PUSH_BACK(mdxBone_t, bone, model->bones);

    mdxGeosetAnim_t *anim = ri.MemAlloc(sizeof(*anim));
    FOR_EACH_LIST(mdxGeoset_t, it, model->geosets) id++;
    anim->geosetId = id;
    anim->staticAlpha = GLOW_STRENGTH;
    anim->staticColor = (vec3_t){ 1, 1, 1 };
    if (model->num_sequences) anim->alphas = MDLX_GlowTrack(model, model->hero_glow->states);
    PUSH_BACK(mdxGeosetAnim_t, anim, model->geosetAnims);
    PUSH_BACK(mdxGeoset_t, geoset, model->geosets);
}
