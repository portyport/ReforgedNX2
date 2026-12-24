static float camera_height_test_deformation(float x) { return 3.0f + 0.0016f * x * (100.0f - x); }

static float camera_height_test_exact(float x, float y) {
    (void)y;
    return 649.0f + 0.2f * x + camera_height_test_deformation(x);
}

static float camera_height_test_smoothed(float x, float y) {
    (void)y;
    return 669.96069f + 0.002f * x * x + camera_height_test_deformation(x);
}

TEST(client_camera, smoothed_snapshots_keep_the_authored_height_offset) {
    viewDef_t const saved_view = cl.viewDef;
    refExport_t const saved_api = re;
    bool const saved_loaded = world_loaded;
    re.GetWindowSize = v_test_window;
    re.CameraUsesTerrainHeight = v_test_terrain;
    re.GetHeightAtPoint = camera_height_test_exact;
    re.GetCameraHeightAtPoint = camera_height_test_smoothed;
    world_loaded = true;
    cl.viewDef = (viewDef_t){ .viewport = { 0, 0, 1, 1 } };

    /* The server has already applied the smoothed base in both samples. */
    cl.viewDef.camerastate[1] = (viewCamera_t){ .origin = { 0, 0, 669.96069f }, .fov = 34.3f,
                                              .znear = 1, .zfar = 5000 };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1];
    T_FEQ(v_test_camera_z(), 669.96069f, 0.001f);
    T_FEQ(cl.viewDef.target.z, 669.96069f, 0.001f);

    /* The new snapshot adds ten units of authored offset. At the midpoint the
     * camera samples the local terrain, including the four-unit deformation. */
    cl.viewDef.camerastate[0].origin = (vec3_t){ 100, 0, 699.96069f };
    cl.viewDef.lerpfrac = 0.5f;
    T_FEQ(v_test_camera_z(), 683.96069f, 0.001f);
    T_FEQ(cl.viewDef.target.z, 683.96069f, 0.001f);

    CL_PredictCameraPosition((vec2_t){ 50, 0 });
    T_FEQ(cl.viewDef.camerastate[1].origin.z, 678.96069f, 0.001f);
    T_FEQ(cl.viewDef.camerastate[0].origin.z, 688.96069f, 0.001f);
    T_FEQ(v_test_camera_z(), 683.96069f, 0.001f);

    cl.viewDef = saved_view;
    re = saved_api;
    world_loaded = saved_loaded;
}
