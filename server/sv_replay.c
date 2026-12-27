/*
 * sv_replay.c — the replay recorder (docs/architecture/replays.md).
 *
 * Quake 2 recorded demos from what the server sent. Here the server records, for every player who plays from a
 * client, everything that client receives except its snapshots (a netchan tap: HUD layouts, fog of war, sounds,
 * configstrings, chat) and builds that player's snapshots again for the file, twice: with the player's own vision and
 * with full vision; and for every computer player of the lobby, whom no client plays, its snapshots with its own
 * vision and what the game sends its entity (its fog of war). The file's snapshots delta against the previous one of
 * the same view, never against what a lossy link acknowledged, and every BZ_REPLAY_KEYFRAME_MSEC each view is written
 * in full after a STATE of what the client keeps (configstrings, HUD, fog), so the viewer seeks by applying the
 * nearest STATE and keyframe without simulating anything or replaying older events.
 *
 * The server thread records and compresses the game. A worker writes <home>/replays/LastReplay.owr.part.
 * SV_ReplayStop joins it before renaming the file to LastReplay.owr. The server and guest recorders share
 * the file lifecycle in common/replay_record.c.
 */
#include "server.h"

#define SV_REPLAY_MAX_KEPT 64 // messages; a client's HUD layers (MAX_LAYOUT_LAYERS), open windows and the rest

/* One message a perspective's client keeps the effect of until a message of the same key replaces it (SV_ReplayKey):
 * a HUD layer, a window, the selection. Its STATE record writes it again. */
typedef struct {
    uint64_t key;                          /* SV_ReplayKey */
    uint32_t size;
    uint8_t *data;                         /* the whole unicast, MemAlloc'd */
} svReplayKept_t;

/* What one client slot keeps, from the start of the game (SV_ReplayArm): the game authors most of a client's HUD as it
 * begins (G_ClientBegin), before the recorder opens its file at the first data the client is sent. */
typedef struct {
    svReplayKept_t msg[SV_REPLAY_MAX_KEPT];
    uint32_t count;
} svReplayHud_t;

/* One recorded player. */
typedef struct {
    client_t *view[REPLAY_NUM_VIEWS];      /* recorder clients that build this player's snapshots (MemAlloc'd) */
    snapshotMemo_t *memo;                  /* the player's own snapshot of this send pass, which the views reuse (#1269);
                                            * MemAlloc'd with the views, NULL for a computer's */
    uint8_t datagram[MAX_GAME_DATAGRAM_SIZE]; /* the game datagram the player's client got last, reused by the views */
    uint32_t datagram_size;
    bool has_datagram;                     /* datagram is this frame's, not yet written into the views */
    uint32_t player;                       /* player number its snapshots are built for */
    uint32_t next_keyframe;                /* game time from which both views are written in full again */
    replayResources_t resources;           /* what the last RESOURCES record says */
    uint32_t next_resources;               /* game time from which a change is written again */
    edict_t *computer;                     /* a computer player's entity (no client plays it), NULL for a client's */
    svReplayHud_t computer_hud;            /* no connection slot owns these layers */
} svReplayPerspective_t;

/* The recorder's state; all of it belongs to the server thread. */
static struct {
    bool armed;                            /* SV_Map started a game: clients are tapped, the file opens at the first data */
    bool active, failed;                   /* recording; or the file could not be opened for this game */
    bool saved;                            /* this game's recording is complete as LastReplay.owr */
    bool computers;                        /* the lobby's computer players' perspectives have begun */
    uint32_t framed;                       /* sv.framenum whose snapshots were written */
    uint32_t playing[MAX_CLIENTS];         /* svs.clients index -> perspective + 1 while it plays, 0 otherwise */
    svReplayPerspective_t persp[BZ_REPLAY_MAX_PERSPECTIVES];
    svReplayHud_t hud[MAX_CLIENTS];        /* svs.clients index -> what that client keeps (SV_ReplayKeep) */
    uint8_t changed[(MAX_CONFIGSTRINGS + 7) / 8]; /* configstrings set since the signon, which STATE records write */
    edict_t *capture;                      /* while a STATE is written: the entity whose unicasts go into it */
    uint32_t capture_p;                    /* that STATE's perspective */
    replayRecording_t rec;
} sv_replay;

