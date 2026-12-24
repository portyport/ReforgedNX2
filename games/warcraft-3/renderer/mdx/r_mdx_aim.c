/*
 * r_mdx_aim.c — a tower's head turns to what the tower attacks (#2900, docs/games/warcraft-3/turret-heads.md).
 *
 * 1.29.2 takes the model node named bone_turret (0x967570) and gives it a rotation of its own in the world while the
 * attack runs: its forward axis points at the target, level (0x80aa00, 0x80b7f0). The node's animated place and size
 * stay, and what hangs on it follows. The turn to a target, to another one and back to the animation takes 150 ms.
 *
 * The client says where renderEntity_t.look_at is. Everything here is presentation kept per entity number, set up by
 * MDLX_PushEntityAnimationTime for every evaluation of an entity's pose (drawing, shadow, picking, lights) and the same
 * for all of them in one frame. An entity that points nowhere costs one test and keeps sharing its pose.
 */
#include "r_mdx.h"
#include "renderer/r_local.h"

#define MDX_AIM_BLEND_MS 150 // milliseconds; 1.29.2's blend from the shown rotation to the next one (0x8104a0)

typedef struct mdxAim_s {
    uint32_t generation; /* renderEntity_t.generation the state belongs to */
    uint32_t target; /* renderEntity_t.look_at_target shown last; 0 = the animation */
    uint32_t last_time, start; /* milliseconds; the last frame it was set up in, and when the running blend began */
    quaternion_t from, shown; /* world rotations: what the blend leaves, and what the last evaluation gave */
    bool valid, blending;
    bool from_known; /* false at a blend's start out of the animation, whose rotation only the pose can tell */
} mdxAim_t;

static mdxAim_t aims[MAX_GAME_ENTITIES]; /* by entity number; only entities of a model with the node are ever touched */

static mdxAimScope_t aim; /* the entity whose pose is evaluated now */

static void MDLX_AimSetUp(renderEntity_t const *entity, uint32_t now) {
    mdxAim_t *const state = &aims[entity->number];
    if (!state->valid || state->generation != entity->generation || now < state->last_time) {
        *state = (mdxAim_t){ .generation = entity->generation, .target = entity->look_at_target, .valid = true };
    } else if (state->target != entity->look_at_target) {
        /* Nobody drew it for longer than a blend: the turn happened out of sight. */
        bool const seen = now - state->last_time < MDX_AIM_BLEND_MS;
        state->from = state->shown;
        state->from_known = state->target || state->blending;
        state->target = entity->look_at_target;
        state->blending = seen;
        state->start = now;
    }
    if (state->blending && now - state->start >= MDX_AIM_BLEND_MS) state->blending = false;
    state->last_time = now;
    if (state->target || state->blending)
        aim = (mdxAimScope_t){ .state = state, .model = entity->model->mdx, .point = entity->look_at };
}

/* Poses evaluated until MDLX_AimEnd are this entity's; returns what they were before. */
mdxAimScope_t MDLX_AimBegin(renderEntity_t const *entity, uint32_t now) {
    mdxAimScope_t const previous = aim;
    aim.state = NULL;
    if (entity && entity->number && entity->number < MAX_GAME_ENTITIES && entity->model &&
        entity->model->modeltype == ID_MDLX && entity->model->mdx && entity->model->mdx->aim_node)
        MDLX_AimSetUp(entity, now);
    return previous;
}

void MDLX_AimEnd(mdxAimScope_t const *previous) { aim = *previous; }

/* The pose evaluated now is this entity's alone: no table of shared poses may give or take it. */
bool MDLX_AimActive(mdxModel_t const *model) { return aim.state && aim.model == model; }

static quaternion_t MDLX_AimRotation(mat4_t const *matrix) {
    mat4_t unit = *matrix;
    FOR_LOOP(i, 3) Vector3_normalize((vec3_t *)unit.m[i]);
    return Quaternion_fromMatrix(&unit);
}

/* `global` is the node's animated matrix in the model's space. Replace its rotation with the aimed one about the
 * node's own pivot, where the animation puts it. */
void MDLX_AimNode(mdxModel_t const *model, mat4_t const *model_matrix, mdxNode_t const *node, mat4_t *global) {
    mdxAim_t *const state = aim.state;
    vec3_t pivot = { 0, 0, 0 };
    mat4_t world, unplace, turn;
    if (!MDLX_AimActive(model)) return;
    if (node->node_id < (uint32_t)model->num_pivots) pivot = model->pivots[node->node_id];
    Matrix4_multiply_affine(model_matrix, global, &world);
    vec3_t const at = Matrix4_multiply_vector3(&world, &pivot);
    quaternion_t rotation = MDLX_AimRotation(&world);
    if (state->blending && !state->from_known) state->from = rotation, state->from_known = true;
    if (state->target) {
        float const dx = aim.point.x - at.x, dy = aim.point.y - at.y;
        /* A target right on the pivot has no direction; the head stays as the animation holds it. */
        if (dx * dx + dy * dy > EPSILON)
            rotation = Quaternion_fromOrientation(&(orientation_t){ .yaw = atan2f(dy, dx) });
    }
    if (state->blending) {
        float const t = (float)(state->last_time - state->start) / MDX_AIM_BLEND_MS;
        rotation = Quaternion_slerp(&state->from, &rotation, t);
        rotation = Quaternion_normalized(&rotation);
    }
    state->shown = rotation;

    vec3_t const origin = { 0, 0, 0 }, place = Matrix4_multiply_vector3(global, &pivot);
    quaternion_t placed = MDLX_AimRotation(model_matrix);
    placed = Quaternion_unm(&placed);
    Matrix4_from_rotation_origin(&unplace, &placed, &origin);
    Matrix4_from_rotation_origin(&turn, &rotation, &origin);
    mat4_t const before = *global;
    Matrix4_multiply_affine(&unplace, &turn, global);
    FOR_LOOP(i, 3) {
        vec3_t *const axis = (vec3_t *)global->m[i];
        *axis = Vector3_scale(axis, Vector3_len((vec3_t const *)before.m[i]));
    }
    vec3_t const moved = Matrix4_multiply_vector3(global, &pivot);
    FOR_LOOP(i, 3) global->m[3][i] += ((float const *)&place)[i] - ((float const *)&moved)[i];
}
