#define API_PLAYERSTATE(NAME) \
jassContext_t const *NAME##Context = jass_getcontext(j); \
player_t *NAME = NAME##Context && NAME##Context->unit ? G_GetPlayerByNumber(NAME##Context->unit->s.player) : currentplayer;

extern player_t *currentplayer;

#include "games/warcraft-3/common/w3_regions.h"
#include "core/camera_state.h"

/* Every retail machine runs a native that presents to its own player (camera, interface, user control,
 * transmissions, a display query). Called in the shared context (a timer, a trigger without a player, map init or a
 * GetLocalPlayer() test every player passes), the native runs once in each player's context: every player's client
 * gets it and a query answers each player its own value. Used by the native named NATIVE as its first statement. */
#define API_EACH_PLAYER(NATIVE) if (!currentplayer) return jass_eachplayer(j, NATIVE)

static gameClient_t *G_CurrentCameraClient(cstring_t func) {
    (void)func;
    if (!currentplayer) {
        return NULL;
    }
    return G_GetPlayerClientByNumber(PLAYER_NUM(currentplayer));
}

static float G_CameraDegreesToRadians(float value) { return value * (float)M_PI / 180.0f; }

/* The camera as it stands at `now`, so that a new transition can start from the one on its way. */
static camerasetup_t G_CameraStateAtTime(gameClient_t *gc, uint32_t now) {
    if (!gc) return (camerasetup_t){ 0 };
    camerasetup_t current = G_CameraFieldsAt(&gc->camera, now);
    if (gc->camera.pan.active)
        current.position = G_CameraPanPositionAtTime(gc, now, NULL);
    /* The fields keep what was set under a turn (1.29.2, #414); the target is where the turn has taken it, so a pan, a
     * freeze or the next turn starts from the target on screen. */
    if (gc->camera.rotate.active)
        G_CameraRotateAtTime(gc, now, &current.position);
    return current;
}

/* A camera that turns absolute leaves from the height it is seen at. */
static void G_CameraEnterType(gameClient_t const *gc, camerasetup_t *from, int32_t type) {
    if (type == CAMERA_TYPE_ABSOLUTE && from->type != CAMERA_TYPE_ABSOLUTE) from->z_absolute = gc->ps.vieworigin.z;
    from->type = type;
}

/* Reconstruct the rendered orbit eye from the same target, orientation, and distance sent to the client. */
static vec3_t G_CameraEyePositionFromState(vec3_t const *target, vec3_t const *angles, float distance) {
    quaternion_t quat;
    mat4_t view, inverse;
    vec3_t eye, origin = Vector3_unm(target);

    quat = Quaternion_fromEuler(angles, ROTATE_ZYX);
    Matrix4_identity(&view);
    Matrix4_translate(&view, &(vec3_t){ 0, 0, -distance });
    Matrix4_rotateQuat(&view, &quat);
    Matrix4_translate(&view, &origin);
    Matrix4_inverse(&view, &inverse);
    eye = (vec3_t){ inverse.v[12], inverse.v[13], inverse.v[14] };
    return eye;
}
static vec3_t G_CameraEyePosition(player_t const *playerstate) {
    return G_CameraEyePositionFromState(&playerstate->vieworigin, &playerstate->viewangles, playerstate->distance);
}

/* Convert the client Euler yaw back to Warcraft's authored rotation field. */
static float G_CameraRotation(player_t const *p) { return G_CameraYawToAuthored(p->viewangles.z, p->viewangles.x); }

#define G_CAMERA_DEPTH_MIN 100.0f // world units; 1.29.2's least target distance and far Z a camera takes (#1305)
#define G_CAMERA_DEPTH_MAX 10000.0f // world units; its greatest: 12000, 30000 and 100000 read back 10000 (#1305)
#define G_CAMERA_FOV_MIN 20.0f // authored degrees; 5 read back as 20 in 1.29.2 (#1305)
#define G_CAMERA_FOV_MAX 120.0f // authored degrees; 170 read back as 120 (#1305)
#define G_CAMERA_ZOFFSET_MAX 4096.0f // world units either way; +-100000 read back +-4096 (#1305)

/* 1.29.2 caps what a camera takes, through SetCameraField and CameraSetupApply alike, while a camerasetup keeps what it
 * was given (#1305, tools/parity/probes/camera-field-caps.j). We applied every value as given, so a map's 12000
 * distance drew a wider view and minimap outline than retail's. Angles wrap and are not capped. */
static void G_CameraCapTaken(camerasetup_t *cam) {
    /* 3.0's absolute camera is the eye itself more than a view of a target: Silverpine Sprint gives it a distance of 5. */
    float const nearest = cam->type == CAMERA_TYPE_ABSOLUTE ? 1.0f : G_CAMERA_DEPTH_MIN;
    cam->target_distance = MIN(G_CAMERA_DEPTH_MAX, MAX(nearest, cam->target_distance));
    cam->far_z = MIN(G_CAMERA_DEPTH_MAX, MAX(G_CAMERA_DEPTH_MIN, cam->far_z));
    cam->fov = W3_CameraVerticalFov(MIN(G_CAMERA_FOV_MAX, MAX(G_CAMERA_FOV_MIN, W3_CameraAuthoredFov(cam->fov))));
    cam->z_offset = MIN(G_CAMERA_ZOFFSET_MAX, MAX(-G_CAMERA_ZOFFSET_MAX, cam->z_offset));
}

/* Retail 1.29.2 reflects zero-duration SetCameraField / CameraSetupApply immediately in GetCameraField without
 * waiting for the next client tick, while timed transitions still read their starting value until time advances (#2760). */
