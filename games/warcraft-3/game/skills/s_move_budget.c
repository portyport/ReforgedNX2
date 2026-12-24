/* Move's path requests, #1228. Charge deterministic grid work independently
 * of the router's cached fields and of how far the unit manages to step. */
#include "s_move_budget.h"
#include "s_move_cells.h"

#define BZ_MOVE_PATH_LIMIT 1100u // cells per service, path-queue.j admits one more search at exactly this total
#define MOVE_PATH_SERVICE 60 // ms; path-queue.j serves requests every two movement updates
#define MOVE_PATH_ADJUST 4 // blocked clicks; path-cohorts.j's north edge released four per two services
#define BZ_PATH_SECTOR 16 // cells, translating an open row by 512 repeats its first batch
#define BZ_PATH_NEAR 20 // cells, the first long-path waypoint advances a sector below this distance
#define BZ_PATH_STANDARD 38 // cells, the 1200-unit reference walk for requests without a point route

/* Read only with a live request. A replacement order stamps the slot
 * again and loading clears all pending requests. */
static struct {
    uint32_t asked, ready;
    bool after_pass;
} move_request[MAX_ENTITIES];

void S_MoveRequestPath(edict_t *unit) {
    move_request[unit->s.number].asked = level.time;
    move_request[unit->s.number].ready = 0;
    move_request[unit->s.number].after_pass = level.paths.served == level.time + 1;
    unit->movement->path_request = ++level.paths.seq;
}

/* Finish earlier ticks first. A detour requested during movement
 * comes after the same tick's pass, so the walkers already waiting
 * keep their place. Within each pass the last order goes first. */
static int move_path_order(void const *a, void const *b) {
    edict_t const *left = *(edict_t *const *)a, *right = *(edict_t *const *)b;
    uint32_t const first = move_request[left->s.number].asked, second = move_request[right->s.number].asked;
    if (first != second) return first < second ? -1 : 1;
    bool const late = move_request[left->s.number].after_pass;
    if (late != move_request[right->s.number].after_pass) return late ? 1 : -1;
    uint32_t const x = left->movement->path_request, y = right->movement->path_request;
    return x < y ? 1 : x > y ? -1 : 0;
}

/* Twelve orders to the last walkable row fit together. The same twelve
 * directed past it, even with separate x coordinates, took three groups
 * of four, 120 ms apart. This work overlaps waiting behind older orders.
 * Stamp the whole batch before granting any of it. */
void S_MoveBeginPathService(edict_t **wait, uint32_t count, uint32_t now) {
    uint32_t const previous = (now - FRAMETIME) / MOVE_PATH_SERVICE;
    uint32_t adjusted = 0;
    level.paths.left = (now / MOVE_PATH_SERVICE - previous) * (BZ_MOVE_PATH_LIMIT + 1);
    if (count > 1) qsort(wait, count, sizeof(*wait), move_path_order);
    FOR_LOOP(i, count) {
        edict_t *ent = wait[i];
        uint32_t const index = ent->s.number;
        if (move_request[index].ready) continue;
        move_request[index].ready = previous + 1 + 2 * (adjusted / MOVE_PATH_ADJUST);
        vec2_t point;
        if (move_is_active_order_walk(ent) && ent->goalentity && ent->goalentity->route &&
            G_GetIssuedOrderPoint(ent, &point) && Vector2_distance(&point, &ent->goalentity->s.origin2) > EPSILON &&
            !CM_PointIsPathableForRadiusFlags(&point, ent->collision, M_UnitStaticPathingFlags(ent)))
            adjusted++;
    }
}

/* A pending head holds the queue. If it becomes ready in the second
 * service of a frame, discard any unused work from the first. */
bool S_MovePathReady(edict_t const *unit, uint32_t now) {
    uint32_t const ready = move_request[unit->s.number].ready;
    uint32_t const last = now / MOVE_PATH_SERVICE;
    if (ready > last) {
        level.paths.left = 0;
        return false;
    }
    if (ready > (now - FRAMETIME) / MOVE_PATH_SERVICE + 1)
        level.paths.left = MIN(level.paths.left, (last - ready + 1) * (BZ_MOVE_PATH_LIMIT + 1));
    return true;
}

/* One axis of a Move request in cells. Count in the direction of travel
 * so west and south see the same sector edges as east and north. */
