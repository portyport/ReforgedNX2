/*
 * sv_observe.c - joining a running LAN game to watch it (issue #557, docs/architecture/network.md "Observers joining
 * a running game"). Beyond 1.29.2, where observers sit down in the lobby or not at all.
 *
 * The game decides (ge->ObserverSeat): whether the host allowed it and which map players play nothing. The server only
 * keeps a number from going to two people: one a client holds, or that a LAN player was given a rejoin token for (held
 * or given up), is never offered. A running game that takes a late observer says "observe" in its LAN reply; a connect
 * whose userinfo carries "\observe\1" with this game's id gets that map player and the ordinary signon a rejoin gets
 * (loading screen, configstrings, baselines, begin), and from its begin on it is a LAN player with a rejoin token.
 */

#include "server.h"
#include "common/online.h"

#include <stdlib.h>

/* Whether a client or a rejoin token already has map player `n`. */
static bool SV_ObserverNumberHeld(uint32_t n) {
    if (svs.rejoin.players[n].token) return true;
    FOR_LOOP(i, svs.num_clients)
        if (svs.clients[i].state != cs_free && SV_ClientPlayerNumber(&svs.clients[i]) == n) return true;
    return false;
}

/* The map player a late observer would get now, MAX_PLAYERS when the game takes none (or no LAN game runs). */
uint32_t SV_ObserverNumber(void) {
    if (sv.state != ss_game || !svs.rejoin.game) return MAX_PLAYERS;
    FOR_LOOP(n, MAX_PLAYERS) if (!SV_ObserverNumberHeld(n) && ge->ObserverSeat(n, NULL, NULL)) return n;
    return MAX_PLAYERS;
}

bool SV_ObserveRequested(cstring_t userinfo) {
    char value[8];
    return atoi(SV_UserinfoValue(userinfo, "observe", value, sizeof(value))) != 0;
}

/* A connect that asks to watch the running game: refused with the reason the client's menu shows, or seated on the
 * map player the game took it on. A repeat of the same attempt never gets here (SV_DirectConnect answers it). */
void SV_ObserveConnect(netadr_t const *from, cstring_t userinfo, uint32_t attempt) {
    char game[24];
    UINAME name;
    uint32_t const player = SV_ObserverNumber();
    uint32_t delay = 0;
    client_t *cl;

    SV_UserinfoValue(userinfo, "game", game, sizeof(game));
    if (sv.state != ss_game || !svs.rejoin.game || strtoull(game, NULL, 16) != svs.rejoin.game) {
        SV_RejoinRefuse(from, attempt, "This game has ended.");
        return;
    }
    if (player >= MAX_PLAYERS) {
        SV_RejoinRefuse(from, attempt, "The host does not let observers join this game.");
        return;
    }
    if (!(cl = SV_RemoteClient(from, userinfo, attempt))) {
        SV_RejoinRefuse(from, attempt, "The game has no free connection.");
        return;
    }
    SV_UserinfoName(userinfo, name, sizeof(name));
    ge->ObserverSeat(player, name, &delay); /* the number SV_ObserverNumber just had accepted */
    cl->playernum = player;
    svs.rejoin.players[player].delay = delay * 1000; /* the seat's, so a rejoin on it is delayed too (sv_delay.c) */
    fprintf(stderr, "SV_DirectConnect: %s joins as an observer on player %u from %s, %u s behind the game\n", cl->name,
            (unsigned)player, NET_AdrToString(from), (unsigned)delay);
    SV_ReplyConnect(cl);
}

/* Whether the running game takes a late observer now, and its id as a room and a connect name it (16 hex digits). */
bool SV_ObserveGame(string_t id, uint32_t size) {
    snprintf(id, size, "%016llx", (unsigned long long)svs.rejoin.game);
    return SV_ObserverNumber() < MAX_PLAYERS;
}

/* An Internet host's room went private at Start (Online_CloseAdmission). While the game takes a late observer the
 * service lists it again, naming the game, so the Internet list offers it to watch (issue #1260); otherwise it stays
 * private. The adapter publishes only a change (Online_Watch). */
void SV_ObserveAdvertise(void) {
    char id[17];
    if (Cvar_Integer("online_mode", 0) && sv.state == ss_game) Online_Watch(SV_ObserveGame(id, sizeof(id)) ? id : NULL);
}
