/*
 * camera_state.c - a player's camera as fields that each move on a clock of their own.
 *
 * SetCameraField over time moves one field and leaves the others to go on with their moves, so a script can set five of
 * them in a row (Silverpine Sprint's chase camera does, every 0.02 s). A camera setup or a reset moves them all at once.
 *
 * clientCamera_t.start_time and end_time are the clock of the last move. A field on its way by an earlier move has a clock in
 * `own`; the camera's old_state and state hold where each field comes from and goes to.
 *
 * A camera of type 1 keeps its target at an absolute world height (CAMERA_FIELD_ZABSOLUTE) instead of an offset over the
 * ground. The type's numbers are read off Silverpine Sprint, the only map of ours that sets one: it gives a setup type 1
 * exactly when it gives it an absolute height, and 0 when it gives an offset.
 */
#include "core/camera_state.h"
#include "games/warcraft-3/common/w3_regions.h"

#define CAMERA_CLOCK_POSITION (CAMERA_FIELD_ZABSOLUTE + 1) // the target's place, which no camerafield names

_Static_assert(CAMERA_CLOCK_POSITION + 1 == CAMERA_CLOCK_COUNT, "one clock for each camera field and one for the place");

/* A camera's own turn where it stands, after it was aimed. Where Blizzard's maps use it the sense of a pitch is plain: a
 * shot of a blimp has 28, one of a dying Blademaster 328. A yaw is taken to go as rotation does; a roll is a guess. */
float *G_CameraLocalAngle(vec3_t *local, CAMERAFIELD field) {
    return field == CAMERA_FIELD_LOCAL_PITCH ? &local->x : field == CAMERA_FIELD_LOCAL_YAW ? &local->y : &local->z;
}

/* The field of a setup that is kept as given, or NULL for one with a rule of its own. */
float *G_CameraPlainField(camerasetup_t *camera, CAMERAFIELD field) {
    switch (field) {
        case CAMERA_FIELD_LOCAL_PITCH:
        case CAMERA_FIELD_LOCAL_YAW:
        case CAMERA_FIELD_LOCAL_ROLL: return G_CameraLocalAngle(&camera->local, field);
        case CAMERA_FIELD_DEPTH_OF_FIELD_DISTANCE: return &camera->focal_distance;
        case CAMERA_FIELD_DEPTH_OF_FIELD_SCALE: return &camera->focal_scale;
        case CAMERA_FIELD_ZABSOLUTE: return &camera->z_absolute;
        default: return NULL;
    }
}

/* Mirror low authored AoA values above the target while preserving their world-facing orbit. */
float G_CameraAuthoredToPitch(float value) { return value < 90 ? 90 + value : -90 - value; }
static float G_CameraPitchWrap(float value) { return (value = fmodf(value, 360)) < 0 ? value + 360 : value; }
/* Whether a pitch holds a low AoA (0..90) above the target, 90 + AoA. Every other AoA is stored -90 - AoA, but the
 * default camera (326), lerps and the client's orbit keep that angle a full turn away; judging by the sign alone took
 * the default's 326 for a low AoA, so a map setting only the AoA (Battle Tanks) turned the view 180 degrees while the
 * minimap's camera box stayed put. Only 90..180 modulo 360 is both forms; there the sign still tells them apart. */
static bool G_CameraPitchAbove(float value) {
    float const p = G_CameraPitchWrap(value);
    return value >= 0 && p >= 90 && p < 180;
}
float G_CameraPitchToAuthored(float value) {
    return G_CameraPitchAbove(value) ? G_CameraPitchWrap(value) - 90 : G_CameraPitchWrap(-90 - value);
}
float G_CameraAuthoredToYaw(float value, float pitch) {
    return G_CameraPitchAbove(pitch) ? 270 - value : 450 - value;
}
/* The same mapping back, a full turn wrapped off: the default yaw 0 is rotation 90, not 450. */
float G_CameraYawToAuthored(float value, float pitch) {
    return G_CameraPitchWrap(G_CameraAuthoredToYaw(value, pitch));
}

/* Read one sampled camera field in the authored units consumed by camera setters. */
float G_GetCameraStateField(camerasetup_t const *camera, CAMERAFIELD field) {
    if (!camera) {
        return 0.0f;
    }
    switch (field) {
        case CAMERA_FIELD_TARGET_DISTANCE: return camera->target_distance;
        case CAMERA_FIELD_FARZ: return camera->far_z;
        case CAMERA_FIELD_NEARZ: return camera->near_z;
        case CAMERA_FIELD_ANGLE_OF_ATTACK: return G_CameraPitchToAuthored(camera->viewangles.x);
        case CAMERA_FIELD_FIELD_OF_VIEW: return W3_CameraAuthoredFov(camera->fov);
        case CAMERA_FIELD_ROLL: return camera->viewangles.y;
        case CAMERA_FIELD_ROTATION: return G_CameraYawToAuthored(camera->viewangles.z, camera->viewangles.x);
        case CAMERA_FIELD_ZOFFSET: return camera->z_offset;
        default: {
            float const *plain = G_CameraPlainField((camerasetup_t *)camera, field);
            return plain ? *plain : 0.0f;
        }
    }
}

