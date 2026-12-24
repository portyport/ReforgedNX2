/*
 * menu/screens/options_pages.c — the main menu's Options pages and the buttons that open them
 * (docs/design/patterns/options-pages.md).
 *
 * common/options_pages.h lists what stands on each page, for this screen and the in-game dialog alike, and builds it.
 * Here is what OptionsMenu.fdf gives to build it of: frames to copy, and the distances between retail's own rows. The
 * Gameplay page stays retail's. Video and Sound keep their title (and Video its Gamma and Display rows) and lose the
 * rest, which set 2002's driver switches and detail levels. The pages retail does not have are panels beside them, each
 * behind a copy of Sound's button.
 */
#include <stddef.h>

#include "../menu_screen.h"
#include "options_local.h"

#define OPTIONS_NEXT_Y -0.32f // FDF units under the page's title: below the fullest sheet

/* The frames the pages are made of or measured by, so that data without one of them says which. */
#define OPT_ART(NAME) { #NAME, offsetof(OptionsMenu_t, NAME) }
static struct { cstring_t name; size_t frame; } const options_art[] = {
    OPT_ART(OptionsControlLayer), OPT_ART(GameplayBackdrop), OPT_ART(GameplayButton), OPT_ART(VideoBackdrop),
    OPT_ART(SoundBackdrop), OPT_ART(OKButton), OPT_ART(GameplayOptionsTitle), OPT_ART(MouseScrollLabel),
    OPT_ART(MouseScrollSlowLabel), OPT_ART(TooltipsCheckBox), OPT_ART(TooltipsLabel), OPT_ART(SubgroupCheckBox),
    OPT_ART(GamePortLabel), OPT_ART(VideoPanel), OPT_ART(VideoOptionsTitle), OPT_ART(GammaLabel),
    OPT_ART(ResolutionLabel), OPT_ART(ResolutionBackdrop), OPT_ART(ResolutionMenu), OPT_ART(ModelDetailLabel),
    OPT_ART(ModelDetailBackdrop), OPT_ART(AnimQualityLabel), OPT_ART(SoundPanel), OPT_ART(SoundOptionsTitle),
    OPT_ART(SoundVolumeSlider),
};

/* What the pages are made of and measured by. Their controls stand in one column, which starts where retail's Resolution
 * (Display's row now) has its pop-up; a slider is as wide as a pop-up. Each gap is one between two of retail's rows. */
optionsArt_t OptionsMenu_Art(OptionsMenu_t const *m) {
    float const row = m->AnimQualityLabel->SetPoint.y, box = m->SubgroupCheckBox->SetPoint.y;
    return (optionsArt_t){
        .title = m->GameplayOptionsTitle, .heading = m->MouseScrollLabel, .note = m->MouseScrollSlowLabel,
        .check = m->TooltipsCheckBox, .words = m->TooltipsLabel,
        .popup = m->ModelDetailBackdrop, .slider = m->SoundVolumeSlider,
        .first = m->MouseScrollLabel,
        .popup_at = { FRAMEPOINT_LEFT, m->ResolutionBackdrop, 0, 0 },
        .next = m->OKButton, .next_size = { 0.18f, m->ResolutionMenu->Height },
        .slider_at = { FRAMEPOINT_LEFT, m->ResolutionBackdrop, m->ResolutionMenu->SetPoint.x, 0, m->ResolutionMenu->Width },
        .gap = {
            [OPTS_WORDS] = { [OPTS_WORDS] = box, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_CHECK] = { [OPTS_WORDS] = m->GamePortLabel->SetPoint.y, [OPTS_CHECK] = box, [OPTS_ROW] = row },
            [OPTS_ROW] = { [OPTS_WORDS] = row, [OPTS_CHECK] = row, [OPTS_ROW] = row },
        },
    };
}

/* A button for each page in the order of options_pages[], a retail step below the last, the keyboard going down them to
 * OK. Retail's column starts too low for six above OK, so it starts one button higher, as the box behind it does
 * (UI_GLUE_OPTIONS_TALL): the second button takes Gameplay's place, and Gameplay hangs above it. */
static void OptionsMenu_BuildTabs(OptionsMenu_t const *m) {
    float const x = m->VideoBackdrop->SetPoint.x, y = m->VideoBackdrop->SetPoint.y;
    frameDef_t *above = m->GameplayBackdrop, *last = m->GameplayButton;
    for (uint32_t i = OPTP_GAMEPLAY + 1; i < OPTP_COUNT; i++) {
        optionsPage_t const *page = &options_pages[i];
        frameDef_t *tab = i == OPTP_VIDEO ? m->VideoBackdrop : i == OPTP_SOUND ? m->SoundBackdrop
                        : OptionsPage_Copy(m->OptionsControlLayer, m->SoundBackdrop, page->name, "Backdrop");
        frameDef_t *button = tab ? UI_FindChildFrameType(tab, FT_GLUETEXTBUTTON) : NULL;
        if (!button) {
            mi.Printf("Options: no button for the %s page\n", page->name);
            continue;
        }
        if (above == m->GameplayBackdrop) {
            UI_TakePlace(tab, above, NULL, NULL);
            above->AnyPointsSet = false;
            UI_SetPoint(above, FRAMEPOINT_BOTTOMRIGHT, tab, FRAMEPOINT_TOPRIGHT, -x, -y);
        } else {
            tab->AnyPointsSet = false;
            UI_SetPoint(tab, FRAMEPOINT_TOPRIGHT, above, FRAMEPOINT_BOTTOMRIGHT, x, y);
        }
        if (page->tab) { /* one retail does not have */
            OptionsPage_Name(button, page->name, "Button");
            OptionsPage_Hotkey(button, m->OptionsControlLayer, page->tab);
            UI_SetOnClick(button, "menu_options_%s", page->command);
        }
        snprintf(last->Control.TabFocusNext, sizeof(last->Control.TabFocusNext), "%s", button->Name);
        above = tab, last = button;
    }
    snprintf(last->Control.TabFocusNext, sizeof(last->Control.TabFocusNext), "%s", m->OKButton->Name);
}

