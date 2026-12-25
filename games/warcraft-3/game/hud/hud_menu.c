/* hud_menu.c — Server-authored in-game pause menu using Blizzard's Esc FDF. */

#include "hud_local.h"
#include "hud_menu_options.h"
#include "hud_window_state.h"
#include "hud_parts.h"
#include "common/options_pages.h"
#include <time.h>
#include <stddef.h>

#define MENU_SAVE_LIST_TEXT 2048 // bytes; bounded transient list payload; used for serialized save rows
#define MENU_SAVE_ENUM_TEXT 4096 // bytes; bounded double-NUL file list; used for save-directory enumeration
#define HUD_OPTIONS_GROW 0.048f // FDF units; the Options dialog's height over retail's, one for the list and every page
                                // so that its title and OK stay put. The fullest pages set it: Gameplay, whose copied
                                // Automatically Save Replays row (a 0.024 checkbox) pushes two more down in OWW's larger
                                // text (0.024 left Difficulty on OK at 1280x720, issue #1214), and Sound's four
                                // checkboxes. The list's six buttons take 0.037 each and fit retail's own height
#define MENU_TIP_TEXT 1024 // bytes; one tip without its quotes; TipStrings.txt's longest 1.29.2 line is 450

typedef enum {
    MENU_PANEL_MAIN,
    MENU_PANEL_END_GAME,
    MENU_PANEL_CONFIRM_QUIT,
    MENU_PANEL_HELP,
    MENU_PANEL_TIPS,
} menuPanel_t;

typedef enum {
    MENU_SAVE_PANEL_SAVE,
    MENU_SAVE_PANEL_LOAD,
} menuSavePanel_t;

typedef struct {
    char text[MENU_SAVE_LIST_TEXT];
    uint32_t used;
} menuSaveRows_t;

static int MenuSaveDebugLevel(void) {
    cstring_t value = gi.CvarString("wc3_save_menu_debug", "0");
    return value ? atoi(value) : 0;
}

static frameDef_t *MenuPanel(menuPanel_t panel) {
    switch (panel) {
        case MENU_PANEL_END_GAME: return hud.menu.EndGamePanel;
        case MENU_PANEL_CONFIRM_QUIT: return hud.menu.ConfirmQuitPanel;
        case MENU_PANEL_HELP: return hud.menu.HelpPanel;
        case MENU_PANEL_TIPS: return hud.menu.TipsPanel;
        case MENU_PANEL_MAIN:
        default: return hud.menu.MainPanel;
    }
}

/* The button that leaves a panel, whose command Escape runs there (#966); the main panel has none. */
static frameDef_t *MenuPanelBack(menuPanel_t panel) {
    switch (panel) {
        case MENU_PANEL_END_GAME: return hud.menu.PreviousButton;
        case MENU_PANEL_CONFIRM_QUIT: return hud.menu.ConfirmQuitCancelButton;
        case MENU_PANEL_HELP: return hud.menu.HelpOKButton;
        case MENU_PANEL_TIPS: return hud.menu.TipsOKButton;
        case MENU_PANEL_MAIN:
        default: return NULL;
    }
}

/* A single-player result is terminal: Blizzard.j's CustomDefeatBJ and the
 * fallback both RemovePlayer before any result dialog offers Load, so a removed
 * player may only load, restart or quit from every Esc-menu page. */
static bool MenuReturnLocked(edict_t const *ent) {
    return G_IsSinglePlayer() && ent->client->jass.removed;
}

/* Remember the back button of the page about to be written for this client: Escape runs its command, as 1.29.2 goes
 * back from Help, Tips, Options, Save Game, Load Game and End Game Options to the main panel (probe ht4, #966). An
 * Options page's Cancel is a client transaction action; the client cancels it on Escape and the game runs its suffix.
 * F10 is the same step in 1.29.2 (#2957, input-menu-keys.txt): it presses that button, and closes the main panel. It
 * did nothing here, as the open window took the key and no frame of it had that hotkey. */
static void MenuSetBack(edict_t const *ent, frameDef_t const *button) {
    static cstring_t const cancels[] = { UI_WINDOW_CVAR_TX_CANCEL_COMMAND_PREFIX, UI_WINDOW_CVAR_TX_STEP_CANCEL_COMMAND_PREFIX };
    cstring_t command = button ? button->OnClick : "";
    char *back = hud.menu_back[ent->client - game.clients];
    UI_SetWindowKey(hud.menu.EscMenuMainPanel, HUD_KEY_F10,
                    MenuReturnLocked(ent) ? "" : button ? button->OnClick : UI_WINDOW_CLOSE_NOTIFY_ACTION);
    FOR_LOOP(i, sizeof(cancels) / sizeof(*cancels))
        if (!strncmp(command, cancels[i], strlen(cancels[i]))) command += strlen(cancels[i]);
    if (snprintf(back, sizeof(hud.menu_back[0]), "%s", command) >= (int)sizeof(hud.menu_back[0]))
        fprintf(stderr, "WC3: Game Menu back command \"%s\" is too long; Escape will close the menu\n", command),
        back[0] = '\0';
}

frameDef_t *MenuSaveListBox(void) {
    return hud.save_list.inuse && hud.save_list.Parent == hud.save_list_art.MapListBox ? &hud.save_list : NULL;
}

