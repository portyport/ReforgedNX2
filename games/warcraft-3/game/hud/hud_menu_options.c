/*
 * hud_menu_options.c — the in-game Options dialog (Esc, Options): a wide panel with a tab for each page
 * (docs/design/patterns/options-pages.md).
 *
 * common/options_pages.h lists what stands on each page, for this dialog and the main menu alike, and
 * common/options_wide.h makes them. Here is what EscMenuOptionsPanel.fdf gives to make them of, and where they stand.
 * Retail's list of pages and its own rows, which set 2002's driver switches or showed what only a restart changed, are
 * hidden; hud_menu_gameplay.c moves the rows about the running game over. HDR Calibration and the cheats keep retail's
 * narrow dialog.
 * The client sets each cvar (local_cvar_popup / local_cvar_slider / local_cvar_checkbox) and shows what the setting under
 * the pointer does (UI_WINDOW_HELP, docs/architecture/client-windows.md).
 */
#include "hud_menu_options.h"
#include "common/options_pages.h"

#define ESC_NEXT_Y -0.285f     // FDF units under the title of a cheat sheet: below the fullest one, above its last button
#define ESC_EDGE 0.036f        // FDF units: from the dialog's side to its rows
#define ESC_CONTROL 0.15f      // FDF units: how wide a slider or pop-up is
#define ESC_BUTTON 0.112f      // FDF units: how wide OK and Cancel are, as retail's
#define ESC_BUTTON_Y 0.034f    // FDF units: their middle over the dialog's lower edge

/* menuOptionsPanel_t counts the pages as options_pages[] does, from Gameplay. */
_Static_assert(MENU_OPTIONS_SOUND - MENU_OPTIONS_GAMEPLAY == OPTP_SOUND && MENU_OPTIONS_HDR - MENU_OPTIONS_GAMEPLAY == OPTP_COUNT,
               "menuOptionsPanel_t lists the pages of options_pages[]");

/* What the pages are made of, and how the narrow ones are measured. Their controls stand in one column: it ends where
 * retail's read-only values end (ResolutionValue) and is as wide as Gamma's slider, the one control retail gives a width
 * of its own. A label has what is left of the line, less the step Gamma's own words keep from the slider. Each gap is one
 * between two of retail's rows. The column used to start where the first label's words ended, so its pop-ups ran over the dialog's frame. */
static optionsArt_t EscArt(EscMenuOptionsPanel_t const *o) {
    /* 3.0 has a pop-up for the resolution and keeps the other values. */
    frameDef_t const *const value = o->ResolutionValue ? o->ResolutionValue : o->ModelDetailValue;
    float const line = value->SetPoint.x, width = o->GammaSlider->Width;
    float const row = o->LightsLabel->SetPoint.y, box = o->SubgroupCheckBox->SetPoint.y;
    optionsPlace_t const column = { FRAMEPOINT_RIGHT, NULL, line, 0, width };
    return (optionsArt_t){
        .title = o->GameplayTitleText, .heading = o->GammaLabel, .note = o->MouseScrollSlowLabel,
        .check = o->TooltipsCheckBox, .words = o->TooltipsLabel,
        .popup = o->EscOptionsParticlesMenu, .slider = o->GammaSlider,
        .first = o->GameSpeedLabel, .popup_at = column, .slider_at = column,
        .line = line, .label = line - width + o->GammaDarkLabel->SetPoint.x,
        .gap = {
            [OPTS_WORDS] = { [OPTS_WORDS] = o->DifficultyLabel->SetPoint.y, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_CHECK] = { [OPTS_WORDS] = o->CustomKeysLabel->SetPoint.y, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_ROW] = { [OPTS_WORDS] = row, [OPTS_CHECK] = o->MouseScrollDisable->SetPoint.y, [OPTS_ROW] = row },
        },
        .next = o->OptionsOKButton, .next_size = { 0.16f, 0.03f },
        .skip = OPTF_MENU |
                Options_Skip(OPTIONS_CONSOLE, gi.CvarString ? atoi(gi.CvarString("fs_graphics", "0")) : 0),
    };
}

