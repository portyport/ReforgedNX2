/* Collision-zero walkers can walk through an idle unit, but cannot end in its
 * cell (#969). Use the placement search to measure the crowd around the click. */
#include "s_move_cells.h"
#include "../core/g_footprint.h"

/* The placement rings are square, including their corners. */
static float cell_distance(vec2_t const *a, vec2_t const *b) {
    return MAX(fabsf(a->x - b->x), fabsf(a->y - b->y));
}

/* Try the nearer neighbour first. If neither fits, continue the ordinary
 * placement search instead of circling the corner. */
static bool move_row_slot(edict_t *ent, vec2_t *mid, vec2_t along, float radius) {
    if (G_CanRepositionUnitAt(ent, mid)) return true;
    float const cell = CM_PathCellWorldSize();
    for (float distance = cell; distance <= radius; distance += cell) {
        vec2_t const near_pos = Vector2_mad(mid, distance / cell, &along);
        vec2_t const far_pos = Vector2_mad(mid, -distance / cell, &along);
        if (G_CanRepositionUnitAt(ent, &near_pos)) {
            *mid = near_pos;
            return true;
        }
        if (G_CanRepositionUnitAt(ent, &far_pos)) {
            *mid = far_pos;
            return true;
        }
    }
    return false;
}

/* On the far edge a walker can enter the middle even if another just stopped
 * there. In both centred runs with the inner five rows full, only a side row
 * released a unit beyond the ring. last_origin holds the approach while the
 * walker steers around the crowd. Keep a follower on the row in front of it. */
static bool move_held_row(edict_t *ent, vec2_t center, vec2_t along, vec2_t *mid) {
    float const cell = CM_PathCellWorldSize(), radius = cell_distance(mid, &center);
    vec2_t const *goal = &ent->goalentity->s.origin2;
    if (cell_distance(mid, goal) < radius) return move_row_slot(ent, mid, along, cell);
    vec2_t adjacent;
    if (!G_FindUnitUnstuckPosition(ent, mid, &adjacent) || cell_distance(mid, &adjacent) > cell) return false;
    vec2_t const approach = Vector2_sub(&ent->movement->last_origin, goal);
    bool const vertical = along.y != 0;
    bool const lateral = vertical != (fabsf(approach.x) > fabsf(approach.y));
    float const depth = vertical ? adjacent.x - center.x : adjacent.y - center.y;
    return lateral || radius <= 2 * cell || fabsf(depth) <= radius || move_row_slot(ent, mid, along, radius);
}

/* The placement search tells us which ring still has room. Its south-first
 * scan sent walkers across the crowd. In the centred wave a walker coming
 * round the north side followed that row towards the middle. */
static bool move_crowd_side(edict_t *ent, vec2_t center, float radius, vec2_t *spot) {
    vec2_t const *at = &ent->s.origin2;
    /* Pass on the side of the order line the walker is already on. The click
     * can be right on the cell boundary, half a cell away from its centre. */
    vec2_t const from = Vector2_sub(at, &ent->goalentity->s.origin2);
    bool const west_east = fabsf(from.x) > fabsf(from.y);
    vec2_t const corner = { center.x + copysignf(radius, from.x), center.y + copysignf(radius, from.y) };
    vec2_t side = west_east ? MAKE(vec2_t, corner.x, center.y) : MAKE(vec2_t, center.x, corner.y);
    float const cell = CM_PathCellWorldSize();
    vec2_t const dx = { copysignf(cell, from.x), 0 }, dy = { 0, copysignf(cell, from.y) };
    if (Vector2_distance(at, &side) > MOVE_POINT_RANGE && !G_CanRepositionUnitAt(ent, &side)) {
        if (cell_distance(at, &center) <= radius + MOVE_POINT_RANGE) {
            if (!move_held_row(ent, center, west_east ? dy : dx, &side)) return false;
        } else {
            /* Pass a held edge on the outside, then turn along the adjoining row. */
            vec2_t next = west_east ? MAKE(vec2_t, center.x, corner.y) : MAKE(vec2_t, corner.x, center.y);
            vec2_t const along = west_east ? dx : dy;
            if (!move_row_slot(ent, &next, along, cell)) return false;
            vec2_t const edge = Vector2_sub(at, &center);
            bool const at_corner = MIN(fabsf(edge.x), fabsf(edge.y)) >= radius - MOVE_POINT_RANGE;
            side = at_corner ? next : Vector2_add(&corner, &along);
        }
    }
    if (G_NearestCliffLevel(&side) != G_NearestCliffLevel(&center) ||
        !CM_LineIsPathableForRadiusFlags(at, &side, 0, M_UnitStaticPathingFlags(ent))) return false;
    *spot = side;
    return true;
}

/* Two arrivals can be in one cell. In the centred wave walker 13 stood in its
 * first free neighbour, (48,144), beside 8. Do not jump a second ring or cross
 * blocked terrain. Pushing back out of a near row left the tail five rows back. */
static bool move_cell_rest(edict_t *ent, vec2_t mid, float radius, vec2_t *spot) {
    vec2_t const *goal = &ent->goalentity->s.origin2, *at = &ent->s.origin2;
    vec2_t here;
    if (!G_FindUnitUnstuckPosition(ent, at, &here)) return false;
    if (Vector2_distance(at, &here) > EPSILON &&
        (radius <= CM_PathCellWorldSize() || cell_distance(at, goal) < radius ||
         Vector2_distance(&here, goal) < Vector2_distance(at, goal))) return false;
    if (cell_distance(&here, &mid) > CM_PathCellWorldSize() ||
        !CM_LineIsPathableForRadiusFlags(at, &here, 0, M_UnitStaticPathingFlags(ent))) return false;
    *spot = here;
    return true;
}

moveCellGoal_t S_MoveCellGoal(edict_t *ent, float step, vec2_t *spot) {
    vec2_t const *goal = &ent->goalentity->s.origin2, *at = &ent->s.origin2;
    if (!CM_LineIsPathableForRadiusFlags(at, goal, 0, M_UnitStaticPathingFlags(ent)) ||
        !G_FindUnitUnstuckPosition(ent, goal, spot) || Vector2_distance(spot, goal) < 0.01f)
        return MOVE_CELL_NONE;
    box2_t const click = G_FootprintBox(goal, 0), current = G_FootprintBox(at, 0);
    vec2_t const center = Box2_center(&click);
    float const radius = cell_distance(spot, &center);
    bool const side = radius > CM_PathCellWorldSize() && move_crowd_side(ent, center, radius, spot);
    float const ring = Vector2_distance(spot, goal), distance = Vector2_distance(at, goal);
    /* A corner is farther from the click than the middle of either edge.
     * Dropping steering there cut diagonally back into a full row. */
    float const reach = cell_distance(spot, &center);
    if (side ? cell_distance(at, &center) > reach + step : distance > ring + step) return MOVE_CELL_NONE;
    if (cell_distance(&current.min, &click.min) == radius &&
        (radius <= CM_PathCellWorldSize() || (!side && distance >= ring) || Box2_containsPoint(&current, spot)) &&
        move_cell_rest(ent, Box2_center(&current), radius, spot)) return MOVE_CELL_STOP;
    return side && reach == radius ? MOVE_CELL_APPROACH : MOVE_CELL_PASS;
}
