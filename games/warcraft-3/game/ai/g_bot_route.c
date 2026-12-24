#include "ai/bot_route.h"
#include "core/g_footprint.h"

/* Computer players make a short route estimate before committing a worker (#1296, #1513), and a long one to learn how
 * far on foot an enemy or a creep camp is (#2139).
 * A clear square is one step, however much ground it covers. Obstacles split it in quarters.
 * A worker's way to a tree is one cell wide, all others two, which can shut a gap or a corner to them.
 * The worker's eventual movement and the checks on the order itself are separate. */
#define BR_LEVELS 4 // sizes of clear squares, 64, 128, 256 and 512 world units
#define BR_TILE (1 << (BR_LEVELS - 1)) // cells in the largest square
#define BR_SIDE (10 * BR_TILE) // cells, covers the 25-cell site radius plus a full tile on each side
#define BR_WOOD 32 // queue pops per tree, including stale entries
#define BR_BUILD 15 // queue pops per site, enough to reach fbAy1's diagonal but not fbA's
#define BR_PUSHES (4 * (BR_TILE + 1)) // entries one pop can add to the queue, four full edges and four corners
#define BR_SPARE 100 // queue pops the next way of a question gets beyond what this one took (1.29.2, 0xac22d4)
#define BR_COST 24 // units per cell for comparing routes before rounding the chosen path to half-cells

/* One square. Its first point of entry stays put even if a shorter route reaches another point. */
typedef struct {
    point2_t at;
    int32_t side, cost, length;
    uint32_t visit;
} brNode_t;

/* Queue entries keep the cost they had on insertion so a later improvement supersedes them. */
typedef struct {
    brNode_t *node;
    int32_t cost, rank;
} brEntry_t;

/* The edges of a square in the order they are tried. South and north run east, east and west run north. */
typedef enum { BR_SOUTH, BR_EAST, BR_NORTH, BR_WEST, BR_EDGES } brSide_t;

/* An edge of a square. An occupied neighbour can expose several shorter entrances on that edge. */
typedef struct {
    point2_t at;
    int32_t level;
    brSide_t side;
} brEdge_t;

/* The cells round an entrance that decide whether a mover two cells wide gets in, by their offset. It stands on the
 * entrance and the cells east, north and north-east of it. */
#define BR_REACH 2 // cells from an entrance to the farthest one looked at
#define BR_ROUND (2 * BR_REACH + 1) // cells a side of the square looked at
#define BR_AT(x, y) (1u << (((y) + BR_REACH) * BR_ROUND + (x) + BR_REACH)) // one cell of it
enum { BR_E = BR_AT(1, 0), BR_N = BR_AT(0, 1), BR_NE = BR_AT(1, 1), BR_ALL = BR_E | BR_N | BR_NE };

/* What has to be clear at an entrance: all of `room`, and one of `ways` where there are any. */
typedef struct {
    uint32_t room, ways[3];
} brRoom_t;

/* 1.29.2 asks for less than the whole mover where it takes the rest for granted, and for a way round the corner at the
 * end of an edge (0x8a2ed0 to 0x8a5200). */
static brRoom_t const br_rooms[4][BR_EDGES] = {
    /* from a square of more than one cell, */
    { { BR_E }, { BR_ALL }, { BR_ALL }, { BR_N } },
    /* and there to the last cell of the square it comes to. */
    { { BR_E | BR_NE, { BR_AT(1, 2), BR_AT(-1, 0) } },
      { BR_ALL, { BR_AT(0, -1) | BR_AT(1, -1), BR_AT(-2, 1) | BR_AT(-1, 1), BR_AT(-1, 1) | BR_AT(0, -1) } },
      { BR_ALL, { BR_AT(-1, 0) | BR_AT(-1, 1), BR_AT(1, -2) | BR_AT(1, -1), BR_AT(1, -1) | BR_AT(-1, 0) } },
      { BR_N | BR_NE, { BR_AT(2, 1), BR_AT(0, -1) } } },
    /* From a single cell, */
    { { BR_E }, { BR_E | BR_NE }, { BR_N | BR_NE }, { BR_N } },
    /* and there to an odd cell of a larger square. */
    { { BR_E, { BR_AT(1, -2), BR_AT(-1, 0) } },
      { BR_E | BR_NE },
      { BR_N | BR_NE },
      { BR_N, { BR_AT(-2, 1), BR_AT(0, -1) } } },
};
/* The corners after them: south-east, north-east, north-west, south-west. */
static brRoom_t const br_corners[BR_EDGES] = { { BR_E }, { BR_ALL }, { BR_N }, { 0 } };

