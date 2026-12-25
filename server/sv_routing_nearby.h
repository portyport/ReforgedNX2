/* The answers of one batch's closest-pathable searches (server/sv_routing.c, CM_BeginPathingBatch).
 *
 * A group's order looks for a spot for each unit among hundreds of candidates on a grid, the same grid for every unit.
 * In a wood each of those searches read ring after ring of cells up to the wood's edge: one click there took 1.5 s on a
 * PC. Nothing moves within a batch, so an answer holds until its end; and a search beside an answered one need not read
 * the rings that one found empty. Both give the cells a search from the start would. */
#ifndef sv_routing_nearby_h
#define sv_routing_nearby_h

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "common/shared.h"

#define NEARBY_ANSWERS 1024 // more than a group's candidates: 25 by 25 at most for twelve units

typedef struct {
    vec2_t at;        /* what was asked, in cells */
    int radius_cells; /* the mover's square */
    int ring;         /* the first ring around at's cell that holds a pathable cell */
    int x, y;         /* the closest one */
} nearbyAnswer_t;

static struct {
    nearbyAnswer_t list[NEARBY_ANSWERS];
    uint32_t count;
} nearby;

static void nearby_forget(void) { nearby.count = 0; }

static nearbyAnswer_t const *nearby_find(vec2_t at, int radius_cells) {
    FOR_LOOP(i, nearby.count) {
        nearbyAnswer_t const *a = &nearby.list[i];
        if (a->at.x == at.x && a->at.y == at.y && a->radius_cells == radius_cells) return a;
    }
    return NULL;
}

/* No ring before this one holds a pathable cell: an answered neighbour's rings, less the way to it. */
static int nearby_first_ring(int x, int y, int radius_cells) {
    int first = 1;
    FOR_LOOP(i, nearby.count) {
        nearbyAnswer_t const *a = &nearby.list[i];
        int const dx = abs((int)floorf(a->at.x) - x), dy = abs((int)floorf(a->at.y) - y);
        if (a->radius_cells == radius_cells) first = MAX(first, a->ring - MAX(dx, dy));
    }
    return first;
}

static void nearby_keep(nearbyAnswer_t answer) {
    if (nearby.count < NEARBY_ANSWERS) nearby.list[nearby.count++] = answer;
}

#endif
