/*
 * sv_snapshot_memo.h — what a player's snapshot asked the game, for the replay recorder's views (#1269,
 * docs/architecture/replays.md).
 */
#ifndef sv_snapshot_memo_h
#define sv_snapshot_memo_h

#include "game.h"

/* What one snapshot asked the game, kept so the replay recorder's views of the same player in the same send pass ask
 * nothing twice (#1269): the edicts it holds in wire order, whether each is a priority entity, and each state's frame
 * before off-screen scenery froze it; the customized states stay in svs.client_entities. Filled by the build of a
 * playing connection's snapshot, read by the recorder's two views of that player (sv_replay.c owns them). */
typedef struct {
    uint32_t number, frame;
    bool priority;
} snapshotMemoEntry_t;
typedef struct {
    uint32_t pass;                /* svs.send_pass the snapshot was built in; 0: never built */
    edict_t const *clent;         /* the player's entity it was built for */
    uint32_t first_entity, num_entities; /* its states in svs.client_entities */
    snapshotMemoEntry_t entries[MAX_PACKET_ENTITIES];
} snapshotMemo_t;

#endif