/* A route grid, a town's window or the whole map, and the complete footprints it is mended from: a town's return as the
 * wood search advances. In both one word holds an 8x8 tile, so all four square sizes can be tested with one mask. */
struct botRoutes_s {
    vec2_t base;
    point2_t center, size; /* cells; the size is in whole tiles */
    brNode_t *nodes, *goal, *from; /* `nodes` has one for each cell */
    brEntry_t *open;
    uint32_t count, visit;
    uint32_t limit, used; /* queue pops a search may take, and those the last one took */
    int32_t width;
    bool *known; /* the whole map's: which tiles have been read; NULL for a town's window, read as a whole */
    uint64_t *full, grid[];
};

/* The whole map's grid and the CM_GetPathRevision its tiles were read at. Process-local: G_BotShutdown drops it. */
static botRoutes_t *br_map;
static uint32_t br_revision;

/* One block, for the caller to free as a whole. */
static botRoutes_t *br_new(point2_t size, uint32_t limit) {
    size_t const cells = (size_t)size.x * size.y, tiles = cells / (BR_TILE * BR_TILE);
    size_t const clear = sizeof(botRoutes_t) + 2 * tiles * sizeof(uint64_t) + cells * sizeof(brNode_t);
    size_t const open = (1 + limit * BR_PUSHES) * sizeof(brEntry_t);
    botRoutes_t *r = gi.MemAlloc(clear + open + tiles * sizeof(bool));
    memset(r, 0, clear);
    r->size = size;
    r->limit = limit;
    r->full = r->grid + tiles;
    r->nodes = (brNode_t *)(r->full + tiles);
    r->open = (brEntry_t *)(r->nodes + cells);
    return r;
}

static point2_t br_cell(botRoutes_t const *r, vec2_t p) {
    return MAKE(point2_t, (int)floorf((p.x - r->base.x) / WC3_BUILD_GRID),
                (int)floorf((p.y - r->base.y) / WC3_BUILD_GRID));
}

static bool br_inside(botRoutes_t const *r, point2_t p) {
    return (unsigned)p.x < (unsigned)r->size.x && (unsigned)p.y < (unsigned)r->size.y;
}

/* One tile of the whole map from the static path cells, which hold the ground and all that stands on it. */
static void br_read(botRoutes_t *r, uint32_t tile) {
    uint32_t const wide = r->size.x / BR_TILE;
    vec2_t const low = {r->base.x + tile % wide * BR_TILE * WC3_BUILD_GRID, r->base.y + tile / wide * BR_TILE * WC3_BUILD_GRID};
    uint64_t word = 0;
    FOR_LOOP(y, BR_TILE * 2) FOR_LOOP(x, BR_TILE * 2) {
        vec2_t const p = {low.x + (x + 0.5f) * WC3_BUILD_CELL, low.y + (y + 0.5f) * WC3_BUILD_CELL};
        uint8_t flags;
        if (!CM_GetPathingFlagsAt(&p, &flags) || (flags & CM_PATHING_UNWALKABLE))
            word |= UINT64_C(1) << (y / 2 * BR_TILE + x / 2);
    }
    r->grid[tile] = r->full[tile] = word;
    r->known[tile] = true;
}

