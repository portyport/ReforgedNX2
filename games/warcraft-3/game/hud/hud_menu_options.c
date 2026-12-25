/*
 * hud_menu_options.c — the in-game Options dialog (Esc, Options): its list and every page but Gameplay, whose retail
 * rows hud_menu_gameplay.c wires (docs/design/patterns/options-pages.md).
 *
 * common/options_pages.h lists what stands on each page, for this dialog and the main menu alike, and builds it. Here is
 * what EscMenuOptionsPanel.fdf gives to build it of: frames to copy, and the distances between retail's own rows. Its
 * Video and Sound pages keep their title (and Video its Gamma row) and lose the rest, which set 2002's driver switches
 * or showed what only a restart changed.
 * The client sets each cvar (local_cvar_popup / local_cvar_slider / local_cvar_checkbox,
 * docs/architecture/client-windows.md).
 */
#include "hud_menu_options.h"
#include "common/options_pages.h"

#define ESC_NEXT_Y -0.285f // FDF units under the page's title: below the fullest sheet, above OK and Cancel

/* menuOptionsPanel_t counts the pages as options_pages[] does, from Gameplay. */
_Static_assert(MENU_OPTIONS_SOUND - MENU_OPTIONS_GAMEPLAY == OPTP_SOUND && MENU_OPTIONS_HDR - MENU_OPTIONS_GAMEPLAY == OPTP_COUNT,
               "menuOptionsPanel_t lists the pages of options_pages[]");

/* What the pages are made of and measured by. Their controls stand in one column: it ends where retail's read-only values
 * end (ResolutionValue) and is as wide as Gamma's slider, the one control retail gives a width of its own. A label has
 * what is left of the line, less the step Gamma's own words keep from the slider. Each gap is one between two of retail's
 * rows. The column used to start where the first label's words ended, so its pop-ups ran over the dialog's frame. */
static optionsArt_t EscArt(EscMenuOptionsPanel_t const *o) {
    /* 3.0 has a pop-up for the resolution and keeps the other values. */
    frameDef_t const *const value = o->ResolutionValue ? o->ResolutionValue : o->ModelDetailValue;
    float const line = value->SetPoint.x, width = o->GammaSlider->Width;
    float const row = o->LightsLabel->SetPoint.y, box = o->SubgroupCheckBox->SetPoint.y;
    optionsPlace_t const column = { FRAMEPOINT_RIGHT, NULL, line, 0, width };
    return (optionsArt_t){
        .title = o->GameplayTitleText, .heading = o->GameSpeedLabel, .note = o->MouseScrollSlowLabel,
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
            UI_SetOnClick(frame, UI_WINDOW_CVAR_SLIDER_PREFIX "%s 0:%g %g:1 1:%g", control->cvar, OPTIONS_GAMMA_DARK, OptionsGammaNotch(frame), OPTIONS_GAMMA_BRIGHT);
            break;
        case OPT_CHOICE: EscChoices(frame, control); break;
    }
}

/* Makes a sheet of a page and gives each of its settings its action. Its "Next page" button stands at one height on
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

/* A sheet of a menuOptionsPanel_t; the list for MENU_OPTIONS_CATEGORIES. NULL when this load of the FDF has none. */
frameDef_t *UI_GameMenuOptionsPanel(EscMenuOptionsPanel_t const *o, menuOptionsPanel_t page, uint32_t sheet) {
    optionsPage_t const *p = page == MENU_OPTIONS_CHEATS ? &esc_cheat_page
        : page == MENU_OPTIONS_HDR || page == MENU_OPTIONS_CATEGORIES ? NULL : &options_pages[page - MENU_OPTIONS_GAMEPLAY];
    char name[sizeof(UINAME)];
    if (sheet) return p && sheet < OptionsPage_Sheets(p)
        ? OptionsPage_Find(o->EscMenuOptionsPanel, OptionsPage_SheetName(name, sizeof(name), p, sheet), "Panel") : NULL;
    switch (page) {
        case MENU_OPTIONS_CATEGORIES: return o->OptionsPanel;
        case MENU_OPTIONS_GAMEPLAY: return o->GameplayPanel;
        case MENU_OPTIONS_VIDEO: return o->VideoPanel;
        case MENU_OPTIONS_SOUND: return o->SoundPanel;
        case MENU_OPTIONS_HDR: return OptionsPage_Find(o->EscMenuOptionsPanel, esc_hdr_page.name, "Panel");
        default: return OptionsPage_Find(o->EscMenuOptionsPanel, p->name, "Panel");
    }
}

