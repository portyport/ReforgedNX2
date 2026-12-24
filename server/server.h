#ifndef server_h
#define server_h

#include "../common/common.h"
#include "game.h"
#include "common/server_api.h"

#include "../common/mpq.h"
#include "../common/replay.h"
#include "sv_configstrings.h"
#include "sv_snapshot_memo.h"
#include "sv_sound_playback.h"

#define EDICT_NUM(n) ((edict_t *)((string_t)ge->edicts + ge->edict_size*(n)))
#define NUM_FOR_EDICT(e) (uint32_t)(((string_t)(e)-(string_t)ge->edicts) / ge->edict_size)

#define BZ_SIGNON_SIZE NETCHAN_DATAGRAM_SIZE // bytes; one unfragmented datagram per remote startup batch
#define BZ_CLIENT_ZOMBIE_MSEC 2000 // milliseconds; Quake 2 disconnect grace period before a client slot can be reused
#define BZ_LOBBY_TIMEOUT_MSEC 45000 // milliseconds; retail 1.29 dropped a silent LAN lobby guest after 43-49 s
#define BZ_RESTART_NOTICE_MSEC 500 // milliseconds between two notices of a map change to a client that missed it; below
                                   // CL_RESTART_GUARD_MSEC, so a client never takes a late copy for a second restart
#define BZ_GAME_TIMEOUT_MSEC 20000 // milliseconds; a playing UDP client acknowledges 10 snapshots a second, so 20 s of
                                   // silence means its game is gone (the client itself gives up after 10 s)

/* Loopback accepts engine-sized messages; a UDP or EOS datagram must fit BZ_SIGNON_SIZE with its netchan header. */
static inline uint32_t SV_DatagramLimit(struct netchan const *chan) { return chan->remote_address.type == NA_LOOPBACK ? chan->message.maxsize : MIN(chan->message.maxsize, BZ_SIGNON_SIZE - (Netchan_IsSequenced(chan) ? NETCHAN_HEADER_SIZE : 0)); }
/* Room for a startup reply. The next packet also carries the pending reliable message (a resend of the one in flight,
 * or the new batch the reply joins) in front of it, so that comes off the datagram budget; it used to be added on top. */
static inline uint32_t SV_SignonLimit(struct netchan const *chan) {
    uint32_t const limit = SV_DatagramLimit(chan), pending = chan->inflight_length + chan->reliable.cursize;
    return chan->remote_address.type == NA_LOOPBACK ? limit : limit - MIN(limit, pending);
}

KNOWN_AS(client_frame, clientFrame_t);
KNOWN_AS(client, client_t);

typedef enum {
    ss_dead, // no map loaded
    ss_lobby, // LAN pregame lobby
    ss_loading, // spawning level edicts
    ss_game, // actively running
    ss_cinematic,
    ss_demo,
    ss_pic
} serverState_t;

typedef enum {
    cs_free,
    cs_zombie,    /* gone; its slot waits a moment before another takes it */
    cs_connected, /* has a slot and loads the map */
    cs_spawned    /* plays */
} clientState_t;

struct client_s {
    player_t ps; // communicated by server to clients
    int ping;
    /* the game module's own fields follow */
};

struct edict_s {
    entityState_t s;
    gameClient_t *client;
    pathTex_t *pathtex;
    float collision;
    box2_t bounds;
    uint32_t svflags;
    uint32_t selected;
    uint32_t areanum;
    link_t area;
    bool inuse;
    box2_t areabounds;
};

struct client_frame {
    player_t ps;
    uint32_t num_entities;
    uint32_t first_entity;        // into the circular sv_packet_entities[]
    uint32_t framenum;            // sv.framenum this snapshot was built for (a delayed observer's: then, sv_delay.c)
    uint32_t time;                // sv.time of that frame, which its svc_frame header names
    bool valid;
};