/* The word of `grid`, the route grid or the complete one, that holds this cell. */
static uint64_t *br_tile(botRoutes_t *r, uint64_t *grid, point2_t p) {
    uint32_t const tile = p.y / BR_TILE * (r->size.x / BR_TILE) + p.x / BR_TILE;
    if (r->known && !r->known[tile]) br_read(r, tile);
    return grid + tile;
}

static int32_t br_bit(point2_t p) { return (p.y % BR_TILE) * BR_TILE + p.x % BR_TILE; }

/* A single occupied cell splits every larger square containing it. */
static bool br_blocked(botRoutes_t *r, point2_t p, int32_t level) {
    static uint64_t const mask[BR_LEVELS] = {1, 0x303, 0x0f0f0f0f, UINT64_MAX};
    int32_t const align = -(1 << level);
    if (!br_inside(r, p)) return true;
    point2_t const low = {p.x & align, p.y & align};
    return *br_tile(r, r->grid, p) & (mask[level] << br_bit(low));
}

/* Read the walking core. The blue building margin keeps other structures away but admits a worker. */
static void br_stamp(botRoutes_t *r, uint64_t *grid, edict_t const *ent) {
    pathTex_t const *tex = ent->pathtex;
    if (!tex) return;
    pathTexTransform_t const rot = CM_GetPathTexTransform(ent);
    vec2_t const half = {rot.width * 16.0f, rot.height * 16.0f};
    vec2_t const p = ent->s.origin2;
    if (p.x + half.x < r->base.x || p.x - half.x >= r->base.x + r->size.x * WC3_BUILD_GRID ||
        p.y + half.y < r->base.y || p.y - half.y >= r->base.y + r->size.y * WC3_BUILD_GRID) return;
    FOR_LOOP(y, tex->height) FOR_LOOP(x, tex->width) {
        if (!tex->map[y * tex->width + x].b) continue;
        int32_t u = x, v = y;
        if (rot.turn & 1) u = y, v = x;
        if (rot.turn == 1 || rot.turn == 2) u = rot.width - 1 - u;
        if (rot.turn >= 2) v = rot.height - 1 - v;
        vec2_t const at = {p.x - half.x + (u + 0.5f) * WC3_BUILD_CELL, p.y - half.y + (v + 0.5f) * WC3_BUILD_CELL};
        point2_t const cell = br_cell(r, at);
        if (br_inside(r, cell)) *br_tile(r, grid, cell) |= UINT64_C(1) << br_bit(cell);
    }
}

/* What a thing holds of the ground: its whole path texture, a mover the path cells of its collision (0x8bc900). */
static box2_t br_holds(edict_t const *ent) {
    if (!ent->pathtex) return G_FootprintBox(&ent->s.origin2, ent->collision);
    pathTexTransform_t const rot = CM_GetPathTexTransform(ent);
    vec2_t const half = {rot.width * 16.0f, rot.height * 16.0f};
    return MAKE(box2_t, .min = Vector2_sub(&ent->s.origin2, &half), .max = Vector2_add(&ent->s.origin2, &half));
}

/* #1296. The ground under an end of the way bars nobody, whatever stands there: it is cleared for the search and put
 * back after it. Both endpoint rectangles include their far edge. Removing only the tree's solid pixels left an
 * adjacent tree on that edge and sent slots four and eight the wrong way. */
static void br_endpoint(botRoutes_t *r, box2_t box, bool restore) {
    point2_t const lo = br_cell(r, box.min), hi = br_cell(r, box.max);
    for (int32_t y = MAX(0, lo.y); y <= MIN(hi.y, r->size.y - 1); y++) {
        for (int32_t x = MAX(0, lo.x); x <= MIN(hi.x, r->size.x - 1); x++) {
            point2_t const p = {x, y};
            uint64_t const mask = UINT64_C(1) << br_bit(p);
            uint64_t *dst = br_tile(r, r->grid, p);
            if (restore) *dst |= mask & *br_tile(r, r->full, p);
            else *dst &= ~mask;
        }
    }
}

