/*
 * sv_ents.c — Server-side entity snapshot and synchronization.
 *
 * Each frame the server collects the set of entities visible to each client
 * (SV_BuildClientFrame), compares it to the previous frame, and sends only
 * the changed fields using delta compression (SV_EmitPacketEntities).
 *
 * The result is an svc_frame message containing svc_playerinfo (camera /
 * player state) followed by svc_packetentities (entity deltas).  The client
 * applies these deltas in cl_parse.c to keep its local entity table up to
 * date.
 */
#include <stdlib.h>

#include "server.h"
#include <limits.h>

#define VISUAL_DISTANCE 1500
#define SNAPSHOT_NEAR_ENTITY_DISTANCE 256 // world units; nearby world presentation outranks distant contacts under saturation
/* A full snapshot (no delta base) of MAX_PACKET_ENTITIES must fit one message with room for the header, player state
 * and game datagram; an entity delta never exceeds its state plus the change mask and number. */
_Static_assert((sizeof(entityState_t) + 8) * MAX_PACKET_ENTITIES + 16 * 1024 <= MAX_MSGLEN,
               "a full snapshot of MAX_PACKET_ENTITIES must fit MAX_MSGLEN");
/* The camera's view, roughly: what lies within this box of the view origin is on screen and ranks first. */
#define SNAPSHOT_VIEW_HALF_WIDTH 2048.0f // world units
#define SNAPSHOT_VIEW_HALF_DEPTH 1536.0f // world units

typedef struct {
    edict_t *edict;
    float score;
    bool priority;
    uint8_t tier;
    int16_t memo;   /* its entry in the snapshotMemo_t the frame is built from, whose state it copies; -1 for none */
} visibleEntityCandidate_t;
/* The overflow heap moves candidates around: an int32_t memo made them 24 bytes and the live snapshot slower. */
_Static_assert(sizeof(visibleEntityCandidate_t) <= 16 && MAX_PACKET_ENTITIES <= INT16_MAX, "candidates stay 16 bytes");

/* One client's snapshot candidates while SV_BuildClientFrameInView walks the edicts. Candidates arrive in edict order,
 * which is the snapshot's wire order, so `items` stays a plain sorted list until the snapshot overflows; only then does
 * it become the heap that drops the worst candidate (`heaped`), and only then must it be sorted back (#1269). */
typedef struct {
    visibleEntityCandidate_t items[MAX_PACKET_ENTITIES];
    int count;
    bool heaped;
} visibleEntityList_t;

/* When more entities are visible than a snapshot holds, the lowest tier goes first. Your own units used to outrank
 * everything wherever they were, so a spawn map with 1,600 footmen at home dropped the enemies on screen. */
enum {
    SNAPSHOT_TIER_OTHER,     /* off screen: scenery, effects, projectiles */
    SNAPSHOT_TIER_OWNED,     /* your own units off screen (control groups, minimap) */
    SNAPSHOT_TIER_ON_SCREEN, /* anything in the camera's view */
    SNAPSHOT_TIER_NEAR,      /* world presentation right at the camera focus */
};

/* Determine whether a client should receive updates for the given entity.
 * Games with visibility rules own that decision; otherwise, always send the
 * client's own entities and use a simple distance check for other entities. */
static bool SV_CanClientSeeEntity(client_t const *client, edict_t const *edict) {
    edict_t *clent = client->edict;
    if (ge->CanSeeEntity) {
        return ge->CanSeeEntity(client->full_vision ? BZ_REPLAY_OBSERVER : clent->client->ps.number, edict);
    }
    if (client->full_vision)
        return true;
    if (edict->s.player == clent->client->ps.number)
        return true;
    if (fabs(edict->s.origin.x - clent->client->ps.vieworigin.x) > VISUAL_DISTANCE)
        return false;
    if (fabs(edict->s.origin.y - clent->client->ps.vieworigin.y) > VISUAL_DISTANCE)
        return false;
    return true;
}