#ifdef __ANDROID__ /* the game always fills the screen */
#define OPTIONS_NO_WINDOWS true
#else
#define OPTIONS_NO_WINDOWS false
#endif

/* A console's build leaves out what does nothing there; a test sets it to see that screen. */
bool options_console = OPTIONS_CONSOLE;
uint32_t options_skip; /* the lines the built pages left out */

/* One sheet of page `i`, and its "Next page" button at one height on every sheet, so pressing it again stays under the
 * pointer. */
static void OptionsMenu_BuildSheet(OptionsMenu_t const *m, optionsArt_t const *art, uint32_t i, uint32_t sheet) {
    optionsBuild_t build = { .page = &options_pages[i], .sheet = sheet };
    char name[sizeof(UINAME)];
    frameDef_t *next, *title;
    OptionsPage_SheetName(name, sizeof(name), build.page, sheet);
    if (i == OPTP_VIDEO && !sheet) { /* below Display, one row's step further */
        build.panel = m->VideoPanel, build.title = m->VideoOptionsTitle;
        build.first = (optionsSlot_t){ m->AnimQualityLabel, m->ModelDetailLabel, m->ResolutionLabel };
        if (OPTIONS_NO_WINDOWS || options_console) { /* no Display row: the page's own rows start in its place */
            build.first = (optionsSlot_t){ m->ResolutionLabel };
            UI_SetHidden(m->ResolutionLabel, true), UI_SetHidden(m->ResolutionBackdrop, true);
        }
    } else if (i == OPTP_SOUND && !sheet) {
        build.panel = m->SoundPanel, build.title = m->SoundOptionsTitle;
    } else {
        if (i == OPTP_VIDEO) build.title = m->VideoOptionsTitle;
        if (i == OPTP_SOUND) build.title = m->SoundOptionsTitle;
        if ((build.panel = UI_Spawn(FT_FRAME, (frameDef_t *)m->VideoPanel->Parent))) OptionsPage_Name(build.panel, name, "Panel");
    }
    if (!build.panel || !OptionsPage_Build(&build, art)) {
        mi.Printf("Options: could not make the %s page\n", build.page->name);
        return;
    }
    title = build.title && !sheet ? build.title : OptionsPage_Find(build.panel, name, "Title");
    if ((next = OptionsPage_NextButton(&build, art, build.panel))) {
        UI_SetPoint(next, FRAMEPOINT_TOPLEFT, title, FRAMEPOINT_BOTTOMLEFT, 0, OPTIONS_NEXT_Y);
        UI_SetOnClick(next, "menu_options_sheet");
    }
}

/* The pages and their buttons, made once per load of the options FDF: a page found by its name means this load has them.
 * False when the data lacks a frame they need; the screen then keeps retail's three. */
bool OptionsMenu_BuildPages(OptionsMenu_t const *m) {
    if (UI_FindFrame("InterfacePanel")) return true;
    FOR_LOOP(i, sizeof(options_art) / sizeof(*options_art)) {
        if (*(frameDef_t *const *)((char const *)m + options_art[i].frame)) continue;
        mi.Printf("Options: OptionsMenu.fdf has no %s to make the pages of\n", options_art[i].name);
        return false;
    }
    frameDef_t *const video[] = {
        m->VideoOptionsTitle, m->GammaLabel, m->GammaDarkLabel, m->GammaSlider, m->GammaNotch, m->GammaBrightLabel,
        m->ResolutionLabel, m->ResolutionBackdrop,
    };
    optionsArt_t art = OptionsMenu_Art(m);
    options_skip = Options_Skip(options_console, mi.Cvar_String ? atoi(mi.Cvar_String("fs_graphics", "0")) : 0);
    art.skip |= options_skip;
    OptionsPage_Clear(m->VideoPanel, video, sizeof(video) / sizeof(*video));
    OptionsPage_Clear(m->SoundPanel, &m->SoundOptionsTitle, 1);
    /* "Always show Health Bars" is a pop-up on the Interface page (options_controls.c hides the row). */
    if (m->HealthBarsCheckBox && m->AutosaveReplayCheckBox)
        UI_TakePlace(m->AutosaveReplayCheckBox, m->HealthBarsCheckBox, NULL, NULL);
    for (uint32_t i = OPTP_GAMEPLAY + 1; i < OPTP_COUNT; i++)
        FOR_LOOP(s, OptionsPage_Sheets(&options_pages[i])) OptionsMenu_BuildSheet(m, &art, i, s);
    OptionsMenu_BuildTabs(m);
    return true;
}