/* Shows one sheet of a page, or the list. OK and Cancel belong to the pages: they end the client's edit of the page and
 * lead back to what opened it. That is the list, as in 1.29.2 (#2957, input-menu-options.txt; both left for the Game
 * Menu's main panel), and Video for the page its Calibrate opens, where Video's own edit goes on. */
void UI_SetGameMenuOptionsSheet(EscMenuOptionsPanel_t *o, menuOptionsPanel_t page, uint32_t sheet) {
    frameDef_t *shown;
    if (!o) return;
    shown = UI_GameMenuOptionsPanel(o, page, sheet);
    if (!shown) shown = UI_GameMenuOptionsPanel(o, page, 0);
    for (menuOptionsPanel_t i = MENU_OPTIONS_CATEGORIES; i <= MENU_OPTIONS_CHEATS; i++) {
        FOR_LOOP(s, OPTIONS_SHEETS) {
            frameDef_t *const panel = UI_GameMenuOptionsPanel(o, i, s);
            if (panel) UI_SetHidden(panel, panel != shown);
        }
    }
    UI_SetHidden(o->BottomButtonPanel, page == MENU_OPTIONS_CATEGORIES || page == MENU_OPTIONS_CHEATS);
    UI_SetHidden(o->NetworkPanel, true);
    UI_SetOnClick(o->OptionsOKButton, page == MENU_OPTIONS_HDR
        ? UI_WINDOW_CVAR_TX_STEP_ACCEPT_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_video"
        : UI_WINDOW_CVAR_TX_ACCEPT_COMMAND_PREFIX MENU_OPTIONS_COMMAND);
    UI_SetOnClick(o->OptionsCancelButton, page == MENU_OPTIONS_HDR
        ? UI_WINDOW_CVAR_TX_STEP_CANCEL_COMMAND_PREFIX MENU_OPTIONS_COMMAND "_video"
        : UI_WINDOW_CVAR_TX_CANCEL_COMMAND_PREFIX MENU_OPTIONS_COMMAND);
}

void UI_SetGameMenuOptionsPage(EscMenuOptionsPanel_t *o, menuOptionsPanel_t page) {
    UI_SetGameMenuOptionsSheet(o, page, 0);
}

/* Where retail's other buttons lead. The edit that OK and Cancel end belongs to one page now, so each page's button begins
 * it. The Options button did, which left a second page with no edit to cancel. */
void UI_WireGameMenuOptions(EscMenuOptionsPanel_t *o) {
    UI_SetOnClick(o->OptionsPreviousButton, "menu");
    UI_SetEnabled(o->GameplayButton, o->GameplayPanel != NULL);
    UI_SetOnClick(o->GameplayButton, MENU_OPTIONS_PAGE_COMMAND "gameplay");
    UI_SetEnabled(o->VideoButton, true);
    UI_SetOnClick(o->VideoButton, MENU_OPTIONS_PAGE_COMMAND "video");
    UI_SetEnabled(o->SoundButton, true);
    UI_SetOnClick(o->SoundButton, MENU_OPTIONS_PAGE_COMMAND "sound");
    UI_SetEnabled(o->NetworkButton, false);
}

/* The list below Gameplay: a button for each page in the order of options_pages[], one retail step below the last, the
 * keyboard going down them to Previous Menu. A window resolves an anchor only to a frame it wrote before, so retail's
 * own Video and Sound, older than the buttons they would hang from, are copies too. Network opened nothing here. */
