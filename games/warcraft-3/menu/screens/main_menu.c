/*
 * ui/screens/main_menu.c — Main menu screen controller.
 *
 * This screen displays the main menu with buttons for:
 * - Realm Select (Battle.net)
 * - Single Player
 * - Battle.net
 * - Local Area Network
 * - Options
 * - Quenching Mod
 * - Credits
 * - Exit
 *
 * The screen loads MainMenu.fdf frame definitions and sends menu commands
 * to the console command buffer for navigation. The game's own updates are
 * offered in the launcher before it (client/cl_launcher.c, docs/updates.md).
 */

#include "../menu_local.h"
#include "../menu_dialog.h"
#include "../menu_look.h"
#include "../menu_screen.h"
#include "../generated/main_menu.h"
#include "common/edition.h"
#include "common/languages.h"

/* Generated FDF frame references */
static cstring_t const main_lft[] = {
    "WarCraftIIILogo",
    "RealmSelect",
    NULL,
};

static MainMenu_t main_menu;
/* DialogWar3.fdf's frame exists once: the quit question and the disconnect message take turns in it. */
static uiDialogWar3_t main_dialog;

/* State */
static frameDef_t *edition_button;
static frameDef_t *expansion_button;
static frameDef_t *version_text;
static frameDef_t *quenching_button;

static bool MainMenu_LoadScreen(void) {
    return MainMenu_Load(&main_menu);
}

static void MainMenu_InitQuitDialog(void) {
    uiDialogWar3Init_t init = {
        .modal_name = "MainMenuQuitModal",
        .template_name = "DialogWar3",
    };

    UI_DialogWar3Init(&main_dialog, main_menu.MainMenuFrame, &init);
}

static void MainMenu_ShowQuitDialog(void) {
    uiDialogWar3Config_t config = {
        .message = "Do you want to Quit?",
        .icon = UI_DIALOG_WAR3_ICON_QUESTION,
        .buttons = UI_DIALOG_WAR3_BUTTONS_YES_NO,
        .no_command = "menu_main",
        .yes_command = "quit",
    };

    UI_DialogWar3Show(&main_dialog, &config);
}

/* Retail prints its build number in the bottom-right corner of the 4:3 menu. No FDF defines that text (MainMenu.fdf
 * and its templates have no such frame; the game draws it itself), so it is built here from the white
 * StandardTitleTextTemplate of StandardTemplates.fdf and carries Open Work Work's own version. It hangs on
 * MainMenuFrame, so it follows the right edge and leaves with the right-hand glue panel. In the retail 1.29.2
 * captures (1024x768 and 2560x1440) the digits end 0.014 left of the box's right edge with their baseline 0.003 above
 * its bottom; the offsets below put our glyphs' ink there once the font's side bearing and descent are taken off. */
static void MainMenu_InitVersionText(void) {
    if (!(version_text = UI_Spawn(FT_TEXT, main_menu.MainMenuFrame))) return;
    UI_InheritFrom(version_text, "StandardTitleTextTemplate");
    strlcpy(version_text->Name, "OpenWorkWorkVersionText", sizeof(version_text->Name));
    version_text->Font.Justification.Horizontal = FONT_JUSTIFYRIGHT;
    version_text->Font.Justification.Vertical = FONT_JUSTIFYBOTTOM;
    UI_SetSize(version_text, 0.2f, 0.02f);
    UI_SetPoint(version_text, FRAMEPOINT_BOTTOMRIGHT, main_menu.MainMenuFrame, FRAMEPOINT_BOTTOMRIGHT, -0.01f, -0.0007f);
    UI_SetText(version_text, "%s", mi.version);
}

/* The Quenching Mod's settings (docs/nx/quenching.md), at the lower edge where MainMenu.fdf has its debug button, whose
 * frame this is: a button that needs no box behind it. It says what is on. A storage alone can hold the mod. */
