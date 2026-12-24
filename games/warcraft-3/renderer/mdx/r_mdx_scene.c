#include "r_mdx.h"
#include "renderer/r_local.h"
#include <stdlib.h>
#include <string.h>

/* The alpha pass's draw list. 1.29.2 draws everything blended of a view in one order across all its models
 * (tools/parity/probes/world-layers.py, #2942; portrait-layers.py, #2034): the lower priority plane first, then far to
 * near, whatever the filter modes. A layer is as far from the eye as the middle of its geoset's own extents, an emitter
 * and a ribbon as their pivot. We drew model after model in the entities' order, all particles of plane 0 and below
 * under them and the rest over them, so a Banshee's robe showed over the smoke before it.
 *
 * The models add what they draw while the alpha pass walks the entities (MDX_RenderModel): a single layer keeps its
 * evaluated tracks, its model's shader state and its bones, an instanced one its place in the instance queue, a trail its
 * vertices. MDLX_SceneFlush sorts the list and draws it, calling for the particles that lie under each entry. */

typedef enum {
    SCENE_LAYER, /* a geoset layer of a model drawn the single way */
    SCENE_INSTANCE, /* a layer in the instance queue (r_mdx_instance.c) */
    SCENE_RIBBON, /* a trail's strip */
    SCENE_KINDS,
} sceneKind_t;

typedef struct {
    mdxScenePlace_t place;
    uint32_t owner; /* the model's turn in the pass: of two as far, the earlier draws first */
    sceneKind_t kind;
    uint32_t index; /* into its kind's list */
} sceneEntry_t;

/* What the shader holds for one model between its layers. */
typedef struct {
    mat4_t matrix, lights[BZ_MODEL_LIGHT_MAX];
    mat3_t normal;
    int light_count, light_mode;
    float boundary;
    uint32_t owner;
    bool no_fogofwar; /* draws as if fully visible: RF_NO_FOGOFWAR */
} sceneModel_t;

typedef struct {
    mdxLayerDraw_t draw;
    uint32_t model, bones, num_bones;
} sceneLayer_t;

typedef struct {
    mdxSceneRibbon_t strip; /* its vertices are found by `first`: the array moves as it grows */
    uint32_t model, first;
} sceneRibbon_t;

/* A list that lives for one pass and keeps its memory. */
typedef struct {
    void *data;
    uint32_t count, capacity;
} sceneList_t;

#define SCENE_LIST_MIN 256 // elements; a list's first allocation, doubled when full; covers an ordinary battle
#define SCENE_NONE UINT32_MAX // an index: no model

static struct {
    sceneList_t entries, models, layers, ribbons, bones, verts;
    uint32_t owner;
    bool no_fogofwar; /* of the model adding its layers */
} scene;

/* `add` more elements at the end of a list, or NULL when there is no memory for them. */
static void *MDLX_SceneGrow(sceneList_t *list, uint32_t add, size_t size) {
    if (list->count + add > list->capacity) {
        uint32_t capacity = MAX(list->capacity, SCENE_LIST_MIN);
        while (capacity < list->count + add) capacity *= 2;
        void *data = ri.MemAlloc((long)(capacity * size));
        if (!data) {
            fprintf(stderr, "MDX scene: cannot allocate %u elements of %u bytes; a layer is not drawn\n", capacity,
                    (uint32_t)size);
            return NULL;
        }
        if (list->data) {
            memcpy(data, list->data, list->count * size);
            ri.MemFree(list->data);
        }
        list->data = data, list->capacity = capacity;
    }
    list->count += add;
    return (char *)list->data + (list->count - add) * size;
}

#define SCENE_GROW(list, type, add) ((type *)MDLX_SceneGrow(&scene.list, add, sizeof(type)))
#define SCENE_AT(list, type, index) ((type *)scene.list.data + (index))

