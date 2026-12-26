/* The Handheld profile's verbs, through a virtual controller and the ordinary event path. */
typedef struct { keyCode_t key; uint32_t mods; cstring_t binding; } padLayerBind_t;

static void pad_layers_run(padLayerBind_t const *binds, size_t count, void (*run)(void)) {
    static UINAME old[16];
    static struct { cstring_t name; void (*fn)(void); } const cmds[] = {
        { "+padlayer", CL_PadLayer_f }, { "-padlayer", CL_PadLayer_f }, { "+padmouse", CL_PadMouse_f }, { "-padmouse", CL_PadMouse_f },
        { "+padshift", CL_PadShift_f }, { "-padshift", CL_PadShift_f }, { "+padgroup", CL_PadGroup_f }, { "-padgroup", CL_PadGroup_f },
    };
    bool added[sizeof(cmds) / sizeof(*cmds)];
    T_ASSERT(count <= sizeof(old) / sizeof(*old));
    FOR_LOOP(i, sizeof(cmds) / sizeof(*cmds)) if ((added[i] = !Cmd_Exists(cmds[i].name))) Cmd_AddCommand(cmds[i].name, cmds[i].fn);
    FOR_LOOP(i, count) {
        strlcpy(old[i], Key_GetBinding(binds[i].key, binds[i].mods), sizeof(old[i]));
        Key_SetBinding(binds[i].key, binds[i].mods, binds[i].binding);
    }
    Cvar_Set("pad_layer_test", "");
    pad_test_run(run);
    Cvar_Set("cl_gamepad_sticks", "0");
    FOR_LOOP(i, count) Key_SetBinding(binds[i].key, binds[i].mods, old[i]);
    FOR_LOOP(i, sizeof(cmds) / sizeof(*cmds)) if (added[i]) Cmd_RemoveCommand(cmds[i].name);
}

static padLayerBind_t const pad_layer_binds[] = {
    { K_JOY_RT, 0, "+padlayer 1" }, { K_JOY_LT, 0, "+padlayer 2" }, { K_JOY_RB, 0, "+padlayer 4" },
    { K_JOY_X, 0, "set pad_layer_test base" }, { K_JOY_X, KEY_MOD_SHIFT, "set pad_layer_test zr" },
    { K_JOY_X, KEY_MOD_CTRL, "set pad_layer_test zl" }, { K_JOY_X, KEY_MOD_SHIFT | KEY_MOD_CTRL, "set pad_layer_test both" },
    { K_JOY_RB, KEY_MOD_ALT, "set pad_layer_test tab" },
};

static void pad_layers_tap(SDL_GameControllerButton button) {
    pad_test_button(button, true);
    pad_test_button(button, false);
    CL_Input();
}

static void pad_layers_columns(void) {
    pad_layers_tap(SDL_CONTROLLER_BUTTON_X);
    T_STREQ(Cvar_String("pad_layer_test", ""), "base");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 32767);
    pad_layers_tap(SDL_CONTROLLER_BUTTON_X);
    T_STREQ(Cvar_String("pad_layer_test", ""), "zr");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_layers_tap(SDL_CONTROLLER_BUTTON_X);
    T_STREQ(Cvar_String("pad_layer_test", ""), "both");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 0);
    pad_layers_tap(SDL_CONTROLLER_BUTTON_X);
    T_STREQ(Cvar_String("pad_layer_test", ""), "zl");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    CL_Input();
    T_EQ(gamepad.layers, 0);
}

/* A layer button does its own entry only when nothing joined it. */
static void pad_layers_tapped(void) {
    pad_layers_tap(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
    T_STREQ(Cvar_String("pad_layer_test", ""), "tab");
    pad_test_button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, true);
    Cvar_Set("pad_layer_test", "");
    pad_layers_tap(SDL_CONTROLLER_BUTTON_X); /* no entry there: nothing, and not the ordinary one by accident */
    T_STREQ(Cvar_String("pad_layer_test", ""), "");
    pad_test_button(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, false);
    CL_Input();
    T_STREQ(Cvar_String("pad_layer_test", ""), "");
}