static void MainMenu_InitQuenching(void) {
    frameDef_t *const art = UI_FindFrame("DebugButton");
    bool const storage = mi.Cvar_String && atoi(mi.Cvar_String(WC3_SINGLE_STORAGE_CVAR, "0")) != 0;
    cstring_t state = "Off";
    if (!art || !storage || !(quenching_button = UI_CloneFrameTree(art, main_menu.ControlLayer ? main_menu.ControlLayer : main_menu.MainMenuFrame))) return;
    if (atoi(mi.Cvar_String("r_quenching", "0")) && *mi.Cvar_String("fs_quenching_version", "")) {
        int const look = atoi(mi.Cvar_String("r_quenching_look", "2"));
        state = look == 1 ? "Versus" : look == 3 ? "RPG" : "Standard";
    }
    strlcpy(quenching_button->Name, "QuenchingButton", sizeof(quenching_button->Name));
    quenching_button->Control.ShortcutKey[0] = '\0';
    quenching_button->AnyPointsSet = false;
    UI_SetHidden(quenching_button, false);
    UI_SetSize(quenching_button, 0.24f, quenching_button->Height);
    UI_SetPoint(quenching_button, FRAMEPOINT_BOTTOMLEFT, main_menu.MainMenuFrame, FRAMEPOINT_BOTTOMLEFT, 0.03f, 0.03f);
    frameDef_t *const text = quenching_button->TextStorage[0] ? UI_FindChildFrame(quenching_button, quenching_button->TextStorage) : NULL;
    if (text) UI_SetText(text, "Quenching Mod: %s", state);
    UI_SetOnClick(quenching_button, "menu_quenching");
    if (!main_menu.CreditsButton) return;
    strlcpy(quenching_button->Control.TabFocusNext, main_menu.CreditsButton->Control.TabFocusNext, sizeof(quenching_button->Control.TabFocusNext));
    strlcpy(main_menu.CreditsButton->Control.TabFocusNext, quenching_button->Name, sizeof(main_menu.CreditsButton->Control.TabFocusNext));
}

/* The 3.0 FDF has South Korea's age rating in the corner, which only Korean shows. */
static void MainMenu_InitRating(void) {
    frameDef_t *const rating = UI_FindChildFrame(main_menu.MainMenuFrame, "RatingsLogo");
    int const language = mi.Cvar_String ? atoi(mi.Cvar_String("cl_text_language", "0")) : 0;
    cstring_t const installed = mi.Cvar_String ? mi.Cvar_String("fs_text_languages", "") : "";
    bool const korean = language > 0 && language <= BZ_LANGUAGE_COUNT ? !strcmp(bz_languages[language - 1].code, "kokr")
                                                                     : installed && !strncmp(installed, "kokr", 4);
    if (rating) UI_SetHidden(rating, !korean);
}

/* Without the edition button its place beside Single Player goes to that button, as wide as the ones below. */
static void MainMenu_HideEditionButton(void) {
    UI_SetHidden(edition_button, true);
    if (!main_menu.SinglePlayerButton || !main_menu.SinglePlayerBackdrop || !main_menu.LocalAreaNetworkButton) return;
    UI_SetSize(main_menu.SinglePlayerButton, main_menu.LocalAreaNetworkButton->Width, main_menu.SinglePlayerButton->Height);
    UI_SetPoint(main_menu.SinglePlayerButton, FRAMEPOINT_TOPRIGHT, main_menu.SinglePlayerBackdrop, FRAMEPOINT_TOPRIGHT,
                -0.012f, -0.0165f);
}