/* Every model drawn in the alpha pass takes a turn, whether it draws the single way or instanced. */
void MDLX_SceneNextModel(bool no_fogofwar) {
    scene.owner++;
    scene.no_fogofwar = no_fogofwar;
}

/* How far from the eye a point of a model is. UI sprites have no eye: all their layers are as far as each other. */
float MDLX_SceneDistance(mat4_t const *matrix, vec3_t const *point) {
    if (tr.viewDef.rdflags & RDF_UI_SPRITE) return 0.0f;
    vec3_t const at = Matrix4_multiply_vector3(matrix, point);
    return Vector3_distance(&at, &tr.scene.eye);
}

/* Where a layer belongs. The model's matrix places the geoset's extents; bones do not move them. Of a model's geosets as
 * far as each other the first of the file draws last in an entity camera's view (#2034). In a world view 1.29.2 draws
 * them now in one order, now in the other, so there the Blend bases come before the additive overlays, then the file's
 * order: ShimmeringPortal's white disk would cover its textured layers otherwise (#643). A material's layers stay in
 * their order in both. */
mdxScenePlace_t MDLX_LayerPlace(mdxGeoset_t const *geoset, mdxMaterial_t const *material, uint32_t layer,
                                mat4_t const *matrix) {
    vec3_t const middle = Box3_Center(&geoset->default_bounds.box);
    uint32_t const file = geoset->index & 0xffff;
    uint32_t const turn = tr.viewDef.rdflags & RDF_USE_ENTITY_CAMERA ? 0xffff - file
                                                                     : (uint32_t)material->layers[0].blendMode << 16 | file;
    return (mdxScenePlace_t){ .priority = material->priority, .distance = MDLX_SceneDistance(matrix, &middle),
                              .rank = turn << 8 | (layer & 0xff) };
}

static void MDLX_SceneAdd(mdxScenePlace_t const *place, sceneKind_t kind, uint32_t index) {
    sceneEntry_t *entry = SCENE_GROW(entries, sceneEntry_t, 1);
    if (entry) *entry = (sceneEntry_t){ .place = *place, .owner = scene.owner, .kind = kind, .index = index };
}

/* The shader's state of the model that is adding its layers, kept once for all of them. */
static uint32_t MDLX_SceneModel(void) {
    modelState_t const *state = &mdlx.shader->state;
    uint32_t const last = scene.models.count - 1;
    sceneModel_t *model;
    if (scene.models.count && SCENE_AT(models, sceneModel_t, last)->owner == scene.owner) return last;
    if (!(model = SCENE_GROW(models, sceneModel_t, 1))) return SCENE_NONE;
    *model = (sceneModel_t){ .matrix = state->model, .normal = state->normalMatrix, .light_count = state->lightCount,
                             .light_mode = state->scene.mode, .boundary = state->boundary, .owner = scene.owner,
                             .no_fogofwar = scene.no_fogofwar };
    memcpy(model->lights, state->lights, MAX(0, state->lightCount) * sizeof(mat4_t));
    return last + 1;
}

/* The pose must be bound: the geoset's bones are copied. */
void MDLX_SceneAddLayer(mdxLayerDraw_t const *draw, mdxScenePlace_t const *place) {
    uint32_t const model = MDLX_SceneModel(), bones = scene.bones.count;
    sceneLayer_t const *last = scene.layers.count ? SCENE_AT(layers, sceneLayer_t, scene.layers.count - 1) : NULL;
    sceneLayer_t entry = { .draw = *draw, .model = model, .bones = bones };
    if (model == SCENE_NONE) return;
    if (last && last->model == model && last->draw.geoset == draw->geoset) { /* the material's next layer */
        entry.bones = last->bones, entry.num_bones = last->num_bones;
    } else {
        mat4_t *out = SCENE_GROW(bones, mat4_t, BZ_BONE_PALETTE_MAX);
        if (!out) return;
        entry.num_bones = MDLX_GeosetPalette(draw->state.model, draw->boned, out);
        scene.bones.count = bones + entry.num_bones;
    }
    sceneLayer_t *layer = SCENE_GROW(layers, sceneLayer_t, 1);
    if (!layer) return;
    *layer = entry;
    MDLX_SceneAdd(place, SCENE_LAYER, scene.layers.count - 1);
}

