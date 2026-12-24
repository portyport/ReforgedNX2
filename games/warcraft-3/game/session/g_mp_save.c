/*
 * g_mp_save.c - Save Game in a multiplayer game (issue #554, docs/games/warcraft-3/multiplayer-save-load.md).
 *
 * As 1.29.2 measured on LAN: a player or a referee may save and an observer may not; each saves once, after which
 * its Save Game stays disabled (still 4 minutes later); Load Game stays disabled in the game. Saving dims every
 * screen for a moment under the "Saving Game..." box (hud_save_splash.c), white on the saver's and green on the
 * others'. The save goes to the multiplayer saves' folder (SESSION_SAVE_MULTIPLAYER). The host's was written on
 * every machine and a guest's on that guest's alone: here the host writes each, then sends it on (SendStorage).
 */

#include "g_local.h"

/* Whether `client` may press Save Game in a multiplayer game. */
bool G_MultiplayerSaveAllowed(gameClient_t const *client) {
    if (G_IsSinglePlayer() || client->ps.number >= MAX_PLAYERS) return false;
    if (client->ps.stats[PLAYERSTATE_OBSERVER] && !G_PauseReferee(client)) return false;
    /* Host Keeps Saves (#2209, beyond 1.29.2): a save is the whole world, fog or not, so the host alone saves. */
    if ((level.setup.map_flags & WC3_MAP_HOST_SAVES) && !gi.ClientIsLocal(G_GetPlayerEntityByNumber(client->ps.number)))
        return false;
    return !(level.mp_save.saved & (1u << client->ps.number));
}

/* Takes the box down and lifts its dim, leaving a pause's. */
void G_EndSaveSplash(void) {
    if (!level.mp_save.splash) return;
    level.mp_save.splash = 0;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = game.clients + i;
        client->ps.cinefade = level.pause.by ? WC3_PAUSE_DIM : 0.0f;
        if (client->connected) UI_HideSaveSplash(G_GetPlayerEntityByNumber(client->ps.number));
    }
}

/* The box went up during the commands before frame F + 1 ran, and that frame's messages carried it: the frame after
 * takes it down. 1.29.2 showed it as long as its synchronous save took; the host here saves within the command. */
void G_RunSaveSplash(void) {
    if (level.mp_save.splash && level.framenum > level.mp_save.splash) G_EndSaveSplash();
}

/* menu_save_named in a multiplayer game. */
void G_MultiplayerSave(edict_t *ent, cstring_t name) {
    gameClient_t *saver = ent->client;
    if (!G_MultiplayerSaveAllowed(saver)) return;
    level.mp_save.saved |= 1u << saver->ps.number;
    snprintf(level.mp_save.asked[saver->ps.number], sizeof(level.mp_save.asked[0]), "%s", name);
    /* TODO: no frame runs while a pause holds to take the box down, so a paused game saves without it; what 1.29.2
     * shows then was not measured. */
    if (!level.pause.by) {
        level.mp_save.splash = level.framenum + 1;
        FOR_LOOP(i, game.max_clients) {
            gameClient_t *client = game.clients + i;
            client->ps.cinefade = WC3_PAUSE_DIM;
            if (client->connected) UI_ShowSaveSplash(G_GetPlayerEntityByNumber(client->ps.number), client == saver);
        }
    }
    gi.RequestSession(SESSION_SAVE_MULTIPLAYER, name);
}

/* The host wrote the save `name`: the host's own goes to every other machine, a guest's to that guest's and leaves
 * the host's folder. A save no player asked for (the console's) stays here, and so does every save under Host Keeps
 * Saves, where only the host may save (G_MultiplayerSaveAllowed). */
void G_MultiplayerSaveWritten(cstring_t name) {
    edict_t *ent = NULL;
    uint32_t clients = 0;

    FOR_LOOP(i, MAX_PLAYERS) {
        if (!level.mp_save.asked[i][0] || strcmp(level.mp_save.asked[i], name)) continue;
        level.mp_save.asked[i][0] = '\0';
        ent = G_GetPlayerEntityByNumber(i);
        break;
    }
    if (!ent || !ent->client) return;
    bool const local = gi.ClientIsLocal(ent);
    if (local && (level.setup.map_flags & WC3_MAP_HOST_SAVES)) return; /* Host Keeps Saves: no copy leaves this machine */
    FOR_LOOP(i, game.max_clients)
        if (game.clients[i].connected && (local || game.clients + i == ent->client)) clients |= 1u << i;
    if (gi.SendStorage(GAME_STORAGE_MULTIPLAYER_SAVE, name, clients) && !local &&
        !gi.EditStorage(GAME_STORAGE_MULTIPLAYER_SAVE, GAME_STORAGE_REMOVE, name, NULL))
        fprintf(stderr, "WC3 save: %s went to its player but stays in the host's folder too\n", name);
}

/* The saved game's players as a lobby's rows, fixed, for the save's header: a lobby made from the save (1.29.2's load
 * lobby) shows each player's name, race, team and colour as they were, a computer as a computer. */
uint32_t G_MultiplayerSaveRows(lobbySlot_t rows[MAX_PLAYERS]) {
    uint32_t count = 0;

    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_PLAYERS)) {
        gameClient_t const *client = game.clients + i;
        mapPlayer_t const *player = client->mapplayer;
        bool const watch = player && player->lobbyObserver;
        if (!player || client->ps.number >= MAX_PLAYERS || count >= MAX_PLAYERS ||
            !(watch || (player->used && (player->playerType == kPlayerTypeHuman ||
                                         player->playerType == kPlayerTypeComputer)))) continue;
        rows[count] = MAKE(lobbySlot_t, .visible = true, .client = MAX_CLIENTS, .map_player = client->ps.number,
            .type = player->playerType == kPlayerTypeComputer && !watch ? LOBBY_SLOT_COMPUTER : LOBBY_SLOT_HUMAN,
            /* the lobby's pick, Random for a drawn race: 1.29.2's load lobby showed "Random", not what was drawn */
            .race = player->playerRace, .team = watch ? LOBBY_TEAM_OBSERVER : client->ps.team,
            .color = client->ps.color, .difficulty = client->jass.ai_difficulty,
            .handicap = (uint32_t)MIN(MAX(lroundf(client->jass.handicap * 100.0f), 1L), 100L));
        strlcpy(rows[count++].name, client->jass.name, sizeof(rows[0].name));
    }
    return count;
}