/* Use the active map file, not the localized mission title. */
static void MenuFormatSaveName(string_t out, uint32_t out_size,
                               cstring_t map_path, struct tm const *local) {
    cstring_t base = map_path ? map_path : "";
    cstring_t dot;
    char timestamp[32] = { 0 };
    size_t length;

    if (!out || !out_size) return;
    out[0] = '\0';
    if (!local || !strftime(timestamp, sizeof(timestamp), "%Y-%m-%d_%H-%M-%S", local)) {
        snprintf(out, out_size, "Save Game");
        return;
    }
    for (cstring_t p = base; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    dot = strrchr(base, '.');
    length = dot && dot > base ? (size_t)(dot - base) : strlen(base);
    /* Leave the timestamp intact even if the active map has a long name. */
    if (!length || length + 1 + strlen(timestamp) >= out_size) {
        snprintf(out, out_size, "%s", timestamp);
        return;
    }
    snprintf(out, out_size, "%.*s_%s", (int)length, base, timestamp);
}

static void MenuDefaultSaveName(string_t out, uint32_t out_size) {
    time_t now = time(NULL);
    MenuFormatSaveName(out, out_size, level.map_path, localtime(&now));
}

bool MenuSavePanelReady(void) {
    return hud.save_menu.EscMenuSaveGamePanel && hud.save_menu.EscMenuSaveLoadContainer && MenuSaveListBox() &&
           hud.save_list_art.MapListBoxBackdrop && hud.save_list_art.MapListScrollBar &&
           hud.save_menu.SaveOnly && hud.save_menu.LoadOnly &&
           hud.save_menu.SaveGameFileEditBox && hud.save_menu.SaveGameFileEditBoxText &&
           hud.save_menu.SaveGameSaveButton && hud.save_menu.SaveGameCancelButton &&
           hud.save_menu.LoadGameLoadButton && hud.save_menu.LoadGameCancelButton;
}

static bool MenuAppendSaveRow(menuSaveRows_t *rows, cstring_t display, cstring_t value) {
    int written;

    if (!rows || !display || !value || rows->used >= sizeof(rows->text)) return false;
    written = snprintf(rows->text + rows->used, sizeof(rows->text) - rows->used,
                       "%s%s\t%s", rows->used ? "\n" : "", display, value);
    if (written < 0 || (uint32_t)written >= sizeof(rows->text) - rows->used) return false;
    rows->used += (uint32_t)written;
    return true;
}

typedef struct {
    string_t names;
    uint32_t size, used;
    bool full;
} menuSaveNames_t;

static void MenuAppendSaveName(cstring_t name, void *context) {
    menuSaveNames_t *list = context;
    size_t len = strlen(name) + 1;
    if (list->full || len >= list->size - list->used) {
        list->full = true;
        return;
    }
    memcpy(list->names + list->used, name, len);
    list->used += (uint32_t)len;
    list->names[list->used] = '\0';
}

/* A multiplayer game's panel lists the multiplayer saves' folder only, as 1.29.2's listed its Multiplayer folder. */
static gameStorageKind_t MenuSaveStorage(void) {
    return G_IsSinglePlayer() ? GAME_STORAGE_SAVE : GAME_STORAGE_MULTIPLAYER_SAVE;
}

static void MenuListSaveNames(string_t names, uint32_t size) {
    menuSaveNames_t list = { .names = names, .size = size };
    gi.VisitCatalog(G_IsSinglePlayer() ? GAME_CATALOG_SAVES : GAME_CATALOG_MULTIPLAYER_SAVES, "", MenuAppendSaveName, &list);
}

/* Build the authored LISTBOX payload as `display\thidden-value` rows. The
 * hidden basename is submitted by the transient-window placeholder expander.
 * Only saves whose headers still resolve to a map are exposed to Load. */
static uint32_t MenuBuildSaveList(void) {
    char names[MENU_SAVE_ENUM_TEXT] = { 0 };
    menuSaveRows_t rows = { 0 };
    uint32_t count = 0;
    frameDef_t *list = MenuSaveListBox();

    if (!MenuSavePanelReady() || !list) {
        if (MenuSaveDebugLevel())
            fprintf(stderr, "WC3_SAVE_MENU build-list unavailable panel=%d list=%d\n",
                    MenuSavePanelReady(), list != NULL);
        return 0;
    }
    MenuListSaveNames(names, sizeof(names));
    if (MenuSaveDebugLevel())
        fprintf(stderr, "WC3_SAVE_MENU enumerate begin list=%s\n", list->Name);
    for (cstring_t name = names; *name; name += strlen(name) + 1) {
        PATHSTR path = { 0 };
        PATHSTR map = { 0 };
        cstring_t display;

        if (!UI_FileNameSafe(name)) {
            if (MenuSaveDebugLevel())
                fprintf(stderr, "WC3_SAVE_MENU enumerate skip name=\"%s\" reason=unsafe\n", name);
            continue;
        }
        Game_StoragePath(&gi, MenuSaveStorage(), GAME_STORAGE_READ, name, path, sizeof(path));
        if (!path[0]) {
            if (MenuSaveDebugLevel())
                fprintf(stderr, "WC3_SAVE_MENU enumerate skip name=\"%s\" reason=no-path\n", name);
            continue;
        }
        if (!G_GetSaveMap(path, map, sizeof(map))) {
            if (MenuSaveDebugLevel())
                fprintf(stderr,
                        "WC3_SAVE_MENU enumerate skip name=\"%s\" path=\"%s\" reason=unreadable-header\n",
                        name, path);
            continue;
        }
        display = !strcasecmp(name, "quick") ? "Quick Save" : name;
        if (!MenuAppendSaveRow(&rows, display, name)) {
            if (MenuSaveDebugLevel())
                fprintf(stderr, "WC3_SAVE_MENU enumerate stop reason=row-buffer-full count=%u\n",
                        (unsigned)count);
            break;
        }
        if (MenuSaveDebugLevel())
            fprintf(stderr,
                    "WC3_SAVE_MENU enumerate add index=%u display=\"%s\" value=\"%s\" map=\"%s\"\n",
                    (unsigned)count, display, name, map);
        count++;
    }
    UI_SetText(list, "%s", rows.text);
    if (MenuSaveDebugLevel())
        fprintf(stderr,
                "WC3_SAVE_MENU enumerate done count=%u bytes=%u list=%s size=%.4fx%.4f "
                "font=%u fontSize=%.4f text=\"%s\"\n",
                (unsigned)count, (unsigned)rows.used, list->Name, list->Width, list->Height,
                (unsigned)list->Font.Index, list->Font.Size, rows.text);
    return count;
}

static void MenuSetButton(frameDef_t *button, bool enabled, cstring_t command) {
    if (!button) return;
    UI_SetEnabled(button, enabled);
    if (enabled && command) UI_SetOnClick(button, "%s", command);
    else UI_SetOnClick(button, "");
}

/* Save Game and Load Game for `client`'s menu (NULL while the menu loads). A multiplayer game enables Save Game for a
 * player or a referee who has not saved yet (g_mp_save.c) and keeps Load Game disabled, as 1.29.2's did. A
 * single-player game offers Load Game with no save at all, an empty list whose Load is disabled (probe ht1, #929); it
 * used to stay greyed until a save existed. */
static void MenuConfigureMainSaveLoad(gameClient_t const *client) {
    bool const ready = MenuSavePanelReady(), available = ready && G_IsSinglePlayer();
    bool const save = available || (ready && client && G_MultiplayerSaveAllowed(client));

    MenuSetButton(hud.menu.SaveGameButton, save, "menu_save_game");
    MenuSetButton(hud.menu.LoadGameButton, available, "menu_load_game");
    if (MenuSaveDebugLevel())
        fprintf(stderr, "WC3_SAVE_MENU main-buttons available=%d saveEnabled=%d\n", available, save);
}
/* Localized GlobalStrings label (with its hotkey colour codes), English fallback. */
static cstring_t HudMenuString(cstring_t key, cstring_t fallback) {
    static uint32_t warned;
    cstring_t value;
    uint32_t bit;

    /* The KEY_* labels are GlobalStrings.fdf's; a menu written before another HUD part loaded it read none. */
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    value = UI_GetString(key);
    if (value && *value && strcmp(value, key)) return value;
    if (!strcmp(key, "KEY_RESUME_GAME")) bit = 1u;
    else if (!strcmp(key, "KEY_RETURN_TO_GAME")) bit = 2u;
    else if (!strcmp(key, "KEY_RESTART_MISSION")) bit = 4u;
    else bit = 8u;
    if (!(warned & bit)) {
        warned |= bit;
        fprintf(stderr, "UI_WC3: missing GlobalStrings entry %s; using fallback\n", key);
    }
    return fallback;
}

/* The Options dialog, its pages made of the FDF's own frames; none when a map's own FDF lacks one of them. */
static void MenuLoadOptions(void) {
    if (EscMenuOptionsPanel_Load(&hud.options)) {
        UI_ConfigureGameMenuOptions(&hud.options);
        return;
    }
    if (!hud.options.EscMenuOptionsPanel) return; /* reduced test and UI data has no such file */
    fprintf(stderr, "WC3 menu: no Options, since EscMenuOptionsPanel lacks the frames named above\n");
    UI_SetHidden(hud.options.EscMenuOptionsPanel, true);
    memset(&hud.options, 0, sizeof(hud.options));
}

void UI_LoadHudMenu(void) {
    if (hud.menu.EscMenuBackdrop) return;
    if (!EscMenuMainPanelGame_Load(&hud.menu)) return;
    if (!hud.menu.EscMenuBackdrop) {
        fprintf(stderr, "WC3 menu: missing EscMenuBackdrop\n");
        return;
    }

    /* Save/load is optional at bind time so reduced test/UI data can still use
     * the rest of the pause menu. Retail Warcraft data provides this panel. */
    EscMenuSaveGamePanel_Load(&hud.save_menu);
    MenuLoadOptions();
    if (hud.save_menu.FileListFrame)
        UI_MakeFileList(&MAKE(uiFileList_t, .list = &hud.save_list, .art = &hud.save_list_art,
                              .slot = hud.save_menu.FileListFrame, .edit = hud.save_menu.SaveGameFileEditBox,
                              .text = hud.save_menu.SaveGameFileEditBoxText, .name = "SaveFileList"));

    UI_SetParent(hud.menu.EscMenuBackdrop, hud.menu.EscMenuMainPanel);
    /* The separate backdrop root loads after the panels. Nest all Esc-menu
     * panel subtrees below it so decoration serializes/draws before controls;
     * explicit anchors still target the bounded controller. */
    UI_SetParent(hud.menu.MainPanel, hud.menu.EscMenuBackdrop);
    UI_SetParent(hud.menu.EndGamePanel, hud.menu.EscMenuBackdrop);
    UI_SetParent(hud.menu.ConfirmQuitPanel, hud.menu.EscMenuBackdrop);
    UI_SetParent(hud.menu.HelpPanel, hud.menu.EscMenuBackdrop);
    UI_SetParent(hud.menu.TipsPanel, hud.menu.EscMenuBackdrop);
    UI_SetParent(hud.save_menu.EscMenuSaveGamePanel, hud.menu.EscMenuBackdrop);
    if (hud.options.EscMenuOptionsPanel)
        UI_SetParent(hud.options.EscMenuOptionsPanel, hud.menu.EscMenuBackdrop);
    UI_SetHidden(hud.save_menu.EscMenuSaveGamePanel, true);
    if (hud.options.EscMenuOptionsPanel) UI_SetHidden(hud.options.EscMenuOptionsPanel, true);

    /* Warsmash leaves these authored controls present but disabled. Open Work Work
     * wires the retail Save/Load panel to the existing serializer while keeping
     * unsupported Delete/overwrite-confirm behavior disabled for now.
     * Restart is backed by the same deferred current-map reload used by the
     * JASS RestartGame native and the game-result dialog. */
    MenuConfigureMainSaveLoad(NULL);
    MenuSetButton(hud.menu.OptionsButton, hud.options.EscMenuOptionsPanel != NULL,
                  hud.options.EscMenuOptionsPanel ? MENU_OPTIONS_COMMAND : NULL);

    UI_SetText(hud.menu.PauseButtonText, HudMenuString("KEY_RESUME_GAME", "Resume Game"));
    UI_SetText(hud.menu.ReturnButtonText, HudMenuString("KEY_RETURN_TO_GAME", "Return to Game"));
    /* PauseButton duplicates ReturnButton's resume action in this menu. */
    UI_SetHidden(hud.menu.PauseButton, true);
    UI_SetText(hud.menu.RestartButtonText, HudMenuString("KEY_RESTART_MISSION", "Restart Mission"));
    UI_SetOnClick(hud.menu.PauseButton, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    UI_SetOnClick(hud.menu.ReturnButton, UI_WINDOW_CLOSE_NOTIFY_ACTION);
    UI_SetOnClick(hud.menu.EndGameButton, "menu_endgame");
    UI_SetOnClick(hud.menu.PreviousButton, "menu");
    UI_SetOnClick(hud.menu.RestartButton,
        UI_WINDOW_CLOSE_COMMAND_PREFIX "menu_restart");
    UI_SetOnClick(hud.menu.QuitButton,
        UI_WINDOW_CLOSE_COMMAND_PREFIX "menu_quit_game");
    UI_SetOnClick(hud.menu.ExitButton, "menu_confirm_exit");
    UI_SetOnClick(hud.menu.ConfirmQuitCancelButton, "menu_endgame");
    UI_SetOnClick(hud.menu.ConfirmQuitQuitButton, UI_WINDOW_QUIT_ACTION);

    if (MenuSavePanelReady()) {
        hud.save_menu.SaveGameFileEditBox->Edit.MaxChars = CMDARG_LEN - 1;
        UI_SetText(hud.save_menu.SaveGameFileEditBoxText, "");

        MenuSetButton(hud.save_menu.SaveGameSaveButton, true,
                      UI_WINDOW_CLOSE_COMMAND_PREFIX
                      "menu_save_named \"{SaveGameFileEditBox}\"");
        MenuSetButton(hud.save_menu.SaveGameDeleteButton, false, NULL);
        MenuSetButton(hud.save_menu.SaveGameCancelButton, true, "menu");
    }
}

/* The FDF gives the Game Menu no anchor; 1.29.2 lifts its main, Options and Save Game panels alike 0.06 above the
 * screen's centre. They sat centred, about 60 px lower at 800x600, until measured (#876). The backdrop is the
 * panel's child (UI_LoadHudMenu), so centred it follows the lift. */
static void MenuPlace(void) {
    UI_CenterFrame(hud.menu.EscMenuMainPanel);
    UI_CenterFrame(hud.menu.EscMenuBackdrop);
    UI_SetPoint(hud.menu.EscMenuMainPanel, FRAMEPOINT_CENTER, NULL, FRAMEPOINT_CENTER, 0.0f, 0.06f);
}

static void MenuSelectPanel(gameClient_t const *client, menuPanel_t panel) {
    frameDef_t *active = MenuPanel(panel);

    MenuConfigureMainSaveLoad(client);
    /* 1.29.2 enables Help and Tips (probe ht1, a single-player game; a multiplayer one was not measured, #929); both
     * were greyed. Tips' Back and Next step one tip (UI_ShowGameMenuTips); each page's OK goes back to this menu. */
    MenuSetButton(hud.menu.HelpButton, true, "menu_help");
    MenuSetButton(hud.menu.TipsButton, true, "menu_tips");
    MenuSetButton(hud.menu.HelpOKButton, true, "menu");
    MenuSetButton(hud.menu.TipsBackButton, true, "menu_tips -1");
    MenuSetButton(hud.menu.TipsNextButton, true, "menu_tips 1");
    MenuSetButton(hud.menu.TipsOKButton, true, "menu");
    UI_SetHidden(hud.menu.EscMenuMainPanel, false);
    UI_SetHidden(hud.menu.EscMenuBackdrop, false);
    UI_SetHidden(hud.menu.MainPanel, panel != MENU_PANEL_MAIN);
    UI_SetHidden(hud.menu.EndGamePanel, panel != MENU_PANEL_END_GAME);
    UI_SetHidden(hud.menu.ConfirmQuitPanel, panel != MENU_PANEL_CONFIRM_QUIT);
    UI_SetHidden(hud.menu.HelpPanel, panel != MENU_PANEL_HELP);
    UI_SetHidden(hud.menu.TipsPanel, panel != MENU_PANEL_TIPS);
    UI_SetHidden(hud.save_menu.EscMenuSaveGamePanel, true);
    if (hud.options.EscMenuOptionsPanel) UI_SetHidden(hud.options.EscMenuOptionsPanel, true);

    /* Warsmash sizes both the wrapper and backdrop from the active authored
     * panel. Keep the latest Open Work Work centering policy while updating those
     * dimensions for EndGame/ConfirmQuit instead of retaining MainPanel size. */
    if (active && active->Width > 0.0f && active->Height > 0.0f) {
        UI_SetSize(hud.menu.EscMenuMainPanel, active->Width, active->Height);
        UI_SetSize(hud.menu.EscMenuBackdrop, active->Width, active->Height);
    }
    MenuPlace();
}

/* The game menu frees the pointer from the game window, as retail's CEscMenu does while it is shown
 * (docs/architecture/cursor-confinement.md). */
static uint32_t MenuWindowFlags(edict_t const *ent) {
    return UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_FREE_CURSOR |
           (MenuReturnLocked(ent) ? UI_WINDOW_NO_ESCAPE : 0) |
           (hud.menu_back[ent->client - game.clients][0] ? UI_WINDOW_ESCAPE_BACK : 0);
}

/* Pause Game in a multiplayer game (g_pause.c): Resume Game while a pause holds, enabled as G_PauseAllowed says, as
 * 1.29.2's menu showed it to players, observers and referees. A single-player game pauses while its menu is open, so
 * there the button stays hidden and Return to Game resumes. */
static void MenuConfigurePause(edict_t const *ent) {
    bool const paused = level.pause.by;
    UI_SetHidden(hud.menu.PauseButton, G_IsSinglePlayer());
    if (G_IsSinglePlayer()) return;
    cstring_t const label = paused ? HudMenuString("KEY_RESUME_GAME", "Resume Game")
                                   : HudMenuString("KEY_PAUSE_GAME", "Pause Game");
    UI_SetText(hud.menu.PauseButtonText, "%s", label);
    MenuSetButton(hud.menu.PauseButton, G_PauseAllowed(ent->client), paused ? "menu_resume_game" : "menu_pause_game");
}

/* `extra` adds window flags: UI_WINDOW_REFRESH rewrites a menu only where it is still open (UI_RefreshMainMenu). */
static void MenuWrite(edict_t *ent, menuPanel_t panel, uint32_t extra) {
    if (!ent || !ent->client || !ent->client->connected) return;
    /* Decorated Esc-menu art is resolved while the FDF is first loaded, so
     * establish the recipient's race skin before entering the template cache. */
    UI_SetCurrentClient(ent->client);
    if (!hud.menu.EscMenuBackdrop) {
        UI_SetCurrentClient(NULL);
        return;
    }
    /* Restarting the authoritative current map is a single-player mission
     * operation. Keep the authored button visible in multiplayer but disabled,
     * and enforce the same policy again in the command handler. */
    UI_SetEnabled(hud.menu.RestartButton, G_IsSinglePlayer());
    UI_SetEnabled(hud.menu.ReturnButton, !MenuReturnLocked(ent));
    MenuSelectPanel(ent->client, panel);
    MenuSetBack(ent, MenuPanelBack(panel));
    MenuConfigurePause(ent);
    G_PauseMenuShown(ent, panel == MENU_PANEL_MAIN);
    UI_WriteWindow(ent, hud.menu.EscMenuMainPanel, &MAKE(uiWindowDef_t,
        .id = BZ_WC3_WINDOW_MENU, .class_id = BZ_WC3_WINDOW_MENU, .flags = MenuWindowFlags(ent) | extra));
    UI_SetCurrentClient(NULL);
}

static void MenuSelectSavePanel(menuSavePanel_t panel) {
    bool saving = panel == MENU_SAVE_PANEL_SAVE;
    frameDef_t *list = MenuSaveListBox();
    uint32_t saves = MenuBuildSaveList();
    bool can_load = G_IsSinglePlayer() && list && saves > 0;
    frameDef_t *root = hud.save_menu.EscMenuSaveGamePanel;
    char load_command[128] = { 0 };
    char default_name[CMDARG_LEN] = { 0 };

    UI_SetHidden(root, false);
    UI_SetHidden(hud.menu.MainPanel, true);
    /* the cheats close straight to the game, and a defeat's Load comes with no page between */
    if (hud.options.EscMenuOptionsPanel) UI_SetHidden(hud.options.EscMenuOptionsPanel, true);
    UI_SetHidden(hud.menu.EndGamePanel, true);
    UI_SetHidden(hud.menu.ConfirmQuitPanel, true);
    UI_SetHidden(hud.menu.HelpPanel, true);
    UI_SetHidden(hud.menu.TipsPanel, true);
    UI_SetHidden(hud.save_menu.SaveOnly, !saving);
    UI_SetHidden(hud.save_menu.LoadOnly, saving);
    /* Retail switches these mutually exclusive controller containers; leaving them visible overlaps their controls. */
    UI_SetHidden(hud.save_menu.EscMenuOverwriteContainer, true);
    UI_SetHidden(hud.save_menu.EscMenuDeleteContainer, true);
    UI_SetSize(hud.menu.EscMenuMainPanel, hud.save_menu.EscMenuSaveLoadContainer->Width,
               hud.save_menu.EscMenuSaveLoadContainer->Height);
    UI_SetSize(hud.menu.EscMenuBackdrop, hud.save_menu.EscMenuSaveLoadContainer->Width,
               hud.save_menu.EscMenuSaveLoadContainer->Height);
    MenuPlace();

    /* 1.29.2's multiplayer panel offered an empty name */
    if (saving && G_IsSinglePlayer()) {
        MenuDefaultSaveName(default_name, sizeof(default_name));
        UI_SetText(hud.save_menu.SaveGameFileEditBoxText, "%s", default_name);
    }

    if (can_load) {
        snprintf(load_command, sizeof(load_command),
                 UI_WINDOW_CLOSE_COMMAND_PREFIX
                 "menu_load_named \"{%s}\"",
                 list->Name);
    }
    MenuSetButton(hud.save_menu.LoadGameLoadButton, !saving && can_load, can_load ? load_command : NULL);
    /* Cancel replaces the unique window with the main page, whose flags re-derive the result lock. */
    MenuSetButton(hud.save_menu.LoadGameCancelButton, true, "menu");
    /* TODO: Delete in a multiplayer game's panel was not measured; menu_delete_named refuses there. */
    MenuSetButton(hud.save_menu.SaveGameDeleteButton, G_IsSinglePlayer() && saving && saves > 0,
                  saving && saves > 0 ? "menu_delete_named \"{SaveFileList}\"" : NULL);

    if (MenuSaveDebugLevel())
        fprintf(stderr,
                "WC3_SAVE_MENU panel mode=%s default=\"%s\" saves=%u "
                "list=%s listType=%d listSize=%.4fx%.4f loadEnabled=%d command=\"%s\"\n",
                saving ? "save" : "load", saving ? default_name : "",
                (unsigned)saves, list ? list->Name : "<missing>",
                list ? (int)list->Type : -1,
                list ? list->Width : 0.0f, list ? list->Height : 0.0f,
                !saving && can_load, can_load ? load_command : "");

}

static bool MenuWriteSavePanel(edict_t *ent, menuSavePanel_t panel) {
    if (!ent || !ent->client || !ent->client->connected || !MenuSavePanelReady()) return false;
    if (!G_IsSinglePlayer() && (panel != MENU_SAVE_PANEL_SAVE || !G_MultiplayerSaveAllowed(ent->client))) return false;

    UI_SetCurrentClient(ent->client);
    MenuSelectSavePanel(panel);
    MenuSetBack(ent, panel == MENU_SAVE_PANEL_SAVE ? hud.save_menu.SaveGameCancelButton
                                                   : hud.save_menu.LoadGameCancelButton);
    G_PauseMenuShown(ent, false);
    /* Reuse the same unique menu identity as MainPanel. Replacing the window
     * preserves modal ownership while Main <-> Save/Load transitions occur. */
    UI_WriteWindowStart(&MAKE(uiWindowDef_t, .id = BZ_WC3_WINDOW_MENU, .class_id = BZ_WC3_WINDOW_MENU, .flags = MenuWindowFlags(ent)));
    UI_WriteFrameWithChildren(hud.menu.EscMenuMainPanel, NULL);
    UI_WriteFrame(&hud.save_list);
    UI_WriteFrameWithChildren(hud.save_list_art.MapListScrollBar, &hud.save_list);
    UI_WriteWindowEnd(ent);
    UI_SetCurrentClient(NULL);
    return true;
}

static void MenuSelectOptionsPanel(menuOptionsPanel_t panel, uint32_t sheet) {
    UI_SetHidden(hud.menu.EscMenuMainPanel, false);
    UI_SetHidden(hud.menu.EscMenuBackdrop, false);
    UI_SetHidden(hud.menu.MainPanel, true);
    UI_SetHidden(hud.menu.EndGamePanel, true);
    UI_SetHidden(hud.menu.ConfirmQuitPanel, true);
    UI_SetHidden(hud.menu.HelpPanel, true);
    UI_SetHidden(hud.menu.TipsPanel, true);
    UI_SetHidden(hud.save_menu.EscMenuSaveGamePanel, true);
    UI_SetHidden(hud.options.EscMenuOptionsPanel, false);
    UI_SetGameMenuOptionsSheet(&hud.options, panel, sheet); /* the client shows each control's cvar (cl_window.c) */

    {
        float width = hud.options.OptionsPanel && hud.options.OptionsPanel->Width > 0.0f
            ? hud.options.OptionsPanel->Width
            : (hud.menu.MainPanel ? hud.menu.MainPanel->Width : 0.288f);
        float height = hud.options.OptionsPanel && hud.options.OptionsPanel->Height > 0.0f
            ? hud.options.OptionsPanel->Height
            : (hud.menu.MainPanel ? hud.menu.MainPanel->Height : 0.384f);
        UI_SetSize(hud.menu.EscMenuMainPanel, width, height + HUD_OPTIONS_GROW);
        UI_SetSize(hud.menu.EscMenuBackdrop, width, height + HUD_OPTIONS_GROW);
    }
    MenuPlace();
}

static void MenuWriteOptions(edict_t *ent, menuOptionsPanel_t panel, uint32_t sheet) {
    if (!ent || !ent->client || !ent->client->connected || !hud.options.EscMenuOptionsPanel) return;
    UI_SetCurrentClient(ent->client);
    MenuSelectOptionsPanel(panel, sheet);
    /* A page runs its Cancel, the list Previous Menu: 1.29.2 went from each page to the list and from there to the main
     * panel (probe ht4 and input-menu-options.txt). */
    MenuSetBack(ent, panel == MENU_OPTIONS_CHEATS ? NULL /* back to the game, which it was opened from */
        : panel == MENU_OPTIONS_CATEGORIES ? hud.options.OptionsPreviousButton : hud.options.OptionsCancelButton);
    if (panel == MENU_OPTIONS_CHEATS) UI_ShowCheatStates(&hud.options, ent->client);
    UI_ShowGameMenuCustomKeys(&hud.options, ent->client);
    UI_ShowGameMenuDifficulty(&hud.options);
    UI_ShowGameMenuGameSpeed(&hud.options);
    G_PauseMenuShown(ent, false);
    UI_WriteWindow(ent, hud.menu.EscMenuMainPanel, &MAKE(uiWindowDef_t,
        .id = BZ_WC3_WINDOW_MENU, .class_id = BZ_WC3_WINDOW_MENU, .flags = MenuWindowFlags(ent)));
    UI_SetCurrentClient(NULL);
}

void UI_ShowMainMenu(edict_t *ent) {
    MenuWrite(ent, MENU_PANEL_MAIN, 0);
}

/* A pause or a resume changed the main panel's Pause/Resume button; a player who closed the menu keeps it closed. */
void UI_RefreshMainMenu(edict_t *ent) {
    MenuWrite(ent, MENU_PANEL_MAIN, UI_WINDOW_REFRESH);
}

void UI_ShowGameMenuEndGame(edict_t *ent) {
    MenuWrite(ent, MENU_PANEL_END_GAME, 0);
}

void UI_ShowGameMenuConfirmExit(edict_t *ent) {
    MenuWrite(ent, MENU_PANEL_CONFIRM_QUIT, 0);
}

/* A Help or Tips text area's text as given: no string-table lookup and no UI_SetText 1024-byte cut (1.29.2's
 * HelpStrings.txt has 3791 bytes). */
static void MenuSetAreaText(frameDef_t *area, cstring_t text) {
    UI_SetTextPointer(area, NULL);
    UI_AddText(area, text);
}

/* Help shows UI\HelpStrings.txt, colour codes and all, in its scrolling text area, as 1.29.2 does (probe ht1). */
void UI_ShowGameMenuHelp(edict_t *ent) {
    uint32_t size = 0;
    string_t text = Game_ReadFile("UI\\HelpStrings.txt", &size);

    if (!text) fprintf(stderr, "UI_ShowGameMenuHelp: no UI\\HelpStrings.txt\n");
    MenuSetAreaText(hud.menu.HelpTextArea, text ? text : "");
    if (text) gi.MemFree(text);
    MenuWrite(ent, MENU_PANEL_HELP, 0);
}

/* Tips shows the tip `step` on from the one `ent` saw last (Next 1, Back -1, 0 to open), wrapping at either end of
 * UI\TipStrings.txt's [General] TipCount: 1.29.2 opens on Tip1, Back there shows Tip60 and Next from Tip60 Tip1, and
 * a reopened Tips shows the tip last seen (probes ht2, ht3). Each tip is one quoted string. */
void UI_ShowGameMenuTips(edict_t *ent, int32_t step) {
    stbIniCache_t ini = { 0 };
    char key[16], text[MENU_TIP_TEXT] = { 0 };
    cstring_t value;
    int32_t count;
    uint16_t *tip;
    size_t len;

    if (!ent || !ent->client) return;
    tip = hud.menu_tip + (ent->client - game.clients);
    Stb_IniCacheLoad(&ini, "UI\\TipStrings.txt");
    value = Stb_IniCacheFind(&ini, "General", "TipCount");
    count = value ? MIN(atoi(value), UINT16_MAX) : 0;
    if (count > 0) {
        *tip = (uint16_t)(((int32_t)*tip % count + step % count + count) % count);
        snprintf(key, sizeof(key), "Tip%d", *tip + 1);
        value = Stb_IniCacheFind(&ini, "General", key);
        len = value ? strlen(value) : 0;
        if (len >= 2 && value[0] == '"' && value[len - 1] == '"') value++, len -= 2;
        if (len >= sizeof(text)) fprintf(stderr, "UI_ShowGameMenuTips: %s cut to %u bytes\n", key, MENU_TIP_TEXT - 1);
        if (!value) fprintf(stderr, "UI_ShowGameMenuTips: UI\\TipStrings.txt has no %s\n", key);
        else snprintf(text, sizeof(text), "%.*s", (int)MIN(len, sizeof(text) - 1), value);
    } else {
        fprintf(stderr, "UI_ShowGameMenuTips: UI\\TipStrings.txt has no [General] TipCount\n");
    }
    Stb_IniCacheFree(&ini);
    MenuSetAreaText(hud.menu.TipsTextArea, text);
    MenuWrite(ent, MENU_PANEL_TIPS, 0);
}

/* Escape on the client's open window `id` (UI_WINDOW_ESCAPE_COMMAND): on a Game Menu page, run its back button's
 * command as a click on it would (MenuSetBack, #966). The main panel sets no back; its window closed on the client. */
void UI_GameMenuEscape(edict_t *ent, uint32_t id) {
    char command[sizeof(hud.menu_back[0])];
    char words[3][sizeof(command)];
    cstring_t argv[3];
    int argc;

    if (!ent || !ent->client || id != BZ_WC3_WINDOW_MENU) return;
    snprintf(command, sizeof(command), "%s", hud.menu_back[ent->client - game.clients]);
    argc = sscanf(command, "%31s %31s %31s", words[0], words[1], words[2]);
    if (argc <= 0) return;
    FOR_LOOP(i, (uint32_t)argc) argv[i] = words[i];
    G_ClientCommand(ent, (uint32_t)argc, argv);
}

void UI_ShowGameMenuSave(edict_t *ent) {
    MenuWriteSavePanel(ent, MENU_SAVE_PANEL_SAVE);
}

/* False when the authored in-game Load panel cannot be written. */
bool UI_ShowGameMenuLoad(edict_t *ent) {
    return MenuWriteSavePanel(ent, MENU_SAVE_PANEL_LOAD);
}

void UI_ShowGameMenuOptionsGameplay(edict_t *ent) {
    MenuWriteOptions(ent, MENU_OPTIONS_GAMEPLAY, 0);
}

/* The Options dialog's commands (player/g_commands.c): "wc3_menu_options" shows the list, "wc3_menu_options_<page>" the
 * page of options_pages[] with that command, and "wc3_menu_options_video hdr" the one the Video page's Calibrate opens. */
void UI_GameMenuOptionsCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    size_t const skip = sizeof(MENU_OPTIONS_COMMAND "_") - 1;
    cstring_t const page = strlen(argv[0]) > skip ? argv[0] + skip : "";
    menuOptionsPanel_t panel = MENU_OPTIONS_CATEGORIES;
    FOR_LOOP(i, OPTP_COUNT) if (!strcmp(page, options_pages[i].command)) panel = MENU_OPTIONS_GAMEPLAY + i;
    if (panel == MENU_OPTIONS_VIDEO && argc == 2 && !strcmp(argv[1], "hdr")) panel = MENU_OPTIONS_HDR;
    MenuWriteOptions(ent, panel, argc == 3 && !strcmp(argv[1], "sheet") ? (uint32_t)MAX(atoi(argv[2]) - 1, 0) : 0);
}

/* MENU_CHEATS_COMMAND. A multiplayer game has no cheats, and a mission that is over nothing to use them on: whatever menu
 * was open stays there. */
void UI_GameMenuCheatsCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    uint32_t const sheet = argc > 1 ? (uint32_t)MAX(atoi(argv[1]), 0) : 1;
    if (!ent || !ent->client || !G_IsSinglePlayer() || MenuReturnLocked(ent)) return;
    if (argc > 2) G_MenuCheat(ent, argv[2], argc > 3 ? argv[3] : "");
    if (sheet) MenuWriteOptions(ent, MENU_OPTIONS_CHEATS, sheet - 1);
}

