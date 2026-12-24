/* The D-pad's walk over the command card. Slots count from 0, row by row; a letter in a drawing is a button. */
static uint32_t pad_card_test_mask(cstring_t rows) {
    uint32_t mask = 0;
    FOR_LOOP(i, PAD_CARD_SLOTS) if (rows[i] != '.') mask |= 1u << i;
    return mask;
}

TEST(client_layout, gamepad_card_steps_along_the_line_before_any_other) {
    enum { UP, RIGHT, DOWN, LEFT };
    uint32_t const card = pad_card_test_mask("ab.d" "e..." "...z");
    T_EQ(SCR_PadCardStep(card, 0, RIGHT), 1);
    T_EQ(SCR_PadCardStep(card, 1, RIGHT), 3); /* over the gap */
    T_EQ(SCR_PadCardStep(card, 3, RIGHT), 0); /* round to the line's first */
    T_EQ(SCR_PadCardStep(card, 0, LEFT), 3);
    T_EQ(SCR_PadCardStep(card, 0, DOWN), 4);
    T_EQ(SCR_PadCardStep(card, 3, DOWN), 11);
    T_EQ(SCR_PadCardStep(card, 11, DOWN), 3);
    T_EQ(SCR_PadCardStep(card, 4, RIGHT), 1); /* alone on its line: the nearest that way */
    T_EQ(SCR_PadCardStep(card, 1, DOWN), 4);
    T_EQ(SCR_PadCardStep(card, 11, LEFT), 4); /* one line up before two */
    T_EQ(SCR_PadCardStep(1u << 5, 5, UP), 5);
}

static void pad_card_test_show(cstring_t rows, bool menu) {
    pad_card.mask = pad_card_test_mask(rows);
    pad_card.menu = menu;
    SCR_PadCardSettle();
}

TEST(client_layout, gamepad_card_focus_waits_out_a_target_and_starts_a_menu_over) {
    __typeof__(pad_card) const saved = pad_card;
    memset(&pad_card, 0, sizeof(pad_card));
    pad_card_test_show("abcd" "ef.." "...z", true);
    T_EQ(pad_card.slot, 0);
    SCR_PadCardMove(2); SCR_PadCardMove(1);
    T_EQ(pad_card.slot, 5);
    T_ASSERT(pad_card.steered);
    pad_card_test_show("...." "...." "...z", false); /* placing the building */
    T_EQ(pad_card.slot, 5);
    pad_card_test_show("abcd" "ef.." "...z", true);
    T_EQ(pad_card.slot, 5);
    pad_card_test_show("abcd" "e..." "...z", true); /* it was the last one allowed */
    T_EQ(pad_card.slot, 4);
    pad_card_test_show("abcd" "ef.." "gh..", false); /* back on the worker's own card */
    T_EQ(pad_card.slot, 0);
    pad_card.wanted = true;
    pad_card_test_show("...." "...." "....", false); /* nothing selected */
    T_ASSERT(!pad_card.wanted);
    pad_card = saved;
}

TEST(client_layout, gamepad_card_takes_menus_by_itself_and_other_cards_when_asked) {
    __typeof__(pad_card) const saved = pad_card;
    float const mode = Cvar_Value("cl_gamepad_card", 1), hud = Cvar_Value("r_hud", 1);
    bool const radial = gamepad_radial_open;
    memset(&pad_card, 0, sizeof(pad_card));
    gamepad_radial_open = false;
    Cvar_Set("r_hud", "1");
    Cvar_Set("cl_gamepad_card", "1");
    pad_card_test_show("ab.." "...." "...z", true);
    T_ASSERT(SCR_PadCardActive());
    pad_card_test_show("...." "...." "...z", false);
    T_ASSERT(!SCR_PadCardActive());
    T_ASSERT(!SCR_PadCardWant(true)); /* Cancel alone is no choice */
    pad_card_test_show("abcd" "...." "....", false);
    T_ASSERT(!SCR_PadCardActive());
    T_ASSERT(SCR_PadCardWant(true));
    T_ASSERT(SCR_PadCardActive());
    T_ASSERT(SCR_PadCardWant(false));
    T_ASSERT(!SCR_PadCardWant(false));
    Cvar_Set("cl_gamepad_card", "2");
    T_ASSERT(SCR_PadCardActive());
    Cvar_Set("cl_gamepad_card", mode ? mode == 1 ? "1" : "2" : "0");
    Cvar_Set("r_hud", hud ? "1" : "0");
    gamepad_radial_open = radial;
    pad_card = saved;
}
