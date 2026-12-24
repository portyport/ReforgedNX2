/*
 * cl_replay_record.c — a guest's own replay of the game it plays on another machine (docs/architecture/replays.md,
 * issue #637).
 *
 * The server records the games it runs (server/sv_replay.c); a guest's client records what the host sent it, in the
 * same format, so the replay viewer plays it: one perspective, this player's, with its fog view only
 * (REPLAY_FLAG_GUEST). Its events are the messages received with their snapshot cut out, as the server's netchan tap
 * records them. A snapshot is not kept as it came: the host deltas against the newest frame this client acknowledged,
 * which a viewer that sought to a keyframe never decoded. Each snapshot the parser applied is written again from the
 * client's entity table, against the previous one written and in full every BZ_REPLAY_KEYFRAME_MSEC, with the game
 * datagram's bytes as they came. The signon is what the client holds when the file opens: its configstrings, the
 * loading screen kept from the signon and the entity baselines. Nothing here decodes a message beyond its type byte:
 * the parser does, and calls the hooks below (CL_ParseServerMessage).
 *
 * Recording starts with the first message after the map is loaded in a game on another machine, when sv_replay is on
 * (the host's option); what arrives before the first snapshot waits in memory until that snapshot opens the file. It
 * ends when the host offers its replay (svc_save_offer of GAME_STORAGE_REPLAY, sent once the host's recording ended
 * with the score screen) or the client leaves the game (CL_ClearState), and becomes LastReplay.owr, which the host's
 * copy of the game replaces when it arrives. Everything runs on the client's thread.
 */
#include "client.h"
#include "cl_replay.h"
#include "common/game_storage.h"

#define CL_RECORD_FRAME_HEADER 13 // bytes; svc_frame, then frame, time and delta base as longs: the game datagram follows

/* Where this game's recording is. */
typedef enum {
    CL_RECORD_IDLE,    /* no game on another machine, or sv_replay is off */
    CL_RECORD_WAITING, /* the map is in: messages wait in `waiting` until the first snapshot opens the file */
    CL_RECORD_ON,      /* writing LastReplay.owr.part */
    CL_RECORD_DONE,    /* this game's recording ended (the host offered its replay); nothing until the next game */
} clRecordState_t;

/* A growing byte buffer (malloc'd). */
typedef struct {
    uint8_t *data;
    uint32_t size, cap;
} clRecordBytes_t;

/* The recorder; it lives from the first message after the map loaded to the end of the game. */
static struct {
    clRecordState_t state;
    replayRecording_t rec;
    lobbyState_t lobby;                       /* the last lobby setup: the header's players */
    clRecordBytes_t loading;                  /* the signon's loading screen, compressed as it came */
    clRecordBytes_t waiting;                  /* events before the first snapshot */
    sizeBuf_t const *msg;                     /* the message being parsed, NULL between messages */
    uint32_t cursor;                          /* msg's first byte not recorded yet */
    bool framing;                             /* inside a snapshot: svc_frame to svc_packetentities */
    uint32_t frame, datagram, datagram_end;   /* where its svc_frame and game datagram lie in msg */
    entityState_t *ents;                      /* the last snapshot written, by entity number (malloc'd) */
    uint32_t num_ents;
    player_t ps;                              /* its player state, with texts of its own (MSG_CopyPlayerState) */
    int32_t framenum;                         /* its server frame, -1 before the first */
    uint32_t next_keyframe;                   /* game time from which the next snapshot is written in full */
    uint8_t buf[MAX_MSGLEN];                  /* a snapshot is composed here */
} cl_rec;

static void CL_RecordAppend(clRecordBytes_t *b, void const *data, uint32_t size) {
    if (b->size + size > b->cap) {
        uint32_t const cap = MAX(b->size + size, b->cap * 2);
        uint8_t *grown = realloc(b->data, cap);
        if (!grown) {
            fprintf(stderr, "CL_Record: out of memory; %u bytes the replay needs are lost\n", (unsigned)size);
            return;
        }
        b->data = grown, b->cap = cap;
    }
    memcpy(b->data + b->size, data, size);
    b->size += size;
}