/* Whether a world sound (no CHAN_OWNER) goes to client: one on an entity while the entity is in its snapshot, one at a
 * point while its player sees the point (game_export.CanSeePoint), one with neither (a map's 2D sound) always. Every
 * world sound went to every client, so a death, an impact or a spell in the fog told each machine what happened there
 * and where (#2203, docs/architecture/fog-leaks.md). */
bool SV_ClientHearsSound(client_t const *client, edict_t const *ent, vec3_t const *origin) {
    if (ent) return SV_CanClientSeeEntity(client, ent);
    if (!origin) return true;
    return ge->CanSeePoint(client->full_vision ? BZ_REPLAY_OBSERVER : client->edict->client->ps.number, origin);
}

/* A visible edict's place in the snapshot's ranking: its tier from the camera and ownership, its distance squared. */
static inline visibleEntityCandidate_t SV_Candidate(edict_t const *clent, edict_t *edict, bool priority, int16_t memo) {
    float const dx = fabsf(edict->s.origin.x - clent->client->ps.vieworigin.x);
    float const dy = fabsf(edict->s.origin.y - clent->client->ps.vieworigin.y);
    uint8_t const tier =
        !priority && dx <= SNAPSHOT_NEAR_ENTITY_DISTANCE && dy <= SNAPSHOT_NEAR_ENTITY_DISTANCE ? SNAPSHOT_TIER_NEAR
        : dx <= SNAPSHOT_VIEW_HALF_WIDTH && dy <= SNAPSHOT_VIEW_HALF_DEPTH ? SNAPSHOT_TIER_ON_SCREEN
        : edict->s.player == clent->client->ps.number ? SNAPSHOT_TIER_OWNED
        : SNAPSHOT_TIER_OTHER;
    return MAKE(visibleEntityCandidate_t, edict, dx * dx + dy * dy, priority, tier, memo);
}

/* Where a memo's entity i lives in the ring of snapshot states. */
static entityState_t const *SV_MemoState(snapshotMemo_t const *memo, uint32_t i) {
    return &svs.client_entities[(memo->first_entity + i) % svs.num_client_entities];
}

/* Put an overflowed list, which the heap left in any order, back into edict order, the wire order the walk collects
 * in: mark each survivor's edict number and read the marks in order. qsort's merge sort, with its scratch allocation,
 * copies and a call per comparison, was a fifth of the live build on Divide and Conquer (#1269). Every number the wire
 * carries is below MAX_GAME_ENTITIES. */
static void SV_SortCandidatesByNumber(visibleEntityList_t *list) {
    static uint64_t marks[MAX_GAME_ENTITIES / 64];
    static int16_t slot[MAX_GAME_ENTITIES];
    static visibleEntityCandidate_t sorted[MAX_PACKET_ENTITIES];
    uint32_t lo = MAX_GAME_ENTITIES, hi = 0, count = 0;
    for (int i = 0; i < list->count; i++) {
        uint32_t const num = NUM_FOR_EDICT(list->items[i].edict);
        marks[num / 64] |= 1ull << (num % 64), slot[num] = (int16_t)i;
        lo = MIN(lo, num), hi = MAX(hi, num);
    }
    for (uint32_t word = lo / 64; list->count && word <= hi / 64; word++)
        for (; marks[word]; marks[word] &= marks[word] - 1)
            sorted[count++] = list->items[slot[word * 64 + (uint32_t)__builtin_ctzll(marks[word])]];
    memcpy(list->items, sorted, count * sizeof(sorted[0]));
}

/* Candidate heap root is the lowest-priority, farthest retained entity. */
static bool SV_CandidateWorse(visibleEntityCandidate_t const *a, visibleEntityCandidate_t const *b) {
    if (a->tier != b->tier) return a->tier < b->tier;
    if (a->priority != b->priority) return !a->priority;
    return a->score > b->score;
}

