#ifndef S_CARRION_ORDER_H
#define S_CARRION_ORDER_H

#include "s_skills.h"

#define SWARM_CELL_SIZE 256.0f // world units between measured changes in AUcs callback order (#2478)

/* A sweep snapshots the identity and order before any damage callback can move a unit. */
typedef struct {
    uint32_t index, serial;
    float along, row, column;
    uint32_t newest;
} carrionCandidate_t;

/* At one contact, 1.29.2 visits rows south to north and columns west to east,
 * newest unit first within each cell. Use the first cell shared by both bounds. */
static void swarm_contact_cell(carrionCandidate_t *hit, vec2_t center, float width) {
    edict_t const *unit = &globals.edicts[hit->index];
    float const radius = MAX(0.0f, unit->collision);
    hit->row = floorf(MAX(center.y - width, unit->s.origin2.y - radius) / SWARM_CELL_SIZE);
    hit->column = floorf(MAX(center.x - width, unit->s.origin2.x - radius) / SWARM_CELL_SIZE);
    hit->newest = unit->serial;
}

static int carrion_candidate_compare(void const *a, void const *b) {
    carrionCandidate_t const *left = a, *right = b;
    if (left->along != right->along) return left->along < right->along ? -1 : 1;
    if (left->row != right->row) return left->row < right->row ? -1 : 1;
    if (left->column != right->column) return left->column < right->column ? -1 : 1;
    if (left->newest != right->newest) return left->newest > right->newest ? -1 : 1;
    return (left->index > right->index) - (left->index < right->index);
}

#endif
