/*
 * menu/screens/options_pages.c — the main menu's Options pages and the tabs that open them
 * (docs/design/patterns/options-pages.md).
 *
 * common/options_pages.h lists what stands on each page, for this screen and the in-game dialog alike, and
 * common/options_wide.h makes them. Here is what OptionsMenu.fdf gives to make them of, and where they stand: a panel as
 * wide as the window, with the tabs along its top and OK and Cancel at its foot. Retail's own rows and its column of
 * buttons are hidden; the two rows with no setting behind them that the pages know, Game Port and Display, move over.
 */
#include <math.h>
#include <stddef.h>

#include "../menu_screen.h"
#include "options_local.h"

#define OPTIONS_INSET 0.014f    // FDF units: what the panel leaves free at the window's sides
#define OPTIONS_BUTTON_Y 0.032f // FDF units: the middle of OK and Cancel over the panel's lower edge

/* The frames the pages are made of or measured by, so that data without one of them says which. */
#define OPT_ART(NAME) { #NAME, offsetof(OptionsMenu_t, NAME) }
static struct { cstring_t name; size_t frame; } const options_art[] = {
    OPT_ART(OptionsMenu), OPT_ART(OptionsControlLayer), OPT_ART(GameplayBackdrop), OPT_ART(VideoBackdrop),
    OPT_ART(SoundBackdrop), OPT_ART(OKBackdrop), OPT_ART(OKButton), OPT_ART(CancelBackdrop), OPT_ART(CancelButton),
    OPT_ART(GameplayPanel), OPT_ART(GameplayOptionsTitle), OPT_ART(MouseScrollLabel), OPT_ART(MouseScrollSlowLabel),
    OPT_ART(TooltipsCheckBox), OPT_ART(TooltipsLabel), OPT_ART(SubgroupCheckBox), OPT_ART(GamePortLabel),
    OPT_ART(GamePortEditBox), OPT_ART(VideoPanel), OPT_ART(ResolutionLabel), OPT_ART(ResolutionBackdrop),
    OPT_ART(ResolutionMenu), OPT_ART(ModelDetailMenu), OPT_ART(AnimQualityLabel), OPT_ART(SoundPanel),
    OPT_ART(SoundVolumeSlider), OPT_ART(OptionsConfirmDialogBackdrop),
};

/* What the pages are made of. The first place and the gaps are the Hotkeys page's, whose one column stands beside its
 * card: each gap is one between two of retail's rows. */
optionsArt_t OptionsMenu_Art(OptionsMenu_t const *m) {
    float const row = m->AnimQualityLabel->SetPoint.y, box = m->SubgroupCheckBox->SetPoint.y, control = m->ResolutionMenu->Width;
    optionsPlace_t const column = { FRAMEPOINT_LEFT, NULL, 0.13f, 0, control };
    return (optionsArt_t){
        .title = m->GameplayOptionsTitle, .heading = m->MouseScrollLabel, .note = m->MouseScrollSlowLabel,
        .check = m->TooltipsCheckBox, .words = m->TooltipsLabel,
        .popup = m->ModelDetailMenu, .slider = m->SoundVolumeSlider,
        .first = m->MouseScrollLabel, .popup_at = column, .slider_at = column,
        .next = m->OKButton,
        .gap = {
            [OPTS_WORDS] = { [OPTS_WORDS] = box, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_CHECK] = { [OPTS_WORDS] = m->GamePortLabel->SetPoint.y, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_ROW] = { [OPTS_WORDS] = row, [OPTS_CHECK] = row, [OPTS_ROW] = row },
        },
    };
}

#ifdef __ANDROID__ /* the game always fills the screen */
#define OPTIONS_NO_WINDOWS true
#else
#define OPTIONS_NO_WINDOWS false
#endif

/* A console's build leaves out what does nothing there; a test sets it to see that screen. */
bool options_console = OPTIONS_CONSOLE;
uint32_t options_skip; /* the lines the built pages left out */
static float options_width; /* the window's width that the pages stand in now */

