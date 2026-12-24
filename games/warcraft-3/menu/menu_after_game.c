/* menu_after_game.c — where a game's end returns (issue #844). 1.29.2's score screen OK goes back to the screen the
 * game was made on, measured: a single-player custom game's Custom Game screen, a LAN game's Local Area Network screen.
 * The game module asks for menu_game_ended (g_main.c) for every game that is not a campaign's, and only the menu
 * knows where that game was made: it remembers the lobby as the map load suspends the menu (M_Shutdown), or as a
 * custom game's Start clears the lobby before it. A game made anywhere else returns to the main menu. */
#include <string.h>

#include "menu_local.h"
#include "menu_screen.h"

/* The screen the game in play was made on, shown once by menu_game_ended; NULL: the main menu. Outside ui_state,
 * which M_Init clears: it is kept from the map load that suspends the menu to the return that resumes it. */
static void (*menu_after_game)(void);

/* The lobby's own screen: an Internet room's list by the same rule as the LAN screen (not measured). */
void M_RememberAfterGame(bool lobby) {
    menu_after_game = !lobby ? NULL : GameSetup_IsSkirmish() ? M_ShowSinglePlayerSkirmishMenu :
                      !strcmp(mi.Cvar_String("online_mode", "0"), "1") ? M_ShowOnlineBrowserMenu : M_ShowLanBrowserMenu;
}

void M_GameEnded_f(void) {
    void (*show)(void) = menu_after_game ? menu_after_game : M_ShowMainMenu;
    menu_after_game = NULL;
    show();
}