struct client {
    struct client_frame frames[UPDATE_BACKUP];
    struct netchan netchan;
    clientState_t state;
    edict_t *edict; // EDICT_NUM(clientnum+1)
    uint32_t lastframe;           // frame the client is known to hold: its newest acknowledged frame, or the last one sent on loopback
    uint32_t built_frames;        // snapshots built for this client; (built_frames - 1) & UPDATE_MASK is the newest slot
    struct { uint32_t slot, ordinal; } delta_base; // where the frame named by lastframe lives, and when it was built
    struct { uint32_t sequence, framenum, slot, ordinal; } sent_frames[UPDATE_BACKUP * 4]; // netchan packet -> snapshot it carried
    uint32_t rate_clear_msec;     // svs.realtime when this client's modem link has drained its last snapshot
    uint32_t playernum;
    uint32_t view;                // which machine of its player this is, from begin: 0 the first, then 1.. on a shared seat
                                  // (game_export.ClientView: each keeps its own camera and selection)
    uint32_t lobby_slot;
    uint32_t drop_time;
    uint32_t lastmessage;         // svs.realtime of the last packet accepted from this client; lobby timeout
    uint32_t connect_attempt;     // UDP connection attempt, unchanged across lobby-to-game signon
    uint32_t restart_notice;      // svs.realtime a client that missed a map change may be told again; 0 before any
    bool start_burst;             // the HUD its begin authored is still on the reliable stream (SV_GameMessage)
    char userinfo[256];
    UINAME name;
    PATHSTR map_ready_path;       // lobby map this client confirmed with "mapready" (matching the host's CRC-32)
    uint32_t map_percent;         // last map download progress the client reported, for the lobby announcements
    uint32_t loading_percent;     // last game loading progress the client reported (CS_LOADING_PROGRESS)
    struct { uint32_t start, end; } queued_frame; // netchan.message bytes of the snapshot last queued (sv_replay.c)
    bool full_vision;             // a replay recorder view: the snapshot holds what the game shows anyone
};

/* One LAN player's claim on its game slot (sv_lan.c, docs/architecture/network.md "LAN rejoin"). A remote player gets
 * a token when it first begins; while it is away the slot waits, and only a connect carrying this game, token and name
 * takes it back. Indexed by map player number; svs.rejoin is reset when a game starts. */
typedef struct {
    uint64_t token;             // 0: no remote player has begun in this slot
    UINAME name;                // the player's sanitized name, which a rejoin must repeat
    uint32_t lobby_slot;        // restored on the rejoining client_t
    uint32_t client;            // index of the client_t holding the slot (playing or rejoining), MAX_CLIENTS if none
    uint32_t since;             // svs.realtime when lost or last claimed by a rejoin; the hold counts from it
    netadr_t address;           // where it last began from; an Internet (NA_EOS) player's transport admits it while held
    uint32_t delay;             // milliseconds a late observer on this map player watches behind the game (sv_delay.c)
    bool away, gone;            // away: the slot waits for its player; gone: given up, rejoins are refused
} rejoinSlot_t;

extern struct server_static {
    struct client clients[MAX_CLIENTS];
    lobbyState_t lobby;
    /* LAN rejoin (sv_lan.c); game is this game's id, 0 outside a game. */
    struct { uint64_t game; rejoinSlot_t players[MAX_PLAYERS]; } rejoin;
    uint64_t lan_session;         /* unique 64-bit id of the active lobby/match for multi-interface browser dedup; 0 when dead */
    entityState_t *client_entities;
    bool initialized;
    uint32_t num_clients;
    uint32_t num_client_entities;
    uint32_t next_client_entities;
    uint32_t realtime;
    uint32_t send_pass;           /* SV_SendClientMessages calls so far: what a snapshotMemo_t is valid for */
} svs;

typedef enum {
    SHAPETYPE_BOX,
    SHAPETYPE_PLANE,
    SHAPETYPE_SPHERE,
    SHAPETYPE_CYLINDER,
} MODELCOLLISIONSHAPETYPE;