static void G_SyncCameraStateImmediate(gameClient_t *gc, camerasetup_t const *target) {
    gc->ps.distance = target->target_distance;
    player_set_lens(&gc->ps, &(gameCamera_t){ .fov = target->fov, .znear = target->near_z, .zfar = target->far_z });
    gc->ps.viewangles.x = target->viewangles.x;
    gc->ps.viewangles.y = target->viewangles.y;
    gc->ps.viewlocal = target->local;
    if (!gc->camera.rotate.active) gc->ps.viewangles.z = target->viewangles.z;
    gc->ps.vieworigin.z = target->type == CAMERA_TYPE_ABSOLUTE ? target->z_absolute : gc->camera.target_height + target->z_offset;
}

/* Whether the camera's distance is the script's own, which the player's default must not replace when their client
 * begins after main() (G_ApplyClientCameraPreference, #3006). */
static void G_CameraDistanceScripted(gameClient_t const *gc, bool scripted) {
    level.camera_preferences[gc->ps.number].scripted = scripted;
}

/* Start one field's move for the current JASS player; the others go on with theirs. */
static void G_SetCameraFieldForCurrentPlayer(CAMERAFIELD field, float value, float duration) {
    gameClient_t *gc = G_CurrentCameraClient("G_SetCameraFieldForCurrentPlayer");
    if (!gc) return;
    if (G_SkipCutscene()) {
        duration = 0.0f;
    }
    if ((uint32_t)field > CAMERA_FIELD_ZABSOLUTE) {
        fprintf(stderr, "WC3: unsupported camera field %d\n", field);
        return;
    }
    G_StartCameraField(&gc->camera, field, G_Time(), (uint32_t)(MAX(0.0f, duration) * 1000.0f));
    G_SetCameraStateField(&gc->camera.state, field, value);
    if (field == CAMERA_FIELD_TARGET_DISTANCE) G_CameraDistanceScripted(gc, true);
    G_CameraCapTaken(&gc->camera.state);
    /* A rotation set under SetCameraRotateMode's turn no longer ends it: 1.29.2 keeps the turned view and only the
     * getter reads the new value (#414). */
    if (gc->camera.end_time == gc->camera.start_time) {
        camerasetup_t const now = G_CameraFieldsAt(&gc->camera, G_Time());
        G_SyncCameraStateImmediate(gc, &now);
    }
}

/* Recover the authored target offset from the terrain-composed runtime target height. */
static float G_CameraZOffset(player_t const *p) {
    gameClient_t *gc = G_CurrentCameraClient("G_CameraZOffset");
    return gc ? p->vieworigin.z - gc->camera.target_height
              : p->vieworigin.z - CM_GetCameraHeightAtPoint(p->vieworigin.x, p->vieworigin.y) - CM_GetCameraHeightOffset();
}

static bool G_CameraParsePanRate(cstring_t text, float *rate) {
    char *end;
    double value;

    if (!text || !*text || !rate) return false;
    value = strtod(text, &end);
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') end++;
    if (end == text || *end || !isfinite(value) || value <= 0.0 || value > FLT_MAX) return false;
    *rate = (float)value;
    return isfinite(*rate) && *rate > 0.0f;
}

static bool G_CameraDefaultPanRates(vec2_t *rate) {
    cstring_t strafe = Stb_IniCacheFind(&game.config.misc, "CameraRates", "Strafe");
    cstring_t forward = Stb_IniCacheFind(&game.config.misc, "CameraRates", "Forward");

    return rate && G_CameraParsePanRate(strafe, &rate->x) && G_CameraParsePanRate(forward, &rate->y);
}

/* Scripted pans own only target XY. Scalar field interpolation remains independent,
 * matching Warcraft/Warsmash where setup fields and target movement can advance at
 * different rates. */
static void G_StartCameraPan(gameClient_t *gc, vec2_t destination, vec2_t rate) {
    camerasetup_t current;
    uint32_t now;

    if (!gc) return;
    now = G_Time();
    current = G_CameraStateAtTime(gc, now);
    destination = G_ClampCameraPosition(gc, &destination);
    G_ClearCameraTarget(gc, "G_StartCameraPan");
    /* A pan ends SetCameraRotateMode's turn and the view faces the rotation field again (1.29.2, #414); the turn
     * used to go on under the pan. */
    gc->camera.rotate.active = false;
    gc->camera.pan.start = current.position;
    gc->camera.pan.destination = destination;
    gc->camera.pan.rate = rate;
    gc->camera.pan.time = now;
    gc->camera.pan.active =
        (destination.x != current.position.x && rate.x > 0.0f) ||
        (destination.y != current.position.y && rate.y > 0.0f);
    if (!gc->camera.pan.active) {
        gc->camera.old_state.position = destination;
        gc->camera.state.position = destination;
        G_ClearCameraPan(gc);
    }
}

static void G_StartCameraPanTimed(gameClient_t *gc, vec2_t destination, float duration) {
    camerasetup_t current;
    vec2_t rate;

    if (!gc) return;
    if (G_SkipCutscene()) duration = 0.0f;
    destination = G_ClampCameraPosition(gc, &destination);
    current = G_CameraStateAtTime(gc, G_Time());
    if (duration <= 0.0f) {
        G_StartCameraPan(gc, destination, (vec2_t){ 0, 0 });
        return;
    }
    rate.x = fabsf(destination.x - current.position.x) / duration;
    rate.y = fabsf(destination.y - current.position.y) / duration;
    G_StartCameraPan(gc, destination, rate);
}

static void G_StartCameraPanDefault(gameClient_t *gc, vec2_t destination) {
    vec2_t rate;

    if (!gc) return;
    if (!G_CameraDefaultPanRates(&rate)) {
        fprintf(stderr, "WC3 camera: missing or invalid UI\\MiscData.txt CameraRates Strafe/Forward; default camera pan not started\n");
        return;
    }
    G_StartCameraPan(gc, destination, rate);
}