TEST(client_input, gamepad_layers_pick_the_binding_column) {
    pad_layers_run(pad_layer_binds, sizeof(pad_layer_binds) / sizeof(*pad_layer_binds), pad_layers_columns);
}
TEST(client_input, gamepad_layer_tapped_alone) {
    pad_layers_run(pad_layer_binds, sizeof(pad_layer_binds) / sizeof(*pad_layer_binds), pad_layers_tapped);
}

/* The left stick is the mouse: B orders where it points, A holds the button while the stick drags. */
static void pad_layers_mouse(void) {
    char command[128];
    float const scroll = Cvar_Value("cl_camera_scroll_speed", 0);
    Cvar_Set("cl_camera_scroll_speed", "0"); /* no world is loaded for the right stick's camera */
    Cvar_Set("cl_gamepad_sticks", "1");
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 32767);
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_EQ(mouse.origin.x, 300);
    pad_test_axis(SDL_CONTROLLER_AXIS_RIGHTX, 0);
    pad_test_axis(SDL_CONTROLLER_AXIS_LEFTX, 32767);
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_ASSERT(mouse.origin.x > 300);
    pad_test_axis(SDL_CONTROLLER_AXIS_LEFTX, 0);
    CL_Input();
    SZ_Clear(&cls.netchan.message);
    pad_layers_tap(SDL_CONTROLLER_BUTTON_B);
    CL_Input();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_ASSERT(!strncmp(command, "smart", 5));
    pad_test_button(SDL_CONTROLLER_BUTTON_A, true);
    CL_Input();
    CL_Input();
    T_ASSERT(cl.selection.in_progress);
    float const from = mouse.origin.x;
    pad_test_axis(SDL_CONTROLLER_AXIS_LEFTX, 32767);
    input.last_ms = SDL_GetTicks() - 50;
    CL_Input();
    T_ASSERT(mouse.origin.x > from && cl.selection.rect.w > 0);
    pad_test_axis(SDL_CONTROLLER_AXIS_LEFTX, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_A, false);
    CL_Input();
    CL_Input();
    T_ASSERT(!cl.selection.in_progress && !gamepad.mouse);
    Cvar_SetValue("cl_camera_scroll_speed", scroll);
}

TEST(client_input, gamepad_stick_is_the_mouse) {
    static padLayerBind_t const binds[] = { { K_JOY_A, 0, "+padmouse 1" }, { K_JOY_B, 0, "+padmouse 2" } };
    pad_layers_run(binds, sizeof(binds) / sizeof(*binds), pad_layers_mouse);
}

static void pad_layers_shift(void) {
    pad_test_button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, true);
    CL_Input();
    T_ASSERT(SDL_GetModState() & KMOD_LSHIFT);
    pad_test_button(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, false);
    CL_Input();
    T_ASSERT(!(SDL_GetModState() & KMOD_SHIFT));
    pad_test_button(SDL_CONTROLLER_BUTTON_Y, true);
    CL_Input();
    T_EQ(gamepad.group, 4);
    CL_GamepadReset();
    T_EQ(gamepad.group, 0);
}

TEST(client_input, gamepad_shift_and_groups_let_go) {
    static padLayerBind_t const binds[] = { { K_JOY_LB, 0, "+padshift" }, { K_JOY_Y, 0, "+padgroup 3" } };
    pad_layers_run(binds, sizeof(binds) / sizeof(*binds), pad_layers_shift);
}

/* The feel of the owner's first port: a round dead zone, 80 pixels a second at its edge and 1013 at a full tilt, and a
 * camera that scrolls as with the arrow keys. */
