/* A projectile seeded with RF_HIDDEN at its launch point on frame N and revealed at its next step on frame N+1
 * must interpolate smoothly from the launch point across every reused render frame between snapshots (#2763). */
TEST(client_entities, hidden_seed_then_visible_step_interpolates_from_launch_point) {
    model_t model = { 0 };
    uint16_t const idx = 43;
    centity_t const saved_ent = cl.ents[idx];
    uint32_t const saved_active = cl.num_active, saved_generation = cl.entities_generation;
    uint32_t const saved_slot0 = cl.active_entities[0];
    model_t *saved_model = cl.models[1];
    viewDef_t const saved_view = cl.viewDef;
    entityState_t *const saved_cursor = cl.cursorEntity;

    cl.models[1] = &model, cl.cursorEntity = NULL;
    cl.active_entities[0] = idx, cl.num_active = 1;

    /* Frame N: hidden seed at launch origin (0, 0, 145). */
    cl.ents[idx] = (centity_t){
        .prev = { .number = idx, .model = 1, .origin = { 0, 0, 145 }, .scale = 1.0f, .renderfx = RF_HIDDEN },
        .current = { .number = idx, .model = 1, .origin = { 0, 0, 145 }, .scale = 1.0f, .renderfx = RF_HIDDEN },
    };
    cl.entities_generation = saved_generation + 1 ? saved_generation + 1 : 1;
    cl.viewDef.lerpfrac = 0.5f;
    V_ClearScene();
    CL_AddEntities();
    T_EQ(view_state.num_entities, 1);
    T_ASSERT((view_state.entities[0].flags & RF_HIDDEN) != 0);

    /* Frame N+1: visible at (180, 0, 145); prev retains launch origin (0, 0, 145). */
    cl.ents[idx].prev = cl.ents[idx].current;
    cl.ents[idx].current.origin = (vec3_t){ 180, 0, 145 };
    cl.ents[idx].current.renderfx = 0;
    if (++cl.entities_generation == 0) cl.entities_generation = 1;
    cl.viewDef.lerpfrac = 0.0f;
    V_ClearScene();
    CL_AddEntities();
    T_EQ(view_state.num_entities, 1);
    T_ASSERT((view_state.entities[0].flags & RF_HIDDEN) == 0);
    T_FEQ(view_state.entities[0].origin.x, 0.0f, 0.01f);

    /* Reused render frames between snapshots interpolate smoothly at display FPS. */
    cl.viewDef.lerpfrac = 0.25f; V_ClearScene(); CL_AddEntities(); T_FEQ(view_state.entities[0].origin.x, 45.0f, 0.01f);
    cl.viewDef.lerpfrac = 0.50f; V_ClearScene(); CL_AddEntities(); T_FEQ(view_state.entities[0].origin.x, 90.0f, 0.01f);
    cl.viewDef.lerpfrac = 0.75f; V_ClearScene(); CL_AddEntities(); T_FEQ(view_state.entities[0].origin.x, 135.0f, 0.01f);
    cl.viewDef.lerpfrac = 1.00f; V_ClearScene(); CL_AddEntities(); T_FEQ(view_state.entities[0].origin.x, 180.0f, 0.01f);

    V_ClearScene();
    cl.ents[idx] = saved_ent;
    cl.active_entities[0] = saved_slot0, cl.num_active = saved_active;
    cl.entities_generation = saved_generation, view_state.cached_generation = 0;
    cl.models[1] = saved_model, cl.viewDef = saved_view, cl.cursorEntity = saved_cursor;
}

/* At Normal (125 ms/tick) and Slow (167 ms/tick) speeds, real time between snapshots exceeds FRAMETIME (100 ms),
 * so cl.time overshoots the next servertime and snaps backwards when the snapshot arrives. V_RenderView must keep
 * viewDef.time monotonic across consecutive ticks so trails and particles do not rewind or wipe every tick (#2763). */
TEST(client_camera, normal_speed_scene_time_stays_monotonic_across_server_ticks) {
    viewDef_t saved = cl.viewDef;
    player_t saved_ps = cl.playerstate;
    struct frame saved_frame = cl.frame;
    uint32_t saved_time = cl.time;
    refExport_t api = re;
    connstate_t saved_state = cls.state;
    bool loaded = world_loaded, built = world_view_built;
    uint32_t saved_active = cl.num_active;
    PATHSTR saved_tick;
    cstring_t saved_paused = Cvar_String("paused", "0");
    char paused_copy[16];
    strlcpy(paused_copy, saved_paused ? saved_paused : "0", sizeof(paused_copy));
    strlcpy(saved_tick, cl.configstrings[CS_TICK_MSEC], sizeof(saved_tick));

    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    re.RenderFrame = v_test_capture_frame;
    world_loaded = true; world_view_built = true; cls.state = ca_active; cl.num_active = 0;
    cl.viewDef = (viewDef_t){ 0 };
    cl.playerstate = (player_t){ .rdflags = RDF_NOFOG | RDF_NOFOGMASK };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1] = (viewCamera_t){
        .origin = { 0, 0, 0 }, .viewangles = { 326, 0, 0 }, .distance = 1650, .fov = 50, .znear = 100, .zfar = 5000
    };
    Cvar_Set("paused", "0");
    strlcpy(cl.configstrings[CS_TICK_MSEC], "125", sizeof(cl.configstrings[CS_TICK_MSEC]));

    /* Tick 10 (servertime=1000): render near end of Normal tick (112 ms elapsed -> cl.time=1112). */
    cl.frame = (struct frame){ .valid = true, .serverframe = 10, .servertime = 1000 };
    cl.time = 1000; V_RenderView();
    uint32_t const t0 = v_test_rendered_view.time;
    cl.time = 1112; V_RenderView();
    uint32_t const t1 = v_test_rendered_view.time;
    T_ASSERT(t1 > t0);

    /* Tick 11 (servertime=1100): cl.time snaps back to 1100 (< 1112); viewDef.time must NOT rewind below t1. */
    cl.frame = (struct frame){ .valid = true, .serverframe = 11, .servertime = 1100 };
    cl.time = 1100; V_RenderView();
    T_ASSERT(v_test_rendered_view.time >= t1);
    cl.time = 1125; V_RenderView();
    T_ASSERT(v_test_rendered_view.time > t1);
    T_ASSERT(v_test_rendered_view.deltaTime > 0u);

    Cvar_Set("paused", paused_copy);
    strlcpy(cl.configstrings[CS_TICK_MSEC], saved_tick, sizeof(cl.configstrings[CS_TICK_MSEC]));
    cl.viewDef = saved; cl.playerstate = saved_ps; cl.frame = saved_frame; cl.time = saved_time;
    cl.num_active = saved_active; re = api; cls.state = saved_state;
    world_loaded = loaded; world_view_built = built;
}
