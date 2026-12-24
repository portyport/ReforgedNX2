#include "server.h"
#include "common/online.h"

#include <stdlib.h>
#include <time.h>

static uint32_t SV_LanPlayerCount(void) {
    uint32_t count = 0;
    FOR_LOOP(i, svs.num_clients) {
        if (svs.clients[i].state == cs_connected || svs.clients[i].state == cs_spawned) {
            count++;
        }
    }
    return count;
}

/* The lobby's Open rows for the LAN reply's "open" key (issue #730): rows it shows that no player, no computer and no
 * Closed holds. The browser's game module counts the taken slots from them; a running game has no lobby. */
static uint32_t SV_LanOpenRows(void) {
    uint32_t open = 0;
    FOR_LOOP(i, svs.lobby.active ? svs.lobby.slot_count : 0) {
        lobbySlot_t const *slot = &svs.lobby.slots[i];
        open += slot->visible && !slot->occupied && slot->type == LOBBY_SLOT_OPEN;
    }
    return open;
}

/* The host player's name for the LAN reply's "host" key (issue #730): the loopback client, which a listen server
 * connects before any guest (sv_init.c); a dedicated server has none and names no one. */
static cstring_t SV_LanHostName(void) {
    FOR_LOOP(i, svs.num_clients) {
        client_t const *cl = &svs.clients[i];
        if ((cl->state == cs_connected || cl->state == cs_spawned) && cl->netchan.remote_address.type == NA_LOOPBACK)
            return cl->name;
    }
    return "";
}

static void SV_LanSanitizeValue(cstring_t in, string_t out, size_t out_size) {
    size_t write = 0;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!in) {
        return;
    }

    for (; *in && write + 1 < out_size; in++) {
        char c = *in;
        if (c == '\\') {
            c = '/';
        } else if (c == '\n' || c == '\r') {
            c = ' ';
        }
        out[write++] = c;
    }
    out[write] = '\0';
}

static void SV_LanInfo(netadr_t const *from) {
    char text[1024]; /* a whole map path and every key behind it; the browser reads as much (CL_ConnectionlessPacket) */

    if ((sv.state != ss_lobby && sv.state != ss_game) || !from) {
        if (from) {
            fprintf(stderr,
                    "SV_LanInfo: ignoring info query from %s while server state=%d\n",
                    NET_AdrToString(from),
                    sv.state);
        }
        return;
    }
    if (sv.state == ss_lobby && svs.lobby.starting) return; /* a starting game leaves the LAN lists, as retail's */
    /* Internet games admit only EOS peers (SV_DirectConnect), so never advertise them on LAN UDP (#2780). */
    if (Cvar_Integer("online_mode", 0) && from->type == NA_IP) return;
    SV_LanInfoText(text, sizeof(text));
    Netchan_OutOfBandPrint(NS_SERVER, *from, "%s", text);
}

