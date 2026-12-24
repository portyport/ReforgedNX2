/* sv_reconnect.h — the connections a map change keeps (server/sv_reconnect.c). Included by server.h after client_t. */
#ifndef sv_reconnect_h
#define sv_reconnect_h

#include "server.h" /* client_t, for a file that includes this one first */

/* A connection SV_Map keeps across its reset of svs.clients. */
typedef struct {
    netadr_t addr;
    uint32_t clientnum;
    uint32_t playernum;
    uint32_t lobby_slot;
    uint32_t connect_attempt;
    uint32_t sequence; /* the last packet sent to it: the restarted channel counts on from there (Netchan_Restart) */
    uint32_t incoming; /* the last packet heard from it, which tells a client that has not restarted */
    char userinfo[256];
    UINAME name;
} savedLobbyClient_t;
void SV_SaveClient(savedLobbyClient_t *saved, uint32_t clientnum);
uint32_t SV_SaveLobbyClients(savedLobbyClient_t *saved, uint32_t max_saved);
void SV_RestoreLobbyClients(savedLobbyClient_t const *saved, uint32_t count);
bool SV_SeatGuest(client_t const *cl);
void SV_RestoreSeatGuests(savedLobbyClient_t const *saved, uint32_t count);
void SV_AnnounceRestart(client_t *cl);

#endif
