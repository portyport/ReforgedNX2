/*
 * sv_lobby_load.c - a LAN lobby made from a multiplayer save (docs/games/warcraft-3/multiplayer-save-load.md). The
 * host's screen opens the lobby on the save's map, names the save with "lobby_load <name>" and authors the saved
 * rows, every one fixed; the countdown's last step then runs "mpload <name>" in place of "map"
 * (SV_LobbyCountdownFrame, SV_LoadMultiplayerGame), and a saved player whose row nobody took leaves the game at its
 * first frame. The rows go to the guests as any lobby's: the save itself stays on the host.
 */

#include "server.h"

/* A multiplayer save's lobby (the LAN load screen and the lobby made from it): a basename in its folder. */
bool SV_ReadMultiplayerSave(cstring_t name, saveLobby_t *out) {
    PATHSTR path;
    FS_MultiplayerSavePath(name, path, sizeof(path));
    if (!ge) SV_InitGameProgs();
    if (!path[0] || !ge || !ge->GetSaveLobby(path, out)) {
        fprintf(stderr, "load: multiplayer save %s has no readable lobby\n", name ? name : "");
        return false;
    }
    return true;
}

/* The multiplayer save this lobby loads, which must be of the lobby's map; an empty name clears it. */
bool SV_LobbyLoad(cstring_t name) {
    saveLobby_t lobby;

    if (sv.state != ss_lobby || !svs.lobby.active || svs.lobby.starting) {
        fprintf(stderr, "lobby_load: no lobby to load %s into, or it is starting\n", name);
        return false;
    }
    svs.lobby.load[0] = '\0';
    if (!*name) return true;
    if (!SV_ReadMultiplayerSave(name, &lobby)) return false;
    if (strcasecmp(lobby.map, svs.lobby.map_path)) {
        fprintf(stderr, "lobby_load: %s is a game on %s, not on the lobby's %s\n", name, lobby.map, svs.lobby.map_path);
        return false;
    }
    strlcpy(svs.lobby.load, name, sizeof(svs.lobby.load));
    fprintf(stderr, "lobby_load: the lobby loads %s\n", name);
    return true;
}

/* lobby_load [name], from the host's screen. */
void SV_LobbyLoad_f(void) { SV_LobbyLoad(Cmd_Argc() > 1 ? Cmd_Argv(1) : ""); }

/* The saved players nobody took in a lobby that loads a save: each player row still Open, a bit per player number. */
uint32_t SV_LobbyLoadGone(void) {
    uint32_t gone = 0;
    FOR_LOOP(i, svs.lobby.load[0] ? MIN(svs.lobby.slot_count, (uint32_t)MAX_PLAYERS) : 0) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];
        if (slot->visible && slot->type == LOBBY_SLOT_OPEN && slot->team != LOBBY_TEAM_OBSERVER &&
            slot->map_player < MAX_PLAYERS) gone |= 1u << slot->map_player;
    }
    return gone;
}

/* The first frame of a loaded save: each saved player nobody took has left, which the game tells everyone. */
void SV_LoadedPlayersGone(void) {
    FOR_LOOP(p, MAX_PLAYERS) if (sv.load_gone & (1u << p)) ge->PlayerConnection(p, PLAYER_CONNECTION_GONE, 0);
    sv.load_gone = 0;
}