/* A pop-up's list, and the values it can take in its action, in the list's order. */
static void EscChoices(frameDef_t *popup, optionsControl_t const *control) {
    frameDef_t *menu = UI_PopupMenuFrame(popup);
    char action[sizeof(UINAME)];
    int used = snprintf(action, sizeof(action), UI_WINDOW_CVAR_POPUP_PREFIX "%s", control->cvar);
    if (!menu) {
        fprintf(stderr, "WC3 menu: no list for the Options setting %s\n", control->cvar);
        return;
    }
    UI_MenuClearItems(menu);
    optionsMenuItem_t some[OPTIONS_LANGUAGES];
    uint32_t count;
    optionsMenuItem_t const *items = Options_Items(control, gi.CvarString, some, &count);
    /* The window shows the item whose value the cvar holds. Where the stored value stands for another (Theme and the
     * languages at 0), that item carries the stored one. */
    int32_t const stored = Options_Int(gi.CvarString, control->cvar);
    int32_t const shown = control->items ? Options_Value(control, stored, gi.CvarString) : stored;
    FOR_LOOP(i, count) {
        int32_t const value = items[i].value == shown ? stored : items[i].value;
        UI_MenuAddItem(menu, UI_GetString(items[i].text), value);
        if (used < (int)sizeof(action)) used += snprintf(action + used, sizeof(action) - used, " %d", (int)value);
    }
    if (used >= (int)sizeof(action)) fprintf(stderr, "WC3 menu: %s's values do not fit a control action\n", control->cvar);
    UI_SetHidden(menu, false);
    UI_PlacePopupParts(popup, (float)count * menu->Menu.Item.Height + menu->Menu.Border * 2.0f);
    UI_SetOnClick(popup, "%s", action);
}

/* A setting's checkbox, slider or pop-up goes live: its action names the cvar it edits, with the values the client stores
 * (docs/architecture/client-windows.md). */
void UI_SetGameMenuOptionsControl(frameDef_t *frame, optionsControl_t const *control) {
    if (!frame) {
        fprintf(stderr, "WC3 menu: no control for the Options setting %s\n", control->cvar);
        return;
    }
    UI_SetEnabled(frame, true);
    switch (control->kind) {
        case OPT_CHECK: UI_SetOnClick(frame, UI_WINDOW_CVAR_CHECKBOX_PREFIX "%s", control->cvar); break;
        case OPT_UNCHECK: UI_SetOnClick(frame, UI_WINDOW_CVAR_CHECKBOX_PREFIX "%s 1 0", control->cvar); break;
        case OPT_VOLUME: UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "%s", control->cvar); break;
        case OPT_SPEED:
            UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "%s 0:%g 1:%g", control->cvar, OPTIONS_SCROLL_SLOW, OPTIONS_SCROLL_FAST);
            break;
        case OPT_RANGE:
            UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "%s 0:%g 1:%g", control->cvar, control->lo, control->hi);
            break;
        case OPT_GAMMA: /* its scale has a kink where the FDF puts its "1.0" notch, as the main menu's does */
            UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "%s 0:%g %g:1 1:%g", control->cvar, OPTIONS_GAMMA_DARK, OPTIONS_GAMMA_MIDDLE, OPTIONS_GAMMA_BRIGHT);
            break;
        case OPT_CHOICE: EscChoices(frame, control); break;
    }
}

/* The two columns in a dialog of ESC_WIDTH: the server that writes it does not know how wide the player's window is, so it
 * fits the narrowest. */