static void pad_layers_feel(void) {
    static cstring_t const vars[] = { "cl_gamepad_cursor_min", "cl_gamepad_cursor_speed", "cl_gamepad_deadzone", "cl_gamepad_camera" };
    UINAME old[sizeof(vars) / sizeof(*vars)];
    FOR_LOOP(i, sizeof(vars) / sizeof(*vars)) strlcpy(old[i], Cvar_String(vars[i], ""), sizeof(old[i]));
    Cvar_Set("cl_gamepad_cursor_min", "80");
    Cvar_Set("cl_gamepad_cursor_speed", "933");
    Cvar_Set("cl_gamepad_deadzone", "0.15");
    float const scale = MAX(1.0f, re.GetWindowSize().width / 1280.0f);
    padCursor_t cursor = { 0 };
    gamepad.tilt = (vec2_t){ 0.1f, 0.1f };
    T_EQ(CL_PadPointerStick().x, 0);
    gamepad.tilt = (vec2_t){ 0.12f, 0.12f }; /* neither axis alone is past 0.15 */
    T_ASSERT(CL_PadPointerStick().x > 0 && CL_PadPointerStick().x == CL_PadPointerStick().y);
    mouse.origin = (vec2_t){ 100, 100 };
    CL_PadCursorStick(&cursor, (vec2_t){ 1, 0 }, 0.1f);
    T_FEQ(mouse.origin.x - 100, 101.3f * scale, 0.1f);
    mouse.origin = (vec2_t){ 100, 100 };
    CL_PadCursorStick(&cursor, (vec2_t){ 0.001f, 0 }, 0.1f);
    T_FEQ(mouse.origin.x - 100, 8 * scale, 0.1f);
    gamepad.rx = 0.3f, gamepad.ry = -0.9f;
    Cvar_Set("cl_gamepad_camera", "0");
    T_FEQ(CL_PadCameraStick().x, 0.3f, 0.001f);
    Cvar_Set("cl_gamepad_camera", "1");
    T_EQ(CL_PadCameraStick().x, 0);
    T_EQ(CL_PadCameraStick().y, -1);
    gamepad.rx = gamepad.ry = 0;
    gamepad.tilt = (vec2_t){ 0 };
    FOR_LOOP(i, sizeof(vars) / sizeof(*vars)) Cvar_Set(vars[i], old[i]);
}
TEST(client_input, gamepad_pointer_and_camera_feel) { pad_layers_run(NULL, 0, pad_layers_feel); }

/* + opens the menu, a second tap at once the cheats, and a later one the menu again. */
static void pad_layers_plus(void) {
    UINAME tap, twice;
    strlcpy(tap, Cvar_String("cl_gamepad_start_tap_action", ""), sizeof(tap));
    strlcpy(twice, Cvar_String("cl_gamepad_start_double_action", ""), sizeof(twice));
    Cvar_Set("cl_gamepad_start_tap_action", "set pad_layer_test menu");
    Cvar_Set("cl_gamepad_start_double_action", "set pad_layer_test cheats");
    gamepad.start_tapped = 0;
    CL_PadStartTap(1000);
    T_STREQ(Cvar_String("pad_layer_test", ""), "menu");
    CL_PadStartTap(1300);
    T_STREQ(Cvar_String("pad_layer_test", ""), "cheats");
    CL_PadStartTap(1500);
    T_STREQ(Cvar_String("pad_layer_test", ""), "menu");
    CL_PadStartTap(2500);
    T_STREQ(Cvar_String("pad_layer_test", ""), "menu");
    Cvar_Set("cl_gamepad_start_tap_action", tap);
    Cvar_Set("cl_gamepad_start_double_action", twice);
}
TEST(client_input, gamepad_plus_twice) { pad_layers_run(NULL, 0, pad_layers_plus); }

/* A skill's button with a layer held shows the skill, and presses it only when it is let go. */
static int pad_layers_sent(cstring_t want) {
    char command[128];
    int count = 0;
    CL_Input();
    while (cls.netchan.message.readcount < cls.netchan.message.cursize) {
        MSG_ReadByte(&cls.netchan.message);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, want);
        count++;
    }
    return count;
}