/* Server thread only. The writer belongs to the current game until SV_ReplayStop. */
replayWriter_t *SV_ReplayRecording(void) { return sv_replay.active ? &sv_replay.rec.writer : NULL; }

static void SV_ReplayTap(struct netchan *chan, uint8_t const *data, uint32_t size, bool reliable);

static void SV_ReplayTick(void) { Replay_Tick(&sv_replay.rec, sv.time, sv.framenum); }

static void SV_ReplayFreeHud(svReplayHud_t *hud) {
    FOR_LOOP(i, hud->count) SAFE_DELETE(hud->msg[i].data, MemFree);
    hud->count = 0;
}

/* A signon baseline as SV_Baselines_f sends it: none for an entity no client is sent. */
static entityState_t const *SV_ReplayBaseline(uint32_t number) {
    return sv.baselines && !(EDICT_NUM(number)->svflags & SVF_NOCLIENT) ? &sv.baselines[number] : NULL;
}

/* Open LastReplay.owr.part and write the signon. A file that cannot be opened is not retried until the next game. */
static void SV_ReplayStart(void) {
    replayHeader_t hdr = { 0 };
    snprintf(hdr.map, sizeof(hdr.map), "%s", sv.configstrings[CS_WORLD]);
    Replay_LobbyPlayers(&hdr, &svs.lobby);
    sv_replay.rec.configstring = SV_ConfigStringValue, sv_replay.rec.baseline = SV_ReplayBaseline;
    if (!Replay_Begin(&sv_replay.rec, &hdr)) {
        sv_replay.failed = true;
        return;
    }
    sv_replay.active = true, sv_replay.computers = false, sv_replay.framed = UINT32_MAX;
    memset(sv_replay.changed, 0, sizeof(sv_replay.changed));
    memset(sv_replay.playing, 0, sizeof(sv_replay.playing));
    Replay_WriteSignon(&sv_replay.rec, &sv.loading, (uint32_t)ge->num_edicts);
}

static client_t *SV_ReplayNewView(edict_t *edict, bool full_vision) {
    client_t *view = MemAlloc(sizeof(client_t));
    memset(view, 0, sizeof(*view));
    *view = (client_t){ .state = cs_spawned, .edict = edict, .lastframe = (uint32_t)-1, .full_vision = full_vision };
    view->netchan.remote_address.type = NA_LOOPBACK; /* lossless: each snapshot deltas against the one before it */
    SZ_Init(&view->netchan.message, view->netchan.message_buf, MAX_MSGLEN);
    return view;
}

/* The perspective of a playing client, begun (BEGIN record) the first time it sends after `begin`. A player who
 * rejoins keeps the perspective of their player number. Returns BZ_REPLAY_MAX_PERSPECTIVES when there is none. */
static uint32_t SV_ReplayPerspective(client_t *cl) {
    uint32_t const index = (uint32_t)(cl - svs.clients), player = cl->edict->client->ps.number;
    replayHeader_t *hdr = &sv_replay.rec.header;
    uint32_t p = 0;
    if (sv_replay.playing[index]) return sv_replay.playing[index] - 1;
    while (p < hdr->num_perspectives && sv_replay.persp[p].player != player) p++;
    if (p == BZ_REPLAY_MAX_PERSPECTIVES) return p;
    if (p == hdr->num_perspectives) {
        hdr->perspectives[hdr->num_perspectives++] = (replayPerspective_t){ .player = player };
        snprintf(hdr->perspectives[p].name, sizeof(UINAME), "%s", cl->name);
        FOR_LOOP(v, REPLAY_NUM_VIEWS) sv_replay.persp[p].view[v] = SV_ReplayNewView(cl->edict, v == REPLAY_VIEW_FULL);
        sv_replay.persp[p].memo = MemAlloc(sizeof(snapshotMemo_t));
        sv_replay.persp[p].memo->pass = 0;
        sv_replay.persp[p].player = player;
    }
    FOR_LOOP(v, REPLAY_NUM_VIEWS) SV_ResetDeltaBase(sv_replay.persp[p].view[v]); /* the next snapshots are keyframes */
    sv_replay.persp[p].has_datagram = false, sv_replay.persp[p].next_keyframe = 0;
    sv_replay.playing[index] = p + 1;
    SV_ReplayTick();
    Replay_WriteConfigStrings(&sv_replay.rec, REPLAY_REC_BEGIN, REPLAY_REC_EVENTS, p);
    return p;
}