static optionsWide_t EscWide(EscMenuOptionsPanel_t const *o) {
    frameDef_t const *const on = o->EscMenuOptionsPanel;
    return (optionsWide_t){
        .labels = { { on, FRAMEPOINT_TOPLEFT, ESC_EDGE }, { on, FRAMEPOINT_TOP, 0.014f } },
        .controls = { { on, FRAMEPOINT_TOP, -0.014f - ESC_CONTROL }, { on, FRAMEPOINT_TOPRIGHT, -ESC_EDGE - ESC_CONTROL } },
        .top = 0.066f, .label = ESC_WIDTH * 0.5f - ESC_EDGE - 0.014f - ESC_CONTROL - 0.008f, .control = ESC_CONTROL,
        .step = { [OPTS_WORDS] = 0.0225f, [OPTS_CHECK] = 0.0225f, [OPTS_ROW] = 0.0255f },
    };
}

/* Makes a wide page and gives each of its settings its action. */
static void EscPage(EscMenuOptionsPanel_t *o, optionsPage_t const *page, optionsArt_t const *art, float reach[OPTIONS_COLUMNS]) {
    optionsWide_t const wide = EscWide(o);
    frameDef_t *panel = OptionsPage_Find(o->EscMenuOptionsPanel, page->name, "Panel");
    if (!panel && (panel = UI_Spawn(FT_FRAME, o->EscMenuOptionsPanel))) OptionsPage_Name(panel, page->name, "Panel");
    if (!panel || !OptionsPage_BuildWide(panel, page, art, &wide, true, reach)) {
        fprintf(stderr, "WC3 menu: could not make the Options page %s\n", page->name);
        return;
    }
    UI_SetHidden(panel, true);
    FOR_LOOP(i, page->count) {
        optionsLine_t const *line = &page->lines[i];
        if (line->control && !(line->flags & art->skip))
            UI_SetGameMenuOptionsControl(OptionsPage_Control(panel, line->control), line->control);
    }
}

/* Makes a sheet of a narrow page and gives each of its settings its action. Its "Next page" button stands at one height on
 * every sheet, so pressing it again stays under the pointer. */
static bool EscSheet(optionsArt_t const *art, optionsBuild_t const *build) {
    optionsPage_t const *page = build->page;
    uint32_t const sheets = OptionsPage_Sheets(page);
    char name[sizeof(UINAME)];
    frameDef_t *next, *title;
    if (!build->panel || !OptionsPage_Build(build, art)) {
        fprintf(stderr, "WC3 menu: could not make the Options page %s\n", page->name);
        return false;
    }
    OptionsPage_SheetName(name, sizeof(name), page, build->sheet);
    OptionsPage_Name(build->panel, name, "Panel");
    UI_SetHidden(build->panel, true);
    FOR_LOOP(i, page->count) {
        optionsLine_t const *line = &page->lines[i];
        if (line->control && OptionsPage_SheetOf(page, i) == build->sheet && !(line->flags & art->skip))
            UI_SetGameMenuOptionsControl(OptionsPage_Control(build->panel, line->control), line->control);
    }
    title = build->title && !build->sheet ? build->title : OptionsPage_Find(build->panel, name, "Title");
    if (sheets > 1 && (next = OptionsPage_NextButton(build, art, build->panel))) {
        UI_SetPoint(next, FRAMEPOINT_TOP, title, FRAMEPOINT_BOTTOM, 0, ESC_NEXT_Y);
        UI_SetEnabled(next, true);
        UI_SetOnClick(next, MENU_OPTIONS_PAGE_COMMAND "%s sheet %u", page->command, (unsigned)((build->sheet + 1) % sheets + 1));
    }
    return true;
}

#include "hud_menu_hdr.inc"
#include "hud_menu_cheats.inc"

static optionsPage_t const *EscPageOf(menuOptionsPanel_t page) {
    return page == MENU_OPTIONS_CHEATS ? &esc_cheat_page : page == MENU_OPTIONS_HDR ? &esc_hdr_page
        : &options_pages[page - MENU_OPTIONS_GAMEPLAY];
}

/* A sheet of a menuOptionsPanel_t; NULL when this load of the FDF has none. */
frameDef_t *UI_GameMenuOptionsPanel(EscMenuOptionsPanel_t const *o, menuOptionsPanel_t page, uint32_t sheet) {
    optionsPage_t const *p = EscPageOf(page);
    char name[sizeof(UINAME)];
    if (sheet >= OptionsPage_Sheets(p)) return NULL;
    return OptionsPage_Find(o->EscMenuOptionsPanel, OptionsPage_SheetName(name, sizeof(name), p, sheet), "Panel");
}