#ifdef BZ_TESTS
#include "shared/test.h"
TEST(wc3_menu, save_default_uses_map_basename_without_extension) {
    struct tm date = { .tm_year = 126, .tm_mon = 8, .tm_mday = 20,
                       .tm_hour = 21, .tm_min = 30, .tm_sec = 30 };
    char name[CMDARG_LEN];
    MenuFormatSaveName(name, sizeof(name), "Maps\\Campaign\\NightElf04.w3x", &date);
    T_STREQ(name, "NightElf04_2026-09-20_21-30-30");
    MenuFormatSaveName(name, sizeof(name), "Maps/Campaign/Human02.w3m", &date);
    T_STREQ(name, "Human02_2026-09-20_21-30-30");
    MenuFormatSaveName(name, sizeof(name), "", &date);
    T_STREQ(name, "2026-09-20_21-30-30");
}

TEST(wc3_menu, save_names_with_spaces_are_valid) {
    T_ASSERT(UI_FileNameSafe("Night Elf 04 custom save"));
    T_ASSERT(UI_FileNameSafe("NightElf04_2026-09-20_21-30-30"));
    T_ASSERT(!UI_FileNameSafe("../outside"));
}

TEST(wc3_menu, options_page_switcher_reveals_gameplay_panel_only_for_gameplay) {
    FRAMEDEF opts = {0}, bottom = {0}, gameplay = {0}, video = {0}, sound = {0}, network = {0};
    EscMenuOptionsPanel_t panel = {
        .OptionsPanel = &opts, .BottomButtonPanel = &bottom, .GameplayPanel = &gameplay,
        .VideoPanel = &video, .SoundPanel = &sound, .NetworkPanel = &network,
    };
    UI_SetGameMenuOptionsPage(&panel, MENU_OPTIONS_GAMEPLAY);
    T_ASSERT(opts.hidden && !bottom.hidden && !gameplay.hidden && video.hidden && sound.hidden && network.hidden);
    UI_SetGameMenuOptionsPage(&panel, MENU_OPTIONS_VIDEO);
    T_ASSERT(opts.hidden && !bottom.hidden && gameplay.hidden && !video.hidden && sound.hidden && network.hidden);
    UI_SetGameMenuOptionsPage(&panel, MENU_OPTIONS_CATEGORIES);
    T_ASSERT(!opts.hidden && bottom.hidden && gameplay.hidden && video.hidden && sound.hidden && network.hidden);
}
#endif