/* The LAN info reply ("info\n" and its \key\value pairs) for the lobby or the running game, which a browser lists. */
void SV_LanInfoText(char *out, size_t size) {
    PATHSTR mapname; /* whole: cut at 79 characters a map of a deep folder could not be found by its row (issue #2910) */
    char hostname[80];
    char host[sizeof(svs.clients[0].name)];
    char speed[16];
    char slots[16];
    char session[28] = "";
    char rejoin[64] = "";

    if (svs.lobby.active) {
        SV_LanSanitizeValue(svs.lobby.map_path, mapname, sizeof(mapname));
        SV_LanSanitizeValue(svs.lobby.map_name, hostname, sizeof(hostname));
        snprintf(speed, sizeof(speed), "%u", (unsigned)svs.lobby.game_speed);
        snprintf(slots, sizeof(slots), "%u", (unsigned)svs.lobby.slot_count);
    } else {
        SV_LanSanitizeValue(sv.configstrings[CS_WORLD], mapname, sizeof(mapname));
        SV_LanSanitizeValue(Cvar_String("sv_hostname", "OpenWarcraft3"), hostname, sizeof(hostname));
        SV_LanSanitizeValue(Cvar_String("sv_game_speed", "2"), speed, sizeof(speed));
        snprintf(slots, sizeof(slots), "%u", (unsigned)(ge ? ge->max_clients : MAX_CLIENTS));
    }
    /* A running LAN game also names itself ("game") and counts the slots waiting for a rejoin ("away"): the browser
     * lists it only to a player holding a token for that game id, or to everyone when it says "observe": it takes a
     * late observer now (sv_observe.c). */
    if (sv.state == ss_game && svs.rejoin.game) {
        uint32_t away = 0;
        FOR_LOOP(i, MAX_PLAYERS) away += svs.rejoin.players[i].away;
        snprintf(rejoin, sizeof(rejoin), "\\game\\%016llx\\away\\%u%s", (unsigned long long)svs.rejoin.game,
                 (unsigned)away, SV_ObserverNumber() < MAX_PLAYERS ? "\\observe\\1" : "");
    }
    if (svs.lan_session) snprintf(session, sizeof(session), "\\session\\%016llx", (unsigned long long)svs.lan_session);
    SV_LanSanitizeValue(SV_LanHostName(), host, sizeof(host));
    /* "host" names the host player, after whom the browser's game module names the game (1.29.2's "Local Game
     * (hosty)"); "hostname" stays the game's own name, the map's, which the browser shows as the map pane's title.
     * "options" is the host's game options word as the lobby carries it (svc_lobby_setup); the server forwards it
     * unread, and the browser's game module tags the row from it (1.29.2's "(observers)"). A browser that knows no
     * such key skips it, as it skips any. "open" counts the lobby's Open rows (SV_LanOpenRows). "session" identifies
     * this lobby/match instance across a multi-homed host's interfaces so the browser lists it once (#2780). */
    snprintf(out, size, "info\n\\hostname\\%s\\mapname\\%s\\players\\%u\\maxplayers\\%u\\speed\\%s\\slots\\%s"
             "\\options\\%u\\host\\%s\\open\\%u%s%s", hostname[0] ? hostname : "OpenWarcraft3", mapname,
             (unsigned)SV_LanPlayerCount(), (unsigned)(ge ? ge->max_clients : MAX_CLIENTS), speed, slots,
             (unsigned)(svs.lobby.active ? svs.lobby.options : 0), host, (unsigned)SV_LanOpenRows(), session, rejoin);
}

void SV_ConnectionlessPacket(netadr_t const *from, sizeBuf_t *msg) {
    char payload[256];
    char command[32] = { 0 };
    char *status;
    uint32_t length;
    int protocol = 0;
    unsigned attempt = 0;

    if (!msg || msg->cursize <= 4) {
        return;
    }

    length = msg->cursize - 4;
    if (length >= sizeof(payload)) {
        length = sizeof(payload) - 1;
    }
    memcpy(payload, msg->data + 4, length);
    payload[length] = '\0';

    status = strchr(payload, '\n');
    if (status) {
        *status++ = '\0';
    }
    sscanf(payload, "%31s %d %u", command, &protocol, &attempt);
    if (!strcmp(command, "connect")) {
        if (protocol != BZ_PROTOCOL_VERSION) {
            fprintf(stderr, "SV_ConnectionlessPacket: client protocol %d does not match %d\n", protocol, BZ_PROTOCOL_VERSION);
            return;
        }
        fprintf(stderr,
                "SV_ConnectionlessPacket: connect from %s\n",
                from ? NET_AdrToString(from) : "unknown");
        SV_DirectConnect(from, status, from && from->type == NA_IP ? attempt : 0);
    } else if (!strcmp(command, "info")) {
        SV_LanInfo(from);
    } else if (!strcmp(command, "getmap") && protocol == BZ_PROTOCOL_VERSION) {
        SV_MapTransferRequest(from, attempt);
    } else if (!strcmp(command, "getsave") && protocol == BZ_PROTOCOL_VERSION) {
        SV_StorageTransferRequest(from, attempt);
    }
}

/* =========================================================================
 * LAN map transfer (host side). Only the current lobby or game map is ever served, and only to connected clients.
 * ========================================================================= */