/* OK or Cancel: at the right of a wide page's foot, beside the line that says what a setting does, and in the middle of a
 * narrow one's. */
static void EscFoot(EscMenuOptionsPanel_t const *o, frameDef_t *button, bool wide, float right, float middle) {
    if (!button) return;
    button->AnyPointsSet = false;
    UI_SetSize(button, ESC_BUTTON, button->Height);
    UI_SetPoint(button, wide ? FRAMEPOINT_RIGHT : FRAMEPOINT_CENTER, o->EscMenuOptionsPanel,
                wide ? FRAMEPOINT_BOTTOMRIGHT : FRAMEPOINT_BOTTOM, wide ? right : middle, wide ? ESC_BUTTON_Y : 0.046f);
}

/* Shows one sheet of a page. OK and Cancel end the client's edit of all the pages and lead back to the Game Menu, whose
 * button opened them. The page that Video's Calibrate opens leads back to Video, where that edit goes on. */
void UI_SetGameMenuOptionsSheet(EscMenuOptionsPanel_t *o, menuOptionsPanel_t page, uint32_t sheet) {
    bool const wide = UI_GameMenuOptionsWide(page);
    frameDef_t *shown, *tabs;
    if (!o) return;
    shown = UI_GameMenuOptionsPanel(o, page, sheet);
    if (!shown) shown = UI_GameMenuOptionsPanel(o, page, 0);
    for (menuOptionsPanel_t i = MENU_OPTIONS_GAMEPLAY; i <= MENU_OPTIONS_CHEATS; i++) {
        FOR_LOOP(s, OptionsPage_Sheets(EscPageOf(i))) {
            frameDef_t *const panel = UI_GameMenuOptionsPanel(o, i, s);
            if (panel) UI_SetHidden(panel, panel != shown);
        }
    }
    if ((tabs = OptionsPage_Find(o->EscMenuOptionsPanel, "OptionsTabs", ""))) {
        optionsArt_t const art = EscArt(o);
        UI_SetHidden(tabs, !wide);
        FOR_LOOP(i, OPTP_COUNT) {
            frameDef_t *tab = OptionsPage_Find(tabs, options_pages[i].name, "Tab");
            if (tab) tab->Tip = MENU_OPTIONS_GAMEPLAY + i == page ? UI_WINDOW_TAB_UP : NULL;
            OptionsPage_ShowTab(tabs, &options_pages[i], &art, MENU_OPTIONS_GAMEPLAY + i == page);
        }
    }
    UI_SetHidden(o->OptionsPanel, true);
    UI_SetHidden(o->NetworkPanel, true);
    UI_SetHidden(o->BottomButtonPanel, page == MENU_OPTIONS_CHEATS);
    EscFoot(o, o->OptionsOKButton, wide, -ESC_EDGE - ESC_BUTTON - 0.006f, -ESC_BUTTON * 0.5f - 0.003f);
    EscFoot(o, o->OptionsCancelButton, wide, -ESC_EDGE, ESC_BUTTON * 0.5f + 0.003f);
    UI_SetOnClick(o->OptionsOKButton, page == MENU_OPTIONS_HDR
        ? UI_WINDOW_CVAR_TX_STEP_ACCEPT_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_video"
        : UI_WINDOW_CVAR_TX_ACCEPT_COMMAND_PREFIX "menu");
    UI_SetOnClick(o->OptionsCancelButton, page == MENU_OPTIONS_HDR
        ? UI_WINDOW_CVAR_TX_STEP_CANCEL_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_video"
        : UI_WINDOW_CVAR_TX_CANCEL_COMMAND_PREFIX "menu");
}

/* A page with tabs, in the wide dialog. */
bool UI_GameMenuOptionsWide(menuOptionsPanel_t page) { return page < MENU_OPTIONS_HDR; }