/* The netchan tap on every client: what a playing client receives, its snapshot cut out, is its perspective's events.
 * The recorder opens its file at the first data a playing client is sent, so the first begin is recorded whole. */
static void SV_ReplayTap(struct netchan *chan, uint8_t const *data, uint32_t size, bool reliable) {
    client_t *cl = (client_t *)((uint8_t *)chan - offsetof(client_t, netchan));
    /* A delayed observer's events come out of its delay line late, beside snapshots the recorder built live. */
    if (!sv_replay.armed || cl->state != cs_spawned || !cl->edict || !cl->edict->client || SV_Delayed(cl)) return;
    if (!sv_replay.active && !sv_replay.failed) SV_ReplayStart();
    uint32_t const p = sv_replay.active ? SV_ReplayPerspective(cl) : BZ_REPLAY_MAX_PERSPECTIVES;
    if (p == BZ_REPLAY_MAX_PERSPECTIVES) return;
    /* The snapshot SV_QueueFrameWithDatagram put into this message, if it is still the message it was queued in. */
    bool const snap = !reliable && cl->queued_frame.start < cl->queued_frame.end && cl->queued_frame.end <= size &&
                      data[cl->queued_frame.start] == svc_frame;
    uint32_t const start = snap ? cl->queued_frame.start : size, end = snap ? cl->queued_frame.end : size;
    if (!reliable) cl->queued_frame.start = cl->queued_frame.end = 0;
    SV_ReplayTick();
    if (start) Replay_Write(&sv_replay.rec.writer, REPLAY_REC_EVENTS, p, 0, data, start);
    if (end < size) Replay_Write(&sv_replay.rec.writer, REPLAY_REC_EVENTS, p, 0, data + end, size - end);
}

/* A perspective per computer player of the lobby, begun with the recording's first frame (#638): a recorder client on
 * the game's entity of that player builds its snapshots, through the fog test a client's are built with
 * (SV_BuildClientFrame), and the game is told to send that entity what it sends a client about its world, which
 * SV_ReplayComputerEvents keeps since no client plays it. It has no full view: every full view shows what it would.
 * A computer the game has no entity of is left out, with the reason on stderr. */
static void SV_ReplayBeginComputers(void) {
    replayHeader_t *hdr = &sv_replay.rec.header;
    sv_replay.computers = true;
    FOR_LOOP(i, hdr->num_players) {
        replayPlayer_t const *pl = &hdr->players[i];
        uint32_t const p = hdr->num_perspectives;
        if (pl->type != LOBBY_SLOT_COMPUTER) continue;
        edict_t *ent = ge->ClientEntity(pl->map_player);
        if (!ent || !ent->client || ent->client->ps.number != pl->map_player || p == BZ_REPLAY_MAX_PERSPECTIVES) {
            fprintf(stderr, "SV_Replay: computer player %u is not recorded (%s)\n", pl->map_player,
                    p == BZ_REPLAY_MAX_PERSPECTIVES ? "no perspective left" : "the game has no entity of it");
            continue;
        }
        hdr->perspectives[p] = (replayPerspective_t){ .player = pl->map_player, .flags = REPLAY_PERSPECTIVE_COMPUTER };
        snprintf(hdr->perspectives[p].name, sizeof(UINAME), "%s", pl->name);
        sv_replay.persp[p] = (svReplayPerspective_t){ .player = pl->map_player, .computer = ent };
        sv_replay.persp[p].view[REPLAY_VIEW_FOG] = SV_ReplayNewView(ent, false);
        hdr->num_perspectives++;
        Replay_WriteConfigStrings(&sv_replay.rec, REPLAY_REC_BEGIN, REPLAY_REC_EVENTS, p);
        ge->RecordPlayer(ent, true);
    }
}