extern struct server {
    serverState_t state;
    PATHSTR name;
    PATHSTR configstrings[MAX_CONFIGSTRINGS];
    PATHSTR sound_aliases[MAX_SOUNDS];
    bool syncstrings[MAX_CONFIGSTRINGS];
    bool strings_synced; /* Last live scan queued every nonempty slot, with no writes since. */
    uint32_t framenum;
    uint32_t time;
    bool paused;
    uint32_t next_frame_msec; /* real-time deadline for the next simulation frame */
    uint32_t pause_msec; /* wall-clock accumulator used only for paused keepalive snapshots */
    /* Multiplayer start: nobody plays until every player has loaded (SV_HoldForLoadingPlayers). */
    bool loading_hold;           /* this frame: still waiting; spawned clients get no snapshots yet */
    bool loading_released;       /* every player loaded (or the wait timed out); later joins never pause */
    bool defer_unicast;          /* coalesce PF_Unicast payloads into the frame/begin packet instead of flushing each */
    struct { edict_t *ent; int32_t view; } unicast_view; /* game_import.UnicastView: unicasts to ent reach its view's
                                                          * machine only; ent NULL while the game names none */
    client_t *command_client;    /* client whose ClientCommand is running now; NULL outside SV_ExecuteUserCommand */
    uint32_t loading_wait_start; /* svs.realtime when the wait began, for sv_load_wait_ms */
    uint32_t load_gone;          /* bit per player number: a loaded save's player nobody took, who leaves at the first
                                  * frame (sv_lobby_load.c) */
    uint32_t keepalive; /* real-time deadline for connected clients without gameplay snapshots */
    entityState_t *baselines;
    sizeBuf_t loading; /* retained compressed loading layout for initial and late connections */
    uint16_t loading_end[3]; /* first gameplay index in each loading media pool: models, images, fonts */
    sizeBuf_t multicast;
    uint8_t multicast_buf[MAX_MSGLEN];
} sv;

/* Match Quake II's "never get more than one tic behind" scheduler policy.
 * A long blocking client/map-loading hitch is wall-clock time, not simulation
 * work that should later be replayed at render-loop speed. Preserve normal
 * sub-tick lateness, but rebase a deadline that is more than one fixed step
 * overdue before running the next game frame. */
static inline uint32_t SV_ClampSimulationDeadlineStep(uint32_t realtime, uint32_t deadline, uint32_t step) {
    if (realtime >= deadline && realtime - deadline > step) {
        return realtime;
    }
    return deadline;
}

static inline uint32_t SV_ClampSimulationDeadline(uint32_t realtime, uint32_t deadline) {
    return SV_ClampSimulationDeadlineStep(realtime, deadline, FRAMETIME);
}

extern struct game_export *ge;

// sv_init.c
void SV_StartLobby(cstring_t mapFilename);
bool SV_StartLocalLobby(cstring_t mapFilename);
void SV_Map(cstring_t pFilename);
void SV_CreateBaseline(void);
bool SV_LoadGame(cstring_t name, cstring_t map);
bool SV_GetScriptSaveMap(cstring_t name, string_t map, uint32_t map_size);
bool SV_LoadScriptGame(cstring_t name, cstring_t map);
bool SV_GetSaveMap(cstring_t name, string_t map, uint32_t map_size);
void SV_ClientConnect(void);
client_t *SV_AllocClientSlot(uint32_t *clientnum);
#include "sv_reconnect.h"
void SV_InitGame(void);
void SV_ReapZombieClients(void);
void SV_DropClient(client_t *cl);
void SV_LeaveClient(edict_t *ent);
bool SV_BuildLoadingScreen(void);
void SV_SendLoadingScreen(client_t *cl);
uint32_t SV_WriteLoadingPage(client_t *cl, uint32_t at);
uint32_t SV_LoadingEnd(void);
client_t *SV_FindClientByAddr(netadr_t const *from);
void SV_DirectConnect(netadr_t const *from, cstring_t userinfo, uint32_t attempt);
void SV_ConnectionlessPacket(netadr_t const *from, sizeBuf_t *msg);
void SV_LanInfoText(char *out, size_t size);
uint64_t SV_RandomId(void);
void SV_LobbySetConfig(uint32_t speed, uint32_t slots, cstring_t map_name);
/* LAN map transfer (sv_lan.c). */
void SV_MapTransferRequest(netadr_t const *from, uint32_t offset);
void SV_MapTransferReset(void);
/* One window of a file sent in the map transfer's pieces (sv_lan.c): the tag, the whole file's size and CRC-32, the
 * window's offset and length, and its bytes. */
