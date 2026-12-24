static bool csg_flat_camera(void) { return false; }

void CM_SetupTestWorldBounds(box2_t const *bounds);

TEST(client_input, control_group_double_tap_focuses_the_first_live_member) {
    uint8_t bytes[512];
    sizeBuf_t const old_msg = cls.netchan.message;
    __typeof__(cl.selection) const old_selection = cl.selection;
    __typeof__(cl.groups[0]) const old_group = cl.groups[0];
    __typeof__(cl.camera_prediction) const old_prediction = cl.camera_prediction;
    viewDef_t const old_view = cl.viewDef;
    entityState_t const old_first = cl.ents[8].current, old_next = cl.ents[7].current;
    bool (*old_terrain)(void) = re.CameraUsesTerrainHeight;
    uint32_t const old_last = cl.group_last, old_ms = cl.group_last_ms, old_time = cl.time;
    int const old_focus = Cvar_Integer("cl_group_focus", 1), old_limit = Cvar_Integer("cl_selection_limit", 64);
    vec2_t const first = { 280, 100 }, next = { 80, 100 };
    box2_t const bounds = { .min = { -512, -512 }, .max = { 512, 512 } };

    CM_SetupTestWorldBounds(&bounds);
    cl.ents[8].current = (entityState_t){ .model = 1, .origin = { first.x, first.y, 0 }, .stats[ENT_HEALTH] = 255 };
    cl.ents[7].current = (entityState_t){ .model = 1, .origin = { next.x, next.y, 0 }, .stats[ENT_HEALTH] = 255 };
    cl.groups[0].entity_nums[0] = 8;
    cl.groups[0].entity_nums[1] = 7;
    cl.groups[0].num_selected = 2;
    cl.camera_prediction.active = false;
    re.CameraUsesTerrainHeight = csg_flat_camera;
    Cvar_Set("cl_group_focus", "1");
    Cvar_Set("cl_selection_limit", "64");
    SZ_Init(&cls.netchan.message, bytes, sizeof(bytes));
    CL_ResetGroupTap();

    cl.time = 1000;
    CL_GroupRecall(0);
    T_ASSERT(!cl.camera_prediction.active);
    cl.time += 800;
    CL_GroupRecall(0);
    T_ASSERT(!cl.camera_prediction.active);
    cl.time += 200;
    CL_GroupRecall(0);
    T_ASSERT(cl.camera_prediction.active);
    T_FEQ(cl.camera_prediction.origin.x, first.x, 0.001f);
    T_FEQ(cl.camera_prediction.origin.y, first.y, 0.001f);
    T_EQ(cl.selection.num_selected, 2);
    T_EQ(cl.selection.entity_nums[0], 8);
    T_EQ(cl.selection.entity_nums[1], 7);

    cl.ents[8].current.stats[ENT_HEALTH] = 0;
    cl.time += 200;
    CL_GroupRecall(0);
    T_FEQ(cl.camera_prediction.origin.x, next.x, 0.001f);
    T_EQ(cl.groups[0].num_selected, 2);

    Cvar_SetValue("cl_group_focus", old_focus);
    Cvar_SetValue("cl_selection_limit", old_limit);
    cl.ents[8].current = old_first;
    cl.ents[7].current = old_next;
    cl.time = old_time;
    cl.group_last = old_last;
    cl.group_last_ms = old_ms;
    cl.groups[0] = old_group;
    cl.selection = old_selection;
    cl.camera_prediction = old_prediction;
    cl.viewDef = old_view;
    cls.netchan.message = old_msg;
    re.CameraUsesTerrainHeight = old_terrain;
    CM_SetupTestWorldBounds(NULL);
}