static void SV_ReplayKeepMessage(svReplayHud_t *hud, uint32_t player, uint8_t const *data, uint32_t size);

/* What the server sends every client (multicasts, configstrings once all clients have them) or the entity of a
 * computer player (ent; NULL for every computer) is that computer's perspective's events. False when no recorded
 * computer took it, and PF_Unicast drops it, quietly since no connection plays a computer (#1346). */
bool SV_ReplayComputerEvents(edict_t const *ent, uint8_t const *data, uint32_t size) {
    bool taken = false;
    if (!sv_replay.active || !sv_replay.computers) return false;
    FOR_LOOP(p, sv_replay.rec.header.num_perspectives) {
        if (!sv_replay.persp[p].computer || (ent && sv_replay.persp[p].computer != ent)) continue;
        svReplayPerspective_t *persp = &sv_replay.persp[p];
        SV_ReplayKeepMessage(&persp->computer_hud, persp->player, data, size);
        if (!taken) SV_ReplayTick();
        Replay_Write(&sv_replay.rec.writer, REPLAY_REC_EVENTS, p, 0, data, size);
        taken = true;
    }
    return taken;
}

/* A configstring every client now has (SV_QueuePendingConfigStrings): the STATE records write it from now on, and the
 * computers' perspectives get it. */
void SV_ReplayConfigString(uint32_t index) {
    uint8_t buf[MAX_MSGLEN];
    sizeBuf_t msg;
    if (sv_replay.active) sv_replay.changed[index / 8] |= (uint8_t)(1u << (index % 8));
    if (!sv_replay.active || !sv_replay.computers) return;
    SZ_Init(&msg, buf, sizeof(buf));
    SV_AppendConfigString(&msg, index);
    SV_ReplayComputerEvents(NULL, msg.data, msg.cursize);
}

/* The client state a unicast replaces until the next of its key: one HUD layer (svc_layout, one per unicast:
 * UI_WriteEnd), one window (svc_window, opened or closed by id), the selection, the targeting cursor and its splat.
 * 0 for every other message: what passes (sounds, prints) or what a STATE writes otherwise (configstrings, fog). */
static uint64_t SV_ReplayKey(uint8_t const *data, uint32_t size) {
    uint32_t id;
    if (size >= 2 && data[0] == svc_layout) return (uint64_t)svc_layout << 32 | data[1];
    if (size < 6 || data[0] != svc_window) return size && (data[0] == svc_set_selection || data[0] == svc_cursor ||
                                                          data[0] == svc_cursor_splat) ? (uint64_t)data[0] << 32 : 0;
    memcpy(&id, data + 2, sizeof(id));
    return (uint64_t)svc_window << 32 | id;
}

/* What the game unicasts a client that it keeps (SV_ReplayKey) replaces the kept message of that key, so each STATE
 * record holds the client's HUD as the events left it; a closed window is dropped. Kept from the start of the game,
 * before its perspective begins, for that is when the game authors most of the HUD. */
void SV_ReplayKeep(client_t const *client, uint8_t const *data, uint32_t size) {
    uint32_t const index = (uint32_t)(client - svs.clients);
    if (!sv_replay.armed || index >= MAX_CLIENTS) return;
    SV_ReplayKeepMessage(&sv_replay.hud[index], client->playernum, data, size);
}

