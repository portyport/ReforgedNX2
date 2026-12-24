/*
 * sv_delay.c - the broadcast delay of an observer who joined a running game (issue #1261,
 * docs/games/warcraft-3/observers.md "Broadcast delay"). Beyond 1.29.2, which has no late observers.
 *
 * The game says how far behind the game a late observer watches (ge->ObserverSeat's delay), and the server keeps it on
 * that map player's rejoin slot, so a rejoin there waits as long. From the observer's begin on, what the server would
 * send it about the game goes into a delay line instead: what the game unicasts and multicasts it (HUD, chat, sounds,
 * pings: SV_ClientMessage), the game datagram, and the snapshot a builder client on its entity makes of the world as it
 * is now. One record goes in each time the server sends, and once the oldest is `delay` of real time old, one comes
 * out: the observer's client gets the snapshots and messages of that long ago through the ordinary frame path, with
 * the server's own acknowledgements, delta bases and rate limit. Nothing is simulated again. Real time, not game time,
 * so a pause reaches the observer when the delay has passed too.
 *
 * A record keeps its snapshot as a lossless delta against the record before (MSG_WritePacketEntities, and the player
 * state against the one before), so a minute costs the bytes that changed. Coming out, the deltas are applied to the
 * delayed world (world[], in[]), from which the observer's frame is written into its client's own frame ring.
 *
 * Configstrings set during the game are delayed too, in a part of the record of their own that comes out onto the
 * reliable stream, ahead of the messages and snapshot of their frame, which may name them: sent live, a model, icon or
 * hero name registered now told the observer a delay early what a player had just queued (#2210,
 * docs/architecture/fog-leaks.md). A multiplayer save, the world as it is now, is not offered to it (sv_savexfer.c).
 *
 * Not delayed: the rejoin token, and the observer's own camera: its view origin, angles and distance come from its
 * live player state, or its client's camera prediction would jump back by the delay each time it lapsed. Where it
 * looks is its own input, not the game's.
 */
#include "server.h"

#define SV_DELAY_MAX_BYTES (256u * 1024u * 1024u) // bytes; a line past this drops the observer rather than the host's
                                                   // memory; a busy 12-player game's 5 minutes take tens of MiB

/* One frame of what the observer would have been sent, in the order it would have gone: the configstrings set, the
 * game's messages, then the snapshot (game datagram, player state, entities). MemAlloc'd with its data. */
typedef struct svDelayRecord_s {
    struct svDelayRecord_s *next;
    uint32_t realtime;                    /* svs.realtime it was taken at */
    uint32_t framenum, time;              /* sv.framenum and sv.time its snapshot names */
    uint32_t strings, stream, dgram, ps, ents; /* the sizes of data's parts, in this order */
    bool full;                            /* ents is a whole snapshot, not a delta against the record before */
    uint8_t data[];
} svDelayRecord_t;

/* One delayed observer's line, by svs.clients index (sv_delay[]); a live client has none. */
typedef struct {
    uint32_t msec;                        /* the delay */
    uint32_t bytes;                       /* held by the records */
    client_t *view;                       /* builds the observer's snapshots of the world as it is now */
    player_t last;                        /* the live player state the newest record encodes */
    svDelayRecord_t *head, *tail;         /* oldest, newest */
    bool begun;                           /* the first record has come out */
    player_t ps;                          /* the delayed player state; its texts are this line's own copies */
    char *retired[UPDATE_BACKUP + 2];     /* texts it replaced, which frames the client may delta against still name */
    uint32_t retire;                      /* next retired[] slot */
    entityState_t *world;                 /* the delayed snapshot's entities by number (ge->max_edicts) */
    uint8_t *in;                          /* whether each is in it */
    sizeBuf_t stream;                     /* what the game sent the observer since the newest record */
    uint8_t stream_buf[MAX_MSGLEN];
    sizeBuf_t strings;                    /* the configstrings set since the newest record (svc_configstring) */
    uint8_t strings_buf[NETCHAN_RELIABLE_MAX];
} svDelay_t;

/* The player state's texts (NFT_DUPTEXT): a decoded one is a copy the line owns. */
static size_t const sv_delay_texts[] = {
    offsetof(player_t, name),
    offsetof(player_t, texts[0]),
    offsetof(player_t, texts[1]),
};
_Static_assert(PLAYERTEXT_COUNT == 2, "sv_delay_texts lists every player text");

static svDelay_t *sv_delay[MAX_CLIENTS];

#define SV_DELAY_TEXT(ps, i) (*(char **)((uint8_t *)(ps) + sv_delay_texts[i]))