void MDLX_SceneAddInstance(uint32_t draw, mdxScenePlace_t const *place) { MDLX_SceneAdd(place, SCENE_INSTANCE, draw); }

/* A trail draws by its emitter's distance among the layers of plane 0, whatever plane its material names. An owned one
 * takes the light of the model that is adding its layers; the trail of a model that is gone takes the world's. */
void MDLX_SceneAddRibbon(mdxSceneRibbon_t const *ribbon, float distance, bool owned) {
    uint32_t const model = owned ? MDLX_SceneModel() : SCENE_NONE, first = scene.verts.count;
    vertex_t *verts;
    sceneRibbon_t *entry;
    if (!ribbon->nverts || !(verts = SCENE_GROW(verts, vertex_t, ribbon->nverts))) return;
    memcpy(verts, ribbon->verts, ribbon->nverts * sizeof(*verts));
    if (!(entry = SCENE_GROW(ribbons, sceneRibbon_t, 1))) return;
    *entry = (sceneRibbon_t){ .strip = *ribbon, .model = model, .first = first };
    MDLX_SceneAdd(&(mdxScenePlace_t){ .distance = distance, .rank = UINT32_MAX }, SCENE_RIBBON, scene.ribbons.count - 1);
}

static int MDLX_CompareSceneEntries(void const *a, void const *b) {
    sceneEntry_t const *lhs = a, *rhs = b;
    if (lhs->place.priority != rhs->place.priority) return lhs->place.priority < rhs->place.priority ? -1 : 1;
    if (lhs->place.distance != rhs->place.distance) return lhs->place.distance > rhs->place.distance ? -1 : 1;
    if (lhs->owner != rhs->owner) return lhs->owner < rhs->owner ? -1 : 1;
    if (lhs->place.rank != rhs->place.rank) return lhs->place.rank < rhs->place.rank ? -1 : 1;
    return lhs->index < rhs->index ? -1 : lhs->index > rhs->index;
}

static void MDLX_BindFogOfWar(uint32_t texture) {
    R_ActiveTexture(GL_TEXTURE2);
    R_BindGLTexture(GL_TEXTURE_2D, texture);
    R_ActiveTexture(GL_TEXTURE0);
}

/* Between two models, and before particles, trails and instances, which read the fog of war themselves. */
static void MDLX_SceneLeaveModel(uint32_t *current) {
    if (*current != SCENE_NONE && SCENE_AT(models, sceneModel_t, *current)->no_fogofwar && tr.world)
        MDLX_BindFogOfWar(R_GetFogOfWarTexture());
    *current = SCENE_NONE;
}

static void MDLX_SceneUseModel(uint32_t *current, uint32_t index) {
    modelState_t *state = &mdlx.shader->state;
    if (*current == index) return;
    MDLX_SceneLeaveModel(current);
    *current = index;
    if (index == SCENE_NONE) {
        MDLX_SetLighting(mdlx.shader, NULL);
        return;
    }
    sceneModel_t const *model = SCENE_AT(models, sceneModel_t, index);
    state->model = model->matrix, state->normalMatrix = model->normal;
    state->boundary = model->boundary;
    state->lightCount = model->light_count, state->scene.mode = model->light_mode;
    state->firstBoneLookupIndex = 0.0f;
    memcpy(state->lights, model->lights, MAX(0, model->light_count) * sizeof(mat4_t));
    if (model->no_fogofwar) MDLX_BindFogOfWar(tr.texture[TEX_WHITE]->texid);
}

