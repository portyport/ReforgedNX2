/*
 * g_pause.c - Pause Game in a multiplayer game's menu (issue #554, docs/games/warcraft-3/pause-and-modal-ui.md).
 *
 * As 1.29.2 measured on LAN: a player pauses up to three times ("<2 timeouts remaining>", then 1, then 0) and then
 * finds Pause Game disabled; a referee pauses with no count and only a referee resumes that pause; an observer does
 * neither. Any other player resumes any player's pause, even one with no timeouts left. While a pause holds, every
 * world is dimmed under the HUD, no order and no selection takes, and chat and the menus still work. level.pause holds
 * it and G_RefreshPauseState turns it into the server's pause; a single-player game pauses with its open menu instead.
 */

#include "g_local.h"
#include "player/ally_plans.h"
#include "script/wait_clock.h"
#include "common/game_options.h"
#include "common/player_colors.h"

#define WC3_PAUSE_TIMEOUTS 3 // pauses; each player's in a multiplayer game, 1.29.2's <2, <1, <0 timeouts remaining>

/* What orders or selects. A paused game refuses these (1.29.2 took no click into the world while paused), and so does
 * a script that holds the player's control. */
static cstring_t const play_commands[] = {
    "autocast",
    "button",
    "cancel",
    "canceltrain",
    "cargounload",
    "cyclesubgroup",
    "cyclesubgroupback",
    "dropitem",
    "focus",
    "gamepadarmy",
    "gamepadbase",
    "gamepadrally",
    "herobutton",
    "herokey",
    "idleworker",
    "inventory",
    "itemdrag",
    "orderqueuerelease",
    "point",
    "repeatlastspell",
    "research",
    "select",
    "smart",
    "smartpoint",
    "talent",
    "upgrade",
    NULL
};

/* A referee: an observer of a lobby whose Observers popup said Referees. */
bool G_PauseReferee(gameClient_t const *client) {
    return client->ps.stats[PLAYERSTATE_OBSERVER] && (level.setup.map_flags & WC3_MAP_REFEREES);
}

/* The name in the colour `viewer` sees its player in (G_ViewedTeamColor; its player colour without a viewer), as
 * 1.29.2 drew it in chat and in the pause lines; an observer's stays plain.
 * TODO: the colour is the default (Classic) palette's, so a player on r_player_colors Reforged sees 1.29.2's shade of
 * it. */
void G_PlayerColorName(gameClient_t const *client, gameClient_t const *viewer, char out[G_COLOR_NAME_LEN]) { G_PlayerColorNameAs(client, viewer, NULL, out); }

/* The same in the player's colour, with `as` for the name when given: the person at one machine of a shared seat
 * (G_ClientViewName), who plays the player but is not its name. */
void G_PlayerColorNameAs(gameClient_t const *client, gameClient_t const *viewer, cstring_t as, char out[G_COLOR_NAME_LEN]) {
    cstring_t const name = as && *as ? as : client->ps.name && *client->ps.name ? client->ps.name : "Player";
    uint32_t const color = viewer ? G_ViewedTeamColor(viewer, client->ps.number, client->ps.color) : client->ps.color;
    if (client->ps.stats[PLAYERSTATE_OBSERVER])
        snprintf(out, G_COLOR_NAME_LEN, "%s", name);
    else
        snprintf(out, G_COLOR_NAME_LEN, "|cff%06x%s|r", WC3_PlayerColorRGB(WC3_PLAYER_COLORS_DEFAULT, color), name);
}

/* Whether `client` may press the menu's Pause Game, or its Resume Game while a pause holds. */
bool G_PauseAllowed(gameClient_t const *client) {
    bool const referee = G_PauseReferee(client);
    if (G_IsSinglePlayer() || client->ps.number >= MAX_PLAYERS || (client->ps.stats[PLAYERSTATE_OBSERVER] && !referee))
        return false;
    if (level.pause.by) return referee || !level.pause.referee;
    return referee || level.pause.used[client->ps.number] < WC3_PAUSE_TIMEOUTS;
}

static bool G_PlayCommand(cstring_t command) {
    for (cstring_t const *name = play_commands; *name; name++) if (!strcmp(*name, command)) return true;
    return false;
}

/* Escape, as `cancel` or the command card's CmdCancel: it skips a cutscene whatever else the script holds back. */
static bool G_EscapeCommand(uint32_t argc, cstring_t const argv[]) {
    return !strcmp(argv[0], "cancel") || (argc > 1 && !strcmp(argv[0], "button") && !strcmp(argv[1], "CmdCancel"));
}

/* True when a player's pause or a script's PauseGame holds and the command would order or select (G_ClientCommand
 * drops it). Under PauseGame 1.29.2 took no right click, no Hold, no F1, no box and no item key, also not once the game
 * went on, but Escape's event came at once (input-pause-orders.j, #2994). Ours kept them and played them at the end. */
bool G_PauseRefuses(edict_t const *ent, uint32_t argc, cstring_t const argv[]) {
    if (!ent || !ent->client || !argc || !argv || !argv[0]) return false;
    if (!level.pause.by && (!level.script_paused || G_EscapeCommand(argc, argv))) return false;
    return G_PlayCommand(argv[0]);
}

/* True when the script holds the player's control, or its interface is hidden, and the command would play: 1.29.2 took
 * no key of a player then, so no order, no selection, no item and no camera jump (input-no-control.j, #2961). Escape
 * passes (G_EscapeCommand). */