static svDelay_t *SV_DelayOf(client_t const *cl) {
    return cl >= svs.clients && cl < svs.clients + MAX_CLIENTS ? sv_delay[cl - svs.clients] : NULL;
}

bool SV_Delayed(client_t const *cl) { return SV_DelayOf(cl) != NULL; }

/* Where the game's next message of `size` bytes to this client goes: the delay line of a delayed observer, else its
 * netchan. */
sizeBuf_t *SV_ClientMessage(client_t *cl, uint32_t size) {
    svDelay_t *d = SV_DelayOf(cl);
    return d ? &d->stream : SV_GameMessage(cl, size);
}

/* Where a configstring set during the game goes for this client: its delay line's, or NULL for its reliable stream. */
sizeBuf_t *SV_DelayConfigStrings(client_t *cl) {
    svDelay_t *d = SV_DelayOf(cl);
    return d ? &d->strings : NULL;
}

static entityState_t const *SV_DelayBaseline(uint32_t number) { (void)number; return NULL; }

void SV_DelayStop(client_t const *cl) {
    svDelay_t *d = SV_DelayOf(cl);
    if (!d) return;
    while (d->head) {
        svDelayRecord_t *next = d->head->next;
        MemFree(d->head);
        d->head = next;
    }
    FOR_LOOP(i, sizeof(d->retired) / sizeof(*d->retired)) SAFE_DELETE(d->retired[i], MemFree);
    FOR_LOOP(i, sizeof(sv_delay_texts) / sizeof(*sv_delay_texts)) SAFE_DELETE(SV_DELAY_TEXT(&d->ps, i), MemFree);
    SAFE_DELETE(d->view, MemFree);
    SAFE_DELETE(d->world, MemFree);
    SAFE_DELETE(d->in, MemFree);
    MemFree(d);
    sv_delay[cl - svs.clients] = NULL;
}

/* A client begins: on a map player whose late observer the game delayed it watches through a new line, from before
 * the game's ClientBegin, so the HUD that authors is delayed too. Any line of the client's last begin is dropped. */
void SV_DelayBegin(client_t *cl) {
    uint32_t const player = cl->playernum;
    uint32_t const msec = sv.state == ss_game && player < MAX_PLAYERS ? svs.rejoin.players[player].delay : 0;
    svDelay_t *d;
    SV_DelayStop(cl);
    if (!msec || !cl->edict) return;
    d = MemAlloc(sizeof(*d));
    memset(d, 0, sizeof(*d));
    d->msec = msec;
    d->view = MemAlloc(sizeof(client_t));
    memset(d->view, 0, sizeof(client_t));
    d->view->state = cs_spawned, d->view->edict = cl->edict, d->view->lastframe = (uint32_t)-1;
    d->world = MemAlloc(sizeof(entityState_t) * (long)ge->max_edicts);
    memset(d->world, 0, sizeof(entityState_t) * (size_t)ge->max_edicts);
    d->in = MemAlloc(ge->max_edicts);
    memset(d->in, 0, (size_t)ge->max_edicts);
    SZ_Init(&d->stream, d->stream_buf, sizeof(d->stream_buf));
    SZ_Init(&d->strings, d->strings_buf, sizeof(d->strings_buf));
    sv_delay[cl - svs.clients] = d;
    fprintf(stderr, "SV_Delay: %s watches player %u's seat %u s behind the game from game time %u ms\n", cl->name,
            (unsigned)player, (unsigned)(msec / 1000), (unsigned)sv.time);
}

/* Take this frame into the line: the game's messages since the last record, the game datagram (asked once per client
 * and frame, as SV_QueueFrameForClient does) and the snapshot of the world as it is now. False when the line is full
 * and the observer was dropped. */