#ifdef WC3_DEBUG_CAMERA_TRACE
/* Emit opt-in camera samples for retail/Open Work Work comparisons without changing map JASS. */
void G_CameraTraceSnapshotForClient(gameClient_t *gc, cstring_t label) {
    player_t const *p;
    camerasetup_t *s;
    vec3_t const *ang;
    float dist, fov, roll, zoff, farz;
    float terrain, sample_height, realized_base, composed_z;
    float k = 0.0f;
    vec3_t eye, realized_target;
    static uint32_t sample;
    cstring_t enabled = gi.CvarString("camera_trace", "0");

    if (!enabled || !*enabled || !strcmp(enabled, "0")) return;
    if (!gc) return;
    p = &gc->ps;
    s = &gc->camera.state;
    terrain = CM_GetHeightAtPoint(p->vieworigin.x, p->vieworigin.y);
    sample_height = terrain;
    if (gc->camera.end_time > G_Time() && G_Time() != gc->camera.start_time) {
        k = (G_Time() - gc->camera.start_time) /
            (float)(gc->camera.end_time - gc->camera.start_time);
        /* Retail keeps the realized eye on the old setup while logical fields expose the new setup. */
        realized_target = p->vieworigin;
        eye = G_CameraEyePositionFromState(&realized_target, &gc->camera.old_state.viewangles,
                                           gc->camera.old_state.target_distance);
        ang = &p->viewangles;
        dist = p->distance;
        fov = p->fov;
        roll = p->viewangles.y;
        /* Report the logical interpolated offset; deriving it from vieworigin
         * uses the stale target height while a transition is in progress. */
        zoff = LerpNumber(gc->camera.old_state.z_offset, gc->camera.state.z_offset, k);
        farz = p->zfar;
    } else {
        if (gc->camera.end_time > gc->camera.start_time && G_Time() < gc->camera.end_time)
            s = &gc->camera.old_state;
        ang = &s->viewangles;
        dist = s->target_distance;
        fov = s->fov;
        roll = s->viewangles.y;
        zoff = s->z_offset;
        farz = s->far_z;
        realized_target = p->vieworigin;
        eye = G_CameraEyePositionFromState(&realized_target, &p->viewangles, p->distance);
    }
    realized_base = p->vieworigin.z - zoff;
    composed_z = gc->camera.target_height + zoff;
    /* Retail exposes newly applied setup fields immediately, while its eye and
     * target getters continue to report the realized camera until the next
     * client update. Keep both halves of that contract in the trace. */
    fprintf(stderr,
            "CAMTRACE n=%u t=%.3f label=%s tx=%.3f ty=%.3f tz=%.3f ex=%.3f ey=%.3f ez=%.3f dist=%.3f aoa=%.3f rot=%.3f fov=%.3f roll=%.3f zoff=%.3f farz=%.3f terrain=%.3f sampleheight=%.3f targetbase=%.3f realizedbase=%.3f composedz=%.3f setupx=%.3f setupy=%.3f k=%.3f\n",
            (unsigned)++sample, G_Time() / 1000.0f, label ? label : "camera-event",
            p->vieworigin.x, p->vieworigin.y, p->vieworigin.z, eye.x, eye.y, eye.z,
            dist, G_CameraDegreesToRadians(G_CameraPitchToAuthored(ang->x)),
            G_CameraDegreesToRadians(G_CameraYawToAuthored(ang->z, ang->x)),
            G_CameraDegreesToRadians(W3_CameraAuthoredFov(fov)),
            G_CameraDegreesToRadians(roll), zoff, farz, terrain, sample_height, gc->camera.target_height,
            realized_base, composed_z, gc->camera.state.position.x, gc->camera.state.position.y, k);
}

void G_CameraTraceSnapshot(cstring_t label) {
    G_CameraTraceSnapshotForClient(G_CurrentCameraClient("G_CameraTraceSnapshot"), label);
}
#endif

static void G_SetCameraPositionForCurrentPlayer(cstring_t func, float x, float y,
                                                 bool set_z, float z_offset,
                                                 float duration) {
    gameClient_t *gc = G_CurrentCameraClient(func);
    vec2_t position = { x, y };

    if (!gc) {
        return;
    }
    /* 1.29.2 ignores the point under SetCameraRotateMode's turn and stops the turn where it is (#414). */
    if (gc->camera.rotate.active) {
        G_FreezeCameraRotate(gc, G_Time());
        return;
    }
    if (G_SkipCutscene()) {
        duration = 0;
    }
    position = G_ClampCameraPosition(gc, &position);
    G_ClearCameraTarget(gc, func);
    G_ClearCameraPan(gc);
    gc->camera.old_state = gc->camera.state;
    gc->camera.target_height = gc->ps.vieworigin.z;
    gc->camera.state.position = position;
    if (set_z) {
        gc->camera.state.z_offset = z_offset;
    }
    G_StartCameraClock(&gc->camera, G_Time(), (uint32_t)(duration * 1000));
}

