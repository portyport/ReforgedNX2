/*
 * replay.h — the replay file: what the server sent each player, recorded so a game can be watched again with seek,
 * rewind and speed (docs/architecture/replays.md).
 *
 * A replay is a fixed-size header (map, date, length, the lobby's players, the recorded perspectives) followed by
 * one raw-deflate stream of records. A record is an 8-byte head (type, perspective, view, reserved, u32 size) and its
 * payload: server messages exactly as a client parses them (svc_configstring, svc_frame, svc_layout, ...). The
 * server writes it (server/sv_replay.c), and so does a guest's client for the game it plays on another machine
 * (client/cl_replay_record.c); the client plays it (client/cl_replay.c) and the menu lists it. Nothing in
 * it is game-specific: a perspective is a connected player, a view is the vision its snapshots were built with.
 */
#ifndef replay_h
#define replay_h

#include "shared.h"
#include "net.h"

#define BZ_REPLAY_MAGIC MAKEFOURCC('O', 'W', 'R', 'P') // the first four bytes of every replay file
/* replay file format; v1: the first; v2: REPLAY_FLAG_GUEST, a file may hold its perspective's fog view alone, which a
 * v1 reader would offer full vision of and show nothing; v3: each perspective's flags (REPLAY_PERSPECTIVE_COMPUTER) in
 * the header; v4: STATE records at each keyframe, where a seek starts; v5: playerState_t.viewlocal in
 * the player deltas; v6: RESOURCES records. A reader refuses any other version. */
#define BZ_REPLAY_VERSION 6
#define BZ_REPLAY_CHUNK (MAX_MSGLEN / 2) // bytes; a signon or begin record is cut into records of at most this much
#define BZ_REPLAY_HEADER_SIZE 8192 // bytes; padded so closing can rewrite it in place; the largest header is ~5.3 KB
#define BZ_REPLAY_RECORD_HEAD 8 // bytes; [u8 type][u8 perspective][u8 view][u8 reserved][u32 payload size]
#define BZ_REPLAY_MAX_PERSPECTIVES 24 // perspectives a file holds; 1.29.2's player count, one per human player
#define BZ_REPLAY_MAX_PLAYERS 28 // lobby rows a header lists; MAX_PLAYERS, neutrals included
#define BZ_REPLAY_KEYFRAME_MSEC 10000 // game ms between full snapshots of every view; a seek decodes at most this much
#define BZ_REPLAY_KEYFRAME_STAGGER 400 // game ms between two perspectives' keyframes; 24 of them fit the interval
#define BZ_REPLAY_DIR "replays" // under the home directory (FS_HomePath)
#define BZ_REPLAY_LAST "LastReplay.owr" // the most recent game, replaced when the next one ends
#define BZ_REPLAY_EXTENSION ".owr" // Open Work Work replay
/* The player number a full view's visibility is asked for (game_export.CanSeeEntity): past every real player, so the
 * game answers as for an observer who sees whatever it shows anyone (WC3: no fog, no stand-in map markers). */
#define BZ_REPLAY_OBSERVER MAX_PLAYERS // player number; one past the last player, neutrals included

/* The vision a perspective's snapshots were built with. Both views of a perspective share its events (HUD, fog of
 * war, sounds), so the viewer can switch between them without losing the player's interface. */
typedef enum {
    REPLAY_VIEW_FOG,  /* what the player saw: the game's visibility for that player */
    REPLAY_VIEW_FULL, /* every entity the game shows anyone (PLAYER_OBSERVER), in that player's presentation */
    REPLAY_NUM_VIEWS
} replayView_t;