static void EscList(EscMenuOptionsPanel_t *o) {
    frameDef_t *const retail[] = { o->VideoButton, o->SoundButton, o->NetworkButton };
    frameDef_t *above = o->GameplayButton;
    UI_SetHidden(o->NetworkButton, true);
    o->NetworkButton->Control.ShortcutKey[0] = '\0'; /* free for another button */
    for (uint32_t i = OPTP_GAMEPLAY + 1; i < OPTP_COUNT; i++) {
        optionsPage_t const *page = &options_pages[i];
        frameDef_t *button = OptionsPage_Copy(o->OptionsPanel, retail[i == OPTP_SOUND], page->name, "Button");
        if (!button) return;
        UI_TakePlace(button, retail[0], o->GameplayButton, above);
        if (page->tab) OptionsPage_Hotkey(button, o->OptionsPanel, page->tab);
        UI_SetEnabled(button, true);
        UI_SetOnClick(button, MENU_OPTIONS_PAGE_COMMAND "%s", page->command);
        snprintf(above->Control.TabFocusNext, sizeof(above->Control.TabFocusNext), "%s", button->Name);
        if (i == OPTP_VIDEO) o->VideoButton = button;
        if (i == OPTP_SOUND) o->SoundButton = button;
        above = button;
    }
    snprintf(above->Control.TabFocusNext, sizeof(above->Control.TabFocusNext), "%s", o->OptionsPreviousButton->Name);
    UI_SetHidden(retail[0], true), UI_SetHidden(retail[1], true);
}

/* Once per load of the Esc FDF (UI_LoadHudMenu): the list, and every page made and wired. */
void UI_ConfigureGameMenuOptions(EscMenuOptionsPanel_t *o) {
    optionsArt_t const art = EscArt(o);
    frameDef_t *const video[] = { o->VideoTitleText, o->GammaLabel, o->GammaSlider, o->GammaNotch, o->GammaDarkLabel, o->GammaBrightLabel };
    frameDef_t *const root = (frameDef_t *)o->VideoPanel->Parent;
    optionsBuild_t build = { 0 };

    UI_WireGameMenuOptions(o);
    UI_ConfigureGameMenuGameplay(o);
    OptionsPage_Clear(o->VideoPanel, video, sizeof(video) / sizeof(*video));
    OptionsPage_Clear(o->SoundPanel, &o->SoundTitleText, 1);
    EscHDRPage(o, &art); /* a copy of Video's title and Gamma row, before Video has rows of its own */
    for (uint32_t i = OPTP_GAMEPLAY + 1; i < OPTP_COUNT; i++) {
        FOR_LOOP(s, OptionsPage_Sheets(&options_pages[i])) {
            build = (optionsBuild_t){ .page = &options_pages[i], .sheet = s };
            if (i == OPTP_VIDEO && !s) {
                /* Under Gamma, as far down as retail's Window Mode. ParticlesLabel's place will not do: in 3.0's FDF it
                 * hangs from a row that is hidden here, and the page's rows were drawn over the dialog's title. */
                frameDef_t const *mode = UI_FindChildFrame(o->VideoPanel, "WindowModeLabel");
                build.panel = o->VideoPanel, build.title = o->VideoTitleText;
                build.below = o->GammaLabel, build.below_y = mode ? mode->SetPoint.y : -0.03f;
            } else if (i == OPTP_SOUND && !s) build.panel = o->SoundPanel, build.title = o->SoundTitleText;
            else {
                if (i == OPTP_VIDEO) build.title = o->VideoTitleText;
                if (i == OPTP_SOUND) build.title = o->SoundTitleText;
                build.panel = UI_Spawn(FT_FRAME, root);
            }
            EscSheet(&art, &build);
        }
    }
    UI_SetGameMenuOptionsControl(o->GammaSlider, &options_controls[OPTC_GAMMA]);
    EscHDRButton(o, &art);
    EscCheatPage(o, &art);
    EscList(o);
}
