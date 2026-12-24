/*
 * g_observers.c - the players who watch a game instead of playing it: the lobby's observers and referees (issue #556,
 * docs/games/warcraft-3/observers.md).
 *
 * A lobby slot on LOBBY_TEAM_OBSERVER seats its player on a map player that spawns nothing (SV_ApplyLobbySettings
 * sets mapPlayer_t.lobbyObserver), and G_InitMapPlayer turns that into the player's PLAYER_STATE_OBSERVER, which
 * IsPlayerObserver, GetPlayerState and Blizzard.j's melee end read. As 1.29.2 measured: an observer sees every player's
 * sight together over a map that starts explored, owns nothing and so orders nothing, and its slot is not a playing
 * one, so the melee start gives it no units and the score screen no row. Under Observers on Defeat a defeated player
 * becomes one too (G_ObserveOnDefeat) and keeps its own economy and score row.
 */

#include "g_local.h"
#include "g_tournament.h"
#include "common/game_options.h"

/* The client that plays `player`, or NULL; G_GetPlayerClientByNumber answers the last client for a number no client
 * has, which would make a missing number an observer whenever that client is one. */
static gameClient_t *G_ObserverClient(uint32_t player) {
    FOR_LOOP(i, game.max_clients) if (game.clients[i].ps.number == player) return game.clients + i;
    return NULL;
}

bool G_PlayerIsObserver(uint32_t player) {
    gameClient_t const *client = player < MAX_PLAYERS ? G_ObserverClient(player) : NULL;
    return client && client->ps.stats[PLAYERSTATE_OBSERVER];
}

/* Whether `client` watches since its defeat (Observers on Defeat) rather than since the lobby: it played, so its bar
 * keeps its own economy and the score screen its row. */
bool G_ObservesSinceDefeat(gameClient_t const *client) {
    return client->ps.stats[PLAYERSTATE_OBSERVER] && client->jass.removed && client->ps.stats[PLAYERSTATE_GAME_RESULT] == 1;
}

/* A player removed with PLAYER_GAME_RESULT_DEFEAT (1) under MAP_OBSERVERS_ON_DEATH, which Observers on Defeat and
 * Full Observers set, watches from then on: 1.29.2 answered IsPlayerObserver and PLAYER_STATE_OBSERVER for it right
 * after MeleeDoDefeat, before Blizzard.j's dialog offered Continue Observing (measured, observers.md). It stayed a
 * player before, so Continue Observing left it its own fogged view. A computer's is not measured. */
void G_ObserveOnDefeat(gameClient_t *client, uint32_t result) {
    if (result == 1 && (level.setup.map_flags & WC3_MAP_OBSERVERS_ON_DEATH)) client->ps.stats[PLAYERSTATE_OBSERVER] = 1;
}

/* Whose economy `client`'s resource bar shows: a player's own; an observer's, as 1.29.2 measured, the selected unit's
 * owner while that owner plays, else nobody's (NULL: 0/0/0 under the observer's own name), or a defeated observer's
 * own (500, 150, 0, No Upkeep in the measured game). A neutral unit selected is not measured and reads as nothing
 * selected. */
gameClient_t *G_ResourceBarClient(gameClient_t *client) {
    edict_t *unit;
    if (!client->ps.stats[PLAYERSTATE_OBSERVER]) return client;
    unit = G_GetMainSelectedUnit(client);
    if (!unit || unit->s.player >= PLAYER_NEUTRAL_AGGRESSIVE || G_PlayerIsObserver(unit->s.player))
        return G_ObservesSinceDefeat(client) ? client : NULL;
    return G_ObserverClient(unit->s.player);
}

/* An observer sees what the players see, all of them together: their units' sight and what they share. The neutrals'
 * creeps lend it nothing, as they lend no player anything. */
bool G_ObserverSharesVision(uint32_t viewer, uint32_t owner) {
    if (owner >= PLAYER_NEUTRAL_AGGRESSIVE || !G_PlayerIsObserver(viewer) || G_PlayerIsObserver(owner)) return false;
    uint32_t focus = tournament.views[viewer].vision;
    return !focus || (!G_PlayerIsObserver(focus - 1) && G_FowPlayersShareVision(focus - 1, owner));
}

/* Whether map player `playernum` plays nothing a late observer could take over: the map and the lobby left it empty,
 * no client is on it and it owns no unit (a custom map's script may give units to an empty player). */
static bool G_ObserverSeatFree(gameClient_t const *client) {
    mapPlayer_t const *player = client->mapplayer;
    if (client->connected || (player && (player->lobbyObserver || (player->used && player->playerType != kPlayerTypeNone))))
        return false;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = g_edicts + i;
        if (ent->inuse && ent->s.player == client->ps.number && ent->data.UnitBalance) return false;
    }
    return true;
}

/* A late observer (ge->ObserverSeat, server/sv_observe.c): beyond 1.29.2, the host's Join In Progress lets a person
 * watch a running game from an empty map player below the neutrals. Seated, it is an observer under its own name
 * with its map explored, as a lobby observer is after config(); ClientBegin follows its signon as anyone's. `delay`
 * gets the host's Observer Delay in seconds (#1261), which the server holds the observer's view back by. */
bool G_ObserverSeat(uint32_t playernum, cstring_t name, uint32_t *delay) {
    gameClient_t *client = playernum < PLAYER_NEUTRAL_AGGRESSIVE ? G_ObserverClient(playernum) : NULL;
    if (!(level.setup.map_flags & WC3_MAP_OBSERVERS_JOIN) || !client || !G_ObserverSeatFree(client)) return false;
    if (delay) *delay = wc3_option_observer_delay[(level.setup.map_flags & WC3_MAP_OBSERVERS_DELAY) >> WC3_MAP_OBSERVERS_DELAY_SHIFT].seconds;
    if (!name) return true;
    client->ps.stats[PLAYERSTATE_OBSERVER] = 1;
    client->ps.team = playernum; /* in no team, as a lobby observer's map player is (SV_LobbySeatObserver) */
    strlcpy(client->jass.name, name, sizeof(client->jass.name));
    client->ps.name = client->jass.name;
    G_FowSetStateRect(&(fogWrite_t){ playernum, WC3_FOG_STATE_FOGGED, false }, &level.fow.bounds);
    return true;
}

/* The observer's view at the start: the whole map explored, fogged where no player sees (no black mask), as 1.29.2's
 * observer saw it whatever the lobby's Visibility. G_SpawnEntities sized the fog grid before config(). */
void G_ObserversAfterConfig(void) {
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *client = game.clients + i;
        if (client->ps.stats[PLAYERSTATE_OBSERVER])
            G_FowSetStateRect(&(fogWrite_t){ client->ps.number, WC3_FOG_STATE_FOGGED, false }, &level.fow.bounds);
    }
}
