/*
 * s_move_stand.c — where a unit ordered to a point it cannot stand on walks (issue #685,
 * docs/games/warcraft-3/move-unreachable-goal.md).
 *
 * Measured in 1.29.2 on a flat map: a unit ordered into a closed shape heads for the stand cell nearest the goal's cell,
 * on a tie the one nearer itself, so it keeps the face toward its start, and walks round to that cell however long the
 * walk (one fresh order per map, up to 25 times the straight distance). The order used to snap the point to the first
 * closest cell a ring scan found, whatever the start, so units of one size all went to the same face.
 */

#include "g_local.h"
#include "../core/g_footprint.h"

/* A diagonal opening beyond an isolated click used to pull the walker away from a clear approach
 * to the facing wall. In stand-mirror.j only corners on the approach side win. Keep a nearer corner
 * on that side and axial destinations (including a walk round to a thinner wall) unchanged. */
static void move_stand_face(edict_t const *ent, vec2_t const *point, uint32_t here, vec2_t *out) {
    box2_t const box = G_FootprintBox(point, 0);
    vec2_t const goal = Box2_center(&box), from = ent->s.origin2;
    vec2_t const delta = Vector2_sub(&from, &goal), corner = Vector2_sub(out, &goal);
    if (!corner.x || !corner.y || Vector2_dot(&delta, &corner) >= 0)
        return;

    float const cell = CM_PathCellWorldSize(), radius = ent->collision;
    bool const along_x = fabsf(delta.x) > fabsf(delta.y);
    float const span = along_x ? delta.x : delta.y;
    vec2_t const step = along_x ? MAKE(vec2_t, copysignf(cell, span), 0) : MAKE(vec2_t, 0, copysignf(cell, span));
    /* Limit this to clicks on the facing edge of the isolated ground. Applying it inside a
     * walkable pocket stopped move-into-pit.j q1 at the near wall instead of walking round. */
    vec2_t const next = Vector2_add(&goal, &step);
    if (CM_PointIsPathableForRadius(&next, radius))
        return;

    /* Check the first cell of our region along the approach axis. A second obstruction between
     * the walker and that face still requires routing, so keep the ordinary destination there. */
    for (int i = 2; i * cell <= fabsf(span); i++) {
        vec2_t const face = Vector2_mad(&goal, i, &step);
        if (!CM_PointIsPathableForRadius(&face, radius) || CM_StaticRegionForRadius(&face, radius) != here)
            continue;
        if (CM_LineIsWalkableForRadius(&from, &face, radius))
            *out = face;
        return;
    }
}

/* The point a unit ordered to 'point' walks to: the point itself where the unit can stand on it and get there, else
 * the nearest stand point in its region, adjusted for an isolated edge above, else (no legal cell
 * round the unit) the closest pathable point, as every order took before. A walker's point in another walkable region
 * (a walled pit) is one it cannot get to and takes the same search; the region labels know walking only, so other
 * movers keep the point.
 * Fix (#685): the search was capped at twice the straight distance, fitted on probe scenes played one after another
 * on one map, where an earlier search changes which face 1.29.2 takes. Played one order per map, 1.29.2 walked round
 * in all 16 scenes up to 25 times the straight distance, the bars the cap was fitted on included; the cap kept the
 * unit on the near face, or still at its start when it stood against that face. */
bool M_MoveStandPoint(edict_t const *ent, vec2_t const *point, vec2_t *out) {
    if (!ent || !point || !out) return false;
    *out = *point;
    /* Fix (#2814): SetUnitPathing(u, false) ignores static footprints and walkable regions;
     * snapping clicked points out of tower footprints or onto the near side of a wall broke
     * player right-clicks (S_MovePlayerGroupOrder) even when movement itself allowed crossing. */
    if (G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING))
        return true;
    uint8_t const flags = M_UnitStaticPathingFlags((edict_t *)ent);
    uint32_t const here = flags == CM_PATHING_UNWALKABLE ? CM_StaticRegionForRadius(&ent->s.origin2, ent->collision) : 0;

    bool const open = CM_PointIsPathableForRadiusFlags(point, ent->collision, flags);
    if (open && (!here || CM_StaticRegionForRadius(point, ent->collision) == here))
        return true;
    if (CM_ClosestReachablePointForRadiusFlags(&ent->s.origin2, point, ent->collision, flags, out)) {
        if (open && here)
            move_stand_face(ent, point, here, out);
        return true;
    }
    return CM_ClosestPathablePointForRadiusFlags(point, ent->collision, flags, out);
}