/* The columns, the tabs and the foot for a window of this width: a wide one gives its controls more room. */
static bool OptionsMenu_Lay(OptionsMenu_t const *m, bool make) {
    frameDef_t *const panel = UI_FindFrame("OptionsWide"), *const layer = m->OptionsControlLayer, *words;
    float const width = UI_GetSceneRect().w - OPTIONS_INSET * 2, wide = MAX(width - 0.77f, 0.0f);
    float const control = 0.145f + wide * 0.2f, half = width * 0.5f - OPTIONS_EDGE;
    float const tabs[2] = { width - 0.05f, 0.027f };
    optionsPage_t const *pages[OPTIONS_TABS];
    optionsArt_t art = OptionsMenu_Art(m);
    optionsWide_t const at = {
        .labels = { { panel, FRAMEPOINT_TOPLEFT, OPTIONS_EDGE }, { panel, FRAMEPOINT_TOP, 0.018f } },
        .controls = { { panel, FRAMEPOINT_TOP, -0.018f - control }, { panel, FRAMEPOINT_TOPRIGHT, -OPTIONS_EDGE - control } },
        .top = 0.074f, .label = half - control - 0.026f, .control = control,
        .step = { [OPTS_WORDS] = 0.0225f, [OPTS_CHECK] = 0.0225f, [OPTS_ROW] = 0.0265f },
    };
    float reach[OPTIONS_COLUMNS], y;
    art.skip = options_skip;
    options_width = UI_GetSceneRect().w;
    FOR_LOOP(i, OPTIONS_TABS) {
        optionsPage_t const *page = pages[i] = OptionsMenu_Page(i);
        frameDef_t *own = OptionsPage_Find(layer, page->name, "Panel");
        if (!own || !OptionsPage_BuildWide(own, page, &art, &at, make, reach)) {
            mi.Printf("Options: could not make the %s page\n", page->name);
            return false;
        }
        if (make && !OptionsPage_Tab(layer, page, &art)) return false;
        if (i == OPTP_VIDEO) y = reach[0], OptionsWide_Row(&at, 0, &y, OPTS_ROW, m->ResolutionLabel, m->ResolutionMenu);
        if (i == OPTP_MULTIPLAYER) y = reach[1], OptionsWide_Row(&at, 1, &y, OPTS_ROW, m->GamePortLabel, m->GamePortEditBox);
    }
    OptionsPage_PlaceTabs(layer, pages, OPTIONS_TABS, &(optionsEdge_t){ panel, FRAMEPOINT_TOP, 0 }, tabs, 0.036f);
    if ((words = OptionsPage_Find(layer, "OptionsHelp", ""))) UI_SetSize(words, width - OPTIONS_EDGE * 2 - 0.255f, 0);
    return true;
}

/* OK or Cancel at the panel's foot, `x` from its right side, off the art that hung them from retail's column. */
static void OptionsMenu_Foot(OptionsMenu_t const *m, frameDef_t const *panel, frameDef_t *button, frameDef_t *art, float x) {
    UI_SetHidden(art, true);
    UI_SetParent(button, m->OptionsControlLayer);
    button->AnyPointsSet = false;
    UI_SetSize(button, 0.115f, button->Height);
    UI_SetPoint(button, FRAMEPOINT_RIGHT, panel, FRAMEPOINT_BOTTOMRIGHT, x, OPTIONS_BUTTON_Y);
}

/* What is installed, on the page's second line. The version is that of the folder found with the game's files. */
void OptionsMenu_ShowQuenching(void) {
    frameDef_t *const line = UI_FindFrame("QuenchingLine1");
    cstring_t const version = mi.Cvar_String("fs_quenching_version", "");
    int const graphics = atoi(mi.Cvar_String("r_graphics", "0"));
    if (!line) return;
    if (!*version) UI_SetText(line, "The mod is not set up yet.");
    else if (!graphics) UI_SetText(line, "Version %s. Classic graphics do not show it.", version);
    else if (graphics == 2 && !atoi(mi.Cvar_String("fs_quenching_definitive", "0")))
        UI_SetText(line, "Version %s, set up for Reforged only.", version);
    else UI_SetText(line, "Version %s is set up.", version);
}

/* The screen, made once per load of the options FDF: a panel found by its name means this load has it. False when the
 * data lacks a frame it needs; the screen then has retail's buttons and no setting. */
