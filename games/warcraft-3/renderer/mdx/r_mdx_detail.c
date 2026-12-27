/* r_mdx_detail.c - the levels of detail of a model of 3.0 (docs/nx/hd-graphics.md, "Levels of detail"). Its file holds each mesh
 * up to four times, 0 the finest. The finest is what the model is made of here; the coarsest hangs on it (`coarse`),
 * moves with the same bones and is drawn in its place where a unit is so small on the screen that it looks the same. */
#include "r_mdx.h"
#include "renderer/r_local.h"

#define DETAIL_EVERY 0xFFFFFFFFu // a mesh's level that says: drawn at all of them. Tools that add a mesh to a model write it
#define DETAIL_PIXELS 4 // square pixels of the box around a model for each triangle of the coarse meshes, at most

static float pixels_at_one; /* of the view: how many a world unit is high at a distance of one; 0 draws all fine */

/* A mesh is called the same at every level but for a colon and "_LOD3" at the end; the first ones have neither. */
uint32_t MDLX_MeshNameHash(char const *name, size_t size) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size && name[i]; i++) {
        if (i + 4 <= size && !strncmp(name + i, "_LOD", 4)) break;
        if (name[i] != ':') hash = (hash ^ (uint8_t)name[i]) * 16777619u;
    }
    return hash;
}

static bool MDLX_SameMesh(mdxGeoset_t const *a, mdxGeoset_t const *b) {
    return a->name_hash == b->name_hash && a->materialID == b->materialID;
}

/* The mesh of `level` that is `fine` there: the one with its name and material in the same place among those that share
 * them. NULL when there are more or fewer of them, or it could not take the fine one's bones and picture. */
static mdxGeoset_t **MDLX_FindCoarse(mdxGeoset_t **levels, mdxGeoset_t *fines, mdxGeoset_t const *fine) {
    uint32_t place = 0, count = 0, have = 0;
    mdxGeoset_t **found = NULL;
    FOR_EACH_LIST(mdxGeoset_t, geoset, fines) {
        if (geoset == fine) place = count;
        count += MDLX_SameMesh(geoset, fine);
    }
    for (mdxGeoset_t **at = levels; *at; at = &(*at)->next)
        if (MDLX_SameMesh(*at, fine) && have++ == place) found = at;
    if (!found || have != count) return NULL;
    return (*found)->skin && fine->skin && (*found)->num_triangles < fine->num_triangles &&
        (*found)->num_texcoordChannels == fine->num_texcoordChannels ? found : NULL;
}

/* Leaves the model its finest meshes, each with its coarsest. A model without levels keeps all it has. */
void MDLX_PairLevels(mdxModel_t *model) {
    uint32_t last = 0;
    bool any = false;
    mdxGeoset_t *fine = NULL, *coarse = NULL, *next, **fine_end = &fine, **coarse_end = &coarse;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        any |= !geoset->lod;
        if (geoset->lod != DETAIL_EVERY) last = MAX(last, geoset->lod);
    }
    if (!any || !last) return;
    for (mdxGeoset_t *geoset = model->geosets; geoset; geoset = next) {
        next = geoset->next;
        geoset->next = NULL;
        if (!geoset->lod || geoset->lod == DETAIL_EVERY) *fine_end = geoset, fine_end = &geoset->next;
        else if (geoset->lod == last) *coarse_end = geoset, coarse_end = &geoset->next;
        else MDLX_ReleaseModelGeoset(geoset);
    }
    model->geosets = fine;
    /* Found first and taken after, so that a place among equals stays what it was. */
    FOR_EACH_LIST(mdxGeoset_t, geoset, fine) {
        mdxGeoset_t **found = MDLX_FindCoarse(&coarse, fine, geoset);
        if (found) geoset->coarse = *found;
    }
    FOR_EACH_LIST(mdxGeoset_t, geoset, fine) {
        for (mdxGeoset_t **at = &coarse; geoset->coarse && *at; at = &(*at)->next)
            if (*at == geoset->coarse) { *at = geoset->coarse->next; break; }
        if (geoset->coarse) geoset->coarse->next = NULL;
    }
    SAFE_DELETE(coarse, MDLX_ReleaseModelGeoset);
}

/* What MDLX_DrawsCoarse asks of a model, once its meshes are packed. */
void MDLX_MeasureDetail(mdxModel_t *model) {
    vec3_t const size = Vector3_sub(&model->bounds.box.max, &model->bounds.box.min);
    model->coarse_triangles = 0;
    model->detail_size = MAX(size.x, MAX(size.y, size.z));
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets)
        if (geoset->coarse && geoset->coarse->num_triangles) model->coarse_triangles += (uint32_t)geoset->coarse->num_triangles / 3;
}

/* A view begins: how large things are in it. */
void MDLX_DetailBegin(void) {
    float const *m = tr.viewDef.viewProjectionMatrix.v;
    int const detail = ri.CvarString ? atoi(ri.CvarString("r_model_detail", "1")) : 1;
    pixels_at_one = 0;
    if (detail != 1 || (tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_USE_ENTITY_CAMERA | RDF_UI_SPRITE))) return;
    pixels_at_one = sqrtf(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) * tr.drawableSize.height * tr.viewDef.viewport.h / 2;
}

/* Whether a model that stands at `transform` is small enough on the screen for its coarse meshes. All passes of a view
 * give the same answer, so a unit's shadow fits it. */
bool MDLX_DrawsCoarse(mdxModel_t const *model, mat4_t const *transform) {
    float const *m = tr.viewDef.viewProjectionMatrix.v, *at = transform->v;
    if (!model->coarse_triangles || pixels_at_one <= 0) return false;
    float const distance = fabsf(m[3] * at[12] + m[7] * at[13] + m[11] * at[14] + m[15]);
    float const scale = sqrtf(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]);
    float const pixels = model->detail_size * scale * pixels_at_one;
    return pixels * pixels <= (float)model->coarse_triangles * DETAIL_PIXELS * distance * distance;
}