static bool SV_DelayCapture(client_t *cl, svDelay_t *d) {
    static uint8_t buf[MAX_MSGLEN];
    uint8_t dgram[MAX_GAME_DATAGRAM_SIZE];
    clientFrame_t const *prev = d->view->built_frames ? &d->view->frames[(d->view->built_frames - 1) & UPDATE_MASK] : NULL;
    uint32_t size, ps;
    clientFrame_t const *frame;
    svDelayRecord_t *rec;
    sizeBuf_t msg;
    bool full;

    SV_ClientView(cl, CLIENT_VIEW_ENTER); /* as SV_QueueFrameForClient asks it */
    size = ge->WriteClientDatagram(cl->edict, dgram, sizeof(dgram));
    SV_ClientView(cl, CLIENT_VIEW_EXIT);
    if (size > sizeof(dgram)) {
        fprintf(stderr, "SV_Delay: game datagram too large (%u)\n", (unsigned)size);
        size = 0;
    }
    SV_BuildClientFrame(d->view);
    frame = &d->view->frames[(d->view->built_frames - 1) & UPDATE_MASK];
    /* The record before deltas against the view's previous snapshot while the shared entity ring still holds it. */
    full = !prev || svs.next_client_entities - prev->first_entity > svs.num_client_entities;
    SZ_Init(&msg, buf, sizeof(buf));
    MSG_WriteDeltaPlayerState(&msg, &d->last, &frame->ps);
    ps = msg.cursize;
    MSG_WritePacketEntities(&msg, &(packetEntities_t){
        .from = { svs.client_entities, svs.num_client_entities, full ? 0 : prev->first_entity, full ? 0 : prev->num_entities },
        .to = { svs.client_entities, svs.num_client_entities, frame->first_entity, frame->num_entities },
        .baseline = SV_DelayBaseline, .frame = sv.framenum, .tag = "SV_Delay" });
    if (msg.overflowed || d->stream.overflowed || d->strings.overflowed)
        fprintf(stderr, "SV_Delay: %s's frame %u overflowed (%s)\n", cl->name, (unsigned)sv.framenum,
                msg.overflowed ? "snapshot" : d->stream.overflowed ? "messages" : "configstrings");
    d->last = frame->ps;
    rec = MemAlloc((long)(sizeof(*rec) + d->strings.cursize + d->stream.cursize + size + msg.cursize));
    *rec = (svDelayRecord_t){ .realtime = svs.realtime, .framenum = sv.framenum, .time = sv.time,
                              .strings = d->strings.cursize, .stream = d->stream.cursize, .dgram = size, .ps = ps,
                              .ents = msg.cursize - ps, .full = full };
    memcpy(rec->data, d->strings.data, rec->strings);
    memcpy(rec->data + rec->strings, d->stream.data, rec->stream);
    memcpy(rec->data + rec->strings + rec->stream, dgram, size);
    memcpy(rec->data + rec->strings + rec->stream + size, msg.data, msg.cursize);
    SZ_Clear(&d->stream), SZ_Clear(&d->strings);
    d->stream.overflowed = d->strings.overflowed = false;
    d->tail ? (d->tail->next = rec) : (d->head = rec), d->tail = rec;
    d->bytes += (uint32_t)sizeof(*rec) + rec->strings + rec->stream + rec->dgram + msg.cursize;
    if (d->bytes <= SV_DELAY_MAX_BYTES) return true;
    fprintf(stderr, "SV_Delay: %s's delay line passed %u MiB; the observer is dropped\n", cl->name,
            SV_DELAY_MAX_BYTES >> 20);
    SV_DropClient(cl);
    return false;
}

/* The next player state of the line. Its texts are decoded into copies; one that changed retires the copy it
 * replaces into retired[], freed UPDATE_BACKUP + 2 changes later: a frame the client may still delta against names it
 * by address, and freeing it at once let the next copy take that address, so the change never went out. */
static void SV_DelayReadState(svDelay_t *d, sizeBuf_t *msg) {
    player_t next = d->ps;
    uint32_t bits;
    FOR_LOOP(i, sizeof(sv_delay_texts) / sizeof(*sv_delay_texts)) SV_DELAY_TEXT(&next, i) = NULL;
    int const number = MSG_ReadPlayerBits(msg, &bits);
    MSG_ReadDeltaPlayerState(msg, &next, number, (int)bits);
    FOR_LOOP(i, sizeof(sv_delay_texts) / sizeof(*sv_delay_texts)) {
        if (!SV_DELAY_TEXT(&next, i)) {
            SV_DELAY_TEXT(&next, i) = SV_DELAY_TEXT(&d->ps, i);
            continue;
        }
        if (!SV_DELAY_TEXT(&d->ps, i)) continue;
        SAFE_DELETE(d->retired[d->retire], MemFree);
        d->retired[d->retire] = SV_DELAY_TEXT(&d->ps, i);
        d->retire = (d->retire + 1) % (sizeof(d->retired) / sizeof(*d->retired));
    }
    d->ps = next;
}