static void MainMenu_InitFrames(void) {
    if (!main_menu.MainMenuFrame) {
        mi.Printf("ERROR: MainMenuFrame not found\n");
        return;
    }

    if (main_menu.RealmSelect) {
        UI_SetHidden(main_menu.RealmSelect, true);
    }
    if (main_menu.ControlLayer) {
        UI_SetHidden(main_menu.ControlLayer, false);
    }
    UI_PlaceMenuLogo(main_menu.WarCraftIIILogo, main_menu.MainMenuFrame, FRAMEPOINT_TOPLEFT, 0.13f, -0.08f);
    MainMenu_InitRating();

    UI_SetOnClick(main_menu.RealmButton, "menu_realm_select");
    UI_SetOnClick(main_menu.SinglePlayerButton, "menu_game");
    UI_SetOnClick(main_menu.BattleNetButton, "menu_online");
    UI_SetOnClick(main_menu.LocalAreaNetworkButton, "menu_multiplayer");
    UI_SetOnClick(main_menu.OptionsButton, "menu_options");
    UI_SetOnClick(main_menu.CreditsButton, "menu_credits");
    UI_SetOnClick(main_menu.ExitButton, "menu_quit");
    /* EditionButton exists in Blizzard's native MainMenu FDF but is optional
     * for reduced/test FDFs, so bind it without making generated-load success
     * depend on the frame being present. */
    edition_button = UI_FindChildFrame(main_menu.MainMenuFrame, "EditionButton");
    if (edition_button) UI_SetOnClick(edition_button, "menu_edition");

    /* A single storage holds both editions and each mission or skirmish picks its own (common/edition.h). */
    bool const both_editions = mi.Cvar_String && atoi(mi.Cvar_String(WC3_SINGLE_STORAGE_CVAR, "0")) != 0;
    if (edition_button && both_editions) MainMenu_HideEditionButton();

    /* Some Reign of Chaos data sets omit Blizzard's EditionButton even when
     * the Frozen Throne assets are installed. Reuse the adjacent RealmButton
     * art as an edition switch in that case. */
    if (!edition_button && !both_editions && main_menu.SinglePlayerBackdrop && main_menu.SinglePlayerButton &&
        main_menu.RealmButton && mi.FS_IsArchiveMounted) {
        bool const expansion_available = mi.FS_IsArchiveMounted("War3x.mpq");
        if (expansion_available) {
            expansion_button = UI_CloneFrameTree(main_menu.RealmButton, main_menu.SinglePlayerBackdrop);
            if (expansion_button) {
                strlcpy(expansion_button->Name, "OpenWorkWorkExpansionButton", sizeof(expansion_button->Name));
                UI_SetOnClick(expansion_button, "menu_edition");
                UI_SetPoint(expansion_button, FRAMEPOINT_TOPRIGHT,
                            main_menu.SinglePlayerBackdrop, FRAMEPOINT_TOPRIGHT, -0.012f, -0.0165f);
                UI_SetSize(main_menu.SinglePlayerButton, 0.149f, main_menu.SinglePlayerButton->Height);
                UI_SetPoint(main_menu.SinglePlayerButton, FRAMEPOINT_TOPRIGHT,
                            expansion_button, FRAMEPOINT_TOPLEFT, 0.001f, 0.0f);
            } else {
                fprintf(stderr, "MainMenu: could not clone RealmButton for expansion switch\n");
            }
        }
    }
    MainMenu_InitVersionText();
    MainMenu_InitQuenching();
    MainMenu_InitQuitDialog();

    /* Realm select buttons */
    if (main_menu.RealmSelect) {
        UI_SetOnClick(main_menu.RealmSelectOKButton, "menu_main");
        UI_SetOnClick(main_menu.RealmSelectCancelButton, "menu_main");
    }
}

static void MainMenu_Init(void) {
    mi.Printf("MainMenu_Init\n");
    edition_button = NULL;
    expansion_button = NULL;
    version_text = NULL;
    quenching_button = NULL;
    MainMenu_InitFrames();
    MainMenu_ShowMainPanel();
}

static void MainMenu_Shutdown(void) {
    if (expansion_button) UI_FreeFrameTree(expansion_button);
    if (version_text) UI_FreeFrameTree(version_text);
    if (quenching_button) {
        if (main_menu.CreditsButton) strlcpy(main_menu.CreditsButton->Control.TabFocusNext, quenching_button->Control.TabFocusNext,
                                             sizeof(main_menu.CreditsButton->Control.TabFocusNext));
        UI_FreeFrameTree(quenching_button);
    }
    quenching_button = NULL;
    expansion_button = NULL;
    version_text = NULL;
    edition_button = NULL;
}

static void MainMenu_ApplyEdition(bool expansion) {
    handle_t data = NULL;
    int size;

    mi.Cvar_Set("fs_expansion", expansion ? "1" : "0");
    if (!expansion) return;

    size = mi.FS_ReadFile("UI\\CampaignStrings_exp.txt", &data);
    if (data) mi.FS_FreeFile(data);
    if (size > 0) return;

    mi.Cvar_Set("fs_expansion", "0");
    mi.Printf("The Frozen Throne data is unavailable.\n");
}

/* Restart only after both authored Death layers have reached their final pose. */
static void MainMenu_FinishEditionSwitch(void) {
    cstring_t expansion = mi.Cvar_String("fs_expansion", "0");

    MainMenu_ApplyEdition(!(expansion && atoi(expansion) != 0));
    mi.Cmd_ExecuteText("menu_restart\n");
}

static void MainMenu_Draw(void) {
    frameDef_t const *roots[2];
    uint32_t num_roots = 0;


    if (main_menu.MainMenuFrame) {
        roots[num_roots++] = main_menu.MainMenuFrame;
    }
    if (UI_DialogWar3Visible(&main_dialog)) {
        roots[num_roots++] = main_dialog.modal;
    }
    if (num_roots > 0) {
        UI_DrawFrames(roots, num_roots);
    }
}

static void MainMenu_KeyEvent(int key, bool down) {
    /* Handle key presses */
    (void)key;
    (void)down;
}

static void MainMenu_BeginEditionSwitch(void) {
    if (!main_menu.MainMenuFrame) return;
    UI_DialogWar3Hide(&main_dialog);
    M_TransitionToAction(MainMenu_FinishEditionSwitch);
}