static void CL_RecordFree(clRecordBytes_t *b) { free(b->data), *b = (clRecordBytes_t){ 0 }; }

static cstring_t CL_RecordConfigString(uint32_t index) { return cl.configstrings[index]; }

/* A baseline the signon gave (CL_ParseBaseline leaves at least its scale set); a cleared one was never sent. */
static entityState_t const *CL_RecordSignonBaseline(uint32_t number) {
    static entityState_t const none;
    return memcmp(&cl.ents[number].baseline, &none, sizeof(none)) ? &cl.ents[number].baseline : NULL;
}

/* What the parser decodes an entity new to a snapshot against (CL_ReadPacketEntities). */
static entityState_t const *CL_RecordBaseline(uint32_t number) { return &cl.ents[number].baseline; }

static int CL_RecordByNumber(void const *a, void const *b) {
    return ((entityState_t const *)a)->number - ((entityState_t const *)b)->number;
}

/* The bytes of the message from the cursor to `end` are events of the perspective. */
static void CL_RecordEvents(uint32_t end) {
    uint8_t const *data = cl_rec.msg->data + cl_rec.cursor;
    if (end <= cl_rec.cursor) return;
    if (cl_rec.state == CL_RECORD_ON) Replay_Write(&cl_rec.rec.writer, REPLAY_REC_EVENTS, 0, 0, data, end - cl_rec.cursor);
    if (cl_rec.state == CL_RECORD_WAITING) CL_RecordAppend(&cl_rec.waiting, data, end - cl_rec.cursor);
    cl_rec.cursor = end;
}

/* Close this game's recording into LastReplay.owr and go to `next`. */
static void CL_RecordFinish(clRecordState_t next) {
    if (cl_rec.state == CL_RECORD_ON) {
        Replay_End(&cl_rec.rec, true);
        cl_rec.lobby.active = false; /* this game's lobby: a later game without one lists no players */
    }
    cl_rec.state = next, cl_rec.msg = NULL, cl_rec.framing = false;
    CL_RecordFree(&cl_rec.waiting);
    SAFE_DELETE(cl_rec.ents, free);
    cl_rec.num_ents = 0;
    MSG_CopyPlayerState(&cl_rec.ps, &(player_t){ 0 });
}

/* The first snapshot arrived: open the file with the signon, begin the perspective and write what waited. */
static void CL_RecordOpen(void) {
    replayHeader_t hdr = { .flags = REPLAY_FLAG_GUEST, .num_perspectives = 1 };
    sizeBuf_t const loading = { .data = cl_rec.loading.data, .maxsize = cl_rec.loading.size, .cursize = cl_rec.loading.size };
    hdr.perspectives[0].player = cl.playerstate.number;
    snprintf(hdr.perspectives[0].name, sizeof(hdr.perspectives[0].name), "%s", Cvar_String("name", ""));
    snprintf(hdr.map, sizeof(hdr.map), "%s", cl.configstrings[CS_WORLD]);
    Replay_LobbyPlayers(&hdr, &cl_rec.lobby);
    cl_rec.rec.configstring = CL_RecordConfigString, cl_rec.rec.baseline = CL_RecordSignonBaseline;
    if (!Replay_Begin(&cl_rec.rec, &hdr)) {
        CL_RecordFinish(CL_RECORD_DONE);
        return;
    }
    cl_rec.state = CL_RECORD_ON, cl_rec.framenum = -1;
    Replay_WriteSignon(&cl_rec.rec, &loading, MAX_CLIENT_ENTITIES);
    Replay_Tick(&cl_rec.rec, (uint32_t)cl.frame.servertime, (uint32_t)cl.frame.serverframe);
    Replay_WriteConfigStrings(&cl_rec.rec, REPLAY_REC_BEGIN, REPLAY_REC_EVENTS, 0);
    if (cl_rec.waiting.size)
        Replay_Write(&cl_rec.rec.writer, REPLAY_REC_EVENTS, 0, 0, cl_rec.waiting.data, cl_rec.waiting.size);
    CL_RecordFree(&cl_rec.waiting);
}