static void SV_ReplayKeepMessage(svReplayHud_t *hud, uint32_t player, uint8_t const *data, uint32_t size) {
    uint64_t const key = SV_ReplayKey(data, size);
    uint32_t i = 0;
    if (!key) return;
    while (i < hud->count && hud->msg[i].key != key) i++;
    if (i < hud->count) SAFE_DELETE(hud->msg[i].data, MemFree);
    if (data[0] == svc_window && data[1] == UI_WINDOW_CLOSE) {
        if (i < hud->count) hud->msg[i] = hud->msg[--hud->count];
        return;
    }
    if (i == SV_REPLAY_MAX_KEPT) {
        fprintf(stderr, "SV_Replay: player %u keeps more than %d HUD messages; seeks miss message %u (%u)\n", player,
                SV_REPLAY_MAX_KEPT, data[0], (uint32_t)key);
        return;
    }
    hud->msg[i] = (svReplayKept_t){ .key = key, .size = size, .data = MemAlloc(size) };
    memcpy(hud->msg[i].data, data, size);
    hud->count = MAX(hud->count, i + 1);
}

/* While a STATE record is written, what the game unicasts its entity goes into it instead of to anyone. */
bool SV_ReplayCapture(edict_t const *ent, uint8_t const *data, uint32_t size) {
    if (!sv_replay.capture || ent != sv_replay.capture) return false;
    Replay_Write(&sv_replay.rec.writer, REPLAY_REC_STATE, sv_replay.capture_p, 0, data, size);
    return true;
}

static void SV_ReplayWriteHud(uint32_t p, svReplayHud_t const *hud) {
    for (svReplayKept_t const *k = hud->msg; k < hud->msg + hud->count; k++)
        Replay_Write(&sv_replay.rec.writer, REPLAY_REC_STATE, p, 0, k->data, k->size);
}

/* A perspective's STATE before its keyframes (#639): what a seek applies after the signon instead of the begin and
 * every event since, so a seek costs one keyframe interval however late. The configstrings set since the signon, the
 * kept messages, then what the game writes again (game_export.WritePlayerState: WC3's fog plane and music). */
static void SV_ReplayWriteState(uint32_t p) {
    svReplayPerspective_t *persp = &sv_replay.persp[p];
    replayRecording_t *rec = &sv_replay.rec;
    FOR_LOOP(i, MAX_CONFIGSTRINGS) {
        cstring_t const value = sv.configstrings[i];
        if (!(sv_replay.changed[i / 8] & (1u << (i % 8)))) continue;
        if (rec->work.cursize + MSG_ConfigStringWireSize(i, value) > BZ_REPLAY_CHUNK)
            Replay_WriteWork(rec, REPLAY_REC_STATE, p);
        MSG_WriteConfigString(&rec->work, i, value);
    }
    if (rec->work.cursize) Replay_WriteWork(rec, REPLAY_REC_STATE, p);
    if (persp->computer) SV_ReplayWriteHud(p, &persp->computer_hud);
    FOR_LOOP(c, MAX_CLIENTS) {
        if (sv_replay.playing[c] == p + 1) SV_ReplayWriteHud(p, &sv_replay.hud[c]);
    }
    sv_replay.capture = persp->computer ? persp->computer : persp->view[REPLAY_VIEW_FOG]->edict;
    sv_replay.capture_p = p;
    ge->WritePlayerState(sv_replay.capture);
    sv_replay.capture = NULL;
}

void SV_ReplayDatagram(client_t const *client, uint8_t const *data, uint32_t size) {
    uint32_t const index = (uint32_t)(client - svs.clients);
    if (!sv_replay.active || client < svs.clients || index >= MAX_CLIENTS || !sv_replay.playing[index]) return;
    svReplayPerspective_t *persp = &sv_replay.persp[sv_replay.playing[index] - 1];
    memcpy(persp->datagram, data, size);
    persp->datagram_size = size, persp->has_datagram = true;
}

/* Where the snapshot of a playing connection is remembered for the recorder's views of its player, or NULL: the
 * recorder is off, the client plays no perspective, or it plays a shared seat, whose snapshots are built in each
 * machine's view while the views show the player as it rests (SV_ClientView). */
snapshotMemo_t *SV_ReplayMemo(client_t const *client) {
    uint32_t const index = (uint32_t)(client - svs.clients);
    if (!sv_replay.active || client < svs.clients || index >= MAX_CLIENTS || !sv_replay.playing[index]) return NULL;
    return SV_SeatShared(client) ? NULL : sv_replay.persp[sv_replay.playing[index] - 1].memo;
}

