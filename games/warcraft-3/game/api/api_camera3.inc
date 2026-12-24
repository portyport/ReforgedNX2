/* api/api_camera3.inc: the natives of 3.0's camera type and depth of field (api_camera3_fields.inc). */

static uint32_t BlzCameraSetCameraType(jass_t *j) {
    API_EACH_PLAYER(BlzCameraSetCameraType);
    int32_t const type = jass_checkinteger(j, 1);
    gameClient_t *gc = G_CurrentCameraClient("BlzCameraSetCameraType");
    if (!gc) return 0;
    G_CameraEnterType(gc, &gc->camera.old_state, type);
    G_CameraEnterType(gc, &gc->camera.state, type);
    return 0;
}
static uint32_t BlzCameraGetCameraType(jass_t *j) {
    API_EACH_PLAYER(BlzCameraGetCameraType);
    gameClient_t *gc = G_CurrentCameraClient("BlzCameraGetCameraType");
    return jass_pushinteger(j, gc ? gc->camera.state.type : CAMERA_TYPE_GROUND);
}
static uint32_t BlzCameraSetupSetCameraType(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    int32_t const type = jass_checkinteger(j, 2);
    if (whichSetup) whichSetup->type = type;
    return 0;
}
static uint32_t BlzCameraSetupGetCameraType(jass_t *j) {
    camerasetup_t *whichSetup = jass_checkhandle(j, 1, "camerasetup");
    return jass_pushinteger(j, whichSetup ? whichSetup->type : CAMERA_TYPE_GROUND);
}
static uint32_t CameraSetFocalDistance(jass_t *j) {
    API_EACH_PLAYER(CameraSetFocalDistance);
    G_SetCameraFieldForCurrentPlayer(CAMERA_FIELD_DEPTH_OF_FIELD_DISTANCE, jass_checknumber(j, 1), 0);
    return 0;
}
static uint32_t CameraSetDepthOfFieldScale(jass_t *j) {
    API_EACH_PLAYER(CameraSetDepthOfFieldScale);
    G_SetCameraFieldForCurrentPlayer(CAMERA_FIELD_DEPTH_OF_FIELD_SCALE, jass_checknumber(j, 1), 0);
    return 0;
}