/* Write one authored camera field while preserving the setup's shared angle convention. */
bool G_SetCameraStateField(camerasetup_t *camera, CAMERAFIELD field, float value) {
    if (!camera) {
        return false;
    }
    switch (field) {
        case CAMERA_FIELD_TARGET_DISTANCE: camera->target_distance = value; break;
        case CAMERA_FIELD_FARZ: camera->far_z = value; break;
        case CAMERA_FIELD_NEARZ: camera->near_z = value; break;
        case CAMERA_FIELD_ANGLE_OF_ATTACK: {
            float rotation = G_CameraYawToAuthored(camera->viewangles.z, camera->viewangles.x);
            camera->viewangles.x = G_CameraAuthoredToPitch(value);
            camera->viewangles.z = G_CameraAuthoredToYaw(rotation, camera->viewangles.x);
            break;
        }
        case CAMERA_FIELD_FIELD_OF_VIEW: camera->fov = W3_CameraVerticalFov(value); break;
        case CAMERA_FIELD_ROLL: camera->viewangles.y = value; break;
        case CAMERA_FIELD_ROTATION: camera->viewangles.z = G_CameraAuthoredToYaw(value, camera->viewangles.x); break;
        case CAMERA_FIELD_ZOFFSET: camera->z_offset = value; break;
        default: {
            float *plain = G_CameraPlainField(camera, field);
            if (!plain) {
                fprintf(stderr, "WC3: unsupported camera field %d\n", field);
                return false;
            }
            *plain = value;
        }
    }
    return true;
}

/* Whether two pitches are stored alike, low AoAs being kept in a form of their own (G_CameraPitchAbove). */
static bool SamePitchForm(float a, float b) { return G_CameraPitchAbove(a) == G_CameraPitchAbove(b); }

/* A rotation stored beside the pitch `from`, as it is stored beside the pitch `to`. */
static float RotationBeside(float yaw, float from, float to) {
    return SamePitchForm(from, to) ? yaw : G_CameraAuthoredToYaw(G_CameraYawToAuthored(yaw, from), to);
}

static void CopyCameraField(camerasetup_t *to, camerasetup_t const *from, uint32_t clock) {
    switch (clock) {
        case CAMERA_CLOCK_POSITION: to->position = from->position; return;
        case CAMERA_FIELD_TARGET_DISTANCE: to->target_distance = from->target_distance; return;
        case CAMERA_FIELD_FARZ: to->far_z = from->far_z; return;
        case CAMERA_FIELD_NEARZ: to->near_z = from->near_z; return;
        case CAMERA_FIELD_FIELD_OF_VIEW: to->fov = from->fov; return;
        case CAMERA_FIELD_ROLL: to->viewangles.y = from->viewangles.y; return;
        case CAMERA_FIELD_ZOFFSET: to->z_offset = from->z_offset; return;
        case CAMERA_FIELD_ROTATION:
            to->viewangles.z = RotationBeside(from->viewangles.z, from->viewangles.x, to->viewangles.x);
            return;
        case CAMERA_FIELD_ANGLE_OF_ATTACK:
            to->viewangles.z = RotationBeside(to->viewangles.z, to->viewangles.x, from->viewangles.x);
            to->viewangles.x = from->viewangles.x;
            return;
        default: *G_CameraPlainField(to, clock) = *G_CameraPlainField((camerasetup_t *)from, clock);
    }
}

/* How far a field's move has come at `now`: 0 at its start, 1 at its end and after it. */
static float CameraShare(clientCamera_t const *camera, uint32_t clock, uint32_t now) {
    bool const own = camera->own[clock].end != 0;
    uint32_t const start = own ? camera->own[clock].start : camera->start_time;
    uint32_t const end = own ? camera->own[clock].end : camera->end_time;
    if (end <= start || now >= end) return 1;
    return now <= start ? 0 : (now - start) / (float)(end - start);
}

/* The ends are given as they are stored: a turn's shortest way to 326 from -394 would else end at -394. */
static float CameraNumber(float a, float b, float k) { return k <= 0 ? a : k >= 1 ? b : LerpNumber(a, b, k); }
static float CameraDegrees(float a, float b, float k) { return k <= 0 ? a : k >= 1 ? b : CL_GameLerpDegrees(a, b, k); }

