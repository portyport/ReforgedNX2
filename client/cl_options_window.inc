/* A window with a line that says what the control under the pointer does, and with tabs: the Options dialog
 * (docs/architecture/client-windows.md). The server sends each control's words as its tooltip; which one the pointer is on
 * only this client knows. */
#define WINDOW_HELP_ROW 0.0113f // canvas units: half a row's height
#define WINDOW_HELP_REACH 0.2f  // canvas units: how far beside a control or its label the pointer still is on its row

/* The line takes the words of the control in the pointer's row, or of the one whose list is open. The tooltips do not show
 * beside the pointer as well. */
static void CL_WindowHelp(clientWindow_t const *window) {
    size_t const skip = sizeof(UI_WINDOW_HELP) - 1;
    vec2_t const at = SCR_ScreenToUI((int)mouse.origin.x, (int)mouse.origin.y);
    uiFrame_t *help = NULL;
    cstring_t words = NULL;
    float best = WINDOW_HELP_REACH;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t *f = SCR_Frame(i);
        if (f && f->flags.type == FT_TEXT && f->text && !strncmp(f->text, UI_WINDOW_HELP, skip)) help = f;
    }
    if (!help) return;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t *f = SCR_Frame(i);
        if (!f || !f->tooltip || !*f->tooltip) continue;
        rect_t const *rect = SCR_LayoutRect(f);
        float const gap = MAX(MAX(rect->x - at.x, at.x - rect->x - rect->w), 0.0f);
        bool const tab = !strcmp(f->tooltip, UI_WINDOW_TAB_UP);
        if (!tab && window->open_popup) words = f->number == window->open_popup ? f->tooltip : words;
        else if (!tab && fabsf(rect->y + rect->h * 0.5f - at.y) <= WINDOW_HELP_ROW && gap < best) best = gap, words = f->tooltip;
        f->tooltip = NULL;
    }
    help->text = words ? words : help->text + skip;
}

/* L and R, Page Up and Page Down: the tab beside the one that is up, round the ends. False in a window without tabs. */
bool CL_WindowStepTab(int step) {
    clientWindow_t *window = CL_WindowModal();
    uiFrame_t *tabs[16];
    int count = 0, up = -1;
    if (!window || window->blackout) return false;
    rect_t const root = CL_WindowRoot(window);
    CL_WindowPrepareState(window, &root);
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t *f = SCR_Frame(i);
        if (!f || !f->onclick || count >= (int)(sizeof(tabs) / sizeof(*tabs)) ||
            strncmp(f->onclick, UI_WINDOW_CVAR_TX_BEGIN_COMMAND_PREFIX, sizeof(UI_WINDOW_CVAR_TX_BEGIN_COMMAND_PREFIX) - 1)) continue;
        if (f->tooltip && !strcmp(f->tooltip, UI_WINDOW_TAB_UP)) up = count;
        tabs[count++] = f;
    }
    if (up < 0 || window->open_popup) return up >= 0;
    CL_WindowActivateFrame(window, tabs[(up + step + count) % count]);
    return true;
}
