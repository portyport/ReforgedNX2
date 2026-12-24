/* sv_lobby_countdown.c — the start countdown of a network lobby (issue #517). Retail 1.29.2's host Start does not load
 * the map: the lobby locks, and after a step every player's chat shows "Game starting in 5", then 4, 3, 2, 1, a step
 * apart, and a step after "1" the game loads. The server runs the count, so every guest sees the same steps
 * (svs.lobby.starting and countdown go out in svc_lobby_setup) and decides what the count still allows; the setup
 * screen only draws them. docs/architecture/lobby-start-countdown.md. */
#include "server.h"

/* Start: the host's Start Game in a LAN or Internet lobby (`lobby_countdown`). Refused while a joined player still
 * lacks the map (SV_LobbyMapsReady tells them), and once a count runs: a second click does not restart it. */
bool SV_LobbyStartCountdown(void) {
    if (sv.state != ss_lobby || !svs.lobby.active || svs.lobby.starting || !SV_LobbyMapsReady()) return false;
    svs.lobby.starting = true;
    svs.lobby.countdown = 0;
    svs.lobby.countdown_next = svs.realtime + BZ_LOBBY_COUNTDOWN_STEP_MSEC;
    svs.lobby.revision++;
    SV_LobbyBroadcastSetup();
    return true;
}

void SV_LobbyCountdown_f(void) {
    if (!SV_LobbyStartCountdown()) fprintf(stderr, "lobby_countdown: no lobby to start, or it is starting already\n");
}

/* One step a BZ_LOBBY_COUNTDOWN_STEP_MSEC, from the lobby's server frame. After "1" the map command is queued, the
 * one the host's Start ran before the count: on the host it also opens the local client's loading screen
 * (Com_Map_f), and SV_Map carries every lobby client into the game. countdown_next 0 keeps it from being queued
 * twice while it waits in the command buffer. */
void SV_LobbyCountdownFrame(void) {
    char command[MAX_PATHLEN + 16];

    if (sv.state != ss_lobby || !svs.lobby.starting || !svs.lobby.countdown_next ||
        svs.realtime < svs.lobby.countdown_next) return;
    svs.lobby.countdown_next += BZ_LOBBY_COUNTDOWN_STEP_MSEC;
    if (svs.lobby.countdown == 1) {
        svs.lobby.countdown_next = 0;
        /* a lobby made from a multiplayer save loads it on the same map (sv_lobby_load.c) */
        snprintf(command, sizeof(command), "%s \"%s\"\n", svs.lobby.load[0] ? "mpload" : "map",
                 svs.lobby.load[0] ? svs.lobby.load : svs.lobby.map_path);
        Cbuf_AddText(command);
        return;
    }
    svs.lobby.countdown = svs.lobby.countdown ? svs.lobby.countdown - 1 : BZ_LOBBY_COUNTDOWN_FROM;
    svs.lobby.revision++;
    SV_LobbyBroadcastSetup();
}

/* While the count runs retail keeps every slot as it was at Start, except a race until the RACE_LOCK line: a slot
 * change is allowed then only when nothing but the race differs. */
bool SV_LobbyCountdownAllows(lobbySlot_t const *old, lobbySlot_t const *config) {
    if (!svs.lobby.starting) return true;
    if (svs.lobby.countdown && svs.lobby.countdown <= BZ_LOBBY_COUNTDOWN_RACE_LOCK) return false;
    return config->visible == old->visible && config->map_player == old->map_player && config->type == old->type &&
           config->team == old->team && config->color == old->color && config->difficulty == old->difficulty &&
           config->handicap == old->handicap; /* a slot's name follows its player or its type */
}