static vec3_t CameraAnglesAt(clientCamera_t const *camera, uint32_t now) {
    vec3_t const *a = &camera->old_state.viewangles, *b = &camera->state.viewangles;
    float const pitch = CameraShare(camera, CAMERA_FIELD_ANGLE_OF_ATTACK, now);
    float const turn = CameraShare(camera, CAMERA_FIELD_ROTATION, now);
    float const roll = CameraDegrees(a->y, b->y, CameraShare(camera, CAMERA_FIELD_ROLL, now));

    if (SamePitchForm(a->x, b->x))
        return (vec3_t){ CameraDegrees(a->x, b->x, pitch), roll, CameraDegrees(a->z, b->z, turn) };
    /* Between a camera under its target and one over it the stored forms differ: turn the authored angles. */
    float const aoa = CameraDegrees(G_CameraPitchToAuthored(a->x), G_CameraPitchToAuthored(b->x), pitch);
    float const rotation = CameraDegrees(G_CameraYawToAuthored(a->z, a->x), G_CameraYawToAuthored(b->z, b->x), turn);
    float const x = G_CameraAuthoredToPitch(G_CameraPitchWrap(aoa));
    return (vec3_t){ x, roll, G_CameraAuthoredToYaw(rotation, x) };
}

/* Every field at `now`; a pan, a held turn and a followed unit are their own controllers' affair. */
camerasetup_t G_CameraFieldsAt(clientCamera_t const *camera, uint32_t now) {
    camerasetup_t const *a = &camera->old_state, *b = &camera->state;
    camerasetup_t out = *b;
#define AT(CLOCK) CameraShare(camera, CLOCK, now)
    float const place = AT(CAMERA_CLOCK_POSITION);
    if (place < 1) out.position = Vector2_lerp(&a->position, &b->position, place);
    out.viewangles = CameraAnglesAt(camera, now);
    out.local = (vec3_t){
        CameraDegrees(a->local.x, b->local.x, AT(CAMERA_FIELD_LOCAL_PITCH)),
        CameraDegrees(a->local.y, b->local.y, AT(CAMERA_FIELD_LOCAL_YAW)),
        CameraDegrees(a->local.z, b->local.z, AT(CAMERA_FIELD_LOCAL_ROLL)),
    };
    out.target_distance = CameraNumber(a->target_distance, b->target_distance, AT(CAMERA_FIELD_TARGET_DISTANCE));
    out.fov = CameraNumber(a->fov, b->fov, AT(CAMERA_FIELD_FIELD_OF_VIEW));
    out.z_offset = CameraNumber(a->z_offset, b->z_offset, AT(CAMERA_FIELD_ZOFFSET));
    out.near_z = CameraNumber(a->near_z, b->near_z, AT(CAMERA_FIELD_NEARZ));
    out.far_z = CameraNumber(a->far_z, b->far_z, AT(CAMERA_FIELD_FARZ));
    out.z_absolute = CameraNumber(a->z_absolute, b->z_absolute, AT(CAMERA_FIELD_ZABSOLUTE));
    out.focal_distance = CameraNumber(a->focal_distance, b->focal_distance, AT(CAMERA_FIELD_DEPTH_OF_FIELD_DISTANCE));
    out.focal_scale = CameraNumber(a->focal_scale, b->focal_scale, AT(CAMERA_FIELD_DEPTH_OF_FIELD_SCALE));
#undef AT
    return out;
}

/* All fields move from old_state to state together; 0 puts them there at once. */
void G_StartCameraClock(clientCamera_t *camera, uint32_t now, uint32_t duration) {
    camera->start_time = now;
    camera->end_time = now + duration;
    memset(camera->own, 0, sizeof(camera->own));
}

/* One field leaves from where it is; the caller then writes its goal into camera->state. */
void G_StartCameraField(clientCamera_t *camera, CAMERAFIELD field, uint32_t now, uint32_t duration) {
    camerasetup_t const current = G_CameraFieldsAt(camera, now);
    bool const moving = camera->end_time > camera->start_time && now < camera->end_time;

    FOR_LOOP(clock, CAMERA_CLOCK_COUNT) {
        if (clock == (uint32_t)field) continue;
        if (!camera->own[clock].end && moving) {
            camera->own[clock].start = camera->start_time;
            camera->own[clock].end = camera->end_time;
        } else if (!camera->own[clock].end || now >= camera->own[clock].end) {
            CopyCameraField(&camera->old_state, &camera->state, clock);
            camera->own[clock].end = 0;
        }
    }
    CopyCameraField(&camera->old_state, &current, field);
    camera->own[field].end = 0;
    camera->start_time = now;
    camera->end_time = now + duration;
}