/* The map being served: open for the lobby and the game, each burst read from disk when it is asked for. */
static struct {
    PATHSTR path;
    fsStream_t file;
    uint32_t crc;
} sv_mapxfer;

void SV_MapTransferReset(void) {
    FS_CloseStream(&sv_mapxfer.file);
    memset(&sv_mapxfer, 0, sizeof(sv_mapxfer));
}

static cstring_t SV_MapTransferPath(void) {
    if (sv.state == ss_lobby && svs.lobby.active) return svs.lobby.map_path;
    return sv.configstrings[CS_WORLD];
}

/* Open and checksum the map once per lobby map; the host's copy is what every joiner must match. The map used to be
 * read whole and kept in memory for the whole game. */
static bool SV_MapTransferLoad(void) {
    cstring_t path = SV_MapTransferPath();

    if (!path || !*path) return false;
    if (sv_mapxfer.file.size && !strcasecmp(sv_mapxfer.path, path)) return true;
    SV_MapTransferReset();
    if (!FS_OpenStream(path, &sv_mapxfer.file) || !sv_mapxfer.file.size || sv_mapxfer.file.size > BZ_MAPXFER_MAX_SIZE ||
        !FS_CrcStream(&sv_mapxfer.file, &sv_mapxfer.crc)) {
        fprintf(stderr, "SV_MapTransfer: cannot serve %s (%u bytes, at most %u)\n", path,
                (unsigned)sv_mapxfer.file.size, (unsigned)BZ_MAPXFER_MAX_SIZE);
        SV_MapTransferReset();
        return false;
    }
    snprintf(sv_mapxfer.path, sizeof(sv_mapxfer.path), "%s", path);
    fprintf(stderr, "SV_MapTransfer: serving %s (%u bytes, crc %08x)\n", path, (unsigned)sv_mapxfer.file.size,
            (unsigned)sv_mapxfer.crc);
    return true;
}

client_t *SV_ClientForAddress(netadr_t const *from) {
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        if (client->state >= cs_connected && NET_CompareAdr(from, &client->netchan.remote_address)) return client;
    }
    return NULL;
}

static void SV_PutLong(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)value; out[1] = (uint8_t)(value >> 8); out[2] = (uint8_t)(value >> 16); out[3] = (uint8_t)(value >> 24);
}

/* Sends one window of a file as pieces under its tag, each paced for the joiner's transport (NET_MapXferPace): a LAN
 * burst of 1200-byte pieces, or over EOS P2P pieces that each fit one P2P packet. A zero size sends one empty piece,
 * which tells the joiner that this host cannot send the file. */
void SV_XferSend(netadr_t const *to, xferWindow_t const *win) {
    uint8_t packet[BZ_MAPXFER_HEADER + BZ_MAPXFER_CHUNK];
    uint32_t const chunk = NET_MapXferPace(to->type).chunk;
    uint32_t offset = win->offset;

    memcpy(packet, win->tag, BZ_MAPXFER_TAG_SIZE);
    if (!win->size) {
        memset(packet + BZ_MAPXFER_TAG_SIZE, 0, 14);
        Netchan_OutOfBand(NS_SERVER, *to, BZ_MAPXFER_HEADER, packet);
        return;
    }
    for (uint32_t at = 0; at < win->length; ) {
        uint32_t const length = MIN(chunk, win->length - at);
        SV_PutLong(packet + BZ_MAPXFER_TAG_SIZE, win->size);
        SV_PutLong(packet + BZ_MAPXFER_TAG_SIZE + 4, win->crc);
        SV_PutLong(packet + BZ_MAPXFER_TAG_SIZE + 8, offset);
        packet[BZ_MAPXFER_TAG_SIZE + 12] = (uint8_t)length;
        packet[BZ_MAPXFER_TAG_SIZE + 13] = (uint8_t)(length >> 8);
        memcpy(packet + BZ_MAPXFER_HEADER, win->bytes + at, length);
        Netchan_OutOfBand(NS_SERVER, *to, BZ_MAPXFER_HEADER + length, packet);
        offset += length, at += length;
    }
}