/* A player's text for a delta: the last one written unless it says something new, since the writer tells texts apart by
 * their address (MSG_GetBits). The client has none (NULL) where a full snapshot left out an empty text; a delta does
 * not tell of an emptied text either. */
static cstring_t CL_RecordText(cstring_t now, cstring_t last) {
    return !now || (last && !strcmp(now, last)) ? last : now;
}

/* Write the snapshot the parser just applied, from the client's entity table and player state. */
static void CL_RecordWriteSnapshot(void) {
    uint32_t const count = cl.num_active + cl.num_modelless;
    bool const key = cl_rec.framenum < 0 || (uint32_t)cl.frame.servertime >= cl_rec.next_keyframe;
    entityState_t *now = malloc(MAX(1u, count) * sizeof(*now));
    player_t const none = { 0 };
    player_t ps = cl.playerstate;
    sizeBuf_t msg;
    if (!now) {
        fprintf(stderr, "CL_Record: out of memory; frame %d is not in the replay\n", cl.frame.serverframe);
        return;
    }
    FOR_LOOP(i, count) {
        uint32_t const number = i < cl.num_active ? cl.active_entities[i] : cl.modelless_entities[i - cl.num_active];
        now[i] = cl.ents[number].current;
        now[i].number = (int)number; /* the table index is the identity, as CL_SaveFrameHistory keeps it */
    }
    qsort(now, count, sizeof(*now), CL_RecordByNumber);
    packetEntities_t const pe = { .from = { cl_rec.ents, cl_rec.num_ents, 0, key ? 0 : cl_rec.num_ents },
                                  .to = { now, count, 0, count }, .baseline = CL_RecordBaseline,
                                  .frame = (uint32_t)cl.frame.serverframe, .tag = "CL_Record" };
    if (key) {
        cl_rec.next_keyframe = (uint32_t)cl.frame.servertime + BZ_REPLAY_KEYFRAME_MSEC;
    } else {
        ps.name = (string_t)CL_RecordText(ps.name, cl_rec.ps.name);
        FOR_LOOP(i, PLAYERTEXT_COUNT) ps.texts[i] = CL_RecordText(ps.texts[i], cl_rec.ps.texts[i]);
    }
    SZ_Init(&msg, cl_rec.buf, sizeof(cl_rec.buf));
    MSG_WriteByte(&msg, svc_frame);
    MSG_WriteLong(&msg, cl.frame.serverframe);
    MSG_WriteLong(&msg, cl.frame.servertime);
    MSG_WriteLong(&msg, key ? -1 : cl_rec.framenum);
    MSG_Write(&msg, cl_rec.msg->data + cl_rec.datagram, cl_rec.datagram_end - cl_rec.datagram);
    MSG_WriteByte(&msg, svc_playerinfo);
    MSG_WriteDeltaPlayerState(&msg, key ? &none : &cl_rec.ps, &ps);
    MSG_WritePacketEntities(&msg, &pe);
    Replay_Write(&cl_rec.rec.writer, key ? REPLAY_REC_KEYFRAME : REPLAY_REC_FRAME, 0, REPLAY_VIEW_FOG, msg.data, msg.cursize);
    free(cl_rec.ents);
    MSG_CopyPlayerState(&cl_rec.ps, &ps);
    cl_rec.ents = now, cl_rec.num_ents = count, cl_rec.framenum = cl.frame.serverframe;
    if (key) Replay_Flush(&cl_rec.rec.writer); /* a crash keeps everything up to the last keyframe */
}