uint32_t SetCameraTargetController(jass_t *j) {
    API_EACH_PLAYER(SetCameraTargetController);
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float xoffset = jass_checknumber(j, 2);
    float yoffset = jass_checknumber(j, 3);
    bool inheritOrientation = jass_checkboolean(j, 4);
    gameClient_t *gc = G_CurrentCameraClient("SetCameraTargetController");
    if (!gc) {
        return 0;
    }
    G_ClearCameraPan(gc);
    gc->camera.target_controller = whichUnit;
    gc->camera.target_offset = (vec2_t){ xoffset, yoffset };
    gc->camera.target_mode = inheritOrientation ? CAMERA_TARGET_FOLLOW_FACING : CAMERA_TARGET_FOLLOW;
    if (whichUnit) {
        vec2_t position = { whichUnit->s.origin2.x + xoffset, whichUnit->s.origin2.y + yoffset };
        /* Only the target follows the unit; the fields go on with the moves they are on. */
        gc->camera.old_state.position = gc->camera.state.position = G_ClampCameraPosition(gc, &position);
        if (inheritOrientation) {
            gc->camera.old_state.viewangles.z = 90.0f - (float)RAD2DEG(whichUnit->s.angle);
            gc->camera.state.viewangles.z = 90.0f - (float)RAD2DEG(whichUnit->s.angle);
        }
    } else {
        gc->camera.target_offset = (vec2_t){ 0, 0 };
        gc->camera.target_mode = CAMERA_TARGET_FOLLOW;
    }
    return 0;
}
uint32_t SetCameraOrientController(jass_t *j) {
    API_EACH_PLAYER(SetCameraOrientController);
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float xoffset = jass_checknumber(j, 2);
    float yoffset = jass_checknumber(j, 3);
    gameClient_t *gc = G_CurrentCameraClient("SetCameraOrientController");
    uint32_t now;
    camerasetup_t current;
    vec3_t target;

    if (!gc) {
        return 0;
    }
    if (!whichUnit) {
        G_ClearCameraTarget(gc, "SetCameraOrientController");
        return 0;
    }

    /* Warcraft's orient controller rotates a stationary camera source toward
     * the moving unit.  Sample any active scalar transition first so taking
     * ownership does not snap to an old transition endpoint. */
    now = G_Time();
    current = G_CameraStateAtTime(gc, now);
    G_ClearCameraPan(gc);
    target = G_MakeServerOrigin(current.position.x, current.position.y, current.z_offset);
    gc->camera.old_state = gc->camera.state = current;
    G_StartCameraClock(&gc->camera, now, 0);
    gc->camera.target_controller = whichUnit;
    gc->camera.target_offset = (vec2_t){ xoffset, yoffset };
    gc->camera.target_mode = CAMERA_TARGET_ORIENT;
    gc->camera.orient_eye = G_CameraEyePositionFromState(&target, &current.viewangles, current.target_distance);
    return 0;
}
uint32_t SetCameraPosition(jass_t *j) {
    API_EACH_PLAYER(SetCameraPosition);
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    G_SetCameraPositionForCurrentPlayer("SetCameraPosition", x, y, false, 0.0f, 0);
    return 0;
}
uint32_t SetCameraQuickPosition(jass_t *j) {
    API_EACH_PLAYER(SetCameraQuickPosition);
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    gameClient_t *gc = G_CurrentCameraClient("SetCameraQuickPosition");
    if (!gc) {
        return 0;
    }
    /* Warcraft's quick position is the spacebar recall point. It must not
     * mutate the current camera target when the script assigns it. */
    gc->camera.quick_position = MAKE(vec2_t, x, y);
    gc->camera.quick_position_set = true;
    /* A newer quick position supersedes prior alerts on repeated Space presses (#2475).
     * The reliable marker envelope requires a positive duration even for a non-drawing reset. */
    G_SendMinimapPing(gc, &gc->camera.quick_position, 1.0f, COLOR32_WHITE, MINIMAP_PING_RESET_RECALL);
    return 0;
}
uint32_t SetCameraBounds(jass_t *j) {
    float bounds[8];

    FOR_LOOP(i, 8) {
        bounds[i] = jass_checknumber(j, i + 1);
    }
    G_SetCameraBounds(bounds);
    return 0;
}
/* Freeze the current timed camera transition at its sampled state. */
uint32_t StopCamera(jass_t *j) {
    API_EACH_PLAYER(StopCamera);
    gameClient_t *gc = G_CurrentCameraClient("StopCamera");
    uint32_t now;

    (void)j;
    if (!gc) {
        return 0;
    }
    now = G_Time();
    gc->camera.state = G_CameraStateAtTime(gc, now);
    gc->camera.old_state = gc->camera.state;
    G_StartCameraClock(&gc->camera, now, 0);
    G_ClearCameraPan(gc);
    /* The turn stops but its view holds (1.29.2, #414); ending it here dropped the view back to the rotation field. */
    if (gc->camera.rotate.active) G_FreezeCameraRotate(gc, now);
    return 0;
}
uint32_t ResetToGameCamera(jass_t *j) {
    API_EACH_PLAYER(ResetToGameCamera);
    float duration = jass_checknumber(j, 1);
    gameClient_t *gc = G_CurrentCameraClient("ResetToGameCamera");
    if (!gc) {
        return 0;
    }
    if (G_SkipCutscene()) {
        duration = 0;
    }
    G_ClearCameraTarget(gc, "ResetToGameCamera");
    G_ClearCameraPan(gc);
    gc->camera.rotate.active = false;
    /* Retail reset returns to ordinary gameplay camera control, including stopping
     * scripted camera shake. Warcraft map wrappers commonly pair these calls, but
     * ResetToGameCamera itself must leave no transient noise behind. */
    memset(gc->camera.noise, 0, sizeof(gc->camera.noise));
    gc->camera.old_state = gc->camera.state;
    {
        gameCamera_t cam;
        CL_GameDefaultCamera(&cam);
        cam.distance = G_ClientCameraDefaultDistance(gc);
        G_CameraDistanceScripted(gc, false);
        gc->camera.state.viewangles = (vec3_t){ cam.pitch, 0, cam.yaw };
        gc->camera.state.local = (vec3_t){ 0, 0, 0 };
        gc->camera.state.fov = cam.fov;
        gc->camera.state.target_distance = cam.distance;
        gc->camera.state.z_offset = 0.0f;
        gc->camera.state.type = CAMERA_TYPE_GROUND;
        gc->camera.state.focal_distance = gc->camera.state.focal_scale = 0;
        gc->camera.state.near_z = cam.znear;
        gc->camera.state.far_z = cam.zfar;
    }
    G_StartCameraClock(&gc->camera, G_Time(), (uint32_t)(duration * 1000));
    /* As after SetCameraField, the next line reads the new values (1650 in main-camera.j); ours read the old (#3006). */
    if (gc->camera.end_time == gc->camera.start_time) G_SyncCameraStateImmediate(gc, &gc->camera.state);
    return 0;
}
uint32_t PanCameraTo(jass_t *j) {
    API_EACH_PLAYER(PanCameraTo);
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    G_StartCameraPanDefault(G_CurrentCameraClient("PanCameraTo"), (vec2_t){ x, y });
    return 0;
}
uint32_t PanCameraToTimed(jass_t *j) {
    API_EACH_PLAYER(PanCameraToTimed);
    float x = jass_checknumber(j, 1);
    float y = jass_checknumber(j, 2);
    float duration = jass_checknumber(j, 3);
    G_StartCameraPanTimed(G_CurrentCameraClient("PanCameraToTimed"), (vec2_t){ x, y }, duration);
    return 0;
}
#define WC3_CAMERA_PAN_EPSILON 0.001f // seconds or world units; retail 1.29.2 CGameCamera::Pan/PanTimed instant-snap threshold that skips zOffsetDest