/* Answers one "getmap" with a window of the map, read from disk for it. */
void SV_MapTransferRequest(netadr_t const *from, uint32_t offset) {
    static uint8_t burst[MAX(BZ_MAPXFER_BURST * BZ_MAPXFER_CHUNK, BZ_MAPXFER_WINDOW_EOS)]; /* the server thread's alone */

    if (!from || !SV_ClientForAddress(from)) return;
    bool const loaded = SV_MapTransferLoad();
    uint32_t const size = sv_mapxfer.file.size;
    uint32_t const want = offset < size ? MIN(NET_MapXferPace(from->type).window, size - offset) : 0;
    if (!loaded || (want && !FS_ReadStream(&sv_mapxfer.file, offset, burst, want))) {
        if (sv_mapxfer.file.size)
            fprintf(stderr, "SV_MapTransfer: cannot read %s at %u\n", sv_mapxfer.path, (unsigned)offset);
        SV_MapTransferReset();
        SV_XferSend(from, &(xferWindow_t){ .tag = BZ_MAPXFER_TAG });
        return;
    }
    SV_XferSend(from, &(xferWindow_t){ BZ_MAPXFER_TAG, size, sv_mapxfer.crc, offset, want, burst });
}

static void SV_MapTransferAnnounce(client_t const *client, cstring_t text) {
    char line[256];
    snprintf(line, sizeof(line), "%s %s", client->name[0] ? client->name : "A player", text);
    fprintf(stderr, "SV_MapTransfer: %s\n", line);
    /* Send as an unprefixed status notice so the lobby styles it as info rather than a player named "Host". */
    SV_LobbyBroadcastChat(NULL, line);
}

/* "mapready <crc> <path>": the client holds the lobby map; it counts only when it is the host's map and copy. The
 * stringcmd tokenizer splits at spaces and quotes, so a path with spaces (the map browser's
 * "Maps\epicwar\Footmen Frenzy Forever\...") arrives as several arguments and is joined again, as lobby_say does.
 * Only argv[2] used to be read, so such a map was never confirmed and the host could not start. */
void SV_MapReady_f(client_t *client, int argc, cstring_t *argv) {
    PATHSTR path = "";
    uint32_t crc;

    if (!client || argc < 3) return;
    crc = (uint32_t)strtoul(argv[1], NULL, 16);
    for (int i = 2; i < argc; i++) strlcat(path, i > 2 ? " " : "", sizeof(path)), strlcat(path, argv[i], sizeof(path));
    if (strcasecmp(path, SV_MapTransferPath())) {
        fprintf(stderr, "SV_MapTransfer: a player has %s, not the lobby map %s\n", path, SV_MapTransferPath());
        return;
    }
    if (!SV_MapTransferLoad()) return;
    if (crc != sv_mapxfer.crc) {
        client->map_ready_path[0] = '\0';
        SV_MapTransferAnnounce(client, "has a different version of this map and cannot join the game.");
        return;
    }
    /* a guest whose session restarted confirms again (CL_MapTransferSession): the lobby heard it the first time */
    if (!strcasecmp(client->map_ready_path, path)) return;
    snprintf(client->map_ready_path, sizeof(client->map_ready_path), "%s", path);
    client->map_percent = 100;
    SV_MapTransferAnnounce(client, "has the map.");
    SV_LobbyBroadcastSetup(); /* lets the host's Start button come on */
}

/* "mapprogress <percent>": announced in 25% steps so the lobby shows who the host is waiting for. */
void SV_MapProgress_f(client_t *client, int argc, cstring_t *argv) {
    uint32_t percent;
    char text[96];

    if (!client || argc < 2) return;
    percent = (uint32_t)MIN(100, MAX(0, atoi(argv[1])));
    if (percent / 25 == client->map_percent / 25 && client->map_percent) return;
    client->map_percent = percent;
    snprintf(text, sizeof(text), "is downloading the map (%u%%)", (unsigned)percent);
    SV_MapTransferAnnounce(client, text);
}

