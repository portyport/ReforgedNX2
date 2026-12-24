/* face_pose.c -- From a line and a time to the bones of the face (docs/nx/faces.md#a-face-at-a-time). */
#include "face.h"
#include <ctype.h>

uint32_t FACE_Key(cstring_t name) {
    uint32_t key = 2166136261u; /* FNV-1a */
    for (; *name; name++) key = (key ^ (uint32_t)tolower((unsigned char)*name)) * 16777619u;
    return key;
}

faceLine_t const *FACE_FindLine(faceSet_t const *set, cstring_t name) {
    if (!set || !name || !*name) return NULL;
    FOR_LOOP(i, set->num_lines) if (!strcasecmp(set->lines[i].name, name)) return set->lines + i;
    return NULL;
}

/* A cubic between two keys, with the slope the first leaves with and the second is met with. */
float FACE_CurveValue(faceKey_t const *keys, uint32_t count, float seconds) {
    uint32_t low = 0, high = count;
    if (!count) return 0;
    if (seconds <= keys[0].time) return keys[0].value;
    if (seconds >= keys[count - 1].time) return keys[count - 1].value;
    while (high - low > 1) {
        uint32_t const middle = (low + high) / 2;
        if (keys[middle].time <= seconds) low = middle; else high = middle;
    }
    faceKey_t const *a = keys + low, *b = a + 1;
    float const span = b->time - a->time;
    if (span <= 0) return b->value;
    float const t = (seconds - a->time) / span, t2 = t * t, t3 = t2 * t;
    return a->value * (2 * t3 - 3 * t2 + 1) + a->out * span * (t3 - 2 * t2 + t) +
           b->value * (3 * t2 - 2 * t3) + b->in * span * (t3 - t2);
}

void FACE_Shapes(faceRig_t const *rig, faceSet_t const *set, faceLine_t const *line, float seconds, float *on) {
    bool curved[FACE_MAX_SHAPES] = { false };
    memset(on, 0, sizeof(*on) * FACE_MAX_SHAPES);
    FOR_LOOP(c, line->count) {
        faceCurve_t const *curve = set->curves + line->first + c;
        FOR_LOOP(i, rig->num_shapes) if (rig->shapes[i].key == curve->key && !strcasecmp(rig->shapes[i].name, curve->shape)) {
            on[i] = FACE_CurveValue(set->keys + curve->first, curve->count, seconds);
            curved[i] = true;
            break;
        }
    }
    FOR_LOOP(i, rig->num_shapes) {
        faceShape_t const *shape = rig->shapes + i;
        /* A product has no part of its own unless a curve gives it one. */
        float value = shape->product && shape->count && !curved[i] ? 1 : on[i];
        FOR_LOOP(k, shape->count) {
            faceLink_t const *link = rig->links + shape->first + k;
            float const part = on[link->from] * link->scale + link->offset;
            value = shape->product ? value * part : value + part;
        }
        on[i] = MAX(shape->min, MIN(value, shape->max));
    }
}

bool FACE_BonePose(faceRig_t const *rig, faceBone_t const *bone, float const *on, facePose_t *pose) {
    bool moved = false;
    *pose = (facePose_t){ .turn = { 0, 0, 0, 1 }, .size = { 1, 1, 1 } };
    FOR_LOOP(i, bone->count) {
        faceMove_t const *move = rig->moves + bone->first + i;
        float const much = move->shape < rig->num_shapes ? on[move->shape] : 0;
        if (much == 0) continue;
        moved = true;
        pose->move = Vector3_mad(&pose->move, much, &move->move);
        pose->size = Vector3_mad(&pose->size, much, &move->grow);
        pose->turn.x += move->turn.x * much;
        pose->turn.y += move->turn.y * much;
        pose->turn.z += move->turn.z * much;
        pose->turn.w += move->turn.w * much;
    }
    if (moved) pose->turn = Quaternion_normalized(&pose->turn);
    return moved;
}