void MainMenu_ShowMainPanel(void) {
    UI_DialogWar3Hide(&main_dialog);
    if (main_menu.MainMenuFrame) {
        UI_SetHidden(main_menu.MainMenuFrame, false);
    }
    if (main_menu.RealmSelect) {
        UI_SetHidden(main_menu.RealmSelect, true);
    }
    if (main_menu.ControlLayer) {
        UI_SetHidden(main_menu.ControlLayer, false);
    }
    if (main_menu.WarCraftIIILogo) {
        UI_SetHidden(main_menu.WarCraftIIILogo, false);
    }
}

void MainMenu_ShowRealmSelect(void) {
    UI_DialogWar3Hide(&main_dialog);
    if (main_menu.RealmSelect) {
        UI_SetHidden(main_menu.RealmSelect, false);
    }
    if (main_menu.ControlLayer) {
        UI_SetHidden(main_menu.ControlLayer, true);
    }
    if (main_menu.WarCraftIIILogo) {
        UI_SetHidden(main_menu.WarCraftIIILogo, true);
    }
}

void MainMenu_ShowQuitConfirm(void) {
    MainMenu_ShowQuitDialog();
}

/* A host that refused a rejoin says why (client "cl_reject_reason"); the box shows that once instead. A lost
 * connection to a game this player can still rejoin (client "cl_rejoin_game") offers Rejoin beside Cancel, beyond
 * retail, so getting back in is one press instead of a trip to the game list (#1237; game-design
 * menus-and-screens.md "respect the player's time", guidance-and-feedback.md: the label says what the press does). */
void MainMenu_ShowDisconnected(void) {
    char reason[256];
    uiDialogWar3Config_t config = {
        .message = "You were disconnected from the game.",
        .icon = UI_DIALOG_WAR3_ICON_MESSAGE,
        .buttons = UI_DIALOG_WAR3_BUTTONS_OK,
        .ok_command = "menu_main",
    };

    snprintf(reason, sizeof(reason), "%s", mi.Cvar_String("cl_reject_reason", ""));
    if (reason[0]) {
        config.message = reason;
        mi.Cvar_Set("cl_reject_reason", "");
    } else if (mi.Cvar_String("cl_rejoin_game", "")[0]) {
        config = (uiDialogWar3Config_t){ .icon = UI_DIALOG_WAR3_ICON_QUESTION, .buttons = UI_DIALOG_WAR3_BUTTONS_YES_NO,
            .message = "You were disconnected from the game. Rejoin takes your slot back while the host still holds it.",
            .yes_command = "menu_rejoin", .yes_text = "Rejoin", .no_command = "menu_main", .no_text = "Cancel" };
    }

    if (main_menu.RealmSelect) {
        UI_SetHidden(main_menu.RealmSelect, true);
    }
    if (main_menu.ControlLayer) {
        UI_SetHidden(main_menu.ControlLayer, false);
    }
    if (main_menu.WarCraftIIILogo) {
        UI_SetHidden(main_menu.WarCraftIIILogo, false);
    }
    UI_DialogWar3Show(&main_dialog, &config);
}

/* Rejoin on the disconnect notice: the client connects ("rejoin") and the box says so until the game's loading screen
 * takes over; Cancel ends the attempt. A failed rejoin brings the notice back with why (menu_disconnected). */
static void MainMenu_Rejoin(void) {
    if (UI_GetCurrentScreen() != &mainMenuScreen) return; /* the notice's own button; its box lives on this screen */
    mi.Cmd_ExecuteText("rejoin\n");
    UI_DialogWar3Show(&main_dialog, &(uiDialogWar3Config_t){ .message = "Rejoining the game...",
        .icon = UI_DIALOG_WAR3_ICON_MESSAGE, .buttons = UI_DIALOG_WAR3_BUTTONS_OK, .ok_command = "disconnect\nmenu_main",
        .ok_text = "Cancel" });
}

/* The screen's commands, registered once per process by UI_RegisterMenuCommands. */
void MainMenu_RegisterCommands(void) {
    mi.Cmd_AddCommand("menu_edition", MainMenu_BeginEditionSwitch);
    mi.Cmd_AddCommand("menu_rejoin", MainMenu_Rejoin);
}

uiScreen_t mainMenuScreen = {
    .name = "main",
    .left = main_lft,
    .glue = { .panel = UI_GLUE_MAIN_MENU },
    .load = MainMenu_LoadScreen,
    .init = MainMenu_Init,
    .shutdown = MainMenu_Shutdown,
    .draw = MainMenu_Draw,
    .key_event = MainMenu_KeyEvent,
};