/* Move the candidate at `index` up until its parent is no better, as when it was the last one pushed on the heap. */
static void SV_SiftCandidateUp(visibleEntityCandidate_t *candidates, int index) {
    while (index > 0) {
        int parent = (index - 1) / 2;
        if (!SV_CandidateWorse(&candidates[index], &candidates[parent]))
            break;
        visibleEntityCandidate_t tmp = candidates[parent];
        candidates[parent] = candidates[index]; candidates[index] = tmp;
        index = parent;
    }
}

/* Keep the worst retained candidate at the root so overflow replacement is logarithmic. Most snapshots never overflow,
 * so the heap is built only when the first candidate past MAX_PACKET_ENTITIES arrives: sifting the list up one item
 * at a time builds exactly the heap that pushing each item had built, so which candidates survive is unchanged. */
static void SV_AddVisibleEntityCandidate(visibleEntityList_t *list, visibleEntityCandidate_t candidate) {
    visibleEntityCandidate_t *candidates = list->items;
    if (list->count < MAX_PACKET_ENTITIES) {
        candidates[list->count++] = candidate;
        return;
    }
    if (!list->heaped) {
        for (int index = 1; index < list->count; index++)
            SV_SiftCandidateUp(candidates, index);
        list->heaped = true;
    }
    if (!SV_CandidateWorse(&candidates[0], &candidate))
        return;
    candidates[0] = candidate;
    for (int index = 0;;) {
        int left = index * 2 + 1, right = left + 1, worst = index;
        if (left < list->count && SV_CandidateWorse(&candidates[left], &candidates[worst])) worst = left;
        if (right < list->count && SV_CandidateWorse(&candidates[right], &candidates[worst])) worst = right;
        if (worst == index)
            break;
        visibleEntityCandidate_t tmp = candidates[index];
        candidates[index] = candidates[worst]; candidates[worst] = tmp;
        index = worst;
    }
}

entityState_t *SV_NextClientEntity(void) {
    int index = svs.next_client_entities++ % svs.num_client_entities;
    return &svs.client_entities[index];
}

/* Static scenery the server ranks off screen keeps the frame this client's previous snapshot carried for it (`prev`,
 * sorted by number like the frame being built; `*cursor` walks it), so hundreds of explored trees emit no per-tick
 * frame deltas over LAN. The frame is the model's animation time and the renderer derives the sequence from it, so
 * the frozen value must be one the game authored. It was 0, outside every sequence: the renderer drew the bind pose
 * with static geoset alpha, showing portrait- or death-only geosets wherever the view box ranked scenery off screen
 * that the camera still showed (#434). Scenery new to the snapshot, or a slot now holding another model, takes its
 * current frame. */
static uint32_t SV_FrozenSceneryFrame(clientFrame_t const *prev, uint32_t *cursor, entityState_t const *state) {
    for (; prev && *cursor < prev->num_entities; ++*cursor) {
        entityState_t const *old = &svs.client_entities[(prev->first_entity + *cursor) % svs.num_client_entities];
        if (old->number > state->number)
            break;
        if (old->number == state->number)
            return old->model == state->model ? old->frame : state->frame;
    }
    return state->frame;
}

/* The edicts a client's snapshot may hold, ranked into `list` (SV_AddVisibleEntityCandidate). With a memo of the
 * player's own snapshot from this send pass (the replay recorder's full view, which shows more), an edict the memo
 * holds keeps the priority the game gave it there instead of being asked again. */