/* A leaving client's perspective ends before the server tells it so: svc_disconnect is not an event of the replay. */
void SV_ReplayDropClient(client_t const *client) {
    uint32_t const index = (uint32_t)(client - svs.clients);
    if (client >= svs.clients && index < MAX_CLIENTS) SV_ReplayFreeHud(&sv_replay.hud[index]); /* its client's gone */
    if (client >= svs.clients && index < MAX_CLIENTS) sv_replay.playing[index] = 0;
    if (client >= svs.clients && index < MAX_CLIENTS) svs.clients[index].netchan.tap = NULL;
}

/* What a perspective's player owns now, unless the last record says so and no seek needs another. */
static void SV_ReplayWriteResources(uint32_t p, bool keyframe) {
    svReplayPerspective_t *persp = &sv_replay.persp[p];
    edict_t const *ent = persp->computer ? persp->computer : persp->view[REPLAY_VIEW_FOG]->edict;
    if (!ent || !ent->client || (!keyframe && sv.time < persp->next_resources)) return;
    uint32_t const *stats = ent->client->ps.stats;
    replayResources_t const now = { stats[PLAYERSTATE_RESOURCE_GOLD], stats[PLAYERSTATE_RESOURCE_LUMBER],
                                    stats[PLAYERSTATE_RESOURCE_FOOD_USED], stats[PLAYERSTATE_RESOURCE_FOOD_CAP] };
    if (!keyframe && !memcmp(&now, &persp->resources, sizeof(now))) return;
    persp->resources = now, persp->next_resources = sv.time + BZ_REPLAY_RESOURCES_MSEC;
    Replay_Write(&sv_replay.rec.writer, REPLAY_REC_RESOURCES, p, 0, &now, sizeof(now));
}

/* Build and write both views of one perspective with the datagram its client got this frame; true for keyframes. A
 * client whose link skipped its snapshot (sequenced UDP, SV_ClientLinkBusy) skips the views too: the game datagram is
 * never sent twice, and the next views delta against the last ones written. */
static bool SV_ReplayWriteViews(uint32_t p) {
    svReplayPerspective_t *persp = &sv_replay.persp[p];
    bool const keyframe = sv.time >= persp->next_keyframe;
    if (keyframe) {
        /* The first interval is shorter by the perspective's place, so that no later frame writes all of them in full:
         * against eleven computers every hundredth tick took 16 ms longer. */
        uint32_t const early = persp->next_keyframe ? 0 : p * BZ_REPLAY_KEYFRAME_STAGGER;
        persp->next_keyframe = sv.time + BZ_REPLAY_KEYFRAME_MSEC - early;
        SV_ReplayWriteState(p);
    }
    persp->has_datagram = false;
    FOR_LOOP(v, REPLAY_NUM_VIEWS) {
        client_t *view = persp->view[v];
        int32_t base;
        if (!view) continue; /* a computer's perspective has its fog view alone */
        if (keyframe) SV_ResetDeltaBase(view);
        SV_BuildClientFrameFrom(view, persp->memo);
        SV_QueueFrameWithDatagram(view, persp->datagram, persp->datagram_size);
        memcpy(&base, view->netchan.message.data + 9, sizeof(base)); /* svc_frame, frame, time, then the base */
        Replay_Write(&sv_replay.rec.writer, base == -1 ? REPLAY_REC_KEYFRAME : REPLAY_REC_FRAME, p, v,
                     view->netchan.message.data, view->netchan.message.cursize);
        SZ_Clear(&view->netchan.message);
    }
    SV_ReplayWriteResources(p, keyframe);
    return keyframe;
}

/* SV_Map started a game: record it unless sv_replay is 0. Every game starts here, loaded saves included. */
void SV_ReplayArm(void) {
    SV_ReplayStop();
    sv_replay.saved = false;
    sv_replay.armed = Cvar_Integer("sv_replay", 1) != 0;
}

/* Once per SV_SendClientMessages: tap every client, and on a new server frame write each playing perspective's
 * snapshots. A server no longer in its game ends the recording. */