/* Retail 1.29.2 CGameCamera::Pan / PanTimed (0x5e1a00 / 0x5e1d70) snap XY and
 * jump past the useZ height animation whenever distance < 0.001 (or duration <
 * 0.001 for PanTimed), leaving CAMERA_FIELD_ZOFFSET untouched. */
static bool G_CameraPanHasDisplacement(gameClient_t *gc, vec2_t destination) {
    camerasetup_t cur = G_CameraStateAtTime(gc, G_Time());
    vec2_t dst = G_ClampCameraPosition(gc, &destination);
    float dx = dst.x - cur.position.x, dy = dst.y - cur.position.y;
    return sqrtf(dx * dx + dy * dy) >= WC3_CAMERA_PAN_EPSILON;
}

uint32_t PanCameraToWithZ(jass_t *j) {
    API_EACH_PLAYER(PanCameraToWithZ);
    vec2_t dst = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    float zOffsetDest = jass_checknumber(j, 3);
    gameClient_t *gc = G_CurrentCameraClient("PanCameraToWithZ");
    if (gc) {
        if (G_CameraPanHasDisplacement(gc, dst))
            G_SetCameraFieldForCurrentPlayer(CAMERA_FIELD_ZOFFSET, zOffsetDest, 0.0f);
        G_StartCameraPanDefault(gc, dst);
    }
    return 0;
}
uint32_t PanCameraToTimedWithZ(jass_t *j) {
    API_EACH_PLAYER(PanCameraToTimedWithZ);
    vec2_t dst = { jass_checknumber(j, 1), jass_checknumber(j, 2) };
    float zOffsetDest = jass_checknumber(j, 3);
    float duration = jass_checknumber(j, 4);
    gameClient_t *gc = G_CurrentCameraClient("PanCameraToTimedWithZ");
    if (gc) {
        if (duration >= WC3_CAMERA_PAN_EPSILON && G_CameraPanHasDisplacement(gc, dst))
            G_SetCameraFieldForCurrentPlayer(CAMERA_FIELD_ZOFFSET, zOffsetDest, duration);
        G_StartCameraPanTimed(gc, dst, duration);
    }
    return 0;
}
uint32_t SetCinematicCamera(jass_t *j) {
    //cstring_t cameraModelFile = jass_checkstring(j, 1);
    return 0;
}
/* SetCameraRotateMode turns the camera round (x, y) by radiansToSweep over duration (RotateCameraAroundLocBJ passes
 * degrees * bj_DEGTORAD), as a 1.29.2 capture shows (#414, cinematics.md): the target orbits the point from where it is
 * and the view turns with it from the rotation field, counter-clockwise from above when positive, a full turn included,
 * which a field transition's shortest arc cannot express. It used to move the target onto the point at once. The
 * fields keep reading what was set; the turned view holds until a pan, a camera setup or ResetToGameCamera.
 * TODO: a turn started under a pan or a field transition takes them where they are; 1.29.2 was not captured there. */
