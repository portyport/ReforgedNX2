/*
 * r_mdx_children.c — the attachment points of a model that carry a model of their own, each with its matrix.
 *
 * The passes of one view all ask for them: the scene's lights, each shadow map, the solid pass and the alpha pass. The
 * first one evaluates those points' chains of nodes, and only theirs; the others get the same matrices from a table
 * that lives as long as the view's poses. A view without one (a portrait) evaluates them each time.
 */
#include "r_mdx.h"

#define MDLX_CHILD_SLOTS 2048u // hashed poses of a view, a power of 2; more entities than fit evaluate theirs again
#define MDLX_CHILD_POINTS 4096u // points kept for a view

typedef struct {
    mdxModel_t const *model;
    uint32_t frame, oldframe, clock, epoch, start, count;
    mat4_t transform;
} mdxChildPose_t;

static struct {
    mdxChildPose_t slots[MDLX_CHILD_SLOTS];
    mdxAttachmentPosition_t points[MDLX_CHILD_POINTS];
    uint32_t used, epoch, evaluated;
    bool open;
} child_poses;

void MDLX_ChildModelsBegin(void) {
    if (++child_poses.epoch == 0) {
        FOR_LOOP(i, MDLX_CHILD_SLOTS) child_poses.slots[i].epoch = 0;
        child_poses.epoch = 1;
    }
    child_poses.used = 0;
    child_poses.open = true;
}

void MDLX_ChildModelsEnd(void) { child_poses.open = false; }
uint32_t MDLX_ChildModelsEvaluated(void) { return child_poses.evaluated; }

static uint32_t MDLX_EvaluateChildModels(mdxPose_t const *pose, mdxAttachmentPosition_t *points, uint32_t max) {
    mdxModel_t const *model = pose->model;
    mdxAttachment_t const *shown[MDLX_CHILD_MODELS];
    mdxNode_t const *nodes[MDLX_CHILD_MODELS];
    uint32_t count = 0, chains = 0, index = 0;
    FOR_EACH_LIST(mdxAttachment_t, attachment, model->attachments) {
        uint32_t const id = attachment->node.node_id, place = index++;
        float visibility = 1.0f;
        if (!attachment->path[0] || count == MIN(max, MDLX_CHILD_MODELS)) continue;
        if (attachment->Visibility) MDLX_GetModelKeytrackValue(model, attachment->Visibility, pose->frame, &visibility);
        if (visibility < EPSILON) continue;
        if (id < MDX_MAX_NODES && model->nodes[id]) nodes[chains++] = model->nodes[id];
        points[count].index = place;
        shown[count++] = attachment;
    }
    if (chains) MDLX_BindNodeChains(pose, nodes, chains);
    child_poses.evaluated++;
    FOR_LOOP(i, count) {
        uint32_t const id = shown[i]->node.node_id;
        vec3_t pivot = { 0, 0, 0 };
        if (id < (uint32_t)model->num_pivots) pivot = model->pivots[id];
        points[i].name = shown[i]->node.name;
        points[i].path = shown[i]->path;
        if (id < MDX_MAX_NODES && model->nodes[id]) {
            pivot = Matrix4_multiply_vector3(&node_matrices[id], &pivot);
            Matrix4_multiply(pose->transform, &node_matrices[id], &points[i].transform);
        } else {
            points[i].transform = *pose->transform;
        }
        points[i].origin = Matrix4_multiply_vector3(pose->transform, &pivot);
    }
    return count;
}

/* The points of `pose` whose model shows, at most `max`, copied to `points`. `index` is a point's place in the model's
 * own list, so it names the same child in every frame. */
uint32_t MDLX_CollectChildModels(mdxPose_t const *pose, mdxAttachmentPosition_t *points, uint32_t max) {
    mdxModel_t const *model = pose->model;
    uint32_t const clock = MDLX_EntityClock();
    if (!model || !model->attachments || (model->flags_baked && !model->has_render_attachments)) return 0;
    if (!child_poses.open) return MDLX_EvaluateChildModels(pose, points, max);
    uint32_t hash = (uint32_t)((uintptr_t)model >> 4) ^ pose->frame * 2654435761u ^ pose->oldframe * 2246822519u;
    FOR_LOOP(i, 3) {
        union { float value; uint32_t bits; } const at = { .value = pose->transform->v[12 + i] };
        hash = (hash ^ at.bits) * 16777619u;
    }
    hash ^= hash >> 15;
    mdxChildPose_t *slot = NULL;
    FOR_LOOP(probe, 8) {
        mdxChildPose_t *const at = &child_poses.slots[(hash + probe) & (MDLX_CHILD_SLOTS - 1)];
        if (at->epoch != child_poses.epoch) { slot = at; break; }
        if (at->model != model || at->frame != pose->frame || at->oldframe != pose->oldframe || at->clock != clock ||
            memcmp(&at->transform, pose->transform, sizeof(at->transform))) continue;
        uint32_t const count = MIN(at->count, max);
        memcpy(points, child_poses.points + at->start, count * sizeof(*points));
        return count;
    }
    uint32_t const count = MDLX_EvaluateChildModels(pose, points, max);
    if (!slot || child_poses.used + count > MDLX_CHILD_POINTS) return count;
    *slot = (mdxChildPose_t){ .model = model, .frame = pose->frame, .oldframe = pose->oldframe, .clock = clock,
        .epoch = child_poses.epoch, .start = child_poses.used, .count = count, .transform = *pose->transform };
    memcpy(child_poses.points + child_poses.used, points, count * sizeof(*points));
    child_poses.used += count;
    return count;
}
