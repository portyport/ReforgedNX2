#ifndef S_CARGO_LANE_H
#define S_CARGO_LANE_H
#include "s_skills.h"
#include "../core/g_footprint.h"

/* #2273. Workers converging on the same entrance can claim overlapping
 * squares a cell ahead even while their collision circles are clear. */
static box2_t cargo_next_square(edict_t *unit, edict_t *transport) {
    vec2_t dir = Vector2_sub(&transport->s.origin2, &unit->s.origin2);
    if (Vector2_len(&dir) <= EPSILON) return G_FootprintBox(&unit->s.origin2, unit->collision);
    Vector2_normalize(&dir);
    vec2_t const next = Vector2_mad(&unit->s.origin2, CM_PathCellWorldSize(), &dir);
    return G_FootprintBox(&next, unit->collision);
}

static bool cargo_boarding(edict_t const *unit) {
    return !IS_HOLLOW(unit) && unit->currentmove && unit->currentmove->proc == CAbilityBattlestations &&
        unit->currentmove->travel && !G_UnitHasFlag(unit, UNIT_FLAG_PAUSED);
}

/* The worker crossing the face yields to the one approaching it head on.
 * Only active boarders can reserve a lane. A hidden passenger releases it. */
static bool cargo_lane_taken(edict_t *unit, edict_t *transport) {
    edict_t *nearby[MAX_CARGO];
    vec2_t const p = unit->s.origin2, d = Vector2_sub(&p, &transport->s.origin2);
    float const reach = 4 * CM_PathCellWorldSize();
    box2_t const area = { { p.x - reach, p.y - reach }, { p.x + reach, p.y + reach } };
    box2_t const want = cargo_next_square(unit, transport);
    uint32_t const n = gi.BoxEdicts(&area, nearby, MAX_CARGO, cargo_boarding);
    FOR_LOOP(i, n) {
        edict_t *other = nearby[i];
        if (other == unit || other->orders->resource_goal != transport) continue;
        vec2_t const b = Vector2_sub(&other->s.origin2, &transport->s.origin2);
        if (MIN(fabsf(b.x), fabsf(b.y)) >= MIN(fabsf(d.x), fabsf(d.y))) continue;
        box2_t const held = G_FootprintBox(&other->s.origin2, other->collision);
        box2_t const next = cargo_next_square(other, transport);
        if (Box2_intersects(&want, &held) || Box2_intersects(&want, &next)) return true;
    }
    return false;
}

#endif
