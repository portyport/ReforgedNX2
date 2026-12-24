/* A mapped virtual pad supplies a real instance id even on a headless build machine. */
#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
static void pad_test_event(SDL_Event event) { T_EQ(SDL_PushEvent(&event), 1); }

static void pad_test_button(int button, bool down) {
    SDL_Event e = { .cbutton = { .type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP,
        .which = CL_GamepadInstance(), .button = button } };
    pad_test_event(e);
}

static void pad_test_axis(int axis, int value) {
    SDL_Event e = { .caxis = { .type = SDL_CONTROLLERAXISMOTION, .which = CL_GamepadInstance(),
        .axis = axis, .value = value } };
    pad_test_event(e);
}

static void pad_test_touch(uint32_t type, float x, float y) {
    SDL_Event e = { .ctouchpad = { .type = type, .which = CL_GamepadInstance(), .x = x, .y = y } };
    pad_test_event(e);
}

/* The dedicated test runner skips CL_InitInput. Register just the commands this pad presses. */
static void pad_test_run(void (*run)(void)) {
    static struct { cstring_t name; void (*fn)(void); } const cmds[] = {
        { "+smart", IN_SmartDown }, { "-smart", IN_SmartUp },
        { "+select", IN_SelectDown }, { "-select", IN_SelectUp },
        { "+selectvisible", CL_GamepadCommand_f }, { "-selectvisible", CL_GamepadCommand_f },
        { "+selectadd", CL_GamepadCommand_f }, { "-selectadd", CL_GamepadCommand_f },
        { "+selectremove", CL_GamepadCommand_f }, { "-selectremove", CL_GamepadCommand_f },
        { "padcursor", CL_GamepadCursor_f }, { "padslot", CL_GamepadSlot_f },
    };
    static cstring_t const vars[] = { "cl_gamepad", "cl_gamepad_cursor", "cl_gamepad_deadzone",
        "cl_gamepad_nintendo", "cl_camera_edge_scroll", "cl_context_cursor", "cl_gamepad_touchpad",
        "cl_gamepad_cursor_speed", "cl_gamepad_labels", "r_hud", "cl_gamepad_hold_ms" };
    bool added[sizeof(cmds) / sizeof(*cmds)];
    float values[sizeof(vars) / sizeof(*vars)];
    struct client_state *saved = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    mouseEvent_t old_mouse = mouse;
    gamepadState_t old_pad = gamepad;
    __typeof__(input) old_input = input;
    bool old_unready = gamepad_unready_reset;
    SDL_Keymod mods = SDL_GetModState();
    uint8_t bytes[1024];
    memcpy(saved, &cl, sizeof(cl));
    memset(&cl, 0, sizeof(cl));
    cls.state = ca_active;
    cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cl.viewDef.viewport = (rect_t){ 0, 0.25f, 1, 0.75f };
    SZ_Init(&cls.netchan.message, bytes, sizeof(bytes));
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    CL_TestInputStart();
    re.TraceEntity = CL_TestSelectEntity;
    re.TraceMinimap = CL_TestNoMinimap;
    re.TraceLocation = CL_TestScreenGround;
    re.EntitiesInRect = CL_TestNoEntitiesInRect;
    input = (__typeof__(input)){ .inside = true, .focus = true };
    mouse.origin = (vec2_t){ 300, 240 };
    gamepad = (gamepadState_t){0};
    FOR_LOOP(i, sizeof(cmds) / sizeof(*cmds)) {
        added[i] = !Cmd_Exists(cmds[i].name);
        if (added[i]) Cmd_AddCommand(cmds[i].name, cmds[i].fn);
    }
    FOR_LOOP(i, sizeof(vars) / sizeof(*vars)) values[i] = Cvar_Value(vars[i], 0);
    Cvar_Set("cl_gamepad", "1");
    Cvar_Set("cl_gamepad_cursor", "1");
    Cvar_Set("cl_gamepad_deadzone", "0.2");
    Cvar_Set("cl_gamepad_nintendo", "0");
    Cvar_Set("cl_camera_edge_scroll", "0");
    Cvar_Set("cl_context_cursor", "0");
    Cvar_Set("cl_gamepad_touchpad", "1");
    Cvar_Set("cl_gamepad_cursor_speed", "900");
    Cvar_Set("cl_gamepad_labels", "1");
    Cvar_Set("r_hud", "1");
    T_EQ(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER), 0);
    SDL_SetModState(KMOD_NONE);
    int idx = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 16, 0);
    T_ASSERT(idx >= 0);
    if (idx >= 0) {
        CL_GamepadOpen(idx);
        T_NOT_NULL(gamepad.controller);
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
        if (gamepad.controller) run();
        CL_GamepadDetach();
        T_EQ(SDL_JoystickDetachVirtual(idx), 0);
    }
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    /* A direct IN_SelectDown in a later test must not inherit the last controller key in Cmd_Argv(1). */
    Cmd_ExecuteString("");
    SCR_ShowLocalNotification(NULL);
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
    SDL_SetModState(mods);
    FOR_LOOP(i, sizeof(vars) / sizeof(*vars)) Cvar_SetValue(vars[i], values[i]);
    FOR_LOOP(i, sizeof(cmds) / sizeof(*cmds)) if (added[i]) Cmd_RemoveCommand(cmds[i].name);
    cl = *saved; MemFree(saved);
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    cls = old_cls; re = old_re; input = old_input; mouse = old_mouse;
    gamepad = old_pad; gamepad_unready_reset = old_unready;
}

