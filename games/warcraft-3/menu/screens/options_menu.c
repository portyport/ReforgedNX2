/*
 * ui/screens/options_menu.c — Main-menu options screen controller: which page is up, the commands that change it, and
 * the two rows only the main menu has, Game Port and Display. options_local.h says what its other sources do.
 */

#include <stdlib.h>
#include <math.h>

#include "common/video_modes.h"
#include "../menu_local.h"
#include "../menu_screen.h"
#include "options_local.h"

#ifndef SDLK_RETURN
#define SDLK_RETURN 13
#endif
#ifndef SDLK_KP_ENTER
#define SDLK_KP_ENTER 1073741912
#endif
#ifndef SDLK_ESCAPE
#define SDLK_ESCAPE 27
#endif

#define OPTIONS_GAME_PORT_MIN 1024
#define OPTIONS_GAME_PORT_MAX 49151
#define OPTIONS_HOTKEYS OPTP_COUNT // page; Hotkeys, which opens from Gameplay and has no button in the column

/* Every page's panel, in the order of options_pages[], then Hotkeys: what slides in and out on the left. */
static cstring_t const opts_lft[] = {
    "GameplayPanel",
    "InterfacePanel",
    "MultiplayerPanel",
    "VideoPanel",
    "QualityPanel",
    "SoundPanel",
    "HotkeysPanel",
    /* the second and third sheets, named by OptionsPage_SheetName */
    "Interface2Panel",
    "Interface3Panel",
    "Interface4Panel", "Interface5Panel", "Interface6Panel",
    "Quality2Panel", "Quality3Panel",
    "Sound2Panel",
    NULL,
};

_Static_assert(sizeof(opts_lft) / sizeof(*opts_lft) == OPTIONS_HOTKEYS + 10, "opts_lft lists a panel for each sheet");

static OptionsMenu_t options_menu;
static uint32_t current_page = OPTP_GAMEPLAY; /* the page that is up, an optionsPageId_t or OPTIONS_HOTKEYS */
static uint32_t next_page = OPTP_GAMEPLAY;    /* the page a command asked for, shown when the panels change over */
static uint32_t current_sheet;                /* of the page that is up, from 0 */

static bool OptionsMenu_LoadScreen(void) {
    return OptionsMenu_Load(&options_menu);
}

static void OptionsMenu_SetHidden(frameDef_t *frame, bool hidden) {
    if (frame) {
        UI_SetHidden(frame, hidden);
    }
}

static frameDef_t *OptionsMenu_EnsureEditText(frameDef_t *edit, cstring_t name) {
    frameDef_t *text;
    frameDef_t const *template;

    if (!edit || !name || !*name) {
        return NULL;
    }
    if (!edit->Edit.TextFrame[0]) {
        snprintf(edit->Edit.TextFrame, sizeof(edit->Edit.TextFrame), "%s", name);
    }
    text = UI_FindChildFrame(edit, edit->Edit.TextFrame);
    if (text) {
        return text;
    }

    text = UI_Spawn(FT_TEXT, edit);
    if (!text) {
        return NULL;
    }
    snprintf(text->Name, sizeof(text->Name), "%s", edit->Edit.TextFrame);
    template = UI_FindFrame("StandardEditBoxTextTemplate");
    if (template) {
        text->DecorateFileNames = template->DecorateFileNames;
        text->Width = template->Width;
        text->Height = template->Height;
        text->Font = template->Font;
    }
    text->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
    text->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    return text;
}

static cstring_t OptionsMenu_EditText(frameDef_t *edit) {
    frameDef_t *text = edit ? UI_FindChildFrame(edit, edit->Edit.TextFrame) : NULL;
    return text && text->Text ? text->Text : "";
}

static void OptionsMenu_SetEditText(frameDef_t *edit, cstring_t text) {
    frameDef_t *text_frame = OptionsMenu_EnsureEditText(edit, "GamePortEditBoxText");

    if (text_frame) {
        UI_SetText(text_frame, "%s", text ? text : "");
    }
}

static frameDef_t *OptionsMenu_PopupTitleText(frameDef_t *popup) {
    frameDef_t *title;
    frameDef_t *text;

    if (!popup) {
        return NULL;
    }
    title = UI_FindChildFrame(popup, popup->Popup.TitleFrame);
    text = title ? UI_FindChildFrame(title, "StandardPopupMenuTitleTextTemplate") : NULL;
    if (!text) {
        text = title ? UI_FindChildFrame(title, "CampaignPopupMenuTitleTextTemplate") : NULL;
    }
    return text ? text : title;
}

static void OptionsMenu_SetPopupTitle(frameDef_t *popup, cstring_t text) {
    frameDef_t *title = OptionsMenu_PopupTitleText(popup);

    if (title) {
        UI_SetText(title, "%s", text ? text : "");
    }
}

