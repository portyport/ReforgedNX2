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
