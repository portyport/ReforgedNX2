/* HDR Calibration: the page about the one setting HDR, which the button at the end of its row on the Video page opens
 * (docs/video-and-graphics-options.md#hdr-calibration). A copy of Video's Gamma row carries the display's peak. */
static optionsMenuItem_t const esc_hdr_white[] = {
    { "80 nits", 80 }, { "100 nits", 100 }, { "120 nits", 120 }, { "140 nits", 140 },
    { "160 nits", 160 }, { "180 nits", 180 }, { "203 nits", 203 }, { "250 nits", 250 },
};
static optionsMenuItem_t const esc_hdr_pattern[] = {
    { "Scene", 0 }, { "1. White", 1 }, { "2. Highlights", 2 }, { "3. Shadows", 3 },
};
/* The client keeps r_hdr_calibrate and r_hdr_compare to this page: neither is a setting (client/cl_window.c). */
static optionsControl_t const esc_hdr_controls[] = {
    OPT_POPUP("r_hdr_white", 160, "White level:", esc_hdr_white),
    OPT_POPUP("r_hdr_calibrate", 0, "Preview:", esc_hdr_pattern),
    { "r_hdr_compare", OPT_CHECK, 0, "Show the saved values" },
};
static optionsLine_t const esc_hdr_lines[] = {
    { OPTL_CONTROL, NULL, &esc_hdr_controls[0] },
    { OPTL_CONTROL, NULL, &esc_hdr_controls[1] },
    { OPTL_CONTROL, NULL, &esc_hdr_controls[2] },
    { OPTL_NOTE, UI_WINDOW_HDR_SIGNAL },
    { OPTL_NOTE, "1. Match white to the room." },
    { OPTL_NOTE, "2. Keep checks just visible." },
    { OPTL_NOTE, "If they stay clear, use Auto." },
    { OPTL_NOTE, "3. Look for steps out of black." },
};
/* What a note says instead while the picture is not in HDR; the client shows it (cl_hdr_window.inc). */
static cstring_t const esc_hdr_inactive[sizeof(esc_hdr_lines) / sizeof(*esc_hdr_lines)] = {
    [4] = UI_WINDOW_HDR_INACTIVE "1. Enable display HDR.",
    [5] = UI_WINDOW_HDR_INACTIVE "2. Tick HDR on the Video page.",
    [6] = UI_WINDOW_HDR_INACTIVE "3. Click OK and restart.",
    [7] = UI_WINDOW_HDR_INACTIVE "Needs Wayland, MSAA off.",
};
static optionsPage_t const esc_hdr_page = OPT_PAGE("HDR", "video hdr", "HDR Calibration", NULL, esc_hdr_lines);

/* Put the common range in the first two thirds of the slider. The left edge returns to the display's peak. */
static void EscHDRPage(EscMenuOptionsPanel_t const *o, optionsArt_t const *art) {
    static struct { cstring_t name, text; } const gamma[] = {
        { "GammaLabel", UI_WINDOW_HDR_PEAK },
        { "GammaDarkLabel", "Auto" },
        { "GammaBrightLabel", "Peak" },
    };
    frameDef_t *panel = UI_CloneFrameTree(o->VideoPanel, (frameDef_t *)o->VideoPanel->Parent), *frame;
    frameDef_t const *mode = UI_FindChildFrame(o->VideoPanel, "WindowModeLabel");
    if (!panel || !EscSheet(art, &(optionsBuild_t){
            .panel = panel, .page = &esc_hdr_page, .title = OptionsPage_Find(panel, o->VideoTitleText->Name, ""),
            .below = OptionsPage_Find(panel, "GammaLabel", ""), .below_y = mode ? mode->SetPoint.y : -0.03f })) return;
    FOR_LOOP(i, sizeof(gamma) / sizeof(*gamma))
        if ((frame = OptionsPage_Find(panel, gamma[i].name, ""))) UI_SetText(frame, "%s", gamma[i].text);
    UI_SetHidden(OptionsPage_Find(panel, "GammaNotch", ""), true);
    if ((frame = OptionsPage_Find(panel, "GammaSlider", ""))) {
        UI_SetEnabled(frame, true);
        UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "r_hdr_peak 0:0 .08:300 .4:1000 .65:1800 .9:4000 1:10000");
    }
    FOR_LOOP(i, esc_hdr_page.count) {
        char part[16];
        snprintf(part, sizeof(part), "Line%u", (unsigned)i);
        if (esc_hdr_inactive[i] && (frame = OptionsPage_Find(panel, esc_hdr_page.name, part))) frame->Tip = esc_hdr_inactive[i];
    }
}

/* The button at the end of the Video page's HDR row, as tall as a pop-up and in line with them. Its letters are the page's
 * own, which retail centres too: those of a full button sat on the lower edge of this one. The row's words wrap before
 * it. The page was one more button of the list, beside the pages it is a part of. */
static void EscHDRButton(EscMenuOptionsPanel_t const *o, optionsArt_t const *art) {
    cstring_t const hdr = options_controls[OPTC_HDR].cvar;
    frameDef_t *box = OptionsPage_Find(o->VideoPanel, hdr, "CheckBox"), *words = OptionsPage_Find(o->VideoPanel, hdr, "Label");
    frameDef_t *button = box && words ? OptionsPage_Copy(o->VideoPanel, o->OptionsOKButton, "HDR", "Button") : NULL;
    frameDef_t *text = button ? UI_FindChildFrame(button, button->TextStorage) : NULL;
    if (!text) return;
    text->Font = art->heading->Font;
    UI_SetSize(button, 0.07f, art->popup->Height);
    button->AnyPointsSet = false;
    UI_SetPoint(button, FRAMEPOINT_RIGHT, box, FRAMEPOINT_LEFT, art->line, 0);
    UI_SetSize(words, words->Width - button->Width, 0);
    OptionsPage_Hotkey(button, o->EscMenuOptionsPanel, "Cali|Cffffffffb|Rrate");
    UI_SetEnabled(button, true);
    UI_SetOnClick(button, MENU_OPTIONS_STEP_COMMAND "%s", esc_hdr_page.command);
}
