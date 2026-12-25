/* Cheats: a dialog of its own in the Game Menu's dress, which + pressed twice opens on a controller
 * (docs/games/warcraft-3/chat-cheats.md#the-menu). Each control runs a chat cheat code (g_chat_cheats.c). A code that stays
 * on is a checkbox, whose frames are named after it as another setting's are after its cvar. */
#define CHEATS_FIRST_Y -0.012f // FDF units under the title: the first place of a button
#define CHEATS_STEP_Y -0.034f  // FDF units: from one place to the next

static optionsControl_t const esc_cheat_controls[] = {
    { "whosyourdaddy", OPT_CHECK, 0, "Invincible, one-hit kills" },
    { "thereisnospoon", OPT_CHECK, 0, "Spells cost no mana" },
    { "warpten", OPT_CHECK, 0, "Build and train 16x faster" },
    { "pointbreak", OPT_CHECK, 0, "No food limit" },
    { "synergy", OPT_CHECK, 0, "No tech requirements" },
    { "iseedeadpeople", OPT_CHECK, 0, "Reveal the whole map" },
    { "daylightsavings", OPT_CHECK, 0, "Stop the time of day" },
    { "itvexesme", OPT_CHECK, 0, "Play on after winning" },
    { "strengthandhonor", OPT_CHECK, 0, "Play on after losing" },
    { "iocainepowder", OPT_CHECK, 0, "Corpses vanish quickly" },
};
static optionsLine_t const esc_cheat_lines[] = {
    { OPTL_HEADING, "Your units:" },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[0] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[1] },
    { OPTL_HEADING, "Building and training:" },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[2] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[3] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[4] },
    { OPTL_HEADING, "The map:" },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[5] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[6] },
    { OPTL_SHEET },
    { OPTL_SHEET },
    { OPTL_HEADING, "The mission:" },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[7] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[8] },
    { OPTL_CONTROL, NULL, &esc_cheat_controls[9] },
};
static optionsPage_t const esc_cheat_page = OPT_PAGE("Cheats", "cheats", "Cheats", NULL, esc_cheat_lines);

/* What happens once. A code that ends the mission closes the menu, so that its event finds the game going on. */
static struct { uint32_t sheet, place; cstring_t words, code; bool ends; } const esc_cheat_buttons[] = {
    { 1, 0, "+500 gold and lumber", "greedisgood 500" },
    { 1, 1, "+5000 gold and lumber", "greedisgood 5000" },
    { 1, 2, "Raise every upgrade", "sharpandshiny" },
    { 1, 3, "End all cooldowns", "thedudeabides" },
    { 1, 4, "Make it morning", "riseandshine" },
    { 1, 5, "Make it evening", "lightsout" },
    { 2, 4, "Win the mission", "allyourbasearebelongtous", true },
    { 2, 5, "Lose the mission", "somebodysetupusthebomb", true },
};

static frameDef_t *EscCheatButton(optionsArt_t const *art, frameDef_t *panel, cstring_t name, cstring_t words) {
    frameDef_t *button = OptionsPage_Copy(panel, art->next, name, "Button");
    if (!button) return NULL;
    button->Control.TabFocusNext[0] = '\0';
    button->AnyPointsSet = false;
    UI_SetSize(button, 0.2f, art->next_size[1]);
    UI_SetEnabled(button, true);
    button->Control.ShortcutKey[0] = '\0'; /* a letter typed by accident must not cheat */
    frameDef_t *text = UI_FindChildFrame(button, button->TextStorage);
    if (text) UI_SetText(text, "%s", words);
    return button;
}

static void EscCheatPage(EscMenuOptionsPanel_t const *o, optionsArt_t const *art) {
    frameDef_t *panels[OPTIONS_SHEETS] = { NULL }, *button;
    uint32_t const sheets = OptionsPage_Sheets(&esc_cheat_page);
    char name[sizeof(UINAME)];
    FOR_LOOP(s, sheets) {
        panels[s] = UI_Spawn(FT_FRAME, (frameDef_t *)o->VideoPanel->Parent);
        if (!EscSheet(art, &(optionsBuild_t){ .page = &esc_cheat_page, .sheet = s, .panel = panels[s] })) return;
        OptionsPage_SheetName(name, sizeof(name), &esc_cheat_page, s);
        if ((button = OptionsPage_Find(panels[s], name, "NextButton")))
            UI_SetOnClick(button, MENU_CHEATS_COMMAND " %u", (unsigned)((s + 1) % sheets + 1));
        /* OK and Cancel end an edit of settings: here the way out stands in their place. */
        snprintf(name, sizeof(name), "Cheats%uBack", (unsigned)s + 1);
        if (!(button = EscCheatButton(art, panels[s], name, ""))) continue;
        UI_SetPoint(button, FRAMEPOINT_BOTTOM, o->EscMenuOptionsPanel, FRAMEPOINT_BOTTOM, 0, o->OptionsOKButton->SetPoint.y);
        UI_SetOnClick(button, UI_WINDOW_CLOSE_NOTIFY_ACTION);
        OptionsPage_Hotkey(button, panels[s], "KEY_RETURN_TO_GAME");
    }
    FOR_LOOP(i, esc_cheat_page.count) {
        optionsControl_t const *control = esc_cheat_lines[i].control;
        uint32_t const sheet = OptionsPage_SheetOf(&esc_cheat_page, i);
        if (control) UI_SetOnClick(OptionsPage_Control(panels[sheet], control), MENU_CHEATS_COMMAND " %u %s", (unsigned)sheet + 1, control->cvar);
    }
    FOR_LOOP(i, sizeof(esc_cheat_buttons) / sizeof(*esc_cheat_buttons)) {
        uint32_t const sheet = esc_cheat_buttons[i].sheet;
        snprintf(name, sizeof(name), "Cheats%uDo%u", (unsigned)sheet + 1, (unsigned)esc_cheat_buttons[i].place);
        if (!(button = EscCheatButton(art, panels[sheet], name, esc_cheat_buttons[i].words))) continue;
        UI_SetPoint(button, FRAMEPOINT_TOP, OptionsPage_Find(panels[sheet], OptionsPage_SheetName(name, sizeof(name), &esc_cheat_page, sheet), "Title"),
                    FRAMEPOINT_BOTTOM, 0, CHEATS_FIRST_Y + CHEATS_STEP_Y * (float)esc_cheat_buttons[i].place);
        UI_SetOnClick(button, "%s" MENU_CHEATS_COMMAND " %u %s", esc_cheat_buttons[i].ends ? UI_WINDOW_CLOSE_COMMAND_PREFIX : "",
                      esc_cheat_buttons[i].ends ? 0 : (unsigned)sheet + 1, esc_cheat_buttons[i].code);
    }
}

/* Ticks the codes that are on. */
void UI_ShowCheatStates(EscMenuOptionsPanel_t const *o, gameClient_t const *client) {
    FOR_LOOP(i, esc_cheat_page.count) {
        optionsControl_t const *control = esc_cheat_lines[i].control;
        frameDef_t *box = control ? OptionsPage_Control(o->EscMenuOptionsPanel, control) : NULL;
        if (box) box->CheckBox.Checked = G_CheatIsOn(client, control->cvar);
    }
}
