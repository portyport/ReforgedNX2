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

static OptionsMenu_t options_menu;
static uint32_t current_page = OPTP_GAMEPLAY; /* the page that is up, an optionsPageId_t, OPTIONS_QUENCHING or OPTIONS_HOTKEYS */
static uint32_t next_page = OPTP_GAMEPLAY;    /* the page a command asked for */

/* Every visit loads the screen again, which looks for each frame under the parent the FDF gave it. The first one moved
 * these (options_pages.c), so the second found none of them and crashed. */
static bool OptionsMenu_LoadScreen(void) {
    struct { frameDef_t **frame; cstring_t name; } const moved[] = {
        { &options_menu.OKButton, "OKButton" }, { &options_menu.CancelButton, "CancelButton" },
        { &options_menu.ResolutionMenu, "ResolutionMenu" }, { &options_menu.ResolutionPopupMenuMenu, "ResolutionPopupMenuMenu" },
        { &options_menu.GamePortLabel, "GamePortLabel" }, { &options_menu.GamePortEditBox, "GamePortEditBox" },
    };
    if (!OptionsMenu_Load(&options_menu)) return false;
    FOR_LOOP(i, sizeof(moved) / sizeof(*moved))
        if (!*moved[i].frame) *moved[i].frame = UI_FindChildFrame(options_menu.OptionsMenu, moved[i].name);
    return true;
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
    static cstring_t const help = "The network port you host games on. Change it if your router forwards another one.";
    cstring_t port = mi.Cvar_String("game_port", "");

    if (options_menu.GamePortEditBox) {
        options_menu.GamePortEditBox->Edit.MaxChars = 5;
        options_menu.GamePortEditBox->Tip = help;
    }
    if (options_menu.GamePortLabel) options_menu.GamePortLabel->Tip = help;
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
    if (options_menu.ResolutionLabel) options_menu.ResolutionLabel->Tip = options_menu.ResolutionMenu->Tip =
        "The size of the game's window, or Borderless to fill the screen.";
    if (options_menu.ResolutionLabel) UI_SetText(options_menu.ResolutionLabel, "Display:");
    OptionsMenu_SetPopupTitle(options_menu.ResolutionMenu, text);
    UI_SetHidden(menu, true);
    UI_SetOnClick(menu, "menu_video_mode");
}

static frameDef_t *OptionsMenu_Panel(uint32_t page) {
    char name[sizeof(UINAME)];
    snprintf(name, sizeof(name), "%.60sPanel", page == OPTIONS_HOTKEYS ? "Hotkeys" : OptionsMenu_Page(page)->name);
    return UI_FindFrame(name);
}

/* Shows one page. Hotkeys opens from Gameplay and has no tab, so its OK and Cancel lead back there (it writes every change
 * at once); every other page's keep the changes of all the pages or put them back. */
void OptionsMenu_ShowPage(uint32_t page) {
    bool const hotkeys = page == OPTIONS_HOTKEYS;
    current_page = page;
    UI_SetOnClick(options_menu.OKButton, hotkeys ? "menu_options_gameplay" : "menu_options_apply");
    UI_SetOnClick(options_menu.CancelButton, hotkeys ? "menu_options_gameplay" : "menu_options_cancel");
    for (uint32_t i = 0; i <= OPTIONS_HOTKEYS; i++) OptionsMenu_SetHidden(OptionsMenu_Panel(i), i != page);
    if (UI_FindFrame("OptionsWide")) OptionsMenu_ShowTabs(&options_menu, page);
    if (hotkeys) OptionsMenu_OpenHotkeys();
    if (page == OPTIONS_QUENCHING) OptionsMenu_ShowQuenching();
}

static void OptionsMenu_ShowNext(void) { OptionsMenu_ShowPage(next_page); }

/* The screen with this page up, from another screen or from this one. */
static void OptionsMenu_Open(uint32_t page) {
    uint32_t const asked = next_page;
    next_page = page;
    if (!UI_RequestScreen(&optionsMenuScreen, optionsMenuScreen.glue, OptionsMenu_ShowNext)) next_page = asked;
}

/* Every row of every page shows its setting. */
static void OptionsMenu_ShowSettings(void) {
    OptionsMenu_InitGamePortEditBox();
    OptionsMenu_InitDisplay();
    OptionsMenu_InitControls(&options_menu);
}

static void OptionsMenu_Init(void) {
    mi.Printf("OptionsMenu_Init\n");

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
    OptionsMenu_RefreshPages(&options_menu, current_page < OPTIONS_TABS ? OptionsMenu_Panel(current_page) : NULL);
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
    if ((key == MENU_KEY_TAB_BEFORE || key == MENU_KEY_TAB_AFTER) && current_page < OPTIONS_TABS && !UI_HasActivePopup())
        OptionsMenu_Open((current_page + (key == MENU_KEY_TAB_AFTER ? 1 : OPTIONS_TABS - 1)) % OPTIONS_TABS);
    if (key == SDLK_ESCAPE) UI_QueueCommand(options_menu.CancelButton->OnClick); /* as in 1.29.2; it did nothing */
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) &&
        UI_EditHasFocus(options_menu.GamePortEditBox)) {
        OptionsMenu_ApplyGamePort();
        UI_ClearEditFocus();
    }
}

/* Every command that opens a page of Options: its last word names the page (menu_video, menu_options_quality), any other
 * opens Gameplay (menu_options, menu_keys). The screen fills the window with a panel of its own, so retail's two leave
 * and no page has a transition. */
void M_ShowOptionsMenu(void) {
    cstring_t const word = strrchr(mi.Cmd_Argv(0), '_');
    uint32_t page = word && !strcmp(word, "_hotkeys") ? OPTIONS_HOTKEYS : OPTP_GAMEPLAY;
    FOR_LOOP(i, OPTIONS_TABS) if (word && !strcmp(word + 1, OptionsMenu_Page(i)->command)) page = i;
    OptionsMenu_Open(page);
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
    .glue = { .panel = UI_GLUE_OWN },
    .load = OptionsMenu_LoadScreen,
    .init = OptionsMenu_Init,
    .shutdown = OptionsMenu_Shutdown,
    .refresh = OptionsMenu_Refresh,
    .draw = OptionsMenu_Draw,
    .key_event = OptionsMenu_KeyEvent,
};