static void SV_CollectCandidates(client_t const *client, snapshotMemo_t const *memo, visibleEntityList_t *list) {
    edict_t *clent = client->edict;
    uint32_t m = 0;
    for (int index = 1; index < ge->num_edicts; index++) {
        edict_t *edict = EDICT_NUM(index);
#ifdef WC3_DEBUG_MINING
        bool const mining_entity = edict->s.class_id == MAKEFOURCC('n','g','o','l');
#endif
        if (!edict->inuse)
            continue;
        if (edict->svflags & SVF_NOCLIENT) {
#ifdef WC3_DEBUG_MINING
            if (mining_entity) fprintf(stderr, "WC3_MINING snapshot-skip client=%d ent=%d reason=noclient "
                                           "hidden=%d model=%d flags=%u\n", client->edict->client->ps.number, index,
                                           !!(edict->s.renderfx & RF_HIDDEN), !!edict->s.model,
                                           (unsigned)edict->s.flags);
#endif
            continue;
        }
        /* Owner-only entities are private snapshot state, unlike ordinary owned units. */
        if ((edict->svflags & SVF_OWNER_ONLY) && edict->s.player != clent->client->ps.number)
            continue;
        if (!edict->s.model && !edict->s.sound && !edict->s.event) {
#ifdef WC3_DEBUG_MINING
            if (mining_entity) fprintf(stderr, "WC3_MINING snapshot-skip client=%d ent=%d reason=no-presentation "
                                           "hidden=%d noclient=%d\n", client->edict->client->ps.number, index,
                                           !!(edict->s.renderfx & RF_HIDDEN),
                                           !!(edict->svflags & SVF_NOCLIENT));
#endif
            continue;
        }
        if (!SV_CanClientSeeEntity(client, edict) && index > ge->max_clients) {
#ifdef WC3_DEBUG_MINING
            if (mining_entity) fprintf(stderr, "WC3_MINING snapshot-skip client=%d ent=%d reason=out-of-view "
                                           "origin=(%.1f,%.1f) camera=(%.1f,%.1f) hidden=%d model=%d\n",
                                           client->edict->client->ps.number, index, edict->s.origin.x, edict->s.origin.y,
                                           clent->client->ps.vieworigin.x, clent->client->ps.vieworigin.y,
                                           !!(edict->s.renderfx & RF_HIDDEN), !!edict->s.model);
#endif
            continue;
        }
#ifdef WC3_DEBUG_MINING
        if (mining_entity) fprintf(stderr, "WC3_MINING snapshot-add client=%d ent=%d hidden=%d "
                                       "noclient=%d model=%d origin=(%.1f,%.1f)\n", client->edict->client->ps.number, index,
                                       !!(edict->s.renderfx & RF_HIDDEN),
                                       !!(edict->svflags & SVF_NOCLIENT), !!edict->s.model,
                                       edict->s.origin.x, edict->s.origin.y);
#endif
        while (memo && m < memo->num_entities && memo->entries[m].number < edict->s.number)
            m++;
        bool const hit = memo && m < memo->num_entities && memo->entries[m].number == edict->s.number;
        bool const priority = hit ? memo->entries[m].priority
            : ge->IsSnapshotPriorityEntity && ge->IsSnapshotPriorityEntity(clent->client->ps.number, edict);
        SV_AddVisibleEntityCandidate(list, SV_Candidate(clent, edict, priority, hit ? (int16_t)m : -1));
    }
}

/* Populate a client frame snapshot with all entities visible to the client.
 * The snapshot records the player state and a list of entity states that will
 * be delta-encoded and sent by SV_WriteFrameToClient. `memo` is the player's own snapshot of this send pass, built
 * in the same view, or NULL: a view in the player's fog takes its entities as they are, a full view what they share;
 * either copies each shared entity's customized state and freezes scenery against its own previous snapshot, so it
 * is what a build of its own was (#1269). `keep`, when given, remembers this snapshot for such views. */