typedef struct { cstring_t tag; uint32_t size, crc, offset, length; uint8_t const *bytes; } xferWindow_t;
void SV_XferSend(netadr_t const *to, xferWindow_t const *win);
client_t *SV_ClientForAddress(netadr_t const *from);
// sv_savexfer.c
uint32_t SV_SendStorage(gameStorageKind_t kind, cstring_t name, uint32_t clients);
void SV_StorageTransferRequest(netadr_t const *from, uint32_t offset);
void SV_StorageTransferDrop(client_t const *client);
void SV_StorageTransferReset(void);
bool SV_ReplayTransferPending(uint32_t since);
void SV_SaveReady_f(client_t *client, int argc, cstring_t *argv);
bool SV_LobbyMapsReady(void);
void SV_LobbyUpdateWaiting(void);
void SV_MapReady_f(client_t *client, int argc, cstring_t *argv);
void SV_MapProgress_f(client_t *client, int argc, cstring_t *argv);
/* LAN and Internet rejoin (sv_lan.c): slots held for players whose game crashed, and the tokens that take them back.
 * A remote player on UDP (LAN) or EOS P2P (Internet) holds a slot; loopback is the host's own player. */
static inline bool SV_RejoinRemote(netadr_t const *a) { return a->type == NA_IP || a->type == NA_EOS; }
void SV_RejoinReset(bool new_game);
bool SV_RejoinRequested(cstring_t userinfo);
uint32_t SV_RejoinFind(cstring_t userinfo, cstring_t *reason);
void SV_RejoinRefuse(netadr_t const *from, uint32_t attempt, cstring_t reason);
void SV_RejoinClaim(uint32_t player, uint32_t clientnum);
void SV_RejoinBegin(client_t *cl);
void SV_RejoinDrop(client_t *cl);
void SV_RejoinLeave(client_t *cl);
void SV_RejoinFrame(void);
/* Joining a running game to watch it (sv_observe.c); the client_t a remote connect gets, and its reply (sv_init.c). */
uint32_t SV_ObserverNumber(void);
bool SV_ObserveRequested(cstring_t userinfo);
void SV_ObserveConnect(netadr_t const *from, cstring_t userinfo, uint32_t attempt);
bool SV_ObserveGame(string_t id, uint32_t size);
void SV_ObserveAdvertise(void);
client_t *SV_RemoteClient(netadr_t const *from, cstring_t userinfo, uint32_t attempt);
void SV_ReplyConnect(client_t const *cl);
void SV_LobbySetSlot(uint32_t slot, lobbySlot_t const *config);
void SV_LobbySetOptions(uint32_t options);
void SV_LobbyInit(cstring_t mapFilename);
void SV_LobbyClientInit(client_t *cl, cstring_t userinfo);
cstring_t SV_UserinfoValue(cstring_t userinfo, cstring_t key, string_t out, uint32_t out_size);
void SV_UserinfoName(cstring_t userinfo, string_t out, uint32_t out_size);
void SV_LobbyRemoveClient(uint32_t clientnum);
bool SV_LobbyAssignClient(uint32_t clientnum, bool host);
bool SV_LobbyAssignClientToSlot(uint32_t clientnum, uint32_t slotnum);
void SV_ApplyLobbySettings(mapInfo_t *info);
void SV_LobbyMovePlayerToTeam(mapInfo_t *info, uint32_t player, uint32_t team);
void SV_LobbyBroadcastSetup(void);
void SV_LobbyWriteSetup(client_t *cl);
void SV_LobbyAddCommands(void);
/* The start countdown (sv_lobby_countdown.c): Start, one step per server frame, what a running count refuses. */
bool SV_LobbyStartCountdown(void);
void SV_LobbyCountdown_f(void);
void SV_LobbyCountdownFrame(void);
/* server/sv_lobby_load.c */
bool SV_LobbyLoad(cstring_t name);
void SV_LobbyLoad_f(void);
uint32_t SV_LobbyLoadGone(void);
void SV_LoadedPlayersGone(void);
bool SV_LobbyCountdownAllows(lobbySlot_t const *old, lobbySlot_t const *config);
/* Each player's own slot (sv_lobby_picks.c): what the host's game leaves open, a guest's lobby_pick. */
void SV_LobbySetPicks(uint32_t teams, uint32_t const *picks, uint32_t count);
bool SV_LobbyPick(uint32_t clientnum, lobbySlot_t const *pick);
uint32_t SV_LobbyFreeColor(uint32_t slotnum);
void SV_LobbyPicks_f(void);
void SV_LobbyPickClient_f(client_t *cl, int argc, cstring_t *argv);
bool SV_LobbySeat(uint32_t clientnum, uint32_t team);
void SV_LobbySeatClient_f(client_t *cl, int argc, cstring_t *argv);
void SV_BuildClientFrame(client_t *client);
void SV_BuildClientFrameFrom(client_t *client, snapshotMemo_t const *memo);
void SV_SendClientDatagram(client_t *client);
void SV_QueueFrameForClient(client_t *client);
void SV_QueueFrameWithDatagram(client_t *client, uint8_t const *data, uint32_t size);
uint32_t SV_WriteFrameToClient(client_t *client);
uint32_t SV_TransmitFrame(client_t *client, uint32_t sequence);
entityState_t *SV_NextClientEntity(void);
/* The broadcast delay of a late observer (sv_delay.c): its line, where the game's messages to a client go, its turn. */
void SV_DelayBegin(client_t *cl);
void SV_DelayStop(client_t const *cl);
bool SV_Delayed(client_t const *cl);
sizeBuf_t *SV_ClientMessage(client_t *cl, uint32_t size);
sizeBuf_t *SV_GameMessage(client_t *cl, uint32_t size);
void SV_StartBurst(client_t *cl);
sizeBuf_t *SV_DelayConfigStrings(client_t *cl);
uint32_t SV_DelaySend(client_t *cl);
bool SV_ClientLinkBusy(client_t const *client);
void SV_AcknowledgeFrames(client_t *client);
void SV_ResetDeltaBase(client_t *client);
void SV_SetPaused(bool paused);
bool SV_HoldForLoadingPlayers(void);
void SV_PublishLoadingProgress(void);
bool SV_HasExternalControl(void);
bool SV_NeedsFrame(void);
bool SV_RequestMap(cstring_t map);
void SV_RequestQuit(void);
void SV_ClearSessionRequests(void);
void SV_ParseClientMessage(sizeBuf_t *msg, client_t *client);
int SV_ModelIndex(cstring_t name);
int SV_SoundIndex(cstring_t name);
int SV_SoundIndexAlias(cstring_t name, cstring_t alias);
client_t *SV_ClientForEntityRecipient(edict_t *ent);
client_t *SV_ClientForEdictRecipient(edict_t *ent);
bool SV_ClientHearsSound(client_t const *client, edict_t const *ent, vec3_t const *origin);
/* Every spawned connection on the seat (game client edict) `seat`: a player may be played from several machines at once
 * (a LOBBY_TEAM_SHARED row), and each gets what the game sends that player. */