static void MDLX_SceneDrawLayer(sceneLayer_t const *layer) {
    modelState_t *state = &mdlx.shader->state;
    memcpy(state->bones, SCENE_AT(bones, mat4_t, layer->bones), layer->num_bones * sizeof(mat4_t));
    state->boneCount = layer->num_bones;
    MDLX_DrawLayer(&layer->draw);
}

/* Neighbours of one batch draw together when no particles lie between them. Returns the entry after the run. */
static uint32_t MDLX_SceneDrawInstances(sceneEntry_t const *entries, uint32_t i, uint32_t *record) {
    uint32_t next = i + 1;
    while (next < scene.entries.count && entries[next].kind == SCENE_INSTANCE &&
           MDLX_InstanceSameBatch(entries[i].index, entries[next].index) &&
           !R_ParticlesUnder(entries[next].place.priority, entries[next].place.distance))
        next++;
    MDLX_InstanceDraw(entries[i].index, *record, next - i);
    *record += next - i;
    return next;
}

/* Sort the pass's entries and draw them, the particles of plane 0 and below in between; R_DrawParticles draws those of a
 * higher plane that no layer lies over. */
void MDLX_SceneFlush(void) {
    sceneEntry_t *entries = scene.entries.data;
    uint32_t const count = scene.entries.count;
    uint32_t model = SCENE_NONE, record = 0;

    if (count > 1) qsort(entries, count, sizeof(*entries), MDLX_CompareSceneEntries);
    FOR_LOOP(i, count) if (entries[i].kind == SCENE_INSTANCE) MDLX_InstanceRecord(entries[i].index);
    MDLX_InstanceUploadRecords();
    if (scene.layers.count || scene.ribbons.count) MDLX_UseView(mdlx.shader);
    for (uint32_t i = 0, next; i < count; i = next) {
        next = i + 1;
        if (R_ParticlesUnder(entries[i].place.priority, entries[i].place.distance)) {
            MDLX_SceneLeaveModel(&model);
            R_Call(glEnable, GL_DEPTH_TEST); /* a NoDepthTest layer leaves it off */
            R_DrawParticlesUnder(entries[i].place.priority, entries[i].place.distance);
        }
        if (entries[i].kind == SCENE_LAYER) {
            sceneLayer_t const *layer = SCENE_AT(layers, sceneLayer_t, entries[i].index);
            MDLX_SceneUseModel(&model, layer->model);
            MDLX_SceneDrawLayer(layer);
        } else if (entries[i].kind == SCENE_INSTANCE) {
            MDLX_SceneLeaveModel(&model);
            next = MDLX_SceneDrawInstances(entries, i, &record);
        } else {
            sceneRibbon_t const *ribbon = SCENE_AT(ribbons, sceneRibbon_t, entries[i].index);
            mdxSceneRibbon_t const *strip = &ribbon->strip;
            MDLX_SceneLeaveModel(&model);
            MDLX_SceneUseModel(&model, ribbon->model);
            MDLX_DrawRibbonVerts(strip->model, SCENE_AT(verts, vertex_t, ribbon->first), strip->nverts, strip->material,
                                 strip->team);
            MDLX_SceneLeaveModel(&model); /* the strip replaced the model's matrix and bones */
        }
    }
    MDLX_SceneLeaveModel(&model);
    if (count && mdlx.shader) MDLX_ResetGeosetState(mdlx.shader, false);
    R_DrawParticlesUnder(0, 0.0f);
    MDLX_InstanceDrop();
    scene.entries.count = scene.models.count = scene.layers.count = 0;
    scene.ribbons.count = scene.bones.count = scene.verts.count = 0;
    scene.owner = 0;
}

void MDLX_SceneShutdown(void) {
    sceneList_t *lists[] = { &scene.entries, &scene.models, &scene.layers, &scene.ribbons, &scene.bones, &scene.verts };
    FOR_LOOP(i, sizeof(lists) / sizeof(*lists)) if (lists[i]->data) ri.MemFree(lists[i]->data);
    memset(&scene, 0, sizeof(scene));
}