static void SV_BuildClientFrameInView(client_t *client, snapshotMemo_t const *memo, snapshotMemo_t *keep) {
    edict_t *clent = client->edict;
    clientFrame_t const *prev = client->built_frames ? &client->frames[(client->built_frames - 1) & UPDATE_MASK] : NULL;
    /* Snapshots live in a ring indexed by how many this client has had built, not by game frame: a rate-limited
     * client skips frames, and skipped frame numbers must not evict the snapshot it will delta against. */
    clientFrame_t *frame = &client->frames[client->built_frames++ & UPDATE_MASK];
    uint32_t cursor = 0;
    /* Keep the per-client, per-frame candidate workspace off the stack. */
    static visibleEntityList_t list;
    visibleEntityCandidate_t const *candidates = list.items;

    list.count = 0, list.heaped = false;
    if (keep) keep->pass = 0;
    frame->ps = clent->client->ps;
    frame->num_entities = 0;
    frame->framenum = sv.framenum, frame->time = sv.time;
    frame->valid = true;
    if (!svs.client_entities || svs.num_client_entities == 0) {
        frame->first_entity = 0;
        return;
    }
    frame->first_entity = svs.next_client_entities;
    /* The player's own candidates: in wire order, and never more than a snapshot holds. One call site keeps
     * SV_AddVisibleEntityCandidate inlined into the walk, where it runs per edict. */
    if (memo && !client->full_vision)
        FOR_LOOP(i, memo->num_entities)
            list.items[list.count++] = SV_Candidate(clent, EDICT_NUM(memo->entries[i].number), memo->entries[i].priority, (int16_t)i);
    else
        SV_CollectCandidates(client, memo, &list);

    /* Without an overflow the list is still in edict order, the wire order; sorting it cost 11% of a snapshot. */
    if (list.heaped)
        SV_SortCandidatesByNumber(&list);
    /* The previous snapshot's entities must outlast this one's writes into the ring every client shares. */
    if (prev && svs.next_client_entities + list.count - prev->first_entity > svs.num_client_entities)
        prev = NULL;

    for (int index = 0; index < list.count; index++) {
        visibleEntityCandidate_t const *cand = &candidates[index];
        edict_t *edict = cand->edict;
        entityState_t *state = SV_NextClientEntity();
        if (cand->memo >= 0)
            *state = *SV_MemoState(memo, (uint32_t)cand->memo), state->frame = memo->entries[cand->memo].frame;
        else
            *state = edict->s, ge->CustomizeEntity(clent->client->ps.number, edict, state);
        if (keep)
            keep->entries[index] = (snapshotMemoEntry_t){ .number = state->number, .frame = state->frame,
                                                          .priority = cand->priority };
        if ((edict->svflags & SVF_STATIC_SCENERY) && cand->tier < SNAPSHOT_TIER_ON_SCREEN)
            state->frame = SV_FrozenSceneryFrame(prev, &cursor, state);
        frame->num_entities++;
    }
    if (keep)
        keep->pass = svs.send_pass, keep->clent = clent, keep->first_entity = frame->first_entity,
        keep->num_entities = frame->num_entities;
}

/* The snapshot of a shared seat's machine is built in its own view: its camera, and the selection CustomizeEntity marks
 * (RF_SELECTED is the game's, which knows whose selection a unit is in). A playing connection's snapshot is kept for
 * the replay recorder's views of its player (SV_ReplayMemo). */
void SV_BuildClientFrame(client_t *client) {
    SV_ClientView(client, CLIENT_VIEW_ENTER);
    SV_BuildClientFrameInView(client, NULL, SV_ReplayMemo(client));
    SV_ClientView(client, CLIENT_VIEW_EXIT);
}

/* A replay recorder's view built from the memo of its player's snapshot (SV_ReplayMemo), or afresh without one. A
 * memo is only valid for the send pass that built it, for that player's entity, and while the ring still holds its
 * states after this frame's writes; otherwise the view builds as it always did. */
void SV_BuildClientFrameFrom(client_t *client, snapshotMemo_t const *memo) {
    bool const valid = memo && memo->pass && memo->pass == svs.send_pass && memo->clent == client->edict &&
                       svs.next_client_entities + MAX_PACKET_ENTITIES - memo->first_entity <= svs.num_client_entities;
    SV_BuildClientFrameInView(client, valid ? memo : NULL, NULL);
}

static entityState_t const *SV_Baseline(uint32_t number) {
    return sv.baselines && number < (uint32_t)ge->max_edicts ? &sv.baselines[number] : NULL;
}

/* Write the delta-compressed entity list of this frame (MSG_WritePacketEntities) from the client's previous frame,
 * or in full without one; both lists live in svs.client_entities. */