uint32_t SetCameraRotateMode(jass_t *j) {
    API_EACH_PLAYER(SetCameraRotateMode);
    float const x = jass_checknumber(j, 1), y = jass_checknumber(j, 2);
    float const sweep = (float)RAD2DEG(jass_checknumber(j, 3)), duration = jass_checknumber(j, 4);
    gameClient_t *gc = G_CurrentCameraClient("SetCameraRotateMode");
    uint32_t const now = G_Time();

    if (!gc) return 0;
    gc->camera.state = G_CameraStateAtTime(gc, now);
    gc->camera.old_state = gc->camera.state;
    G_StartCameraClock(&gc->camera, now, 0);
    G_ClearCameraTarget(gc, "SetCameraRotateMode");
    G_ClearCameraPan(gc);
    gc->camera.rotate = (__typeof__(gc->camera.rotate)){
        .active = true,
        .time = now,
        .duration = G_SkipCutscene() ? 0 : (uint32_t)(MAX(0.0f, duration) * 1000.0f),
        .yaw = gc->camera.state.viewangles.z,
        .sweep = sweep,
        .center = { x, y },
        .start = gc->camera.state.position,
    };
    return 0;
}
uint32_t SetCameraField(jass_t *j) {
    API_EACH_PLAYER(SetCameraField);
    CAMERAFIELD *whichField = jass_checkhandle(j, 1, "camerafield");
    float value = jass_checknumber(j, 2);
    float duration = jass_checknumber(j, 3);

    if (whichField) {
        G_SetCameraFieldForCurrentPlayer(*whichField, value, duration);
    }
    return 0;
}
uint32_t AdjustCameraField(jass_t *j) {
    API_EACH_PLAYER(AdjustCameraField);
    CAMERAFIELD *whichField = jass_checkhandle(j, 1, "camerafield");
    float offset = jass_checknumber(j, 2);
    float duration = jass_checknumber(j, 3);
    gameClient_t *gc = G_CurrentCameraClient("AdjustCameraField");

    if (gc && whichField) {
        camerasetup_t current = G_CameraStateAtTime(gc, G_Time());
        G_SetCameraFieldForCurrentPlayer(*whichField, G_GetCameraStateField(&current, *whichField) + offset, duration);
    }
    return 0;
}
uint32_t CreateCameraSetup(jass_t *j) {
    API_ALLOC(camerasetup_t, camerasetup);
    {
        gameCamera_t cam;
        CL_GameDefaultCamera(&cam);
        camerasetup->viewangles = (vec3_t){ cam.pitch, 0, cam.yaw };
        camerasetup->fov = cam.fov;
        camerasetup->target_distance = cam.distance;
        camerasetup->near_z = cam.znear;
        camerasetup->far_z = cam.zfar;
    }
    return 1;
}
uint32_t CameraSetupSetField(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    CAMERAFIELD *whichField = jass_checkhandle(j, 2, "camerafield");
    float value = jass_checknumber(j, 3);
    if (!whichSetup || !whichField) return 0;
    switch (*whichField) {
        /* 1.29.2's camerasetup keeps a negative distance or Z offset as 0 and every other value as given (#1305). */
        case CAMERA_FIELD_TARGET_DISTANCE: whichSetup->target_distance = MAX(0.0f, value); break;
        case CAMERA_FIELD_FARZ: whichSetup->far_z = value; break;
        case CAMERA_FIELD_NEARZ: whichSetup->near_z = value; break;
        case CAMERA_FIELD_ANGLE_OF_ATTACK: {
            float rotation = G_CameraYawToAuthored(whichSetup->viewangles.z, whichSetup->viewangles.x);
            whichSetup->viewangles.x = G_CameraAuthoredToPitch(value);
            whichSetup->viewangles.z = G_CameraAuthoredToYaw(rotation, whichSetup->viewangles.x);
            break;
        }
        case CAMERA_FIELD_FIELD_OF_VIEW: whichSetup->fov = W3_CameraVerticalFov(value); break;
        case CAMERA_FIELD_ROLL: whichSetup->viewangles.y = value; break;
        case CAMERA_FIELD_ROTATION: whichSetup->viewangles.z = G_CameraAuthoredToYaw(value, whichSetup->viewangles.x); break;
        case CAMERA_FIELD_ZOFFSET: whichSetup->z_offset = MAX(0.0f, value); break;
        default: G_SetCameraStateField(whichSetup, *whichField, value); break;
    }
//    float duration = jass_checknumber(j, 4);
    return 0;
}
uint32_t CameraSetupGetField(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    uint32_t *whichField = jass_checkhandle(j, 2, "camerafield");
    float value = 0;
    if (!whichSetup || !whichField) return jass_pushnumber(j, 0);
    switch (*whichField) {
        case CAMERA_FIELD_TARGET_DISTANCE: value = whichSetup->target_distance; break;
        case CAMERA_FIELD_FARZ: value = whichSetup->far_z; break;
        case CAMERA_FIELD_NEARZ: value = whichSetup->near_z; break;
        case CAMERA_FIELD_ANGLE_OF_ATTACK: value = G_CameraPitchToAuthored(whichSetup->viewangles.x); break;
        case CAMERA_FIELD_FIELD_OF_VIEW: value = W3_CameraAuthoredFov(whichSetup->fov); break;
        case CAMERA_FIELD_ROLL: value = whichSetup->viewangles.y; break;
        case CAMERA_FIELD_ROTATION: value = G_CameraYawToAuthored(whichSetup->viewangles.z, whichSetup->viewangles.x); break;
        case CAMERA_FIELD_ZOFFSET: value = whichSetup->z_offset; break;
        default: value = G_GetCameraStateField(whichSetup, *whichField); break;
    }
    return jass_pushnumber(j, value);
}
uint32_t CameraSetupSetDestPosition(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
//    float duration = jass_checknumber(j, 4);
    if (!whichSetup) return 0;
    whichSetup->position.x = x;
    whichSetup->position.y = y;
    return 0;
}
uint32_t CameraSetupGetDestPositionLoc(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    if (!whichSetup) return jass_pushnullhandle(j, "location");
    /* 1.29.2 allocates a fresh consecutive location handle rather than aliasing setup storage (#1917). */
    API_ALLOC(vec2_t, location);
    *location = whichSetup->position;
    return 1;
}
uint32_t CameraSetupGetDestPositionX(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    return jass_pushnumber(j, whichSetup ? whichSetup->position.x : 0);
}
uint32_t CameraSetupGetDestPositionY(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    return jass_pushnumber(j, whichSetup ? whichSetup->position.y : 0);
}
/* CameraSetup Apply variants share one state transition. The plain Apply
 * still has no retained per-field duration, but WithZ must override the setup's
 * authored Z offset exactly like Warsmash's setTargetZOffset path. */