static bool SV_ClientLacksLobbyMap(client_t const *client, cstring_t path) {
    return client->state >= cs_connected && client->netchan.remote_address.type != NA_LOOPBACK &&
           strcasecmp(client->map_ready_path, path);
}

/* sv_lobby_waiting counts joined players without the lobby map; the host's setup screen keeps Start disabled
 * while it is above zero. Refreshed before every lobby broadcast, so the host's screen re-reads it right away. */
void SV_LobbyUpdateWaiting(void) {
    char text[16];
    uint32_t waiting = 0;
    cstring_t path = SV_MapTransferPath();

    if (sv.state == ss_lobby && svs.lobby.active) {
        FOR_LOOP(i, svs.num_clients) {
            if (SV_ClientLacksLobbyMap(&svs.clients[i], path)) waiting++;
        }
    }
    snprintf(text, sizeof(text), "%u", (unsigned)waiting);
    Cvar_Set("sv_lobby_waiting", text);
}

/* The host may start only when every joined player has confirmed the lobby map, as in the original LAN game. */
bool SV_LobbyMapsReady(void) {
    bool ready = true;
    cstring_t path = SV_MapTransferPath();

    if (!(sv.state == ss_lobby && svs.lobby.active)) return true;
    FOR_LOOP(i, svs.num_clients) {
        client_t *client = &svs.clients[i];
        if (SV_ClientLacksLobbyMap(client, path)) {
            SV_MapTransferAnnounce(client, "does not have the map yet; the game starts when everyone has it.");
            ready = false;
        }
    }
    return ready;
}

/* =========================================================================
 * LAN rejoin (docs/architecture/network.md, "LAN rejoin"). A remote player that crashed, or whose PC died, keeps its
 * slot for sv_rejoin_minutes while the game runs on. It comes back from the LAN list with the token it was given at
 * begin; the game hears LOST, RETURNED and GONE through ge->PlayerConnection.
 * ========================================================================= */

static uint32_t SV_RejoinMinutes(void) {
    int const minutes = Cvar_Integer("sv_rejoin_minutes", BZ_REJOIN_MINUTES);
    return minutes > 0 ? (uint32_t)minutes : 0;
}

/* Session ids, game ids and tokens only have to be unguessable between friends on a LAN, not cryptographically:
 * the wall clock, the process clock and an ASLR address seed splitmix64 (as xoshiro seeds itself). Zero means "none". */
uint64_t SV_RandomId(void) {
    static uint64_t state;
    uint64_t z;
    if (!state) state = ((uint64_t)time(NULL) << 32) ^ (uint64_t)clock() ^ (uint64_t)(uintptr_t)&state;
    z = (state += 0x9e3779b97f4a7c15ull + svs.realtime);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    return z ? z : 1;
}

/* A new game gets a new id and forgets every token; SV_Shutdown clears it to "no LAN game". */
void SV_RejoinReset(bool new_game) {
    FOR_LOOP(i, MAX_PLAYERS) if (svs.rejoin.players[i].token) Online_HoldPeer(&svs.rejoin.players[i].address, false);
    FOR_LOOP(i, MAX_CLIENTS) SV_DelayStop(&svs.clients[i]); /* a delayed observer watches no other game */
    memset(&svs.rejoin, 0, sizeof(svs.rejoin));
    FOR_LOOP(i, MAX_PLAYERS) svs.rejoin.players[i].client = MAX_CLIENTS;
    if (new_game) svs.rejoin.game = SV_RandomId();
}

bool SV_RejoinRequested(cstring_t userinfo) {
    char token[24];
    return *SV_UserinfoValue(userinfo, "rejoin", token, sizeof(token)) != '\0';
}

/* The slot a rejoin may take: this game's id, a token the server handed out and the same player name must all match,
 * and the slot must not have been given up. Returns the map player, or MAX_PLAYERS with *reason for the refusal. */