#define FOR_SEAT_CLIENTS(seat, cl) \
    for (client_t *cl = svs.clients; cl < svs.clients + svs.num_clients; cl++) \
        if (cl->state == cs_spawned && cl->edict == (seat))
bool SV_SeatShared(client_t const *cl);
void SV_ClientView(client_t const *cl, clientViewEvent_t event);
bool SV_ClientIsLocal(edict_t const *ent);
uint32_t SV_ClientPlayerNumber(client_t const *cl);
void PF_Unicast(edict_t *ent);
void PF_UnicastView(edict_t *ent, int32_t view);
cstring_t PF_ViewName(edict_t *ent, int32_t view);
void SV_StartSoundPolicy(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume,
                         float attenuation, float timeofs, soundPolicy_t const *policy);
void SV_StartSound(vec3_t const *origin, edict_t *ent, int channel, int sound_index, float volume, float attenuation,
                   float timeofs);
void SV_MinimapPing(edict_t *ent, vec2_t const *position, float duration, color32_t color, uint32_t flags);
int SV_ImageIndex(cstring_t name);
int SV_FontIndex(cstring_t name, uint32_t fontSize);
//void SV_LoadModels(void); // model animation data is loaded lazily by game modules now

// sv_game.c
void SV_WritePayload(sizeBuf_t *msg, uint8_t opcode, sizeBuf_t const *payload);
void SV_Multicast(vec3_t const *origin, multicast_t to);
void SV_InitGameProgs(void);
void PF_error(cstring_t fmt, ...) __attribute__((noreturn, format(printf, 1, 2))); /* the game module's gi.error */