void SV_EmitPacketEntities(clientFrame_t const *from, clientFrame_t const *to, sizeBuf_t *msg) {
    packetEntities_t const pe = {
        .from = { svs.client_entities, svs.num_client_entities, from ? from->first_entity : 0, from ? from->num_entities : 0 },
        .to = { svs.client_entities, svs.num_client_entities, to->first_entity, to->num_entities },
        .baseline = SV_Baseline, .debug = Cvar_Integer("sv_debug_entities", 0), .frame = sv.framenum, .tag = "SV" };
    MSG_WritePacketEntities(msg, &pe);
}

void SV_WritePlayerstateToClient(clientFrame_t const *from, clientFrame_t const *to, sizeBuf_t *msg) {
    player_t const *ps = &to->ps;
    player_t const *ops = NULL;
    player_t dummy;
    if (!from) {
        memset(&dummy, 0, sizeof(dummy));
        ops = &dummy;
    } else {
        ops = &from->ps;
    }
    MSG_WriteByte(msg, svc_playerinfo);
    MSG_WriteDeltaPlayerState(msg, ops, ps);
}

/* Queue the frame packet (svc_frame header + player state + entity list) on the
 * client's outgoing channel. On a lossless channel the client now holds it; over
 * UDP SV_WriteFrameToClient records the packet that carried it. The game datagram is asked for once per client and
 * frame (it may advance per-player state); the replay recorder reuses these bytes for its views of the player. */
void SV_QueueFrameForClient(client_t *client) {
    uint8_t data[MAX_GAME_DATAGRAM_SIZE];
    SV_ClientView(client, CLIENT_VIEW_ENTER);
    uint32_t size = ge->WriteClientDatagram(client->edict, data, sizeof(data));
    SV_ClientView(client, CLIENT_VIEW_EXIT);
    if (size > sizeof(data)) {
        fprintf(stderr, "SV_WriteFrameToClient: game datagram too large (%u)\n", (unsigned)size);
        size = 0;
    }
    SV_ReplayDatagram(client, data, size);
    SV_QueueFrameWithDatagram(client, data, size);
}

/* The frame packet of SV_QueueFrameForClient with a game datagram already written. */
void SV_QueueFrameWithDatagram(client_t *client, uint8_t const *data, uint32_t size) {
    uint32_t const slot = (client->built_frames - 1) & UPDATE_MASK;
    clientFrame_t *frame = &client->frames[slot];
    /* Delta against a frame the client has acknowledged (Q2), never merely the last one sent: a lost snapshot then
     * costs a larger delta instead of a desynchronised entity table. The client keeps its last UPDATE_BACKUP
     * snapshots and the server its entity ring, so a base that is too many snapshots back means a full resend. */
    clientFrame_t *oldframe = NULL;
    if (client->lastframe != (uint32_t)-1 && client->built_frames - client->delta_base.ordinal < UPDATE_BACKUP - 2 &&
        svs.next_client_entities - client->frames[client->delta_base.slot].first_entity <= svs.num_client_entities) {
        oldframe = &client->frames[client->delta_base.slot];
        if (!oldframe->valid || oldframe->framenum != client->lastframe) oldframe = NULL;
    }
    uint32_t start_size = client->netchan.message.cursize;

    MSG_WriteByte(&client->netchan.message, svc_frame);
    /* The frame's own number and time: a delayed observer's snapshot was built a while ago (sv_delay.c). */
    MSG_WriteLong(&client->netchan.message, frame->framenum);
    MSG_WriteLong(&client->netchan.message, frame->time);
    MSG_WriteLong(&client->netchan.message, oldframe ? oldframe->framenum : (uint32_t)-1);
    SZ_Write(&client->netchan.message, data, size);
    SV_WritePlayerstateToClient(oldframe, frame, &client->netchan.message);
    SV_EmitPacketEntities(oldframe, frame, &client->netchan.message);
    /* Where the snapshot lies in the message: the replay recorder's tap leaves it out of the client's events. */
    client->queued_frame.start = start_size, client->queued_frame.end = client->netchan.message.cursize;

    if (!Netchan_IsSequenced(&client->netchan)) { // lossless transport: the client holds what we sent
        client->lastframe = frame->framenum;
        client->delta_base.slot = slot;
        client->delta_base.ordinal = client->built_frames;
    }

    if (client->netchan.message.overflowed ||
        client->netchan.message.cursize + 1024 >= client->netchan.message.maxsize) {
        fprintf(stderr,
                "SV_WriteFrameToClient: frame=%u entities=%u old_entities=%u bytes=%u start=%u max=%u overflow=%d\n",
                (unsigned)sv.framenum,
                (unsigned)frame->num_entities,
                oldframe ? (unsigned)oldframe->num_entities : 0,
                (unsigned)client->netchan.message.cursize,
                (unsigned)start_size,
                (unsigned)client->netchan.message.maxsize,
                client->netchan.message.overflowed ? 1 : 0);
    }
}

