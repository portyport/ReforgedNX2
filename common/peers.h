#ifndef common_peers_h
#define common_peers_h

/*
 * What the other players of a game let this client see of their screens while they play: where each one points, what
 * it is about to place there and what it has selected (docs/architecture/network.md#peers). The game decides who shows
 * what to whom and writes the records for each recipient (game_export.WriteClientDatagram, flag
 * BZ_GAME_DATAGRAM_PEERS); the client (client/cl_peers.c) copies them, moves each pointer on smoothly between two
 * samples and draws. Every frame carries the whole snapshot, so a lost one costs a frame, and a frame without the
 * section means that nobody shows anything.
 *
 * On the wire: peersHeader_t, then its pointers, ghosts and marks, packed as below.
 */

#include "common/shared.h"

#define MAX_PEERS 32 // pointers; one for each machine of a game: 28 player slots and 4 machines that share a player
#define MAX_PEER_GHOSTS 64 // structures; one under each pointer and as many again that builders are on their way to
#define MAX_PEER_MARKS 744 // selected entities; 24, a full selection, for each pointer but the viewer's own. With all the
                           // rest a section has 4884 bytes then, of the MAX_GAME_DATAGRAM_SIZE it shares

typedef struct {
    uint8_t pointers, ghosts; /* records that follow, at most MAX_PEERS and MAX_PEER_GHOSTS */
    uint16_t marks;           /* at most MAX_PEER_MARKS */
    uint16_t font;            /* CS_FONTS: the names', 0 draws none */
    uint16_t reserved;        /* 0 */
} peersHeader_t;

/* One player's pointer. The client keeps none of it but the last drawn place, which `id` finds again. */
typedef struct {
    uint8_t id;           /* the machine; the same number from frame to frame while it is in the game */
    uint8_t color;        /* team colour index (refExport_t.TeamColor) */
    uint8_t alpha;        /* 0..255; the game fades a pointer that rests or left the world */
    uint8_t interaction;  /* as UI_PLAYERSTAT_CURSOR_INTERACTION */
    int16_t x, y;         /* world units, the ground under it */
    uint16_t model;       /* CS_MODELS: its cursor; 0 shows none (a structure stands for it) */
    uint16_t name;        /* the player's, as entityState_t.name; 0 none */
    uint16_t icon;        /* CS_IMAGES: the command it is about to give; 0 none */
    uint16_t area;        /* CS_IMAGES: the area that command would reach, drawn around the pointer; 0 none */
    uint16_t area_radius; /* world units */
    uint16_t reserved;    /* 0 */
} peerPointer_t;

/* A structure a player is about to place, or has ordered and nobody has started. */
typedef struct {
    int16_t x, y;   /* world units */
    uint16_t model; /* CS_MODELS */
    uint8_t color;  /* team colour index */
    uint8_t alpha;  /* 0..255 */
    float scale, angle;
    uint32_t frame; /* the model's frame it stands still in */
} peerGhost_t;

/* An entity a player has selected. Two players' marks on one entity are two records. */
typedef struct {
    uint16_t entity;
    uint8_t color;    /* team colour index */
    uint8_t reserved; /* 0 */
} peerMark_t;

_Static_assert(sizeof(peersHeader_t) == 8, "the peers header is a wire record");
_Static_assert(sizeof(peerPointer_t) == 20, "a peer's pointer is a wire record");
_Static_assert(sizeof(peerGhost_t) == 20, "a peer's ghost is a wire record");
_Static_assert(sizeof(peerMark_t) == 4, "a peer's mark is a wire record");
_Static_assert(MAX_PEERS <= UINT8_MAX && MAX_PEER_GHOSTS <= UINT8_MAX && MAX_PEER_MARKS <= UINT16_MAX,
               "peersHeader_t counts every record it may carry");
_Static_assert(MAX_CLIENTS < MAX_PEERS, "every player has a pointer");

/* What the records after the header take on the wire. */
static inline uint32_t peers_size(peersHeader_t const *header) {
    return header->pointers * (uint32_t)sizeof(peerPointer_t) + header->ghosts * (uint32_t)sizeof(peerGhost_t) +
           header->marks * (uint32_t)sizeof(peerMark_t);
}

/* A world coordinate as the records and a client's report have it. A place next to the last one that fits may not: a
 * structure is moved onto a grid. */
static inline int16_t peers_coord(float value) { return (int16_t)MAX(INT16_MIN, MIN(INT16_MAX, value)); }

#endif