typedef struct {
    int count, phase;
    float center; // signed distance from the walker to its cell centre
} moveAxis_t;

/* Cell offsets along and across the first leg, shared by steering and path cost. */
typedef struct { int run, side; } moveLeg_t;

static moveAxis_t move_path_axis(float from, float to) {
    float const cell = CM_PathCellWorldSize();
    int const start = (int)floorf(from / cell), end = (int)floorf(to / cell);
    int const index = end < start ? -1 - start : start;
    float const center = start + 0.5f - from / cell;
    return MAKE(moveAxis_t, .count = abs(end - start), .phase = index & (BZ_PATH_SECTOR - 1),
                .center = end < start ? -center : center);
}

/* A long walk only searches to its first intermediate point. In a straight
 * lane that point is one cell into the next sector at least 20 cells away.
 * Project the other axis onto the same grid on an oblique walk. */
static moveLeg_t move_path_leg(moveAxis_t x, moveAxis_t y, bool turn) {
    /* A turn is itself on the way to a further sector. Only the final
     * destination can skip the waypoint on entering its own sector. */
    int const end = x.count + x.phase - (turn ? 1 : BZ_PATH_SECTOR);
    for (int edge = BZ_PATH_SECTOR; edge <= end; edge += BZ_PATH_SECTOR) {
        int const run = edge + 1 - x.phase;
        /* Pick the lane at the sector edge. Projecting another cell
         * into the sector and rounding twice took the far lane on
         * every eighth walker in path-cohorts.j. */
        float const crossing = edge - x.phase - 0.5f + x.center;
        float const aim = y.phase - 1 - y.center + crossing * y.count / x.count;
        int const side = y.count < 2 || y.count + y.phase < BZ_PATH_SECTOR ? 0 :
            (int)roundf(aim / BZ_PATH_SECTOR) * BZ_PATH_SECTOR + 1 - y.phase;
        /* Starting on the cell edge instead of the centre can put the
         * same waypoint just outside the near radius (path-cost.j). */
        vec2_t const offset = { run + x.center, side + y.center };
        if (Vector2_dot(&offset, &offset) < BZ_PATH_NEAR * BZ_PATH_NEAR) continue;
        return MAKE(moveLeg_t, run, side);
    }
    return MAKE(moveLeg_t, x.count, y.count);
}

static uint32_t move_path_span(moveAxis_t x, moveAxis_t y, bool turn) {
    moveLeg_t const leg = move_path_leg(x, y, turn);
    int const major = MAX(leg.run, abs(leg.side)), minor = MIN(leg.run, abs(leg.side));
    /* Each cardinal and diagonal step can occur in either order. The grid
     * of their combinations includes the origin, with two side cells to
     * check at each diagonal corner. One cell off the axis costs the same
     * as a straight walk in the mixed-order probe. */
    if (minor < 2) return major + 1;
    return (minor + 1) * (major - minor + 1) + 2 * minor;
}

static uint32_t move_path_cost(edict_t const *unit) {
    if (!move_is_active_order_walk(unit) || !unit->goalentity || !unit->goalentity->route ||
        (unit->aiflags & AI_FLYING) || G_UnitHasFlag(unit, UNIT_FLAG_NO_PATHING)) return BZ_PATH_STANDARD;
    wc3LocalRoute_t const *route = &unit->movement->local_route;
    vec2_t const p = unit->s.origin2;
    vec2_t const goal = route->valid && route->cursor < route->count ? route->points[route->cursor] : unit->goalentity->s.origin2;
    moveAxis_t const x = move_path_axis(p.x, goal.x), y = move_path_axis(p.y, goal.y);
    bool const turn = route->valid && route->cursor + 1 < route->count;
    return x.count >= y.count ? move_path_span(x, y, turn) : move_path_span(y, x, turn);
}

/* A search can finish past the limit. Discard its excess before
 * starting the next 60 ms service, including two in the same frame. */
void S_MoveChargePath(edict_t *unit) {
    uint32_t const left = (level.paths.left - 1) % (BZ_MOVE_PATH_LIMIT + 1) + 1;
    uint32_t const cost = move_path_cost(unit);
    level.paths.left -= MIN(left, cost);
    unit->movement->path_request = 0;
}

