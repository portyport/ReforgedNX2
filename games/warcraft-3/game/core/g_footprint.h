#ifndef G_FOOTPRINT_H
#define G_FOOTPRINT_H
#include "../g_local.h"

/* World bounds of the pathing cells occupied by a unit at this point, shared by placement and combat. */
box2_t G_FootprintBox(vec2_t const *point, float collision);

/* A corner can stop a carrier outside the handoff circle (#2259). Use the same
 * occupied square and blocked cells as melee reach, including transparent borders. */
static inline bool G_FootprintTouches(edict_t const *target, vec2_t const *at, float collision) {
    if (!target->pathtex) return false;
    box2_t const box = G_FootprintBox(at, collision);
    vec2_t const center = Box2_center(&box);
    return CM_SquareGapToPathingFootprint(target, &center) <= box.max.x - center.x;
}

#endif