void SV_ReplayFrame(void) {
    if (!sv_replay.armed) return;
    if (!svs.initialized || sv.state != ss_game) {
        SV_ReplayStop();
        return;
    }
    FOR_LOOP(i, svs.num_clients) {
        client_t *cl = &svs.clients[i];
        cl->netchan.tap = cl->state == cs_connected || cl->state == cs_spawned ? SV_ReplayTap : NULL;
        if (sv_replay.playing[i] && cl->state != cs_spawned) sv_replay.playing[i] = 0;
    }
    replayWriter_t *writer = SV_ReplayRecording();
    if (!writer || sv.loading_hold || sv.framenum == sv_replay.framed) return;
    bool flush = false;
    SV_ReplayTick();
    if (!sv_replay.computers) SV_ReplayBeginComputers();
    FOR_LOOP(i, svs.num_clients) {
        uint32_t const p = sv_replay.playing[i];
        if (p && sv_replay.persp[p - 1].has_datagram) flush |= SV_ReplayWriteViews(p - 1);
    }
    FOR_LOOP(p, sv_replay.rec.header.num_perspectives) {
        svReplayPerspective_t *persp = &sv_replay.persp[p];
        if (!persp->computer) continue;
        /* No client asks for a computer's game datagram, so its per-player state (blight sweep) advances here. */
        persp->datagram_size = ge->WriteClientDatagram(persp->computer, persp->datagram, sizeof(persp->datagram));
        if (persp->datagram_size > sizeof(persp->datagram)) {
            fprintf(stderr, "SV_ReplayFrame: game datagram too large (%u)\n", (unsigned)persp->datagram_size);
            persp->datagram_size = 0;
        }
        flush |= SV_ReplayWriteViews(p);
    }
    sv_replay.framed = sv.framenum;
    if (flush) Replay_Flush(writer); /* a crash keeps everything up to the last completed flush */
}

/* Close the recording and make it LastReplay.owr; called before the server tells its clients the game is over. Its
 * autosaved copy goes to Multiplayer when the server opened the network port (a LAN game). */
void SV_ReplayStop(void) {
    bool const was = sv_replay.active;
    FOR_LOOP(i, MAX_CLIENTS) svs.clients[i].netchan.tap = NULL, SV_ReplayFreeHud(&sv_replay.hud[i]);
    sv_replay.armed = sv_replay.failed = false;
    if (!was) return;
    sv_replay.active = false;
    sv_replay.saved = Replay_End(&sv_replay.rec, NET_IsConfigured(NS_SERVER));
    FOR_LOOP(p, BZ_REPLAY_MAX_PERSPECTIVES) {
        svReplayPerspective_t *persp = &sv_replay.persp[p];
        if (persp->computer) ge->RecordPlayer(persp->computer, false); /* its fog would reach nothing now */
        SV_ReplayFreeHud(&persp->computer_hud);
        FOR_LOOP(v, REPLAY_NUM_VIEWS) SAFE_DELETE(persp->view[v], MemFree);
        SAFE_DELETE(persp->memo, MemFree);
        persp->computer = NULL;

    }
    memset(sv_replay.playing, 0, sizeof(sv_replay.playing));
}

/* The game is over and its score screen sent (the game's FinishReplay, issue #843): the replay ends with what the
 * players were sent, so the Save Replay button and panel that follow are not in it and a replay's own score screen
 * offers OK only, as 1.29.2's; and LastReplay.owr (with its autosaved copy) is complete while the score screen shows,
 * as 1.29.2's autosaved copy was. A reliable message still queued, the score screen's, is recorded as if it went on
 * the wire now; nothing is recorded after. True when this game's replay was saved. */
bool SV_ReplayFinish(void) {
    if (sv_replay.active) {
        FOR_LOOP(i, svs.num_clients) {
            client_t *cl = &svs.clients[i];
            sizeBuf_t const *queued = Netchan_Reliable(&cl->netchan);
            if (cl->netchan.tap && queued->cursize) cl->netchan.tap(&cl->netchan, queued->data, queued->cursize, true);
        }
        SV_ReplayStop();
    }
    return sv_replay.saved;
}