static void G_ApplyCameraSetup(camerasetup_t *setup, bool apply_position,
                               bool override_z, float z_offset, float duration_ms) {
    gameClient_t *gc = G_CurrentCameraClient("CameraSetupApply");
    camerasetup_t current;
    if (!gc || !setup) {
        return;
    }
    if (G_SkipCutscene()) {
        duration_ms = 0;
    }
    current = G_CameraStateAtTime(gc, G_Time());
    G_ClearCameraTarget(gc, "CameraSetupApply");
    if (apply_position) G_ClearCameraPan(gc);
    gc->camera.rotate.active = false;
    G_CameraEnterType(gc, &current, setup->type);
    gc->camera.old_state = current;
    if (apply_position && (setup->position.x != current.position.x ||
                           setup->position.y != current.position.y)) {
        gc->camera.target_height = CM_GetCameraHeightAtPoint(setup->position.x, setup->position.y);
    }
    gc->camera.state = *setup;
    G_CameraDistanceScripted(gc, true);
    if (!apply_position) {
        gc->camera.state.position = current.position;
    }
    /* Retail applies the setup's authored Z offset for ordinary CameraSetupApply*;
     * only the WithZ variants replace it with their explicit argument. */
    if (override_z) {
        gc->camera.state.z_offset = z_offset;
    }
    G_CameraCapTaken(&gc->camera.state);
    gc->camera.state.position = G_ClampCameraPosition(gc, &gc->camera.state.position);
    G_StartCameraClock(&gc->camera, G_Time(), (uint32_t)duration_ms);
    if (gc->camera.end_time == gc->camera.start_time) G_SyncCameraStateImmediate(gc, &gc->camera.state);
}
uint32_t CameraSetupApply(jass_t *j) {
    API_EACH_PLAYER(CameraSetupApply);
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    bool doPan = jass_checkboolean(j, 2);
    bool panTimed = jass_checkboolean(j, 3);
    if (whichSetup && doPan && panTimed) {
        vec2_t destination = whichSetup->position;
        G_ApplyCameraSetup(whichSetup, false, false, 0.0f, 0);
        G_StartCameraPanDefault(G_CurrentCameraClient("CameraSetupApply"), destination);
    } else {
        G_ApplyCameraSetup(whichSetup, doPan, false, 0.0f, 0);
    }
#ifdef WC3_DEBUG_CAMERA_TRACE
    G_CameraTraceSnapshot("CameraSetupApply");
#endif
    return 0;
}
uint32_t CameraSetupApplyWithZ(jass_t *j) {
    API_EACH_PLAYER(CameraSetupApplyWithZ);
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    float zDestOffset = jass_checknumber(j, 2);
    if (whichSetup) {
        vec2_t destination = whichSetup->position;
        G_ApplyCameraSetup(whichSetup, false, true, zDestOffset, 0);
        G_StartCameraPanDefault(G_CurrentCameraClient("CameraSetupApplyWithZ"), destination);
    }
#ifdef WC3_DEBUG_CAMERA_TRACE
    G_CameraTraceSnapshot("CameraSetupApplyWithZ");
#endif
    return 0;
}
uint32_t CameraSetupApplyForceDuration(jass_t *j) {
    API_EACH_PLAYER(CameraSetupApplyForceDuration);
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    bool doPan = jass_checkboolean(j, 2);
    float forceDuration = jass_checknumber(j, 3);
    G_ApplyCameraSetup(whichSetup, doPan, false, 0.0f, forceDuration * 1000);
#ifdef WC3_DEBUG_CAMERA_TRACE
    G_CameraTraceSnapshot("CameraSetupApplyForceDuration");
#endif
    return 0;
}
uint32_t CameraSetupApplyForceDurationWithZ(jass_t *j) {
    API_EACH_PLAYER(CameraSetupApplyForceDurationWithZ);
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    float zDestOffset = jass_checknumber(j, 2);
    float forceDuration = jass_checknumber(j, 3);
    G_ApplyCameraSetup(whichSetup, true, true, zDestOffset, forceDuration * 1000);
#ifdef WC3_DEBUG_CAMERA_TRACE
    G_CameraTraceSnapshot("CameraSetupApplyForceDurationWithZ");
#endif
    return 0;
}
/* Store the native's inputs only; G_RunClients owns the waveform so the shake stays game logic. */
static void G_SetCameraNoise(cameraNoiseSlot_t slot, float magnitude, float velocity, bool vert_only) {
    gameClient_t *gc = G_CurrentCameraClient("G_SetCameraNoise");

    if (!gc) return;
    gc->camera.noise[slot].magnitude = magnitude;
    gc->camera.noise[slot].velocity = velocity;
    gc->camera.noise[slot].vert_only = vert_only;
}