static void pad_layers_peek(void) {
    pad_test_card(false, false);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    T_EQ(pad_layers_sent(""), 0);
    T_EQ(pad_peeks[0].key, K_JOY_X);
    T_STREQ(pad_peeks[0].click, "button first");
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent("button first"), 1);
    T_EQ(pad_peeks[0].key, 0);
    /* The trigger a moment before the thumb: still meant. */
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent("button first"), 1);
    /* The trigger let go and the button kept: thought better of it. */
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    CL_Input();
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    CL_Input();
    T_EQ(pad_peeks[0].key, K_JOY_X);
    CL_PadPeekFrame(pad_peeks[0].left_ms + PAD_PEEK_GRACE_MS);
    T_EQ(pad_peeks[0].key, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent(""), 0);
    /* Another skill took the place of the one that was looked at. */
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    CL_Input();
    pad_test_card(true, false);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent(""), 0);
    /* Two overlapping taps are two presses; a pad that goes away presses nothing. */
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_Y, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent("button second"), 1);
    T_EQ(pad_peeks[0].key, K_JOY_Y);
    CL_GamepadReset();
    T_EQ(pad_layers_sent(""), 0);
    T_EQ(pad_peeks[0].key, 0);
    /* Off: at once. */
    Cvar_Set("cl_gamepad_peek", "0");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_Y, false);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, true);
    T_EQ(pad_layers_sent("button second"), 1);
    pad_test_button(SDL_CONTROLLER_BUTTON_X, false);
    T_EQ(pad_layers_sent(""), 0);
    Cvar_Set("cl_gamepad_peek", "1");
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    CL_Input();
    MemFree(cl.layout[LAYER_COMMANDBAR]);
}

TEST(client_input, gamepad_skill_shows_while_held_and_acts_when_let_go) {
    static padLayerBind_t const binds[] = {
        { K_JOY_LT, 0, "+padlayer 2" }, { K_JOY_X, KEY_MOD_CTRL, "padslot 10" }, { K_JOY_Y, KEY_MOD_CTRL, "padslot 10" },
    };
    pad_layers_run(binds, sizeof(binds) / sizeof(*binds), pad_layers_peek);
}

/* + with a layer's button or Shift's: the quest log and its like, and no layer. */
static void pad_layers_with_plus(void) {
    static cstring_t const vars[] = { "cl_gamepad_start_left_shoulder_action", "cl_gamepad_start_left_trigger_action", "cl_gamepad_start_tap_action" };
    UINAME old[3];
    FOR_LOOP(i, 3) strlcpy(old[i], Cvar_String(vars[i], ""), sizeof(old[i]));
    Cvar_Set(vars[0], "set pad_layer_test quests");
    Cvar_Set(vars[1], "set pad_layer_test allies");
    Cvar_Set(vars[2], "set pad_layer_test menu");
    gamepad.start = true;
    CL_GamepadKey(K_JOY_LB, true, 100);
    T_STREQ(Cvar_String("pad_layer_test", ""), "quests");
    T_ASSERT(!(SDL_GetModState() & KMOD_SHIFT));
    CL_GamepadKey(K_JOY_LB, false, 120);
    CL_GamepadKey(K_JOY_LT, true, 200);
    T_STREQ(Cvar_String("pad_layer_test", ""), "allies");
    T_EQ(gamepad.layers, 0);
    CL_GamepadKey(K_JOY_LT, false, 220);
    T_ASSERT(gamepad.start_used); /* letting go of + opens no menu */
    T_ASSERT(pad_speaks);
    gamepad.start = gamepad.start_used = false;
    /* The button first, then +, as the texts say it. */
    Cvar_Set("pad_layer_test", "");
    CL_GamepadKey(K_JOY_LT, true, 300);
    T_EQ(gamepad.layers, KEY_MOD_CTRL);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, true, 400);
    T_STREQ(Cvar_String("pad_layer_test", ""), "allies");
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, false, 450);
    T_STREQ(Cvar_String("pad_layer_test", ""), "allies"); /* no menu on top of it */
    CL_GamepadKey(K_JOY_LT, false, 900);
    CL_GamepadKey(K_JOY_LB, true, 1000);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, true, 1100);
    T_STREQ(Cvar_String("pad_layer_test", ""), "quests");
    CL_GamepadKey(K_JOY_LB, false, 1150);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, false, 1200);
    T_STREQ(Cvar_String("pad_layer_test", ""), "quests");
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, true, 2000);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, false, 2050);
    T_STREQ(Cvar_String("pad_layer_test", ""), "menu");
    FOR_LOOP(i, 3) Cvar_Set(vars[i], old[i]);
}
TEST(client_input, gamepad_plus_with_a_layer_button) {
    static padLayerBind_t const binds[] = { { K_JOY_LB, 0, "+padshift" }, { K_JOY_LT, 0, "+padlayer 2" } };
    pad_layers_run(binds, 2, pad_layers_with_plus);
}