void OptionsMenu_SetPopupItems(frameDef_t *popup, frameDef_t *menu, optionsMenuItem_t const *items, uint32_t count,
                               uint32_t selected) {
    if (!menu || !items || !count) {
        return;
    }
    UI_MenuClearItems(menu);
    FOR_LOOP(i, count) {
        UI_MenuAddItem(menu, UI_GetString(items[i].text), items[i].value);
    }
    UI_SetHidden(menu, true);
    if (selected >= count) {
        selected = 0;
    }
    OptionsMenu_SetPopupTitle(popup, UI_GetString(items[selected].text));
}

static int OptionsMenu_CvarInteger(cstring_t name, int fallback) {
    cstring_t value = mi.Cvar_String(name, NULL);

    return value && *value ? atoi(value) : fallback;
}

static uint32_t OptionsMenu_CvarSelection(cstring_t name, uint32_t fallback, uint32_t count) {
    int value = OptionsMenu_CvarInteger(name, (int)fallback);

    if (value < 0 || value >= (int)count) {
        return fallback < count ? fallback : 0;
    }
    return (uint32_t)value;
}

static void OptionsMenu_InitGamePortEditBox(void) {
    cstring_t port = mi.Cvar_String("game_port", "");

    if (options_menu.GamePortEditBox) {
        options_menu.GamePortEditBox->Edit.MaxChars = 5;
    }
    OptionsMenu_SetEditText(options_menu.GamePortEditBox, port);
}

static void OptionsMenu_ApplyGamePort(void) {
    cstring_t text = OptionsMenu_EditText(options_menu.GamePortEditBox);
    int port = text && *text ? atoi(text) : 0;
    char command[64];

    if (port < OPTIONS_GAME_PORT_MIN || port > OPTIONS_GAME_PORT_MAX) {
        OptionsMenu_InitGamePortEditBox();
        return;
    }
    snprintf(command, sizeof(command), "seta game_port %d\n", port);
    if (mi.Cmd_ExecuteText) {
        mi.Cmd_ExecuteText(command);
    }
}

/* Display (the FDF's "Resolution:" row, relabelled): a window of each fixed size, then Borderless, fullscreen at the
 * desktop's size without a frame (menu_video_mode, menu_main.c). Fixed sizes keep their persisted vid_mode indices;
 * Borderless is appended so it renumbers no config. Android has no windows and hides the row (options_pages.c). */
static void OptionsMenu_InitDisplay(void) {
    frameDef_t *menu = options_menu.ResolutionPopupMenuMenu;
    uint32_t const mode = OptionsMenu_CvarSelection("vid_mode", BZ_VIDEO_MODE_DEFAULT, video_mode_count());
    char text[32];

    if (!menu) return;
    UI_MenuClearItems(menu);
    FOR_LOOP(i, video_mode_count()) {
        snprintf(text, sizeof(text), "%ux%u window", (unsigned)video_modes[i].width, (unsigned)video_modes[i].height);
        UI_MenuAddItem(menu, text, (int32_t)i);
    }
    UI_MenuAddItem(menu, "Borderless", (int32_t)video_mode_count());
    if (OptionsMenu_CvarInteger("vid_native", 0) && OptionsMenu_CvarInteger("vid_fullscreen", 0))
        snprintf(text, sizeof(text), "Borderless");
    else if (OptionsMenu_CvarInteger("vid_native", 0)) /* set from the console: a window of the desktop's size */
        snprintf(text, sizeof(text), "Desktop window");
    else
        snprintf(text, sizeof(text), "%ux%u %s", (unsigned)video_modes[mode].width, (unsigned)video_modes[mode].height,
                 OptionsMenu_CvarInteger("vid_fullscreen", 0) ? "fullscreen" : "window");
    if (options_menu.ResolutionLabel) UI_SetText(options_menu.ResolutionLabel, "Display:");
    OptionsMenu_SetPopupTitle(options_menu.ResolutionMenu, text);
    UI_SetHidden(menu, true);
    UI_SetOnClick(menu, "menu_video_mode");
}

/* The current sheet's panel alone of all of them. */
static void OptionsMenu_ShowSheet(void) {
    char name[sizeof(UINAME)] = "Hotkeys", panel[sizeof(UINAME) + 8];
    if (current_page < OPTP_COUNT) OptionsPage_SheetName(name, sizeof(name), &options_pages[current_page], current_sheet);
    snprintf(panel, sizeof(panel), "%sPanel", name);
    FOR_LOOP(i, sizeof(opts_lft) / sizeof(*opts_lft) - 1)
        OptionsMenu_SetHidden(UI_FindFrame(opts_lft[i]), strcmp(opts_lft[i], panel) != 0);
}

/* Shows one page. Hotkeys opens from Gameplay and has no button in the column, so its OK and Cancel lead back there (it
 * writes every change at once); every other page's keep the changes of all the pages or put them back. */