void UI_SetGameMenuOptionsPage(EscMenuOptionsPanel_t *o, menuOptionsPanel_t page) {
    UI_SetGameMenuOptionsSheet(o, page, 0);
}

/* The tabs, and the line at the foot. A window resolves an anchor only to a frame it wrote before, so all hang from the
 * dialog, its first frame. A tab begins the client's edit, which goes on when another one is pressed: Cancel puts back what
 * was changed on any of them. */
static void EscTabs(EscMenuOptionsPanel_t *o, optionsArt_t const *art) {
    frameDef_t *tabs = UI_Spawn(FT_FRAME, o->EscMenuOptionsPanel), *help, *tab, *mark;
    float const size[2] = { ESC_WIDTH - 0.05f, 0.027f };
    optionsPage_t const *pages[OPTP_COUNT];
    if (!tabs) return;
    OptionsPage_Name(tabs, "OptionsTabs", "");
    FOR_LOOP(i, OPTP_COUNT) {
        optionsPage_t const *page = pages[i] = &options_pages[i];
        if (!(tab = OptionsPage_Tab(tabs, page, art))) continue;
        if ((mark = OptionsPage_Find(tabs, page->name, "TabMark"))) mark->ui_flags |= UIFLAG_TEXTURE_OVERLAY; /* over the dialog's art */
        UI_SetEnabled(tab, true);
        UI_SetOnClick(tab, MENU_OPTIONS_PAGE_COMMAND "%s", page->command);
    }
    OptionsPage_PlaceTabs(tabs, pages, OPTP_COUNT, &(optionsEdge_t){ o->EscMenuOptionsPanel, FRAMEPOINT_TOP, 0 }, size, 0.036f);
    if (!(help = OptionsPage_Copy(tabs, art->note, "OptionsHelp", ""))) return;
    help->AnyPointsSet = false;
    UI_SetPoint(help, FRAMEPOINT_LEFT, o->EscMenuOptionsPanel, FRAMEPOINT_BOTTOMLEFT, ESC_EDGE, ESC_BUTTON_Y);
    UI_SetSize(help, ESC_WIDTH - ESC_EDGE * 2 - ESC_BUTTON * 2 - 0.018f, 0.034f);
    help->Font.Justification.Horizontal = FONT_JUSTIFYLEFT, help->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    UI_SetText(help, "%s", UI_WINDOW_HELP "Point at a setting to see what it does.");
}

/* Once per load of the Esc FDF (UI_LoadHudMenu): every page made and wired. */
void UI_ConfigureGameMenuOptions(EscMenuOptionsPanel_t *o) {
    optionsArt_t const art = EscArt(o);
    frameDef_t *const game[] = { o->GameSpeedLabel, o->GameSpeedSlider, o->GameSpeedValue, o->CustomKeysLabel, o->CustomKeysValue, o->DifficultyLabel, o->DifficultyValue };
    frameDef_t *const video[] = { o->VideoTitleText, o->GammaLabel, o->GammaSlider, o->GammaNotch, o->GammaDarkLabel, o->GammaBrightLabel };
    float reach[OPTIONS_COLUMNS];

    OptionsPage_Clear(o->VideoPanel, video, sizeof(video) / sizeof(*video));
    EscHDRPage(o, &art); /* a copy of Video's title and Gamma row */
    EscCheatPage(o, &art); /* measured by Game Speed's row, which moves below */
    OptionsPage_Clear(o->GameplayPanel, game, sizeof(game) / sizeof(*game));
    OptionsPage_Clear(o->VideoPanel, NULL, 0);
    OptionsPage_Clear(o->SoundPanel, NULL, 0);
    FOR_LOOP(i, OPTP_COUNT) {
        EscPage(o, &options_pages[i], &art, reach);
        if (i == OPTP_GAMEPLAY) {
            optionsWide_t const wide = EscWide(o);
            UI_ConfigureGameMenuGameplay(o, &wide, reach[1]);
        }
    }
    EscHDRButton(o, &art);
    EscTabs(o, &art);
}