/* Queue and send this frame to the client; returns the bytes sent. Over UDP, remember the packet that carried the
 * frame, so its acknowledgement says the client holds it. This was recorded before sending, against the packet's
 * expected sequence, so a frame the netchan dropped (overflowed message) still became a delta base. */
uint32_t SV_WriteFrameToClient(client_t *client) {
    uint32_t const sequence = client->netchan.outgoing_sequence + 1;
    SV_QueueFrameForClient(client);
    return SV_TransmitFrame(client, sequence);
}

/* Send the frame just queued, expected in packet `sequence` (outgoing_sequence + 1 before it was queued, which may
 * have sent a unicast on its own), and remember that packet as the one carrying the client's newest snapshot. */
uint32_t SV_TransmitFrame(client_t *client, uint32_t sequence) {
    struct netchan *chan = &client->netchan;
    uint32_t const bytes = Netchan_Transmit(NS_SERVER, chan), slot = (client->built_frames - 1) & UPDATE_MASK;
    if (Netchan_IsSequenced(chan) && chan->unreliable_sequence == sequence) {
        typeof(*client->sent_frames) *sent = &client->sent_frames[sequence % (sizeof(client->sent_frames) / sizeof(*client->sent_frames))];
        *sent = (typeof(*sent)){ .sequence = sequence, .framenum = client->frames[slot].framenum, .slot = slot,
                                 .ordinal = client->built_frames };
    }
    return bytes;
}

/* True while a rate-limited client's link is still draining its previous snapshot (Q2 SV_RateDrop). */
bool SV_ClientLinkBusy(client_t const *client) {
    return Netchan_IsSequenced(&client->netchan) && Cvar_Integer("sv_rate", 0) > 0 && svs.realtime < client->rate_clear_msec;
}

/* Forget which snapshots the client holds: the next one goes in full, and acknowledgements of packets sent so far
 * (a previous session's, or deltas the client could not decode) no longer name a delta base. */
void SV_ResetDeltaBase(client_t *client) {
    client->lastframe = (uint32_t)-1;
    memset(client->sent_frames, 0, sizeof(client->sent_frames));
}

/* The client acknowledged a packet: if it carried a snapshot, that snapshot is the new delta base. */
void SV_AcknowledgeFrames(client_t *client) {
    uint32_t const sequence = client->netchan.incoming_acknowledged;
    size_t const count = sizeof(client->sent_frames) / sizeof(*client->sent_frames);
    if (!sequence || client->sent_frames[sequence % count].sequence != sequence) return;
    typeof(*client->sent_frames) const *sent = &client->sent_frames[sequence % count];
    if (client->lastframe != (uint32_t)-1 && (int32_t)(sent->ordinal - client->delta_base.ordinal) <= 0) return;
    client->lastframe = sent->framenum;
    client->delta_base.slot = sent->slot;
    client->delta_base.ordinal = sent->ordinal;
}