uint32_t SV_RejoinFind(cstring_t userinfo, cstring_t *reason) {
    char game[24], token[24];
    UINAME name;
    uint64_t want;

    SV_UserinfoValue(userinfo, "game", game, sizeof(game));
    SV_UserinfoValue(userinfo, "rejoin", token, sizeof(token));
    SV_UserinfoName(userinfo, name, sizeof(name));
    want = strtoull(token, NULL, 16);
    *reason = "This game has ended.";
    if (sv.state != ss_game || !svs.rejoin.game || strtoull(game, NULL, 16) != svs.rejoin.game) return MAX_PLAYERS;
    *reason = "The host does not know this player in this game.";
    FOR_LOOP(i, MAX_PLAYERS) {
        rejoinSlot_t const *slot = &svs.rejoin.players[i];
        if (!want || slot->token != want || strcmp(slot->name, name)) continue;
        if (!slot->gone) return i;
        *reason = "The host gave up your slot; the game went on without you.";
    }
    return MAX_PLAYERS;
}

void SV_RejoinRefuse(netadr_t const *from, uint32_t attempt, cstring_t reason) {
    fprintf(stderr, "SV_Rejoin: refused %s: %s\n", NET_AdrToString(from), reason);
    Netchan_OutOfBandPrint(NS_SERVER, *from, "client_reject %d %u\n%s", BZ_PROTOCOL_VERSION, (unsigned)attempt, reason);
}

/* A rejoining client_t holds the slot from its connect on, and the hold starts again: a rejoin that dies while loading
 * gets the full time once more, but only the token's owner can keep the slot from being given up. */
void SV_RejoinClaim(uint32_t player, uint32_t clientnum) {
    rejoinSlot_t *slot = &svs.rejoin.players[player];
    slot->client = clientnum;
    slot->since = svs.realtime;
}

static void SV_RejoinGiveUp(uint32_t player) {
    rejoinSlot_t *slot = &svs.rejoin.players[player];
    uint32_t const clientnum = slot->client;

    slot->client = MAX_CLIENTS; /* a rejoin still loading comes too late; SV_RejoinDrop must not hold the slot again */
    slot->away = false;
    slot->gone = true;
    Online_HoldPeer(&slot->address, false); /* an Internet player is no longer admitted once it left the room */
    if (clientnum < MAX_CLIENTS) SV_DropClient(&svs.clients[clientnum]);
    fprintf(stderr, "SV_Rejoin: player %u (%s) did not come back; the slot is given up\n", (unsigned)player, slot->name);
    ge->PlayerConnection(player, PLAYER_CONNECTION_GONE, 0);
}

/* A remote player has begun: it gets (or, after a rejoin, gets again) this game's id, its token and its name as the
 * host knows it on the reliable stream, and the client keeps them in its user folder. */
void SV_RejoinBegin(client_t *cl) {
    uint32_t const player = cl->playernum;
    rejoinSlot_t *slot;
    sizeBuf_t *reliable;
    char text[24];
    bool returned;

    if (sv.state != ss_game || !svs.rejoin.game || player >= MAX_PLAYERS || !SV_RejoinRemote(&cl->netchan.remote_address))
        return;
    slot = &svs.rejoin.players[player];
    if (slot->gone) return;
    /* A shared seat's guest gets the token too, so a dropped co-op guest can come back (#1321; it got none). Its player
     * never waits for it, so its return is no news to the game. The seat's one token is the first remote machine's. */
    if (SV_SeatShared(cl) && slot->token && slot->client < MAX_CLIENTS && slot->client != (uint32_t)(cl - svs.clients))
        return;
    returned = slot->away;
    if (!slot->token) {
        slot->token = SV_RandomId();
        slot->lobby_slot = cl->lobby_slot;
        snprintf(slot->name, sizeof(slot->name), "%s", cl->name);
    }
    /* An Internet player that crashes leaves the EOS room; the host's transport keeps admitting its Product User ID
     * while the slot is held, so the restarted game can reach the host without the (now private) room. */
    slot->address = cl->netchan.remote_address;
    Online_HoldPeer(&slot->address, true);
    slot->client = (uint32_t)(cl - svs.clients);
    slot->away = false;
    reliable = Netchan_Reliable(&cl->netchan);
    MSG_WriteByte(reliable, svc_rejoin);
    snprintf(text, sizeof(text), "%016llx", (unsigned long long)svs.rejoin.game);
    MSG_WriteString(reliable, text);
    snprintf(text, sizeof(text), "%016llx", (unsigned long long)slot->token);
    MSG_WriteString(reliable, text);
    MSG_WriteString(reliable, slot->name); /* the name as the host compares it, sanitized */
    if (SV_SeatShared(cl)) fprintf(stderr, "SV_Rejoin: %s plays player %u with the host\n", slot->name, (unsigned)player);
    if (!returned) return;
    fprintf(stderr, "SV_Rejoin: player %u (%s) rejoined\n", (unsigned)player, slot->name);
    ge->PlayerConnection(player, PLAYER_CONNECTION_RETURNED, 0);
}