/* CL_ParseServerMessage begins a message: a game on another machine starts its recording once its map is in. */
void CL_RecordMessage(sizeBuf_t const *msg) {
    if (cl_rec.state == CL_RECORD_IDLE && !CL_ReplayActive() && cls.netchan.remote_address.type != NA_LOOPBACK &&
        cl.refresh_prepped && Cvar_Integer("sv_replay", 1))
        cl_rec.state = CL_RECORD_WAITING, cl_rec.framenum = -1;
    cl_rec.msg = msg, cl_rec.cursor = msg->readcount, cl_rec.framing = false;
}

/* Before the parser handles a command that starts at `start`: mark the snapshot's parts, and record what came before
 * a disconnect or the host's replay offer, which ends the recording (the host's own ended with the score screen). */
void CL_RecordCommand(uint8_t cmd, uint32_t start) {
    if (!cl_rec.msg || cl_rec.state == CL_RECORD_IDLE || cl_rec.state == CL_RECORD_DONE) return;
    if (cmd == svc_frame)
        cl_rec.framing = true, cl_rec.frame = start,
        cl_rec.datagram = start + CL_RECORD_FRAME_HEADER, cl_rec.datagram_end = 0;
    if (cmd == svc_playerinfo && cl_rec.framing) cl_rec.datagram_end = start;
    if (cmd == svc_disconnect) CL_RecordEvents(start);
    if (cmd == svc_save_offer && start + 1 < cl_rec.msg->cursize && cl_rec.msg->data[start + 1] == GAME_STORAGE_REPLAY)
        CL_RecordEvents(start), CL_RecordFinish(CL_RECORD_DONE);
}

/* The parser handled svc_packetentities: the snapshot is whole. The events before it carry its game time; an applied
 * snapshot is written, and the first opens the file. */
void CL_RecordSnapshot(bool applied) {
    if (!cl_rec.msg || !cl_rec.framing) return;
    /* The player part ends the game datagram. Without one, or behind a cut header, the datagram had the length of the
     * snapshot before, which reached past the message, or a negative one. */
    if (applied && cl_rec.datagram_end < cl_rec.datagram) {
        fprintf(stderr, "CL_Record: frame %d came without its player; it is not in the replay\n", cl.frame.serverframe);
        applied = false;
    }
    if (applied && cl_rec.state == CL_RECORD_WAITING) CL_RecordOpen();
    if (cl_rec.state == CL_RECORD_ON) Replay_Tick(&cl_rec.rec, (uint32_t)cl.frame.servertime, (uint32_t)cl.frame.serverframe);
    CL_RecordEvents(cl_rec.frame);
    if (applied && cl_rec.state == CL_RECORD_ON) CL_RecordWriteSnapshot();
    cl_rec.cursor = cl_rec.msg->readcount, cl_rec.framing = false;
}

/* The message ends: the rest of it is events, but a snapshot the parser left unfinished. */
void CL_RecordMessageEnd(void) {
    if (!cl_rec.msg) return;
    CL_RecordEvents(cl_rec.framing ? cl_rec.frame : cl_rec.msg->readcount);
    cl_rec.msg = NULL;
}

/* The signon's loading screen, whole and compressed: the viewer loads the map under it. */
void CL_RecordLoadingScreen(uint8_t const *data, uint32_t size) {
    cl_rec.loading.size = 0;
    CL_RecordAppend(&cl_rec.loading, data, size);
}

void CL_RecordLobby(lobbyState_t const *lobby) { cl_rec.lobby = *lobby; }

bool CL_RecordActive(void) { return cl_rec.state == CL_RECORD_ON; }

/* The client leaves its game or quits: the recording becomes LastReplay.owr. */
void CL_RecordStop(void) {
    CL_RecordFinish(CL_RECORD_IDLE);
    CL_RecordFree(&cl_rec.loading);
}