/* Record types in the deflate stream. The time of every record is the game time of the TICK before it. */
typedef enum {
    REPLAY_REC_NONE,
    REPLAY_REC_SIGNON,   /* every configstring and baseline when recording began; perspective-free, first record */
    REPLAY_REC_TICK,     /* [u32 game time][u32 server frame]: a new server frame starts */
    REPLAY_REC_BEGIN,    /* a perspective's client began (or rejoined): every configstring at that moment */
    REPLAY_REC_EVENTS,   /* what the server sent that perspective's client, snapshots excluded */
    REPLAY_REC_FRAME,    /* one view's snapshot (svc_frame ... svc_packetentities), delta against its previous one */
    REPLAY_REC_KEYFRAME, /* one view's full snapshot: where a seek starts decoding that view */
    /* A perspective's lasting client state before its keyframes (a run of records): the configstrings changed since
     * the signon, its HUD layers, windows and other kept messages, and what the game writes again (WC3: fog plane,
     * music). A seek applies the signon and the latest STATE, then the events after it, never what came before. */
    REPLAY_REC_STATE,
    /* A perspective's replayResources_t, for the panel that shows every player's (client/cl_replay_observer.inc): when
     * they changed, at most once a second, and with each keyframe. No client applies it. */
    REPLAY_REC_RESOURCES,
    REPLAY_NUM_RECORDS
} replayRecord_t;

#define REPLAY_FLAG_COMPLETE 1 // the recording was closed normally; otherwise the stream ends at its last flush
/* Recorded by a guest's client from what the host sent it (client/cl_replay_record.c): one perspective, its own fog
 * view (REPLAY_VIEW_FOG) and no full view. */
#define REPLAY_FLAG_GUEST 2

/* One lobby row of the recorded game, for the replay list: the server's lobbySlot_t at the start. */
typedef struct {
    uint32_t type, race, team, color, map_player; /* lobbySlotType_t, playerRace_t and the rest as in lobbySlot_t */
    UINAME name;
} replayPlayer_t;

/* A computer player's perspective (server/sv_replay.c): no client plays it, so its events are only what the game sent
 * its entity (its fog of war) and every client's configstrings and multicasts, and it has its fog view alone. */
#define REPLAY_PERSPECTIVE_COMPUTER 1

/* One recorded perspective: a player whose stream and snapshots are in the file. */
typedef struct {
    uint32_t player; /* the player number its snapshots were built for (playerState number) */
    uint32_t flags;  /* REPLAY_PERSPECTIVE_* */
    UINAME name;
} replayPerspective_t;

/* The file header. Written at the start and rewritten in place when the recording closes. */
typedef struct {
    uint32_t version, protocol, flags;
    uint32_t start, duration; /* game time of the first TICK and the game ms from it to the last */
    uint32_t ticks;
    int64_t date;             /* seconds since the epoch when recording began */
    PATHSTR map;              /* the map archive (CS_WORLD) */
    UINAME map_name;          /* the lobby's map name, empty outside a lobby */
    uint32_t num_players, num_perspectives;
    replayPlayer_t players[BZ_REPLAY_MAX_PLAYERS];
    replayPerspective_t perspectives[BZ_REPLAY_MAX_PERSPECTIVES];
} replayHeader_t;

#define BZ_REPLAY_OUTPUT_SIZE 65536 // bytes; one deflate output buffer, also the largest queued write

/* The recording thread owns deflate. Between open and drain only the optional output worker touches the file. */
typedef struct {
    FILE *file;
    struct replayOutput *output;
    void *zs;             /* z_stream */
    uint8_t *out;         /* deflate output buffer */
    uint64_t written;     /* uncompressed record bytes */
    bool failed;          /* a write or deflate call failed; the file is dropped at close */
} replayWriter_t;

/* A recording in progress: LastReplay.owr.part being written and what its header will say when it closes. Owned by
 * the server's recorder (server/sv_replay.c) and a guest client's (client/cl_replay_record.c), each on its own
 * thread; common/replay_record.c writes the parts both record alike. */
typedef struct {
    replayWriter_t writer;
    replayHeader_t header;
    PATHSTR part, path;
    uint32_t tick_frame;                              /* server frame of the last TICK written */
    bool ticked;                                      /* a TICK has been written */
    cstring_t (*configstring)(uint32_t index);        /* what a client is sent for a configstring ("" for none) */
    entityState_t const *(*baseline)(uint32_t number); /* the signon's baseline of an entity, NULL for none */
    sizeBuf_t work;
    uint8_t work_buf[MAX_MSGLEN];                     /* signon and begin records are composed here */
} replayRecording_t;