/* Called for every dropped client before its lobby assignment is cleared. A playing remote player's slot starts to wait
 * (or, with sv_rejoin_minutes 0, is given up at once); a player that never began has no token and leaves for good. */
void SV_RejoinDrop(client_t *cl) {
    uint32_t const player = cl->playernum, clientnum = (uint32_t)(cl - svs.clients), minutes = SV_RejoinMinutes();
    rejoinSlot_t *slot;

    if (sv.state != ss_game || !svs.rejoin.game || player >= MAX_PLAYERS || !SV_RejoinRemote(&cl->netchan.remote_address))
        return;
    slot = &svs.rejoin.players[player];
    if (slot->gone) return;
    /* A shared seat's player is still played from another machine: it neither waits nor leaves, and its guest keeps
     * the token to come back with whenever it can (#1321). */
    if (SV_SeatShared(cl)) {
        if (slot->client == clientnum) slot->client = MAX_CLIENTS;
        if (slot->client == MAX_CLIENTS && slot->token)
            fprintf(stderr, "SV_Rejoin: %s left player %u to the host; it may rejoin\n", slot->name, (unsigned)player);
        return;
    }
    if (!slot->token) {
        SV_RejoinGiveUp(player);
        return;
    }
    if (slot->client != clientnum) return; /* an older connection the rejoin already replaced */
    slot->client = MAX_CLIENTS;
    slot->since = svs.realtime;
    if (slot->away) return; /* a rejoin that died while loading: the hold restarts, the others were told already */
    slot->away = true;
    if (!minutes) {
        SV_RejoinGiveUp(player);
        return;
    }
    fprintf(stderr, "SV_Rejoin: player %u (%s) lost connection; the slot is held for %u minutes\n", (unsigned)player,
            slot->name, (unsigned)minutes);
    ge->PlayerConnection(player, PLAYER_CONNECTION_LOST, minutes);
}

/* A remote player deliberately left (e.g. Quit Game): give up its slot immediately without holding it for rejoin. */
void SV_RejoinLeave(client_t *cl) {
    uint32_t const player = cl->playernum, clientnum = (uint32_t)(cl - svs.clients);
    rejoinSlot_t *slot;
    if (sv.state != ss_game || player >= MAX_PLAYERS || !SV_RejoinRemote(&cl->netchan.remote_address)) return;
    if (SV_SeatShared(cl)) {
        slot = &svs.rejoin.players[player];
        if (slot->client == clientnum) slot->client = MAX_CLIENTS;
        return;
    }
    slot = &svs.rejoin.players[player];
    if (slot->gone) return;
    slot->client = MAX_CLIENTS;
    slot->away = false;
    slot->gone = true;
    Online_HoldPeer(&slot->address, false);
    if (ge && ge->PlayerConnection) ge->PlayerConnection(player, PLAYER_CONNECTION_GONE, 0);
}

/* A slot nobody reclaimed within sv_rejoin_minutes is given up, and the map's own leave rules take over. */
void SV_RejoinFrame(void) {
    uint32_t const hold = SV_RejoinMinutes() * 60000u;

    if (sv.state != ss_game || !svs.rejoin.game) return;
    FOR_LOOP(i, MAX_PLAYERS) {
        rejoinSlot_t const *slot = &svs.rejoin.players[i];
        if (slot->away && svs.realtime - slot->since > hold) SV_RejoinGiveUp(i);
    }
}
