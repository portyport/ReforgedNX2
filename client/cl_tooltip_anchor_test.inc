/* A length-prefixed UI frame carries a NUL-terminated tooltip string.
 * The first byte can select source-relative placement without becoming a glyph. */
static uiTooltip_t hxa_style = { .background.Background = 1 };
static rect_t hxa_box;
static char hxa_measured[64], hxa_drawn[64];

static size2_t hxa_window(void) { return MAKE(size2_t, 1024, 768); }

static vec2_t hxa_measure(drawText_t const *text) {
    strlcpy(hxa_measured, text->text, sizeof(hxa_measured));
    return MAKE(vec2_t, strlen(text->text) * 0.008f, 0.014f);
}

static void hxa_backdrop(drawBackdrop_t const *backdrop) { hxa_box = backdrop->screen; }

static void hxa_text(drawText_t const *text) {
    strlcpy(hxa_drawn, text->text, sizeof(hxa_drawn));
}

TEST(client_layout, authored_tooltip_anchor_survives_the_wire_and_respects_detail) {
    /* Literal protocol byte makes this test runnable against the previous decoder. */
    cstring_t const marked = "\x11" "500 / 900";
    uiFrame_t const empty = {0};
    uiFrame_t const source_frame = { .number = 1, .tooltip = marked };
    uiFrame_t presenter = { .color = COLOR32_WHITE };
    presenter.buffer.data = &hxa_style;
    presenter.buffer.size = sizeof(hxa_style);
    rect_t const fixed = { .x = 0.580f, .y = 0.340f, .w = 0.220f, .h = 0.100f };
    rect_t const bar = { .x = 0.314f, .y = 0.502f, .w = 0.180f, .h = 0.014f };
    rect_t const edge = { .x = 0.752f, .y = 0.006f, .w = 0.036f, .h = 0.037f };
    uint8_t bytes[128];
    sizeBuf_t message;
    uint32_t bits = 0;
    uiFrame_t decoded = {0};
    __typeof__(re) const saved_renderer = re;
    texture_t const *const saved_picture = cl.pics[1];
    int32_t const saved_details = Cvar_Integer("cl_enhanced_tooltips", 1);
    re.GetWindowSize = hxa_window;
    re.SetUIScene = NULL;
    CL_CanvasInit();
    cl.pics[1] = (texture_t *)(uintptr_t)1;
    re.GetTextSize = hxa_measure;
    re.DrawBackdrop = hxa_backdrop;
    re.DrawText = hxa_text;

    SZ_Init(&message, bytes, sizeof(bytes));
    MSG_WriteDeltaUIFrame(&message, &empty, &source_frame, true);
    int const number = MSG_ReadEntityBits(&message, &bits);
    MSG_ReadDeltaUIFrame(&message, &decoded, number, bits);
    T_STREQ(decoded.tooltip, marked);
    T_EQ(message.readcount, message.cursize);

    FOR_LOOP(enhanced, 2) {
        Cvar_Set("cl_enhanced_tooltips", enhanced ? "1" : "0");
        SCR_DrawAuthoredTooltip(&presenter, &fixed, &bar, decoded.tooltip);
        T_STREQ(hxa_measured, "500 / 900");
        T_STREQ(hxa_drawn, "500 / 900");
        T_FEQ(hxa_box.x, 0.494f, 0.0001f);
        T_FEQ(hxa_box.y, 0.478f, 0.0001f);
        T_FEQ(hxa_box.w, 0.082f, 0.0001f);

        SCR_DrawAuthoredTooltip(&presenter, &fixed, &edge, decoded.tooltip);
        T_FEQ(hxa_box.x + hxa_box.w, SCR_UICanvasWidth(), 0.0001f);
        T_FEQ(hxa_box.y, 0.0f, 0.0001f);

        /* Radial tooltips use this same presenter without a mouse source. */
        SCR_DrawAuthoredTooltip(&presenter, &fixed, NULL, decoded.tooltip);
        T_STREQ(hxa_measured, "500 / 900");
        T_STREQ(hxa_drawn, "500 / 900");
        T_FEQ(hxa_box.x, fixed.x, 0.0001f);
        T_FEQ(hxa_box.w, fixed.w, 0.0001f);

        SCR_DrawAuthoredTooltip(&presenter, &fixed, &edge, "Attack\x0e" " explanation\x0f");
        T_STREQ(hxa_drawn, enhanced ? "Attack explanation" : "Attack");
        T_FEQ(hxa_box.x, enhanced ? fixed.x : SCR_UICanvasWidth() - 0.058f, 0.0001f);

        hxa_drawn[0] = '\0';
        SCR_DrawAuthoredTooltip(&presenter, &fixed, &edge, "\x0e" "Resource description\x0f");
        T_STREQ(hxa_drawn, enhanced ? "Resource description" : "");
    }

    Cvar_Set("cl_enhanced_tooltips", saved_details ? "1" : "0");
    cl.pics[1] = saved_picture;
    re = saved_renderer;
    CL_CanvasInit();
}