/* One record of a loaded replay, in file order. */
typedef struct {
    uint32_t offset, size, time; /* payload offset in replay_t.data, its size, the game time of its tick */
    uint8_t type, perspective, view;
} replayEntry_t;

/* A replay loaded for playback: the header, every record inflated into memory and indexed. */
typedef struct {
    replayHeader_t header;
    uint8_t *data;
    uint32_t size;
    ARRAY(replayEntry_t, entries);
} replay_t;

/* A RESOURCES record: PLAYERSTATE_RESOURCE_GOLD, LUMBER, FOOD_USED and FOOD_CAP of the perspective's player. */
typedef struct { uint32_t gold, lumber, food_used, food_cap; } replayResources_t;
#define BZ_REPLAY_RESOURCES_MSEC 1000 // game ms between two RESOURCES records of a perspective, keyframes aside

/* Called with each payload a client applies, in order. */
typedef void (*replayVisit_t)(replayEntry_t const *entry, uint8_t const *data, void *ctx);

/* Whether the file holds `view` of perspective p: every perspective has its fog view, a client's of a server's
 * recording its full view too. */
static inline bool Replay_HasView(replayHeader_t const *hdr, uint32_t p, replayView_t view) {
    return p < hdr->num_perspectives && (view == REPLAY_VIEW_FOG || (view == REPLAY_VIEW_FULL &&
           !(hdr->flags & REPLAY_FLAG_GUEST) && !(hdr->perspectives[p].flags & REPLAY_PERSPECTIVE_COMPUTER)));
}

bool Replay_Create(replayWriter_t *w, cstring_t path, replayHeader_t const *hdr);
void Replay_Write(replayWriter_t *w, replayRecord_t type, uint32_t perspective, uint32_t view, void const *data,
                  uint32_t size);
void Replay_Flush(replayWriter_t *w);
bool Replay_Close(replayWriter_t *w, replayHeader_t const *hdr);

/* replay_output.c: a server recording queues compressed blocks. A zero size requests an ordered file flush. */
void Replay_StartOutput(replayWriter_t *w);
void Replay_Output(replayWriter_t *w, uint32_t size);
void Replay_DrainOutput(replayWriter_t *w);

void Replay_LobbyPlayers(replayHeader_t *hdr, lobbyState_t const *lobby);
bool Replay_Begin(replayRecording_t *rec, replayHeader_t const *hdr);
void Replay_Tick(replayRecording_t *rec, uint32_t time, uint32_t framenum);
void Replay_WriteWork(replayRecording_t *rec, replayRecord_t type, uint32_t perspective);
void Replay_WriteConfigStrings(replayRecording_t *rec, replayRecord_t first, replayRecord_t rest, uint32_t perspective);
void Replay_WriteSignon(replayRecording_t *rec, sizeBuf_t const *loading, uint32_t num_entities);
bool Replay_End(replayRecording_t *rec, bool multiplayer);

bool Replay_ReadHeader(cstring_t path, replayHeader_t *hdr);
bool Replay_Copy(cstring_t from, cstring_t to);
bool Replay_Load(replay_t *rp, cstring_t path);
void Replay_Free(replay_t *rp);
uint32_t Replay_Seek(replay_t const *rp, uint32_t perspective, uint32_t view, uint32_t time, replayVisit_t visit,
                     void *ctx);
uint32_t Replay_Advance(replay_t const *rp, uint32_t cursor, uint32_t perspective, uint32_t view, uint32_t until,
                        replayVisit_t visit, void *ctx);
uint32_t Replay_BeginTime(replay_t const *rp, uint32_t perspective);
bool Replay_Resources(replay_t const *rp, uint32_t cursor, uint32_t perspective, replayResources_t *out);

#endif
