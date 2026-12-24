/* sv_reconnect.c — the connections a map change keeps: a lobby's clients when it starts its game, and at a running
 * game's level change the guests that share the host's player (the co-op campaign, issue #1319). SV_Map saves them
 * before it resets svs.clients and asks each to connect again after (Q2's reconnect at a map change). */
#include "server.h"

void SV_SaveClient(savedLobbyClient_t *saved, uint32_t clientnum) {
    client_t const *cl = &svs.clients[clientnum];
    *saved = (savedLobbyClient_t){ .addr = cl->netchan.remote_address, .clientnum = clientnum,
        .playernum = cl->playernum, .lobby_slot = cl->lobby_slot, .connect_attempt = cl->connect_attempt,
        .sequence = cl->netchan.outgoing_sequence,
        /* a client not heard from since the last restart is still at the number of the session before */
        .incoming = cl->netchan.incoming_sequence ? cl->netchan.incoming_sequence : cl->netchan.restart_incoming };
    snprintf(saved->userinfo, sizeof(saved->userinfo), "%s", cl->userinfo);
    snprintf(saved->name, sizeof(saved->name), "%s", cl->name);
}

uint32_t SV_SaveLobbyClients(savedLobbyClient_t *saved, uint32_t max_saved) {
    uint32_t count = 0;

    if (sv.state != ss_lobby || !saved || max_saved == 0) {
        return 0;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];

        if (cl->state != cs_connected && cl->state != cs_spawned) {
            continue;
        }
        if (count >= max_saved) {
            break;
        }
        SV_SaveClient(&saved[count++], i);
    }
    return count;
}

/* Q2's reconnect at a map change, out of band and without an attempt number: the client starts its session again and
 * asks for the game with "new". It goes once from SV_Map and again for every packet of a client that missed it
 * (netchan.peer_behind), at most once a BZ_RESTART_NOTICE_MSEC: a lost notice left a guest on its lobby or loading
 * screen for good (#2997). */
void SV_AnnounceRestart(client_t *cl) {
    cl->netchan.peer_behind = false;
    if (cl->restart_notice && svs.realtime < cl->restart_notice) return;
    if (cl->restart_notice)
        fprintf(stderr, "SV_AnnounceRestart: %s missed the map change; telling it again\n", cl->name);
    cl->restart_notice = svs.realtime + BZ_RESTART_NOTICE_MSEC;
    Netchan_OutOfBandPrint(NS_SERVER, cl->netchan.remote_address, "client_connect %d", BZ_PROTOCOL_VERSION);
}

/* A saved connection back in slot `cl`, asked to connect again: Q2's reconnect at a map change. The client answers
 * with "new" and is sent the loading screen and the next map's signon. */
static void SV_RestoreClient(client_t *cl, savedLobbyClient_t const *saved) {
    memset(cl, 0, sizeof(*cl));
    cl->state = cs_connected;
    cl->lastframe = (uint32_t)-1;
    cl->netchan.remote_address = saved->addr;
    Netchan_Restart(&cl->netchan, saved->sequence, saved->incoming);
    cl->playernum = saved->playernum;
    cl->lobby_slot = saved->lobby_slot;
    cl->connect_attempt = saved->connect_attempt;
    snprintf(cl->userinfo, sizeof(cl->userinfo), "%s", saved->userinfo);
    snprintf(cl->name, sizeof(cl->name), "%s", saved->name);
    SZ_Init(&cl->netchan.message, cl->netchan.message_buf, MAX_MSGLEN);
    SV_AnnounceRestart(cl);
}

void SV_RestoreLobbyClients(savedLobbyClient_t const *saved, uint32_t count) {
    if (!saved || count == 0) {
        SV_ClientConnect();
        return;
    }
    uint32_t client_limit = MIN(ge->max_clients, MAX_CLIENTS);
    FOR_LOOP(i, count) {
        uint32_t clientnum = saved[i].clientnum;

        if (clientnum >= client_limit) continue;
        SV_RestoreClient(&svs.clients[clientnum], &saved[i]);
        svs.num_clients = MAX(svs.num_clients, clientnum + 1);
    }
}

/* This machine's own connection (loopback), or NULL on a dedicated server. */
static client_t *SV_LocalClient(void) {
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        if (cl->state >= cs_connected && cl->netchan.remote_address.type == NA_LOOPBACK) return cl;
    }
    return NULL;
}

/* A remote connection that plays this machine's own player: the co-op campaign's Share Units guest
 * (docs/games/warcraft-3/coop-campaign.md). */
bool SV_SeatGuest(client_t const *cl) {
    client_t const *local = SV_LocalClient();
    return cl->state >= cs_connected && cl->netchan.remote_address.type != NA_LOOPBACK && local &&
           SV_ClientPlayerNumber(cl) == SV_ClientPlayerNumber(local);
}

/* The next level's guests on this machine's seat, whatever player the next map gives it: they share its player as
 * they did, and SV_Begin_f makes each a view of its own again. The next map has no lobby row for them. */
void SV_RestoreSeatGuests(savedLobbyClient_t const *saved, uint32_t count) {
    client_t const *local = SV_LocalClient();
    FOR_LOOP(i, local ? count : 0) {
        uint32_t clientnum;
        client_t *cl = SV_AllocClientSlot(&clientnum);
        if (!cl) {
            fprintf(stderr, "SV_Map: no connection left for %s, who shared the host's player\n", saved[i].name);
            continue;
        }
        SV_RestoreClient(cl, &saved[i]);
        cl->playernum = local->playernum, cl->lobby_slot = MAX_PLAYERS;
    }
}
