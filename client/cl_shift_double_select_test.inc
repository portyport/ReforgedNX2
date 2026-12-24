typedef struct {
    uint8_t bytes[1024];
    char command[1024];
} selectionClickTest_t;

static void CL_TestSelectionClick(selectionClickTest_t *click, SDL_Keymod mods, uint32_t time) {
    SDL_SetModState(mods);
    cl.time = time;
    input.select = true;
    cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200 };
    SZ_Init(&cls.netchan.message, click->bytes, sizeof(click->bytes));
    IN_SelectUp();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, click->command);
}

TEST(client_input, shift_double_click_uses_second_click_modifier_and_viewport) {
    static struct {
        SDL_Keymod first, second;
        cstring_t first_command, second_command;
    } const clicks[] = {
        { KMOD_LSHIFT, KMOD_LSHIFT, "select 7 queue", "select 7 sametype 8 queue" },
        { KMOD_NONE, KMOD_LSHIFT, "select 7", "select 7 sametype 8 queue" },
        { KMOD_LSHIFT, KMOD_NONE, "select 7 queue", "select 7 sametype 8" },
        { KMOD_LSHIFT | KMOD_LCTRL, KMOD_LSHIFT, "select 7 sametype 8 queue", "select 7 sametype 8 queue" },
        { KMOD_RSHIFT | KMOD_RCTRL, KMOD_NONE, "select 7 sametype 8 queue", "select 7 sametype 8" },
    };
    selectionClickTest_t click;
    __typeof__(input) const old_input = input;
    __typeof__(cl.selection) const old_selection = cl.selection;
    refExport_t const old_renderer = re;
    viewDef_t const old_view = cl.viewDef;
    sizeBuf_t const old_message = cls.netchan.message;
    uint32_t const old_time = cl.time;
    int const old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int const old_limit = Cvar_Integer("cl_selection_limit", 64);
    int const old_same_type = Cvar_Integer("cl_same_type_select", 0);
    SDL_Keymod const old_mods = SDL_GetModState();
    uint32_t old_classes[MAX_CMDARGS + 8];
    uint32_t const old_hits = marquee_test_hits;
    uint32_t const old_capacity = marquee_test_capacity;
    rect_t const old_same_type_rect = same_type_rect;

    cls.state = ca_active;
    cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input = (__typeof__(input)){ .focus = true };
    cl.viewDef.viewport = (rect_t){ .x = 0.1f, .y = 0.2f, .w = 0.5f, .h = 0.6f };
    re.TraceEntity = CL_TestSelectEntity;
    re.TraceLocation = CL_TestNoLocation;
    re.EntitiesInRect = CL_TestEntitiesInRect;
    re.GetWindowSize = CL_TestWindowSize;
    Cvar_Set("cl_selection_limit", "64");
    Cvar_Set("cl_same_type_select", "1");
    FOR_LOOP(i, sizeof(old_classes) / sizeof(*old_classes)) {
        old_classes[i] = cl.ents[i].current.class_id;
        cl.ents[i].current.class_id = i == 9 ? 0x22222222u : 0x11111111u;
    }

    /* Entity 10 matches the class but is outside the viewport's hit list. */
    FOR_LOOP(i, sizeof(clicks) / sizeof(*clicks)) {
        CL_ResetSelectClickChain();
        CL_TestSelectionClick(&click, clicks[i].first, 1000);
        T_STREQ(click.command, clicks[i].first_command);
        CL_TestSelectionClick(&click, clicks[i].second, 1190);
        T_STREQ(click.command, clicks[i].second_command);
    }
    CL_TestSelectionClick(&click, KMOD_LSHIFT, 1800);
    T_STREQ(click.command, "select 7 queue");

    re.EntitiesInRect = CL_TestManyEntitiesInRect;
    marquee_test_hits = MAX_CMDARGS + 8;
    CL_TestSelectionClick(&click, KMOD_LSHIFT, 1990);
    uint32_t words = 1;
    for (cstring_t p = click.command; *p; p++) words += *p == ' ';
    T_EQ(words, MAX_CMDARGS);
    T_STREQ(strrchr(click.command, ' '), " queue");

    FOR_LOOP(i, sizeof(old_classes) / sizeof(*old_classes)) cl.ents[i].current.class_id = old_classes[i];
    marquee_test_hits = old_hits;
    marquee_test_capacity = old_capacity;
    same_type_rect = old_same_type_rect;
    input = old_input;
    cl.selection = old_selection;
    re = old_renderer;
    cl.viewDef = old_view;
    cls.netchan.message = old_message;
    cl.time = old_time;
    cls.state = old_state;
    cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_selection_limit", old_limit);
    Cvar_SetValue("cl_same_type_select", old_same_type);
    SDL_SetModState(old_mods);
}
