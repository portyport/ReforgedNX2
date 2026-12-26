/* The panel over a held layer: groups first and in order, then heroes, and nothing for what a button's own badge shows. */
TEST(client_layout, gamepad_hints_list_a_layer_in_order) {
    enum { LAYER = KEY_MOD_ALT | KEY_MOD_SHIFT };
    static struct { keyCode_t key; cstring_t binding; } const binds[] = {
        { K_JOY_B, "cmd herokey 1" }, { K_JOY_X, "+padgroup 2" }, { K_JOY_A, "+padgroup 1" }, { K_JOY_Y, "padslot 3" },
        { K_JOY_DPUP, "zoomdefault" },
    };
    char old[PAD_HINT_KEYS][MAX_PATH];
    padHint_t hints[PAD_HINT_KEYS];
    FOR_LOOP(i, PAD_HINT_KEYS) {
        strlcpy(old[i], Key_GetBinding(K_JOY_A + i, LAYER), sizeof(old[i]));
        Key_SetBinding(K_JOY_A + i, LAYER, NULL);
    }
    FOR_LOOP(i, sizeof(binds) / sizeof(*binds)) Key_SetBinding(binds[i].key, LAYER, binds[i].binding);
    T_EQ(SCR_GamepadHints(LAYER, hints), 4);
    T_STREQ(hints[0].text, "Group 1");
    T_STREQ(hints[1].text, "Group 2");
    T_STREQ(hints[2].text, "Hero 2");
    T_STREQ(hints[3].text, "Default zoom");
    FOR_LOOP(i, PAD_HINT_KEYS) Key_SetBinding(K_JOY_A + i, LAYER, *old[i] ? old[i] : NULL);
}

TEST(client_layout, gamepad_key_badges_have_a_width_with_every_label) {
    FOR_LOOP(labels, PAD_LABELS_COUNT) FOR_LOOP(i, PAD_HINT_KEYS) T_ASSERT(SCR_GamepadKeyWidth(K_JOY_A + i, labels, 1) >= 1);
}

/* "Menu (F10)" as the Handheld profile's player reads it. */
TEST(client_layout, gamepad_words_name_the_buttons) {
    static struct { keyCode_t key; cstring_t binding; } const binds[] = {
        { K_JOY_START, "+system" }, { K_JOY_DPDOWN, "+dpaddown" }, { K_JOY_BACK, "cmd words_direct" },
        { K_F1, "cmd words_none" }, { K_F2, "cmd words_direct" }, { K_F8, "cmd idleworker" }, { K_F9, "cmd quests" }, { K_F10, "cmd menu" },
    };
    static struct { cstring_t name, value; } const vars[] = {
        { "cl_gamepad_labels", "3" }, { "cl_gamepad_start_tap_action", "cmd menu" }, { "cl_gamepad_start_left_shoulder_action", "cmd quests" },
        { "cl_gamepad_start_right_shoulder_action", "cmd menu" }, { "cl_gamepad_dpad_down_action", "cmd idleworker" },
    };
    char old[8][MAX_PATH], value[5][MAX_PATH];
    FOR_LOOP(i, 8) strlcpy(old[i], Key_GetBinding(binds[i].key, 0), MAX_PATH), Key_SetBinding(binds[i].key, 0, binds[i].binding);
    FOR_LOOP(i, 5) strlcpy(value[i], Cvar_String(vars[i].name, ""), MAX_PATH), Cvar_Set(vars[i].name, vars[i].value);
    if (CL_GamepadLabelStyle() == PAD_LABELS_NINTENDO) { /* a program with the real cl_input.c */
        T_STREQ(SCR_WordsForPad("Menu (|Cfffed312F10|R)"), "Menu (|Cfffed312+|R)");
        T_STREQ(SCR_WordsForPad("Quests (F9)"), "Quests (L & +)");
        T_STREQ(SCR_WordsForPad("Spare (one) (F2)\nText"), "Spare (one) (-)\nText");
    }
    T_STREQ(SCR_WordsForPad("Idle Workers (|Cfffed312F8|R)\nMore."), "Idle Workers (|Cfffed312D-pad down|R)\nMore.");
    T_STREQ(SCR_WordsForPad("Hero (|Cfffed312F1|R) here"), "Hero here"); /* no button does it */
    cstring_t const same[] = { "Footman (F)", "Attack (|cffffcc00A|r)", "Level (F10", "(F123)", "", "|" };
    FOR_LOOP(i, sizeof(same) / sizeof(*same)) T_STREQ(SCR_WordsForPad(same[i]), same[i]);
    FOR_LOOP(i, 8) Key_SetBinding(binds[i].key, 0, *old[i] ? old[i] : NULL);
    FOR_LOOP(i, 5) Cvar_Set(vars[i].name, value[i]);
}
