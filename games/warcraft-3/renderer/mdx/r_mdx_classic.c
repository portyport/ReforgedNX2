/*
 * r_mdx_classic.c -- The effects of Reforged's models (docs/nx/hd-graphics.md#effects).
 *
 * Their fires, smoke, missiles and spells are PopcornFX programs (CORN chunks naming .pkb files), which r_mdx_popcorn.c
 * runs. This is for the models with one that it does not understand. The storage holds the Classic version of most
 * models, with particle, ribbon and model emitters; such a model gets that version as a companion, drawn after it:
 *
 * - a model with meshes of its own keeps them and takes the companion's emitters alone, and of those only the kinds it
 *   has none of;
 * - an ability's effect also takes the see-through meshes, which are its glows and shells, and leaves the solid ones;
 * - a model that is nothing but emitters, as most effects are, shows the whole companion.
 *
 * Both have their own timeline: a frame goes from the sequence it is in to the one of that name in the companion, as far
 * into it as before.
 */
#include "r_mdx_classic.h"


/* How well two sequence names agree: all of it, or the words they start with ("Stand - 2" and "Stand"). */
static uint32_t MDLX_SequenceLikeness(cstring_t a, cstring_t b) {
    uint32_t words = 0;
    if (!strcasecmp(a, b)) return UINT32_MAX;
    while (*a && *b) {
        size_t const n = strcspn(a, " -"), m = strcspn(b, " -");
        if (n != m || strncasecmp(a, b, n)) break;
        words++;
        a += n, a += strspn(a, " -");
        b += m, b += strspn(b, " -");
    }
    return words;
}

static uint16_t MDLX_ClassicSequence(mdxModel_t const *classic, cstring_t name) {
    uint32_t best = 0;
    uint16_t found = CLASSIC_NO_SEQUENCE;
    if (classic->num_sequences == 1) return 0;
    FOR_LOOP(i, classic->num_sequences) {
        uint32_t const likeness = MDLX_SequenceLikeness(name, classic->sequences[i].name);
        if (likeness > best) best = likeness, found = (uint16_t)i;
    }
    return found;
}

/* Leaves a companion its emitters, and with `blended` its see-through meshes. */
static void MDLX_DropMeshes(mdxModel_t *model, bool blended) {
    for (mdxGeoset_t **at = &model->geosets; *at;) {
        mdxGeoset_t *geoset = *at;
        if (blended && geoset->material && MDLX_IsBlendedMaterial(geoset->material)) { at = &geoset->next; continue; }
        *at = geoset->next;
        geoset->next = NULL;
        MDLX_ReleaseModelGeoset(geoset);
    }
}

#define CLASSIC_REACH 96.0f // world units between an emitter and the Reforged one it stands in for

/* The Reforged models have other proportions: a torch is as high as a man where the old one was twice that, and its fire
 * burned in the air. Each emitter of the companion goes to the nearest place its model has an effect at. */
static void MDLX_PlaceEmitter(mdxModel_t const *mdx, mdxModel_t *classic, mdxNode_t const *node) {
    float nearest = CLASSIC_REACH;
    vec3_t const *to = NULL;
    if (node->node_id >= (uint32_t)classic->num_pivots) return;
    FOR_EACH_LIST(mdxPopcorn_t, corn, mdx->popcorn) {
        if (corn->node.node_id >= (uint32_t)mdx->num_pivots || strcasestr(corn->path, "glow")) continue; /* no place for a fire */
        vec3_t const *at = mdx->pivots + corn->node.node_id;
        float const away = Vector3_distance(at, classic->pivots + node->node_id);
        if (away < nearest) nearest = away, to = at;
    }
    if (to) classic->pivots[node->node_id] = *to;
}

bool MDLX_WantsClassic(mdxModel_t const *mdx, cstring_t path) {
    return mdx->popcorn && !mdx->plays_popcorn && strncasecmp(path, CLASSIC_ART_PREFIX, strlen(CLASSIC_ART_PREFIX));
}

bool MDLX_FitClassic(mdxModel_t *mdx, mdxModel_t *classic, cstring_t path) {
    static char const effects[] = "Abilities\\";
    if (classic->popcorn) return false;
    if (mdx->geosets) {
        if (mdx->emitters || mdx->emitters1) classic->muted |= MUTE_PARTICLES;
        if (mdx->ribbons) classic->muted |= MUTE_RIBBONS;
        MDLX_DropMeshes(classic, !strncasecmp(path, effects, sizeof(effects) - 1));
        if (((classic->muted & MUTE_PARTICLES) || (!classic->emitters && !classic->emitters1)) &&
            ((classic->muted & MUTE_RIBBONS) || !classic->ribbons) && !classic->geosets) return false;
        FOR_EACH_LIST(mdxParticleEmitter_t, emitter, classic->emitters) MDLX_PlaceEmitter(mdx, classic, &emitter->node);
        FOR_EACH_LIST(mdxParticleEmitter1_t, emitter, classic->emitters1) MDLX_PlaceEmitter(mdx, classic, &emitter->node);
    } else if (classic->bounds.radius > mdx->bounds.radius) {
        mdx->bounds = classic->bounds;
    }
    if (!mdx->num_sequences) return true;
    mdx->classic_sequences = ri.MemAlloc(mdx->num_sequences * sizeof(*mdx->classic_sequences));
    FOR_LOOP(i, mdx->num_sequences) mdx->classic_sequences[i] = MDLX_ClassicSequence(classic, mdx->sequences[i].name);
    return true;
}

/* `frame` of `mdx` on the companion's timeline; false where the companion plays nothing. */
static bool MDLX_ClassicFrame(mdxModel_t const *mdx, uint32_t frame, uint32_t *out) {
    mdxModel_t const *classic = mdx->classic->mdx;
    mdxSequence_t const *from = R_FindSequenceAtTime(mdx, frame);
    uint32_t to = 0;
    *out = frame;
    if (!classic->num_sequences) return true;
    if (from && (to = mdx->classic_sequences[from - mdx->sequences]) == CLASSIC_NO_SEQUENCE) return false;
    mdxSequence_t const *seq = classic->sequences + to;
    uint32_t const length = MAX(1, seq->interval[1] - seq->interval[0]);
    uint32_t const had = from ? MAX(1, from->interval[1] - from->interval[0]) : length;
    uint32_t const into = from ? frame - from->interval[0] : frame % length;
    *out = seq->interval[0] + MIN((uint32_t)((uint64_t)into * length / had), length - 1);
    return true;
}

bool MDLX_ClassicEntity(renderEntity_t const *entity, mdxModel_t const *mdx, renderEntity_t *out) {
    if (!mdx || !mdx->classic) return false;
    *out = *entity;
    out->model = mdx->classic;
    if (!MDLX_ClassicFrame(mdx, entity->frame, &out->frame)) return false;
    if (!MDLX_ClassicFrame(mdx, entity->oldframe, &out->oldframe)) out->oldframe = out->frame;
    return true;
}

void MDLX_RenderClassicEffects(renderEntity_t const *entity, mdxModel_t const *mdx, mat4_t const *transform) {
    renderEntity_t companion;
    if (!mdx || !mdx->classic || tr.render_phase == RENDER_PHASE_LIGHTS || !MDLX_ClassicEntity(entity, mdx, &companion)) return;
    MDX_RenderModel(&companion, mdx->classic->mdx, transform);
}