void OptionsMenu_ShowPage(uint32_t page) {
    bool const hotkeys = page == OPTIONS_HOTKEYS;
    current_page = page;
    UI_SetOnClick(options_menu.OKButton, hotkeys ? "menu_options_gameplay" : "menu_options_apply");
    UI_SetOnClick(options_menu.CancelButton, hotkeys ? "menu_options_gameplay" : "menu_options_cancel");
    current_sheet = 0;
    OptionsMenu_ShowSheet();
    if (hotkeys) OptionsMenu_OpenHotkeys();
}

/* menu_options_sheet, a page's "Next page" button: its next sheet, the first after the last. */
void OptionsMenu_NextSheet(void) {
    if (current_page >= OPTP_COUNT) return;
    current_sheet = (current_sheet + 1) % OptionsPage_Sheets(&options_pages[current_page]);
    OptionsMenu_ShowSheet();
}

static void OptionsMenu_ShowNext(void) { OptionsMenu_ShowPage(next_page); }

/* Every row of every page shows its setting. */
static void OptionsMenu_ShowSettings(void) {
    OptionsMenu_InitGamePortEditBox();
    OptionsMenu_InitDisplay();
    OptionsMenu_InitControls(&options_menu);
}

static void OptionsMenu_Init(void) {
    mi.Printf("OptionsMenu_Init\n");

    UI_SetOnClick(options_menu.GameplayButton, "menu_options_gameplay");
    UI_SetOnClick(options_menu.VideoButton, "menu_options_video");
    UI_SetOnClick(options_menu.SoundButton, "menu_options_sound");
    UI_SetOnClick(options_menu.ConfirmOKButton, "menu_main");
    UI_SetOnClick(options_menu.ConfirmCancelButton, "menu_options");

    if (OptionsMenu_BuildPages(&options_menu)) OptionsMenu_InitHotkeys(&options_menu);
    OptionsMenu_KeepSettings();
    OptionsMenu_ShowSettings();
    OptionsMenu_SetHidden(options_menu.OptionsConfirmDialog, true);
    OptionsMenu_ShowPage(OPTP_GAMEPLAY);
}

static void OptionsMenu_Shutdown(void) {
}

static void OptionsMenu_Refresh(int msec) {
    (void)msec;
    OptionsMenu_RefreshControls(&options_menu);
}

static void OptionsMenu_Draw(void) {
    if (options_menu.OptionsMenu) {
        UI_DrawFrame(options_menu.OptionsMenu);
    }
}

static void OptionsMenu_KeyEvent(int key, bool down) {
    if (!down) {
        return;
    }
    if (current_page == OPTIONS_HOTKEYS && OptionsMenu_HotkeysKey(key)) return;
    if (key == SDLK_ESCAPE) UI_QueueCommand(options_menu.CancelButton->OnClick); /* as in 1.29.2; it did nothing */
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
        UI_EditHasFocus(options_menu.GamePortEditBox)) {
        OptionsMenu_ApplyGamePort();
        UI_ClearEditFocus();
    }
}

/* Every command that opens a page of Options: its last word names the page (menu_video, menu_options_quality), any other
 * opens Gameplay (menu_options, menu_keys). The page's number is its glue page too, so each change of page has its own
 * transition. A request made during another one's is refused, and the page that one asked for stays. */
void M_ShowOptionsMenu(void) {
    cstring_t const word = strrchr(mi.Cmd_Argv(0), '_');
    uint32_t const asked = next_page;
    next_page = word && !strcmp(word, "_hotkeys") ? OPTIONS_HOTKEYS : OPTP_GAMEPLAY;
    FOR_LOOP(i, OPTP_COUNT) if (word && !strcmp(word + 1, options_pages[i].command)) next_page = i;
    glueDest_t const glue = { .panel = UI_GLUE_OPTIONS, .tab = 1, .page = (int)next_page, .right = UI_GLUE_OPTIONS_TALL };
    if (!UI_RequestScreen(&optionsMenuScreen, glue, OptionsMenu_ShowNext)) next_page = asked;
}

void OptionsMenu_Apply(void) {
    OptionsMenu_ApplyGamePort();
    if (mi.Cmd_ExecuteText) {
#ifdef __ANDROID__
        mi.Cmd_ExecuteText("writeconfig\n");
#else
        mi.Cmd_ExecuteText("vid_apply\nwriteconfig\n");
#endif
    }
}

/* Cancel and Escape: the settings go back and their rows with them, or a control changed in this very frame would be read
 * as a new change. */
void OptionsMenu_Cancel(void) {
    OptionsMenu_PutBackSettings();
    OptionsMenu_ShowSettings();
}

uiScreen_t optionsMenuScreen = {
    .name = "options",
    .left = opts_lft,
    .glue = { .panel = UI_GLUE_OPTIONS, .tab = 1, .right = UI_GLUE_OPTIONS_TALL },
    .load = OptionsMenu_LoadScreen,
    .init = OptionsMenu_Init,
    .shutdown = OptionsMenu_Shutdown,
    .refresh = OptionsMenu_Refresh,
    .draw = OptionsMenu_Draw,
    .key_event = OptionsMenu_KeyEvent,
};
