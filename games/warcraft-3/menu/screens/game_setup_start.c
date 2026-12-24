/* game_setup_start.c — why a network lobby's Start is refused, and the box that says so (issue #556).
 *
 * Measured in 1.29.2's LAN lobby (2026-12-13): the host alone gets GlobalStrings' NEED_MORE_THAN_ONE, an observing
 * host with one computer NEED_AT_LEAST_TWO, a host and a computer on one team NEED_MORE_TEAMS, each in a red-icon box
 * with OK, and the lobby stays as it was. A single-player Custom Game starts alone, so game_setup.c asks only for a
 * LAN or Internet lobby. */
#include <string.h>

#include "../menu_local.h"
#include "../menu_screen.h"
#include "../menu_dialog.h"

static uiDialogWar3_t game_setup_start_box;

/* The GlobalStrings key of the refusal, or NULL to start. A row counts when a player or a computer holds it; one
 * that watches (LOBBY_TEAM_OBSERVER) plays no team. `free_teams`: the players picked their teams, so all of them on
 * one is refused. TODO: under a map's forces the map seats the teams; whether 1.29.2 refuses a game whose players
 * all sit in one force is not measured (WarChasers and Azure Tower Defense hold a computer force each), so it starts. */
cstring_t GameSetup_StartRefusal(lobbyStartRow_t const *rows, uint32_t count, bool free_teams) {
    uint32_t taken = 0, playing = 0, team = LOBBY_TEAM_OBSERVER;
    bool teams = false;

    FOR_LOOP(i, count) {
        if (!rows[i].taken) continue;
        taken++;
        if (rows[i].team == LOBBY_TEAM_OBSERVER) continue;
        /* A Share Units row (co-op campaign, #558) is a second human on the row's player: a mission's lobby may hold
         * only those two, its computers being the script's. It plays, but on no team of its own. */
        if (rows[i].team == LOBBY_TEAM_SHARED) {
            playing++;
            continue;
        }
        teams |= playing++ && rows[i].team != team;
        team = rows[i].team;
    }
    return taken < 2 ? "NEED_MORE_THAN_ONE" : playing < 2 ? "NEED_AT_LEAST_TWO" :
           free_teams && !teams ? "NEED_MORE_TEAMS" : NULL;
}

/* The box over the lobby; its OK (menu_game_setup_start_ok) only closes it. */
void GameSetup_RefuseStart(frameDef_t *root, cstring_t key) {
    uiDialogWar3Init_t const init = { .modal_name = "GameSetupStartModal", .template_name = "DialogWar3" };
    uiDialogWar3Config_t const config = { .message = UI_GetString(key), .icon = UI_DIALOG_WAR3_ICON_ERROR,
                                          .buttons = UI_DIALOG_WAR3_BUTTONS_OK, .ok_command = "menu_game_setup_start_ok" };

    if (UI_DialogWar3Init(&game_setup_start_box, root, &init)) UI_DialogWar3Show(&game_setup_start_box, &config);
}

/* The box, forgotten when a game cleared every frame (M_Shutdown): its old pointers then name other frames. */
static uiDialogWar3_t *GameSetup_StartBoxFrames(void) {
    if (game_setup_start_box.modal != UI_FindFrame("GameSetupStartModal"))
        memset(&game_setup_start_box, 0, sizeof(game_setup_start_box));
    return &game_setup_start_box;
}

void GameSetup_StartOk_f(void) { UI_DialogWar3Hide(GameSetup_StartBoxFrames()); }

/* The box's modal while it shows, for the lobby's draw (a screen draws only the roots it names), else NULL. */
frameDef_t const *GameSetup_StartBox(void) {
    uiDialogWar3_t const *box = GameSetup_StartBoxFrames();
    return UI_DialogWar3Visible(box) ? box->modal : NULL;
}