uint32_t CameraSetTargetNoise(jass_t *j) {
    API_EACH_PLAYER(CameraSetTargetNoise);
    G_SetCameraNoise(CAMERA_NOISE_TARGET, jass_checknumber(j, 1), jass_checknumber(j, 2), false);
    return 0;
}
uint32_t CameraSetSourceNoise(jass_t *j) {
    API_EACH_PLAYER(CameraSetSourceNoise);
    G_SetCameraNoise(CAMERA_NOISE_SOURCE, jass_checknumber(j, 1), jass_checknumber(j, 2), false);
    return 0;
}
uint32_t CameraSetTargetNoiseEx(jass_t *j) {
    API_EACH_PLAYER(CameraSetTargetNoiseEx);
    G_SetCameraNoise(CAMERA_NOISE_TARGET, jass_checknumber(j, 1), jass_checknumber(j, 2), jass_checkboolean(j, 3));
    return 0;
}
uint32_t CameraSetSourceNoiseEx(jass_t *j) {
    API_EACH_PLAYER(CameraSetSourceNoiseEx);
    G_SetCameraNoise(CAMERA_NOISE_SOURCE, jass_checknumber(j, 1), jass_checknumber(j, 2), jass_checkboolean(j, 3));
    return 0;
}
uint32_t CameraSetSmoothingFactor(jass_t *j) {
    //float factor = jass_checknumber(j, 1);
    return 0;
}
uint32_t GetCameraMargin(jass_t *j) {
    int32_t whichMargin = jass_checkinteger(j, 1);
    box2_t const camera = G_CameraBoundsRect(level.mapinfo->cameraBounds.bounds);
    box2_t const playable = G_PlayableMapBounds();

    switch (whichMargin) {
        case 0: jass_pushnumber(j, camera.min.x - playable.min.x); break;
        case 1: jass_pushnumber(j, playable.max.x - camera.max.x); break;
        case 2: jass_pushnumber(j, playable.max.y - camera.max.y); break;
        case 3: jass_pushnumber(j, camera.min.y - playable.min.y); break;
        default: jass_pushnull(j);
    }
    return 1;
}
uint32_t GetCameraBoundMinX(jass_t *j) {
    return jass_pushnumber(j, level.camera_bounds.min.x);
}
uint32_t GetCameraBoundMinY(jass_t *j) {
    return jass_pushnumber(j, level.camera_bounds.min.y);
}
uint32_t GetCameraBoundMaxX(jass_t *j) {
    return jass_pushnumber(j, level.camera_bounds.max.x);
}
uint32_t GetCameraBoundMaxY(jass_t *j) {
    return jass_pushnumber(j, level.camera_bounds.max.y);
}
uint32_t GetCameraField(jass_t *j) {
    API_EACH_PLAYER(GetCameraField);
    handle_t whichField = jass_checkhandle(j, 1, "camerafield");
    API_PLAYERSTATE(playerstate);
    float value = 0;
    if (playerstate && whichField) switch (*(CAMERAFIELD *)whichField) {
        case CAMERA_FIELD_TARGET_DISTANCE: value = playerstate->distance; break;
        case CAMERA_FIELD_FARZ: value = playerstate->zfar; break;
        case CAMERA_FIELD_NEARZ: value = playerstate->znear; break;
        /* Warcraft's field getters expose angles and FOV in radians; runtime state stores degrees. */
        case CAMERA_FIELD_ANGLE_OF_ATTACK:
            value = G_CameraDegreesToRadians(G_CameraPitchToAuthored(playerstate->viewangles.x)); break;
        case CAMERA_FIELD_FIELD_OF_VIEW:
            value = G_CameraDegreesToRadians(W3_CameraAuthoredFov(playerstate->fov)); break;
        case CAMERA_FIELD_ROLL: value = G_CameraDegreesToRadians(playerstate->viewangles.y); break;
        case CAMERA_FIELD_ROTATION: {
            /* 1.29.2 reads the field as last set under SetCameraRotateMode's turn, not the turned view (#414). */
            gameClient_t *gc = G_GetPlayerClientByNumber(PLAYER_NUM(playerstate));
            camerasetup_t cur;
            value = G_CameraRotation(playerstate);
            if (gc && gc->camera.rotate.active)
                cur = G_CameraStateAtTime(gc, G_Time()), value = G_GetCameraStateField(&cur, CAMERA_FIELD_ROTATION);
            value = G_CameraDegreesToRadians(value);
            break;
        }
        case CAMERA_FIELD_ZOFFSET: value = G_CameraZOffset(playerstate); break;
        case CAMERA_FIELD_LOCAL_PITCH:
        case CAMERA_FIELD_LOCAL_YAW:
        case CAMERA_FIELD_LOCAL_ROLL:
            value = G_CameraDegreesToRadians(*G_CameraLocalAngle(&playerstate->viewlocal, *(CAMERAFIELD *)whichField)); break;
        case CAMERA_FIELD_ZABSOLUTE: value = playerstate->vieworigin.z; break; /* whatever holds the camera there */
        default: {
            gameClient_t *gc = G_GetPlayerClientByNumber(PLAYER_NUM(playerstate));
            camerasetup_t const cur = G_CameraStateAtTime(gc, G_Time());
            value = G_GetCameraStateField(&cur, *(CAMERAFIELD *)whichField);
        }
    }
    return jass_pushnumber(j, value);
}
uint32_t GetCameraTargetPositionX(jass_t *j) {
    API_EACH_PLAYER(GetCameraTargetPositionX);
    API_PLAYERSTATE(playerstate);
    return jass_pushnumber(j, playerstate ? playerstate->vieworigin.x : 0);
}
uint32_t GetCameraTargetPositionY(jass_t *j) {
    API_EACH_PLAYER(GetCameraTargetPositionY);
    API_PLAYERSTATE(playerstate);
    return jass_pushnumber(j, playerstate ? playerstate->vieworigin.y : 0);
}
uint32_t GetCameraTargetPositionZ(jass_t *j) {
    API_EACH_PLAYER(GetCameraTargetPositionZ);
    API_PLAYERSTATE(playerstate);
    return jass_pushnumber(j, playerstate ? playerstate->vieworigin.z : 0);
}

uint32_t GetCameraTargetPositionLoc(jass_t *j) {
    API_EACH_PLAYER(GetCameraTargetPositionLoc);
    API_ALLOC(vec2_t, location);
    API_PLAYERSTATE(playerstate);
    if (playerstate) {
        *location = (vec2_t){ playerstate->vieworigin.x, playerstate->vieworigin.y };
    }
    return 1;
}
uint32_t GetCameraEyePositionX(jass_t *j) {
    API_EACH_PLAYER(GetCameraEyePositionX);
    API_PLAYERSTATE(playerstate);
    vec3_t eye = playerstate ? G_CameraEyePosition(playerstate) : (vec3_t){ 0 };
    return jass_pushnumber(j, eye.x);
}
uint32_t GetCameraEyePositionY(jass_t *j) {
    API_EACH_PLAYER(GetCameraEyePositionY);
    API_PLAYERSTATE(playerstate);
    vec3_t eye = playerstate ? G_CameraEyePosition(playerstate) : (vec3_t){ 0 };
    return jass_pushnumber(j, eye.y);
}
uint32_t GetCameraEyePositionZ(jass_t *j) {
    API_EACH_PLAYER(GetCameraEyePositionZ);
    API_PLAYERSTATE(playerstate);
    vec3_t eye = playerstate ? G_CameraEyePosition(playerstate) : (vec3_t){ 0 };
    return jass_pushnumber(j, eye.z);
}
uint32_t GetCameraEyePositionLoc(jass_t *j) {
    API_EACH_PLAYER(GetCameraEyePositionLoc);
    API_ALLOC(vec2_t, location);
    API_PLAYERSTATE(playerstate);
    if (playerstate) {
        vec3_t eye = G_CameraEyePosition(playerstate);
        *location = (vec2_t){ eye.x, eye.y };
    }
    return 1;
}
