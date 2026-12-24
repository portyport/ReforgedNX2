/* A native paddle event must keep its identity even when Steam Input is not providing Xbox aliases. */
#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
static void pad_test_paddles(void) {
    char command[128];
    int keys[4];
    UINAME old[4], shifted[4];
    FOR_LOOP(i, 4) {
        int const key = CL_GamepadKeyForButton(SDL_CONTROLLER_BUTTON_PADDLE1 + i);
        T_ASSERT(key > 0 && key < K_MOUSE1);
        if (key <= 0 || key >= K_MOUSE1) return;
        keys[i] = key;
        strlcpy(old[i], Key_GetBinding(key, 0), sizeof(old[i]));
        strlcpy(shifted[i], Key_GetBinding(key, KEY_MOD_CTRL), sizeof(shifted[i]));
    }
    Cvar_Set("cl_gamepad_cursor", "0");
    Cmd_ExecuteString("exec steam_controller.cfg");
    Cbuf_Execute();
    T_EQ(Cvar_Integer("cl_gamepad_cursor", 0), 1);
    static cstring_t const roles[] = { "+select", "+smart", "+cancel", "+radial" };
    static int const slots[] = { 9, 10, 12, 11 };
    FOR_LOOP(i, 4) {
        T_STREQ(Key_GetBinding(keys[i], 0), roles[i]);
        snprintf(command, sizeof(command), "padslot %d", slots[i]);
        T_STREQ(Key_GetBinding(keys[i], KEY_MOD_CTRL), command);
    }
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE2, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE2, false);
    CL_Input();
    CL_Input();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "smart 7 300 528");
    pad_test_card(true, false);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE2, true);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE2, false);
    CL_Input();
    CL_Input();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "button second");
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    T_ASSERT(!gamepad.lt && !gamepad.x);
    /* A grip can take over a held action while the thumb returns to the trackpad. */
    Cvar_Set("cl_gamepad_hold_ms", "10000");
    pad_test_button(SDL_CONTROLLER_BUTTON_A, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE1, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_A, false);
    CL_Input();
    T_ASSERT(gamepad.a);
    pad_test_button(SDL_CONTROLLER_BUTTON_PADDLE1, false);
    CL_Input();
    T_ASSERT(!gamepad.a);
    /* A grip label is only needed when it is the sole route to that slot. */
    int labels;
    UINAME face;
    strlcpy(face, Key_GetBinding(K_JOY_X, KEY_MOD_CTRL), sizeof(face));
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 32767);
    CL_Input();
    T_EQ(CL_GamepadSlotKey(10, &labels), K_JOY_X);
    Key_SetBinding(K_JOY_X, KEY_MOD_CTRL, NULL);
    T_EQ(CL_GamepadSlotKey(10, &labels), keys[1]);
    Key_SetBinding(K_JOY_X, KEY_MOD_CTRL, face);
    pad_test_axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, 0);
    CL_Input();
    MemFree(cl.layout[LAYER_COMMANDBAR]);
    FOR_LOOP(i, 4) {
        Key_SetBinding(keys[i], 0, old[i]);
        Key_SetBinding(keys[i], KEY_MOD_CTRL, shifted[i]);
    }
}

TEST(client_input, gamepad_steam_paddles) { pad_test_run(pad_test_paddles); }
#endif