/* Apply the next record's entities to the delayed world, as a client applies svc_packetentities (cl_parse.c). */
static void SV_DelayReadEntities(svDelay_t *d, sizeBuf_t *msg, bool full) {
    uint32_t bits;
    if (full) memset(d->in, 0, (size_t)ge->max_edicts);
    if (MSG_ReadByte(msg) != svc_packetentities) {
        fprintf(stderr, "SV_Delay: a record without its entities\n");
        return;
    }
    while (msg->readcount + sizeof(uint32_t) + sizeof(uint16_t) <= msg->cursize) {
        int const number = MSG_ReadEntityBits(msg, &bits);
        if (!number && !bits) return;
        if (number < 0 || number >= ge->max_edicts) {
            fprintf(stderr, "SV_Delay: bad entity %d in a record\n", number);
            return;
        }
        if (bits & (1u << U_REMOVE)) {
            d->in[number] = 0;
            continue;
        }
        if (!d->in[number]) d->world[number] = (entityState_t){ 0 }; /* new: against no baseline, as it was written */
        MSG_ReadDeltaEntity(msg, &d->world[number], number, (int)bits);
        d->in[number] = 1;
    }
}

/* The oldest record comes out: its configstrings go onto the client's reliable stream and its messages onto its
 * netchan, and with `snapshot` its frame goes into the client's frame ring and is queued, under the frame number and
 * time it was built for. */
static void SV_DelayRelease(client_t *cl, svDelay_t *d, bool snapshot) {
    svDelayRecord_t *rec = d->head;
    uint8_t const *stream = rec->data + rec->strings, *dgram = stream + rec->stream;
    sizeBuf_t msg = { .data = (uint8_t *)dgram + rec->dgram, .maxsize = rec->ps + rec->ents,
                      .cursize = rec->ps + rec->ents };
    sizeBuf_t *reliable = Netchan_Reliable(&cl->netchan);
    player_t const *live = &cl->edict->client->ps;

    if (reliable->cursize + rec->strings > reliable->maxsize) Netchan_Transmit(NS_SERVER, &cl->netchan);
    if (reliable->cursize + rec->strings > reliable->maxsize)
        fprintf(stderr, "SV_Delay: %s's reliable stream has no room for %u bytes of configstrings\n", cl->name,
                (unsigned)rec->strings);
    SZ_Write(reliable, rec->data, rec->strings);
    SZ_Write(SV_GameMessage(cl, rec->stream), stream, rec->stream);
    if (!d->begun) d->begun = true, SV_StartBurst(cl); /* the first record holds the HUD of its begin */
    SV_DelayReadState(d, &msg);
    SV_DelayReadEntities(d, &msg, rec->full);
    if (snapshot) {
        clientFrame_t *frame = &cl->frames[cl->built_frames++ & UPDATE_MASK];
        frame->ps = d->ps;
        frame->ps.vieworigin = live->vieworigin, frame->ps.viewangles = live->viewangles;
        frame->ps.viewlocal = live->viewlocal;
        frame->ps.distance = live->distance;
        frame->framenum = rec->framenum, frame->time = rec->time, frame->valid = true;
        frame->first_entity = svs.next_client_entities, frame->num_entities = 0;
        FOR_LOOP(n, (uint32_t)ge->max_edicts) if (d->in[n]) *SV_NextClientEntity() = d->world[n], frame->num_entities++;
        SV_QueueFrameWithDatagram(cl, dgram, rec->dgram);
    }
    d->head = rec->next;
    if (!d->head) d->tail = NULL;
    d->bytes -= (uint32_t)sizeof(*rec) + rec->strings + rec->stream + rec->dgram + rec->ps + rec->ents;
    MemFree(rec);
}

/* A delayed observer's turn in SV_SendClientMessages: a record goes in, and the oldest comes out once it is old enough
 * (a modem still draining the last snapshot gets its messages without the snapshot, as SV_SendClientDatagram does).
 * Until then, a keepalive. Returns the bytes sent. */
uint32_t SV_DelaySend(client_t *cl) {
    svDelay_t *d = SV_DelayOf(cl);
    if (!SV_DelayCapture(cl, d)) return 0;
    if (svs.realtime - d->head->realtime >= d->msec) {
        bool const busy = SV_ClientLinkBusy(cl);
        uint32_t const sequence = cl->netchan.outgoing_sequence + 1;
        SV_DelayRelease(cl, d, !busy);
        return busy ? Netchan_Transmit(NS_SERVER, &cl->netchan) : SV_TransmitFrame(cl, sequence);
    }
    if (svs.realtime < sv.keepalive && !cl->netchan.message.cursize) return 0;
    if (!cl->netchan.message.cursize) MSG_WriteByte(&cl->netchan.message, svc_nop);
    return Netchan_Transmit(NS_SERVER, &cl->netchan);
}