/* Align to the map before cropping around the town. Moving the crop must not move any square boundaries. */
static float br_base(float v, float min) {
    float const tile = BR_TILE * WC3_BUILD_GRID;
    return min + (floorf((v - min) / tile) - BR_SIDE / (2 * BR_TILE)) * tile;
}

botRoutes_t *G_BotRoutes(vec2_t center, botTown_t const *town) {
    botRoutes_t *r = br_new(MAKE(point2_t, BR_SIDE, BR_SIDE), town ? BR_WOOD : BR_BUILD);
    box2_t const bounds = CM_GetWorldBounds();
    bool const opening = town && level.framenum <= 1;
    r->width = town ? 1 : 2;
    r->base = MAKE(vec2_t, br_base(center.x, bounds.min.x), br_base(center.y, bounds.min.y));
    r->center = br_cell(r, center);
    FOR_LOOP(y, BR_SIDE * 2) FOR_LOOP(x, BR_SIDE * 2) {
        vec2_t const p = {r->base.x + (x + 0.5f) * WC3_BUILD_CELL, r->base.y + (y + 0.5f) * WC3_BUILD_CELL};
        uint8_t flags;
        if (!CM_GetTerrainPathingFlagsAt(&p, &flags) || (flags & CM_PATHING_UNWALKABLE)) {
            point2_t const cell = {x / 2, y / 2};
            *br_tile(r, r->grid, cell) |= UINT64_C(1) << br_bit(cell);
        }
    }
    /* At map start both placed and scripted trees join the grid as the search restores each
     * footprint. Even a tree created in the same call as a later pass is present from the start. */
    FILTER_EDICTS(ent, ent->inuse && ent->pathtex && !M_IsDead(ent)) {
        br_stamp(r, opening && ent->targtype == TARG_TREE ? r->full : r->grid, ent);
    }
    if (town) {
        if (town->hall) br_endpoint(r, br_holds(town->hall), false);
        FOR_LOOP(tile, (BR_SIDE / BR_TILE) * (BR_SIDE / BR_TILE)) r->full[tile] |= r->grid[tile];
    }
    return r;
}