bool G_ControlRefuses(edict_t const *ent, uint32_t argc, cstring_t const argv[]) {
    static cstring_t const camera[] = { "quickcamera", "+portraitcamera" };
    gameClient_t const *client = ent ? ent->client : NULL;
    if (!client || !argc || !argv || !argv[0]) return false;
    if (!client->no_control && client->ps.client_ui_state != CLIENT_UI_CINEMATIC) return false;
    if (G_EscapeCommand(argc, argv)) return false;
    FOR_LOOP(i, sizeof(camera) / sizeof(*camera)) if (!strcmp(camera[i], argv[0])) return true;
    return G_PlayCommand(argv[0]);
}

/* GlobalStrings' line with the player's coloured name (and the timeouts left), to every player. The name keeps its
 * player colour for every viewer: whether Ally Color Mode recoloured it in 1.29.2 is not measured. */
static void G_PauseAnnounce(gameClient_t const *client, cstring_t key, uint32_t left) {
    char name[G_COLOR_NAME_LEN], line[256];
    G_PlayerColorName(client, NULL, name);
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    snprintf(line, sizeof(line), UI_GetString(key), name, left);
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (other->connected) UI_ShowText(G_GetPlayerEntityByNumber(other->ps.number), &MAKE(vec2_t, 0, 0), line, UI_MessageDuration(line));
    }
}

/* Starts or ends the pause: the server's pause, every world's dim and every open main menu's Pause/Resume button. */
static void G_PauseSet(gameClient_t const *by) {
    level.pause.by = by ? (uint8_t)(by->ps.number + 1) : 0;
    level.pause.referee = by && G_PauseReferee(by);
    if (!by) level.pause.waiting = 0; /* Resume Game ends the wait, leaving the server's slots intact. */
    G_EndSaveSplash(); /* no frame runs while paused to take the box down; the pause's dim replaces the save's */
    FOR_LOOP(i, game.max_clients) game.clients[i].ps.cinefade = by ? WC3_PAUSE_DIM : 0.0f;
    G_RefreshPauseState();
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (other->connected && (level.pause.menu_main & (1u << i)))
            UI_RefreshMainMenu(G_GetPlayerEntityByNumber(other->ps.number));
    }
}

/* Only a hold started here may end on return or expiry. A player's or referee's own pause stays theirs.
 * The server measures the slot timeout in real time even when the simulation is stopped. */
bool G_RejoinPause(gameClient_t const *client, playerConnection_t state) {
    uint32_t const bit = 1u << client->ps.number;
    if (state != PLAYER_CONNECTION_LOST) {
        if (!(level.pause.waiting & bit)) return false;
        level.pause.waiting &= ~bit;
        if (!level.pause.waiting) G_PauseSet(NULL);
        return false;
    }
    if (client->jass.removed || client->ps.stats[PLAYERSTATE_OBSERVER] || G_IsSinglePlayer() ||
        (level.pause.by && !level.pause.waiting) || !atoi(gi.CvarString("sv_rejoin_pause", "0"))) return false;
    level.pause.waiting |= bit;
    if (!level.pause.by) G_PauseSet(client);
    return true;
}

/* menu_pause_game: the Pause Game button. A click that lost a race (another player paused first, the timeouts ran
 * out) does nothing. */
void G_PauseGame(edict_t *ent) {
    gameClient_t *client = ent ? ent->client : NULL;
    if (!client || level.pause.by || !G_PauseAllowed(client)) return;
    if (G_PauseReferee(client)) {
        G_PauseAnnounce(client, "PAUSE_GAME_NOTIFY_NO_TIMEOUT", 0);
    } else {
        level.pause.used[client->ps.number]++;
        G_PauseAnnounce(client, "PAUSE_GAME_NOTIFY", WC3_PAUSE_TIMEOUTS - level.pause.used[client->ps.number]);
    }
    G_PauseSet(client);
}

/* menu_resume_game: the Resume Game button, which any player may press unless a referee holds the pause. */
void G_ResumeGame(edict_t *ent) {
    gameClient_t *client = ent ? ent->client : NULL;
    if (!client || !level.pause.by || !G_PauseAllowed(client)) return;
    G_PauseAnnounce(client, "RESUME_GAME_NOTIFY", 0);
    G_PauseSet(NULL);
}

/* A paused game runs no frame, and the frame writes each player's messages (G_RunFrame), so a line given while a
 * player pause holds, the pause line or chat, is written after the command that gave it: 1.29.2 showed both while
 * paused. */
static void PauseWriteMessages(void) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        edict_t *ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (!client->connected || !client->presentation_dirty || !ent) continue;
        UI_WriteDialoguePresentation(ent);
        client->presentation_dirty = false;
    }
}
void G_PauseFlushMessages(void) { if (level.pause.by) PauseWriteMessages(); }

/* The server's call every FRAMETIME of real time while paused (game_export PausedFrame). 1.29.2 times its text
 * messages out on real time whatever paused the game: PauseGame, a script dialog, the F10 menu (#809). They used to
 * stay up for the whole pause, since the game ran nothing then. */
void G_PausedFrame(uint32_t msec) {
    FOR_LOOP(i, game.max_clients)
        if (UI_AgeTextMessages(game.clients + i, msec)) game.clients[i].presentation_dirty = true;
    PauseWriteMessages();
    G_UpdateTimerDialogs();
    G_RunAllyPlans(true);
    G_PausedScriptTurns(msec);
}

/* The game menu was written for `ent`: on its main panel (where Pause Game is) or on another one. A menu the player
 * closed keeps its bit, which costs only a refresh the client drops (UI_WINDOW_REFRESH). */
void G_PauseMenuShown(edict_t const *ent, bool main) {
    uint32_t const bit = ent && ent->client ? 1u << (uint32_t)(ent->client - game.clients) : 0;
    level.pause.menu_main = main ? level.pause.menu_main | bit : level.pause.menu_main & ~bit;
}
