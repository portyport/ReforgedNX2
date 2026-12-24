/* The window owns the controls and their text frames. Resolve two device-specific readouts locally, just as
 * CL_WindowApplyCvarBindings resolves slider positions. No display information goes to the server.
 * "Show the saved values" shows what Cancel on this page brings back. */
static float CL_WindowDisplayValue(cstring_t name, float fallback) {
    bool const compared = (!strcmp(name, "r_hdr_peak") || !strcmp(name, "r_hdr_white")) && Cvar_Integer("r_hdr_compare", 0);
    cstring_t const before = compared ? CL_WindowCvarBefore(name) : NULL;
    return before ? (float)atof(before) : Cvar_Value(name, fallback);
}

/* Restrict calibration to an authored controls window. An ordinary text frame cannot activate a test patch. */
static void CL_WindowHDR(void) {
    static char peak_text[32], signal_text[64];
    uiFrame_t *peak = NULL, *signal = NULL;
    bool controls = false;
    int const display = re.HDRPeak ? re.HDRPeak() : 0;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t *f = SCR_Frame(i);
        if (!f) continue;
        if (f->flags.type == FT_SLIDER) {
            windowCvar_t binding;
            if (CL_WindowCvarBinding(f, &binding) && !strcmp(binding.name, "r_hdr_peak")) controls = true;
        }
        if (f->flags.type != FT_TEXT || !f->text) continue;
        if (!strcmp(f->text, UI_WINDOW_HDR_PEAK)) peak = f;
        if (!strcmp(f->text, UI_WINDOW_HDR_SIGNAL)) signal = f;
        /* Like the loading caption, a text frame can carry its alternate wording in the tooltip field. */
        if (f->tooltip && !strncmp(f->tooltip, UI_WINDOW_HDR_INACTIVE, sizeof(UI_WINDOW_HDR_INACTIVE) - 1)) {
            /* Keep the authored TextLength. A nonzero value reserves that many spaces, not glyphs. */
            if (!display) f->text = f->tooltip + sizeof(UI_WINDOW_HDR_INACTIVE) - 1;
            f->tooltip = NULL;
        }
    }
    if (!controls || !peak || !signal) return;
    int const setting = (int)CL_WindowDisplayValue("r_hdr_peak", 0);
    int const white = (int)CL_WindowDisplayValue("r_hdr_white", 160);
    int const pattern = Cvar_Integer("r_hdr_calibrate", 0);
    int const limit = HDR_Peak(display, setting);
    if (display && re.CalibrateHDR) {
        hdrCalibration_t preview = { MAX(HDR_SCENE, MIN(HDR_SHADOWS, pattern)), MAX(80, MIN(250, white)), limit };
        re.CalibrateHDR(&preview);
        snprintf(peak_text, sizeof(peak_text), "%d nits", limit);
        snprintf(signal_text, sizeof(signal_text), "HDR10 (%s)", setting < 300 ? "Auto" : setting > display ? "Limited" : "Manual");
    } else {
        snprintf(peak_text, sizeof(peak_text), "Inactive");
        snprintf(signal_text, sizeof(signal_text), "%s", Cvar_Integer("r_hdr", 0) ? "SDR (check output)" : "HDR is off");
    }
    peak->text = peak_text;
    signal->text = signal_text;
}