/* A trackpad mapped as a mouse and a pad button can arrive in the same poll. Check the actual order. */
static void pad_test_aim(void) {
    char command[128];
    pad_test_event((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 171, .y = 321 } });
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    CL_Input();
    CL_Input();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "smart 7 171 447");
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 32767);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTY, -32768);
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_ASSERT(mouse.origin.x > 171 && mouse.origin.x < 300);
    T_ASSERT(mouse.origin.y < 321 && mouse.origin.y > 200);
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 1500);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTY, 0);
    CL_Input();
    vec2_t stop = mouse.origin;
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_EQ(mouse.origin.x, stop.x);
    T_EQ(mouse.origin.y, stop.y);
    Cvar_Set("cl_gamepad_cursor", "0");
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 32767);
    CL_Input();
    T_EQ(mouse.origin.x, 512);
    T_EQ(mouse.origin.y, 288);
}

static void pad_test_swipe(void) {
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0.5f, 0.5f);
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.75f, 0.25f);
    pad_test_touch(SDL_CONTROLLERTOUCHPADUP, 0.75f, 0.25f);
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    T_EQ(mouse.origin.y, 48);
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0.0f, 0.0f);
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 1.0f, 1.0f);
    CL_Input();
    T_EQ(mouse.origin.x, 1023);
    T_EQ(mouse.origin.y, 767);
    T_EQ(cls.netchan.message.cursize, 0);
}

TEST(client_input, gamepad_cursor_aim_and_smart) { pad_test_run(pad_test_aim); }
TEST(client_input, gamepad_cursor_relative_swipe) { pad_test_run(pad_test_swipe); }

/* The shifted binding owns both edges, including when the trigger comes up before the action button. */
static void pad_test_layer(void) {
    UINAME old;
    strlcpy(old, Key_GetBinding(K_JOY_X, KEY_MOD_CTRL), sizeof(old));
    Key_SetBinding(K_JOY_X, KEY_MOD_CTRL, "set pad_test_layer 1");
    Cvar_Set("pad_test_layer", "0");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    CL_Input();
    CL_Input();
    T_EQ(Cvar_Integer("pad_test_layer", 0), 1);
    T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(!gamepad.lt && !gamepad.x);
    Cvar_Set("pad_test_layer", "0");
    Key_SetBinding(K_JOY_X, KEY_MOD_CTRL, old);
}

TEST(client_input, gamepad_cursor_second_layer) { pad_test_run(pad_test_layer); }

/* A command supplied by the game can change independently of the physical pad or the last draw. */
static void pad_test_card(bool wide, bool disabled) {
    uint8_t bytes[256];
    sizeBuf_t msg;
    uiFrame_t empty = {0}, f = { .number = 1, .flags.type = FT_COMMANDBUTTON, .size = {0.039f, 0.039f},
        .onclick = wide ? "button second" : "button first", .tex.index = 1, .color = COLOR32_WHITE };
    int const edge = wide ? FPP_MAX : FPP_MIN;
    float const left = 0.6175f + 0.0434f;
    f.points.x[edge] = (uiFramePoint_t){ .used = 1, .targetPos = edge,
        .offset = (int16_t)((wide ? left + f.size.width - UI_BASE_WIDTH : left) * UI_FRAMEPOINT_SCALE) };
    f.points.y[FPP_MIN] = (uiFramePoint_t){ .used = 1, .offset = (int16_t)(-0.554f * UI_FRAMEPOINT_SCALE) };
    if (disabled) f.flagsvalue |= UIFRAME_DISABLED;
    SZ_Init(&msg, bytes, sizeof(bytes));
    MSG_WriteByte(&msg, LAYER_COMMANDBAR);
    MSG_WriteDeltaUIFrame(&msg, &empty, &f, true);
    MSG_WriteByte(&msg, 0);
    MSG_WriteLong(&msg, 0);
    MSG_WriteShort(&msg, 0);
    CL_ParseLayout(&msg);
}

