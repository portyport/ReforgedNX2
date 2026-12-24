/* Exercise what Steam Input actually sends. The left pad changes focus while the right pad owns the pointer. */
#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
static void pad_test_front_pads(void) {
    bool const add_cmd = !Cmd_Exists("cmd"), add_right = !Cmd_Exists("+dpadright"), add_up = !Cmd_Exists("-dpadright");
    int const limit = Cvar_Integer("cl_selection_limit", 24);
    if (add_cmd) Cmd_AddCommand("cmd", CL_ForwardToServer_f);
    if (add_right) Cmd_AddCommand("+dpadright", CL_GamepadCommand_f);
    if (add_up) Cmd_AddCommand("-dpadright", CL_GamepadCommand_f);
    Cvar_Set("cl_selection_limit", "24");
    pad_test_event((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 171, .y = 321 } });
    /* Original left pad east, then the four directions of the newer model. */
    pad_test_button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT, true);
    pad_test_button(SDL_CONTROLLER_BUTTON_DPAD_RIGHT, false);
    static int const keys[] = { SDLK_F1, SDLK_F2, SDLK_F3, SDLK_F8 };
    FOR_LOOP(i, 4) {
        pad_test_event((SDL_Event){ .key = { .type = SDL_KEYDOWN, .keysym.sym = keys[i] } });
        pad_test_event((SDL_Event){ .key = { .type = SDL_KEYUP, .keysym.sym = keys[i] } });
    }
    CL_Input();
    static cstring_t const actions[] = { "quickcamera", "herokey 0", "herokey 1", "herokey 2", "idleworker" };
    FOR_LOOP(i, 5) {
        char command[128];
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, actions[i]);
    }
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    T_EQ(mouse.origin.x, 171);
    T_EQ(mouse.origin.y, 321);

    /* A press and drag on the 2026 right pad draws the same selection rectangle as a physical mouse. */
    SDL_Event e = { .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 171, .y = 321 } };
    pad_test_event(e);
    pad_test_event((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 291, .y = 411 } });
    CL_Input();
    T_ASSERT(cl.selection.in_progress);
    T_EQ(cl.selection.rect.w, 120);
    T_EQ(cl.selection.rect.h, 90);
    e.button = (SDL_MouseButtonEvent){ .type = SDL_MOUSEBUTTONUP, .button = SDL_BUTTON_LEFT, .x = 291, .y = 411 };
    pad_test_event(e);
    CL_Input();
    T_ASSERT(!cl.selection.in_progress && !input.select);
    if (add_up) Cmd_RemoveCommand("-dpadright");
    if (add_right) Cmd_RemoveCommand("+dpadright");
    if (add_cmd) Cmd_RemoveCommand("cmd");
    Cvar_SetValue("cl_selection_limit", limit);
}

TEST(client_input, gamepad_steam_front_pads) { pad_test_run(pad_test_front_pads); }
#endif