/* Equal estimates rise on insertion. On removal the right child wins a tie between children. */
static void br_push(botRoutes_t *r, brEntry_t entry) {
    uint32_t i = r->count++;
    assert(i <= r->limit * BR_PUSHES);
    while (i && r->open[(i - 1) / 2].rank >= entry.rank) {
        r->open[i] = r->open[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    r->open[i] = entry;
}

static brEntry_t br_pop(botRoutes_t *r) {
    brEntry_t const first = r->open[0], last = r->open[--r->count];
    uint32_t i = 0;
    while (2 * i + 1 < r->count) {
        uint32_t child = 2 * i + 1;
        if (child + 1 < r->count && r->open[child + 1].rank <= r->open[child].rank) child++;
        if (last.rank <= r->open[child].rank) break;
        r->open[i] = r->open[child];
        i = child;
    }
    r->open[i] = last;
    return first;
}

/* Find the largest clear square containing this point. Only the lower left cell owns a node. */
static brNode_t *br_node(botRoutes_t *r, point2_t p) {
    if (br_blocked(r, p, 0)) return NULL;
    int32_t level = 1;
    while (level < BR_LEVELS && !br_blocked(r, p, level)) level++;
    int32_t const side = 1 << (level - 1);
    brNode_t *n = &r->nodes[(p.y & -side) * r->size.x + (p.x & -side)];
    if (n->visit != r->visit) *n = MAKE(brNode_t, .at = p, .side = side, .cost = INT32_MAX, .visit = r->visit);
    return n;
}

/* 1.29.2 takes the whole root of a whole square, which a float no longer holds across a map. */
static int32_t br_dist(point2_t a, point2_t b, int32_t scale) {
    double const x = (a.x - b.x) * scale, y = (a.y - b.y) * scale;
    return (int32_t)sqrt(x * x + y * y);
}

/* Whether all `cells` (BR_AT) round this one are free. */
static bool br_vacant(botRoutes_t *r, point2_t p, uint32_t cells) {
    for (; cells; cells &= cells - 1) {
        int32_t const i = __builtin_ctz(cells);
        point2_t const at = {p.x + i % BR_ROUND - BR_REACH, p.y + i / BR_ROUND - BR_REACH};
        if (br_blocked(r, at, 0)) return false;
    }
    return true;
}

/* Whether a mover two cells wide has the room it needs at the entrance `p`. */
static bool br_fits(botRoutes_t *r, point2_t p, brRoom_t const *need) {
    if (!br_vacant(r, p, need->room)) return false;
    if (!need->ways[0]) return true;
    FOR_LOOP(i, sizeof(need->ways) / sizeof(*need->ways))
        if (need->ways[i] && br_vacant(r, p, need->ways[i])) return true;
    return false;
}

/* The square's point of entry is set even when the mover does not fit in there. */
static bool br_enter(botRoutes_t *r, point2_t p, brRoom_t const *need) {
    brNode_t *n = br_node(r, p), *from = r->from;
    if (!n || (r->width == 2 && !br_fits(r, p, need))) return false;
    int32_t const cost = from->cost + br_dist(from->at, n->at, BR_COST);
    if (cost < n->cost) {
        n->cost = cost;
        n->length = from->length + br_dist(from->at, n->at, 2);
        br_push(r, MAKE(brEntry_t, n, cost, cost + br_dist(n->at, r->goal->at, BR_COST)));
    }
    return true;
}

/* Bits 0 and 1 report whether the low and high ends respectively allow cutting the corner. */
static uint32_t br_entrances(botRoutes_t *r, brEdge_t e) {
    bool const rises = e.side == BR_EAST || e.side == BR_WEST, lone = r->from->side == 1;
    int32_t const k = e.level, t = rises ? e.at.y : e.at.x;
    if (!br_inside(r, e.at)) return 0;
    if (!k || !br_blocked(r, e.at, k)) {
        bool const tight = lone ? (t & 1) && !br_blocked(r, e.at, 1) : !((t + 1) & ((1 << k) - 1));
        return br_enter(r, e.at, &br_rooms[2 * lone + tight][e.side]) && (k || lone) ? 3 : 0;
    }
    e.level--;
    brEdge_t high = e;
    int32_t const half = 1 << e.level, mid = ((t >> k) << k) + half;
    int32_t const low = t < mid ? t : mid - MIN(r->width, half);
    if (rises) e.at.y = low, high.at.y = MAX(t, mid);
    else e.at.x = low, high.at.x = MAX(t, mid);
    uint32_t const first = br_entrances(r, e);
    return (first & 1) | (br_entrances(r, high) & 2);
}

/* Visit the four edges from south counterclockwise, then the open corners in the same order. */
static void br_expand(botRoutes_t *r) {
    brNode_t const *n = r->from;
    int32_t const d = n->side, x = n->at.x & -d, y = n->at.y & -d;
    int32_t const u = MIN(n->at.x, x + MAX(d - r->width, 0)), v = MIN(n->at.y, y + MAX(d - r->width, 0));
    int32_t k = 0;
    while ((1 << k) < d) k++;
    uint32_t const south = br_entrances(r, MAKE(brEdge_t, {u,y-1}, k, BR_SOUTH));
    uint32_t const east = br_entrances(r, MAKE(brEdge_t, {x+d,v}, k, BR_EAST));
    uint32_t const north = br_entrances(r, MAKE(brEdge_t, {u,y+d}, k, BR_NORTH));
    uint32_t const west = br_entrances(r, MAKE(brEdge_t, {x-1,v}, k, BR_WEST));
    if ((south & 2) && (east & 1)) br_enter(r, MAKE(point2_t, x+d, y-1), &br_corners[0]);
    if ((east & 2) && (north & 2)) br_enter(r, MAKE(point2_t, x+d, y+d), &br_corners[1]);
    if ((north & 1) && (west & 2)) br_enter(r, MAKE(point2_t, x-1, y+d), &br_corners[2]);
    if ((west & 1) && (south & 1)) br_enter(r, MAKE(point2_t, x-1, y-1), &br_corners[3]);
}

/* Each probe has its own queue and entry points. A ShiftTownSpot inside a building
 * leaves no free start square, so the first clear site in walk order keeps its priority.
 * A goal nobody can stand on takes 1.29.2 all of its pops to give up; here it is known at once. */
static int32_t br_search(botRoutes_t *r, point2_t a, point2_t b) {
    r->visit++;
    r->count = r->used = 0;
    brNode_t *start = br_node(r, a);
    r->goal = br_node(r, b);
    if (!start || start == r->goal) return br_dist(a, b, 2);
    if (!r->goal) {
        r->used = r->limit;
        return -1;
    }
    start->cost = 0;
    br_push(r, MAKE(brEntry_t, .node = start));
    while (r->count && r->used++ < r->limit) {
        brEntry_t const entry = br_pop(r);
        if (entry.cost != entry.node->cost) continue;
        if (entry.node == r->goal) return entry.node->length;
        r->from = entry.node;
        br_expand(r);
    }
    return -1;
}

bool G_BotSiteRoute(botRoutes_t *r, vec2_t site) {
    return br_search(r, r->center, br_cell(r, site)) >= 0;
}

/* The hall is already absent from this search. Only the other trees obstruct a trip home. */
int32_t G_BotTreeRoute(botRoutes_t *r, edict_t const *tree) {
    box2_t const box = br_holds(tree);
    br_endpoint(r, box, false);
    int32_t const length = br_search(r, br_cell(r, tree->s.origin2), r->center);
    br_endpoint(r, box, true);
    return length;
}

void G_BotForgetWalks(void) {
    if (br_map) gi.MemFree(br_map);
    br_map = NULL;
}

/* The whole map's grid, all of it to be read again once a building or a tree has come or gone. */
static botRoutes_t *br_world(void) {
    float const tile = BR_TILE * WC3_BUILD_GRID;
    box2_t const box = CM_GetWorldBounds();
    point2_t const size = {(int)ceilf((box.max.x - box.min.x) / tile) * BR_TILE,
                           (int)ceilf((box.max.y - box.min.y) / tile) * BR_TILE};
    if (br_map && (br_map->size.x != size.x || br_map->size.y != size.y)) G_BotForgetWalks();
    bool const fresh = !br_map;
    if (fresh) br_map = br_new(size, BOT_WALK_POPS), br_map->known = (bool *)(br_map->open + 1 + BOT_WALK_POPS * BR_PUSHES);
    if (fresh || br_revision != CM_GetPathRevision() || br_map->base.x != box.min.x || br_map->base.y != box.min.y)
        memset(br_map->known, 0, size.x / BR_TILE * (size.y / BR_TILE) * sizeof(bool));
    br_revision = CM_GetPathRevision();
    br_map->base = box.min;
    br_map->width = 2;
    return br_map;
}

/* How far `walk` is on foot, in half cells of 32 world units, or -1 with no way found within its limit. 1.29.2 begins at
 * the computer's end (0x7fd610) and asks for the room of a mover two cells wide (tools/parity/probes/ai-ways.j). Ours
 * began at the other end and went through any gap, so on Twisted Meadows a camp behind trees passed for the nearest. */
int32_t G_BotWalk(botWalk_t *walk) {
    botRoutes_t *r = br_world();
    vec2_t const from = walk->hall ? walk->hall->s.origin2 : walk->from;
    box2_t const start = walk->hall ? br_holds(walk->hall) : G_FootprintBox(&from, 0), goal = br_holds(walk->to);
    r->limit = walk->limit;
    br_endpoint(r, start, false);
    br_endpoint(r, goal, false);
    int32_t const length = br_search(r, br_cell(r, from), br_cell(r, walk->to->s.origin2));
    br_endpoint(r, start, true);
    br_endpoint(r, goal, true);
    walk->limit = MIN(walk->limit, r->used + BR_SPARE);
    return length;
}