bool OptionsMenu_BuildPages(OptionsMenu_t const *m) {
    frameDef_t *panel, *help;
    if (UI_FindFrame("OptionsWide")) return true;
    FOR_LOOP(i, sizeof(options_art) / sizeof(*options_art)) {
        if (*(frameDef_t *const *)((char const *)m + options_art[i].frame)) continue;
        mi.Printf("Options: OptionsMenu.fdf has no %s to make the pages of\n", options_art[i].name);
        return false;
    }
    options_skip = OPTF_GAME | Options_Skip(options_console, mi.Cvar_String ? atoi(mi.Cvar_String("fs_graphics", "0")) : 0);
    options_skip |= *mi.Cvar_String("fs_quenching_version", "") ? OPTF_NO_QUENCHING : OPTF_QUENCHING;
    if (!(panel = OptionsPage_Copy(m->OptionsMenu, m->OptionsConfirmDialogBackdrop, "OptionsWide", ""))) return false;
    panel->AnyPointsSet = false;
    UI_SetPoint(panel, FRAMEPOINT_TOPLEFT, m->OptionsMenu, FRAMEPOINT_TOPLEFT, OPTIONS_INSET, -0.018f);
    UI_SetPoint(panel, FRAMEPOINT_BOTTOMRIGHT, m->OptionsMenu, FRAMEPOINT_BOTTOMRIGHT, -OPTIONS_INSET, 0.018f);
    UI_SetParent(m->OptionsControlLayer, panel); /* what lies under a frame is drawn over it */

    OptionsPage_Clear(m->GameplayPanel, NULL, 0);
    OptionsPage_Clear(m->VideoPanel, &m->ResolutionLabel, 1);
    OptionsPage_Clear(m->SoundPanel, NULL, 0);
    UI_SetHidden(m->GameplayBackdrop, true), UI_SetHidden(m->VideoBackdrop, true), UI_SetHidden(m->SoundBackdrop, true);
    FOR_LOOP(i, OPTIONS_TABS) {
        optionsPage_t const *page = OptionsMenu_Page(i);
        frameDef_t *own = OptionsPage_Find(m->OptionsControlLayer, page->name, "Panel");
        if (!own && (own = UI_Spawn(FT_FRAME, m->OptionsControlLayer))) OptionsPage_Name(own, page->name, "Panel");
    }
    UI_SetParent(m->ResolutionMenu, m->VideoPanel);
    if (OPTIONS_NO_WINDOWS || options_console) UI_SetHidden(m->ResolutionLabel, true), UI_SetHidden(m->ResolutionMenu, true);
    frameDef_t *const network = OptionsPage_Find(m->OptionsControlLayer, options_pages[OPTP_MULTIPLAYER].name, "Panel");
    if (network) UI_SetParent(m->GamePortLabel, network), UI_SetParent(m->GamePortEditBox, network);
    UI_SetHidden(m->GamePortLabel, false), UI_SetHidden(m->GamePortEditBox, false);
    m->ResolutionLabel->Font = m->GamePortLabel->Font = m->MouseScrollSlowLabel->Font; /* as every row's */

    if (!OptionsMenu_Lay(m, true)) return false;
    FOR_LOOP(i, OPTIONS_TABS) {
        optionsPage_t const *page = OptionsMenu_Page(i);
        UI_SetOnClick(OptionsPage_Find(m->OptionsControlLayer, page->name, "Tab"), "menu_options_%s", page->command);
    }
    OptionsMenu_Foot(m, panel, m->OKButton, m->OKBackdrop, -OPTIONS_EDGE - 0.12f);
    OptionsMenu_Foot(m, panel, m->CancelButton, m->CancelBackdrop, -OPTIONS_EDGE);
    if ((help = OptionsPage_Copy(m->OptionsControlLayer, m->MouseScrollSlowLabel, "OptionsHelp", ""))) {
        help->AnyPointsSet = false;
        UI_SetPoint(help, FRAMEPOINT_LEFT, panel, FRAMEPOINT_BOTTOMLEFT, OPTIONS_EDGE, OPTIONS_BUTTON_Y);
        help->Font.Justification.Horizontal = FONT_JUSTIFYLEFT, help->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
        OptionsMenu_Lay(m, false);
    }
    return true;
}

/* Which page's tab is up; none on Hotkeys, a page of Gameplay's with no tab. */
void OptionsMenu_ShowTabs(OptionsMenu_t const *m, uint32_t up) {
    optionsArt_t const art = OptionsMenu_Art(m);
    FOR_LOOP(i, OPTIONS_TABS) {
        optionsPage_t const *page = OptionsMenu_Page(i);
        frameDef_t *tab = OptionsPage_Find(m->OptionsControlLayer, page->name, "Tab");
        OptionsPage_ShowTab(m->OptionsControlLayer, page, &art, i == up);
        if (tab) UI_SetHidden(tab, up >= OPTIONS_TABS);
    }
}

/* The setting in the pointer's row: the nearest control or label whose height the pointer is at. The line asks to point at
 * one, unless the page has none. */
static cstring_t OptionsMenu_HelpAt(frameDef_t const *panel, vec2_t at) {
    cstring_t text = NULL;
    bool any = false;
    float best = 0.2f;
    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t const *frame = &frames[i];
        rect_t rect;
        if (!frame->inuse || frame->Parent != panel || !frame->Tip || !UI_FrameLaidOutRect(frame, &rect)) continue;
        any = true;
        float const gap = MAX(MAX(rect.x - at.x, at.x - rect.x - rect.w), 0.0f);
        if (fabsf(rect.y + rect.h * 0.5f - at.y) > 0.0113f || gap >= best) continue;
        best = gap, text = frame->Tip;
    }
    return text ? text : any ? "Point at a setting to see what it does." : "";
}

/* Every frame the screen is up: the pages follow the window's width, and the line at the foot the pointer. An open list
 * keeps its setting's words. */
void OptionsMenu_RefreshPages(OptionsMenu_t const *m, frameDef_t const *panel) {
    frameDef_t *help;
    if (!options_width) return;
    if (fabsf(UI_GetSceneRect().w - options_width) > 0.001f) OptionsMenu_Lay(m, false);
    if (UI_HasActivePopup() || !(help = UI_FindFrame("OptionsHelp"))) return;
    cstring_t const words = panel ? OptionsMenu_HelpAt(panel, UI_PointerPlace()) : "";
    if (!help->Text || strcmp(help->Text, words)) UI_SetText(help, "%s", words);
}