static void pad_test_slot(void) {
    static keyCode_t const expected[] = {
        K_JOY_DPLEFT, K_JOY_DPUP, K_JOY_DPRIGHT, K_JOY_DPDOWN,
        K_JOY_LB, K_JOY_RB, K_JOY_RSTICK, K_JOY_RT,
        K_JOY_A, K_JOY_X, K_JOY_Y, K_JOY_B,
    };
    char command[128];
    int labels = 0;
    T_STREQ(Key_GetBinding(K_JOY_LSTICK, 0), "padcursor");
    T_STREQ(Key_GetBinding(K_JOY_X, KEY_MOD_CTRL), "padslot 10");
    Cvar_Set("cl_gamepad_cursor", "0");
    pad_test_button(SDL_CONTROLLER_BUTTON_LEFTSTICK, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_LEFTSTICK, false);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    CL_Input();
    T_EQ(Cvar_Integer("cl_gamepad_cursor", 0), 1);
    FOR_LOOP(i, sizeof(expected) / sizeof(*expected)) T_EQ(CL_GamepadSlotKey(i + 1, &labels), expected[i]);
    T_EQ(labels, PAD_LABELS_XBOX);
    Cvar_Set("cl_gamepad_labels", "2");
    T_EQ(CL_GamepadSlotKey(10, &labels), K_JOY_X);
    T_EQ(labels, PAD_LABELS_SONY);
    FOR_LOOP(i, 4) {
        pad_test_card(i != 0, i == 2);
        cl.playerstate.uiflags = i == 3 ? 1u << LAYER_COMMANDBAR : 0;
        pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
        pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
        CL_Input();
        if (i < 2) {
            T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
            MSG_ReadString(&cls.netchan.message, command);
            T_STREQ(command, i ? "button second" : "button first");
        }
        T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    }
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    CL_Input();
    T_EQ(CL_GamepadSlotKey(10, &labels), 0);
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    MemFree(cl.layout[LAYER_COMMANDBAR]);
}

TEST(client_input, gamepad_cursor_live_card) { pad_test_run(pad_test_slot); }

static void pad_test_owners(void) {
    Cvar_Set("cl_gamepad_cursor", "0");
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0, 0);
    pad_test_event((SDL_Event){ .ctouchpad = { .type = SDL_CONTROLLERTOUCHPADMOTION,
        .which = CL_GamepadInstance() + 1, .x = 0.8f } });
    pad_test_event((SDL_Event){ .ctouchpad = { .type = SDL_CONTROLLERTOUCHPADMOTION,
        .which = CL_GamepadInstance(), .finger = 1, .x = 0.75f } });
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.25f, 0);
    pad_test_touch(SDL_CONTROLLERTOUCHPADUP, 0.25f, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    CL_Input();
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    T_EQ(mouse.origin.y, 240);
    Cvar_Set("cl_gamepad_touchpad", "0");
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0, 0);
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.25f, 0);
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    Cvar_Set("cl_gamepad_touchpad", "1");
    SCR_GamepadRadialOpen();
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.5f, 0);
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    SCR_GamepadRadialCancel();
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.75f, 0);
    CL_Input();
    T_EQ(mouse.origin.x, 556);
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0, 0);
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 1, 1);
    CL_Input();
    Cvar_Set("cl_camera_edge_scroll", "1");
    T_EQ(CL_MouseScroll().x, 0);
    T_EQ(CL_MouseScroll().y, 0);
    Cvar_Set("cl_camera_edge_scroll", "0");
    pad_test_event((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 0, .y = 120 } });
    CL_Input();
    Cvar_Set("cl_camera_edge_scroll", "1");
    T_EQ(CL_MouseScroll().x, -1);
}

TEST(client_input, gamepad_cursor_contact_ownership) { pad_test_run(pad_test_owners); }

/* A held click on a command is still a click. Paint and same-type tap chains apply only to world hits. */
static void pad_test_hud(void) {
    pad_test_card(false, false);
    Cvar_Set("cl_gamepad_hold_ms", "0");
    FOR_LOOP(i, 2) {
        pad_test_event((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 864, .y = 730 } });
        pad_test_button(SDL_CONTROLLER_BUTTON_A, true);
        CL_Input();
        T_ASSERT(CL_MouseOverGameplayUI());
        T_ASSERT(!gamepad.paint);
        pad_test_button(SDL_CONTROLLER_BUTTON_A, false);
        CL_Input();
        CL_Input();
        char command[128];
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, "button first");
    }
    MemFree(cl.layout[LAYER_COMMANDBAR]);
}

TEST(client_input, gamepad_cursor_hud_clicks) { pad_test_run(pad_test_hud); }

/* SDL keeps sending controller events to background windows. An alt-tab must not queue a fresh aim or chord. */
static void pad_test_focus(void) {
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_touch(SDL_CONTROLLERTOUCHPADDOWN, 0, 0);
    CL_Input();
    T_ASSERT(gamepad.lt && gamepad.cursor.touching);
    pad_test_event((SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_LOST } });
    CL_Input();
    T_ASSERT(!input.focus && !gamepad.lt && !gamepad.cursor.touching);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 32767);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_touch(SDL_CONTROLLERTOUCHPADMOTION, 0.75f, 0);
    pad_test_event((SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_GAINED } });
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_ASSERT(input.focus && !gamepad.lt && !gamepad.rx);
    T_EQ(mouse.origin.x, 300);
}

TEST(client_input, gamepad_cursor_focus) { pad_test_run(pad_test_focus); }
#endif