// sv_user.c
void SV_ExecuteUserCommand(sizeBuf_t *msg, client_t *client);
void SV_LobbyBroadcastChat(cstring_t sender, cstring_t text);
void SV_LobbyBroadcastChatFrom(uint32_t sender_client, cstring_t sender, cstring_t text);
void SV_LobbySayHost(cstring_t text);

/* Unit UI data requests (Phase 8) */
void SV_HandleUnitUIRequest(client_t *client, sizeBuf_t *msg);

// sv_world.c
/* Opt-in BZ_PROFILE_SPATIAL counters for event-driven spatial maintenance.
 * Without the compile flag the returned counters remain zero. */
typedef struct {
    uint64_t link_calls, unchanged_links, rebuilt_links;
    uint64_t area_queries, area_candidates;
} svSpatialProfile_t;
void SV_ResetSpatialProfile(void);
svSpatialProfile_t SV_GetSpatialProfile(void);
void SV_LinkEntity(edict_t *ent);
void SV_UnlinkEntity(edict_t *ent);
uint32_t SV_AreaEdicts(box2_t const *area, edict_t * *list, uint32_t maxcount, bool (*pred)(edict_t const *));
void SV_ClearWorld(void);

void SV_SaveNamed(cstring_t name, bool multiplayer);

// sv_replay.c: the replay recorder (docs/architecture/replays.md)
void SV_ReplayArm(void);
void SV_ReplayFrame(void);
void SV_ReplayDatagram(client_t const *client, uint8_t const *data, uint32_t size);
snapshotMemo_t *SV_ReplayMemo(client_t const *client);
void SV_ReplayDropClient(client_t const *client);
bool SV_ReplayComputerEvents(edict_t const *ent, uint8_t const *data, uint32_t size);
void SV_ReplayConfigString(uint32_t index);
void SV_ReplayKeep(client_t const *client, uint8_t const *data, uint32_t size);
bool SV_ReplayCapture(edict_t const *ent, uint8_t const *data, uint32_t size);
void SV_ReplayStop(void);
replayWriter_t *SV_ReplayRecording(void);
bool SV_ReplayFinish(void);
#endif