/* On an open column the intermediate point lies at the odd cell centre of each pair (#2737).
 * South from x=144 toward x=64, the unit first moves east to 176. Aiming at the final click
 * throughout squeezed two columns of Footmen into a single splash. Keep diagonal routes separate. */
static bool move_column_point(vec2_t const *from, vec2_t const *goal, vec2_t *out) {
    float const cell = CM_PathCellWorldSize();
    moveAxis_t const x = move_path_axis(from->x, goal->x), y = move_path_axis(from->y, goal->y);
    bool const swap = y.count > x.count;
    moveAxis_t const maj = swap ? y : x, mn = swap ? x : y;
    if (maj.count < BZ_PATH_NEAR || mn.count >= BZ_PATH_SECTOR) return false;
    moveLeg_t const leg = move_path_leg(maj, mn, false);
    if (leg.run == maj.count) return false;
    int const start = (int)floorf((swap ? from->y : from->x) / cell);
    int const end = (int)floorf((swap ? goal->y : goal->x) / cell);
    int const edge = (start + (end < start ? -1 : 1) * (leg.run - 1)) | 1;
    int lane = (int)floorf((swap ? from->x : from->y) / cell) | 1;
    /* A click just across a sector boundary changes lanes on the last intermediate
     * leg. From (-2448,-80) toward (0,0) the turns were (-1488,-80) and (-464,48). */
    if (mn.phase + mn.count >= BZ_PATH_SECTOR && maj.count - leg.run < BZ_PATH_SECTOR) {
        int const target = (int)floorf((swap ? goal->x : goal->y) / cell);
        lane = (target & ~(BZ_PATH_SECTOR - 1)) + (lane < target ? 1 : BZ_PATH_SECTOR - 1);
    }
    float const along = (edge + 0.5f) * cell, across = (lane + 0.5f) * cell;
    *out = swap ? MAKE(vec2_t, across, along) : MAKE(vec2_t, along, across);
    return true;
}

/* Keep the current turn on the mover until it crosses the edge. Side steps during a pass
 * must not keep selecting a different lane. The original order remains the arrival target. */
bool S_MoveColumnDirection(edict_t *unit, vec2_t const *goal, vec2_t *dir) {
    routePath_t *path = &unit->movement->path;
    vec2_t const *from = &unit->s.origin2;
    vec2_t const delta = Vector2_sub(goal, from), left = Vector2_sub(&path->waypoint, from);
    bool const ahead = fabsf(delta.x) > fabsf(delta.y) ? delta.x * left.x > 0 : delta.y * left.y > 0;
    if (!path->valid || !ahead || Vector2_len(&left) <= MOVE_POINT_RANGE ||
        Vector2_distance(&path->target, goal) > EPSILON) {
        if (!move_column_point(from, goal, &path->waypoint)) return false;
        path->target = *goal;
    }
    if (!CM_LineIsPathableForRadiusFlags(from, &path->waypoint, 0, M_UnitStaticPathingFlags(unit))) return false;
    path->valid = true;
    *dir = Vector2_sub(&path->waypoint, from);
    return true;
}

/* Two parallel orders a row apart can share a sector turn. In the 150/200 pass the
 * centres got 19 apart before either left its row. Keep head-on and merging traffic
 * on the usual swept test. Only a direct column has both a turn and a clear line. */
bool S_MoveSeparateColumns(edict_t const *a, edict_t const *b) {
    if (!a->movement || !b->movement || !a->movement->flow_direct || !b->movement->flow_direct ||
        !a->movement->path.valid || !b->movement->path.valid || a->s.player != b->s.player) return false;
    vec2_t const *p = &a->s.origin2, *q = &b->s.origin2;
    vec2_t const *to = &a->movement->path.target, *other = &b->movement->path.target;
    vec2_t const first = Vector2_sub(to, p), second = Vector2_sub(other, q);
    bool const vertical = fabsf(first.y) > fabsf(first.x);
    if (vertical != (fabsf(second.y) > fabsf(second.x))) return false;
    if ((vertical ? first.y * second.y : first.x * second.x) <= 0) return false;
    float const cell = CM_PathCellWorldSize();
    float const gap = vertical ? to->x - other->x : to->y - other->y;
    float const row = floorf((vertical ? p->x : p->y) / cell);
    float const neighbour = floorf((vertical ? q->x : q->y) / cell);
    return fabsf(gap) >= cell && (row - neighbour) * gap > 0;
}
