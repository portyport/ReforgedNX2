#define ge (&globals)
#ifndef EDICT_NUM
#define EDICT_NUM(n) (globals.edicts + (n))
#endif

#include "server/routing.h"
#include "server/sv_routing_nearby.h"
#include <float.h>
#include <limits.h>
#include <stdlib.h>  /* abs (CM_LineIsWalkable) */

/* Point orders stamp every live unit into pathmap.data to snap a blocked target to a free spot. A spawn wave's group
 * order used to copy the whole map and restamp every unit once per unit. Inside one CM_BeginPathingBatch /
 * CM_EndPathingBatch bracket no unit moves, spawns or dies, so the first stamp is reused; outside a batch every
 * query stamps afresh, so a unit that died between two orders is never left behind. */
static uint32_t dynamic_batch_depth;
static bool dynamic_stamped;
static uint8_t dynamic_stamp_flags;
/* pathmap.original changed since the summed-area tables were built. CM_BakeStaticObstacles runs once per created or
 * removed structure, and DotA 6.83c's set-up creates and removes 34 in one tick: rebuilding the four tables (16 MB on a
 * 256x256 map) every time was most of a 50-80 ms freeze (#1268). The one reader rebuilds them when it needs them. */
static bool static_prefix_stale;
static uint32_t static_prefix_dirty_y; /* lowest row changed since the last prefix rebuild */
/* CM_BakeStaticObstacles' scratch list of the edicts it stamps after the walkable surfaces; grows to max_edicts. */
static uint32_t *bake_blockers, bake_blocker_cap;


/* Upper bound on flow-field BFS expansion.  Each cell is closed at most once,
 * so the connected pathable component is fully covered in at most width*height
 * iterations, after which the open queue empties and the loop exits naturally.
 * A fixed 0xffff (65535) silently truncated the flow field on maps larger than
 * that many cells (e.g. NightElfX01 is 384*512=196608) — units beyond the
 * covered third got no flow vector and stopped mid-map, looking "gated" when
 * the goal was actually reachable.  Bound by the real map size for full
 * coverage, matching the original's whole-map pathing. */
#define HEATMAP_MAX_ITERATIONS(cells) ((int)(cells))

/* One bounded point search's scratch node (path_search_bounded_filtered, path_query_distance). `veto` is the caller's
 * blocked() answer at the cell centre, kept while `veto_stamp` is the search's stamp: one search asked it up to a dozen
 * times per cell (#1270). It outlives the node's own reset, since a cell is asked before it is reached. */
typedef struct {
    int parent, f, g, heap_pos;
    uint32_t stamp, veto_stamp;
    bool closed, veto;
} pathNode_t;

/* Per-build heatmap node.  x/y are NOT stored here — they are derivable
 * from the flat array index (x = index % width, y = index / width).
 * 'price' is the shortest-path cost to the goal (INT_MAX = unreached); 'closed'
 * is the SPFA "currently in the relaxation queue" flag, and 'blocked' a cell the build's mover cannot stand on. */
typedef struct routeNode_s {
    int price;
    bool closed, blocked;
} routeNode_t;

typedef struct {
    uint8_t unused:1;
    uint8_t nowalk:1;
    uint8_t nofly:1;
    uint8_t nobuild:1;
    uint8_t unused2:1;
    uint8_t blight:1;
    uint8_t nowater:1;
    uint8_t unknown:1;
} pathMapCell_t;

struct {
    uint32_t width;
    uint32_t height;
    pathMapCell_t *terrain;  /* WPM terrain before entity footprints; only script edits change it after load */
    pathMapCell_t *original;
    pathMapCell_t *data;
    routeNode_t *heatmap;
    uint32_t *queue;          /* SPFA relaxation queue (ring buffer, width*height+1) */
    pathNode_t *pathnodes; /* generation-stamped scratch nodes for bounded point routes */
    uint32_t *pathheap;       /* binary min-heap of pathmap indexes */
    uint32_t *obstacle_prefix; /* summed-area table for static nowalk cells */
    uint32_t *nofly_prefix;    /* summed-area table for static nofly cells */
    uint32_t *nowater_prefix;  /* summed-area table for static nowater cells */
    uint32_t *walk_water_prefix;   /* summed-area table for cells with both walk and water blockers */
    uint8_t *approach_mask;    /* reusable footprint-approach proximity/candidate mask */
    uint8_t *pathable;         /* scratch: one row of pathable_row's answers */
    uint8_t *stamped;          /* cells of original some footprint of the last bake covers; the rest are terrain */
} pathmap = { 0 };

#define HEATMAP_CACHE_SLOTS 16

typedef struct {
    point2_t target;    /* pathmap cell coordinate of the goal; {-1,-1} = invalid */
    int      radius_cells; /* mover footprint used when this field was built */
    uint8_t     blocked_flags; /* pathing bits treated as blocked by this field */
    uint32_t    generation;
    int     *prices;      /* cached distance-to-goal price per cell */
} heatmapCacheEntry_t;

static heatmapCacheEntry_t heatmap_cache[HEATMAP_CACHE_SLOTS];
static uint32_t    heatmap_next_generation = 1;
static int      heatmap_lru[HEATMAP_CACHE_SLOTS];
static int      heatmap_lru_clock = 0;
static heatmapCacheEntry_t *active_heatmap = NULL;

typedef struct {
    bool active;
    bool started;
    point2_t target;
    edict_t *requester;
    edict_t *goalentity;
    int radius_cells;
    uint8_t blocked_flags;
    uint32_t head;
    uint32_t tail;
    uint32_t work_done;
    int max_price; /* a cell's walk plus its straight distance to 'toward' is at most this (INT_MAX: no bound) */
    point2_t toward;
} heatmapJob_t;

typedef struct {
    point2_t target;
    int radius_cells;
    uint8_t blocked_flags;
    edict_t *requester;
    edict_t *goalentity;
} heatmapRequest_t;

typedef struct {
    pathTex_t const *pathtex;
    uint32_t x, y;
    int turn;
} pathTexPointParams_t;

/* Generic game routing is built incrementally.  The old game-side cap allowed
 * only two synchronous whole-map floods for the lifetime of the map, which
 * made later reachable right-click destinations fall back to straight-line
 * steering and stop at trees/buildings.  Keep one resumable build here so the
 * expensive relaxation work is bounded per simulation frame. */
static heatmapJob_t heatmap_job = { 0 };
static heatmapRequest_t *heatmap_pending = NULL;
static uint32_t heatmap_pending_count = 0;
static uint32_t heatmap_pending_capacity = 0;
static uint32_t path_search_stamp = 0;
/* Changes only when static pathing/cache authority is republished, not when
 * an ordinary moving unit temporarily occupies a cell. Zero is reserved. */
static uint32_t path_map_revision = 0;

/* The regions of the static pathmap, one labelling per kind of mover (label_kinds) and size (radius_cells - 1), for footprint approach
 * points (a worker is sent only to a side of a building its own region touches) and Move's stand point (a point in
 * another region is out of reach). Each is built on its first query after a static change and kept: one labelling for
 * every size was rebuilt whenever orders alternated between sizes, a flood of the whole map per order once every Move
 * asked. Owned by the pathmap (CM_SetupPathMap). */
static struct {
    uint32_t *label;   /* region per cell, 1-based; 0 = not pathable for this size; NULL until first asked */
    uint32_t revision; /* path_map_revision the labels describe; 0 = none yet */
} static_components[4][PATH_FOOTPRINT_MAX_CELLS];

/* What blocks each kind: walkers, flyers, ships, and those that walk and swim. */
static uint8_t const label_kinds[4] = { CM_PATHING_UNWALKABLE, CM_PATHING_UNFLYABLE, CM_PATHING_UNSWIMMABLE,
    CM_PATHING_REQUIRE_ALL | CM_PATHING_UNWALKABLE | CM_PATHING_UNSWIMMABLE };

uint32_t CM_GetPathRevision(void) { return path_map_revision; }


#define PATH_ACCEL_MAX_EXPANSIONS 4096 // nodes/request; bounds immediate point-route work before shared-field fallback. Was 2048: a route round a band 2560 wide ran out, so 100 walkers to points of their own waited for one flow field each, the last at 5.0 s (1.29.2: 0.76 s, path-cost.j, #1455). 3072 still left some waiting; at 6144 the #1119 dead-end search (t_move_partial_turn.c) no longer runs out
#define PATH_ACCEL_MAX_DISTANCE 48 // cells per axis beyond which only a scheduled static detour can run

static uint8_t normalize_blocked_flags(uint8_t blocked_flags) {
    return blocked_flags ? blocked_flags : CM_PATHING_UNWALKABLE;
}

static void heatmap_job_cancel(void) {
    memset(&heatmap_job, 0, sizeof(heatmap_job));
}

#if defined(TOOL_COMMON_NO_MPQ) || defined(BZ_TESTS)
/* Per-call perf counters; only tracked in test builds to avoid overhead. */
static struct {
    uint32_t cache_hits, cache_misses, heatmap_iterations, pathability_checks, flow_cells_computed, closest_reachable_calls;
    uint32_t region_labels; /* floods of label_static_components */
    uint32_t unit_stamps; /* copies of the whole path map with every unit stamped into them */
} g_perf;

void CM_ResetTestPathPerfStats(void) { memset(&g_perf, 0, sizeof(g_perf)); }

routePerfStats_t CM_GetTestPathPerfStats(void) {
    return (routePerfStats_t){
        g_perf.cache_hits, g_perf.cache_misses,
        g_perf.heatmap_iterations, g_perf.pathability_checks,
        g_perf.flow_cells_computed, g_perf.closest_reachable_calls, g_perf.region_labels, g_perf.unit_stamps,
    };
}
#define PERF_INC(field) g_perf.field++
#define PERF_ADD(field, n) g_perf.field += (n)
#else
#define PERF_INC(field) ((void)0)
#define PERF_ADD(field, n) ((void)0)
#endif

static void heatmap_cache_invalidate(void) {
    if (++path_map_revision == 0)
        ++path_map_revision;
    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        heatmap_cache[i].target    = (point2_t){ -1, -1 };
        heatmap_cache[i].radius_cells = -1;
        heatmap_cache[i].blocked_flags = 0;
        heatmap_cache[i].generation = 0;
        /* Keep price buffers allocated to avoid malloc churn on map reload. */
    }
    /* Generation handles can remain cached on route entities after a static
     * rebuild.  Never recycle them just because the cache was invalidated: a
     * newly committed field reusing the same small generation could make a
     * stale route activate an unrelated post-build field.  Keep the counter
     * monotonic across invalidations; zero remains the only invalid handle. */
    heatmap_lru_clock       = 0;
    active_heatmap          = NULL;
    memset(heatmap_lru, 0, sizeof(heatmap_lru));
    heatmap_job_cancel();
    heatmap_pending_count = 0;
}

void CM_InvalidatePathCache(void) {
    heatmap_cache_invalidate();
}

/* Activate the cached integration field for a generation without rebuilding.
 * The public name is retained for callers, but cache entries now store prices
 * rather than a pre-baked VECTOR2 for every map cell. */
bool CM_ActivateCachedFlow(uint32_t generation) {
    if (!generation)
        return false;
    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        if (heatmap_cache[i].generation == generation && heatmap_cache[i].prices) {
            active_heatmap = &heatmap_cache[i];
            heatmap_lru[i] = heatmap_lru_clock++;
            return true;
        }
    }
    return false;
}

bool CM_ActivateCachedFlowForFlags(uint32_t generation, uint8_t blocked_flags) {
    uint8_t const normalized = normalize_blocked_flags(blocked_flags);
    if (!CM_ActivateCachedFlow(generation) || !active_heatmap)
        return false;
    if (active_heatmap->blocked_flags != normalized) {
        active_heatmap = NULL;
        return false;
    }
    return true;
}

bool CM_FlowReachedGoal(uint32_t generation, float x, float y) {
    vec2_t n;
    int cx, cy;

    if (!generation || !pathmap.width || !pathmap.height)
        return false;

    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        if (heatmap_cache[i].generation != generation || !heatmap_cache[i].prices)
            continue;
        n = CM_GetNormalizedMapPosition(x, y);
        cx = (int)floorf(n.x * pathmap.width);
        cy = (int)floorf(n.y * pathmap.height);
        return cx == (int)heatmap_cache[i].target.x &&
               cy == (int)heatmap_cache[i].target.y;
    }
    return false;
}

bool CM_FlowCanReach(uint32_t generation, float x, float y) {
    vec2_t n;
    int cx, cy;

    if (!generation || !pathmap.width || !pathmap.height)
        return false;

    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        if (heatmap_cache[i].generation != generation || !heatmap_cache[i].prices)
            continue;
        n = CM_GetNormalizedMapPosition(x, y);
        cx = (int)floorf(n.x * pathmap.width);
        cy = (int)floorf(n.y * pathmap.height);
        if (cx < 0 || cy < 0 || cx >= (int)pathmap.width || cy >= (int)pathmap.height)
            return false;
        return heatmap_cache[i].prices[cx + cy * pathmap.width] != INT_MAX;
    }
    return false;
}

static void rebuild_static_obstacle_prefix(void) {
    uint32_t const stride = pathmap.width + 1;

    if (!pathmap.obstacle_prefix || !pathmap.nofly_prefix || !pathmap.nowater_prefix ||
        !pathmap.walk_water_prefix || !pathmap.original)
        return;

    /* Every entry past the first row and column is written below; those stay 0 from CM_SetupPathMap's allocation, so
     * the memset of all four tables that came first here (a quarter of the rebuild's time) cleared nothing. Rows before
     * static_prefix_dirty_y are unchanged since the last build. */
    uint32_t const start_y = MIN(static_prefix_dirty_y, pathmap.height);
    static_prefix_stale = false;
    static_prefix_dirty_y = pathmap.height;
    for (uint32_t y = start_y; y < pathmap.height; y++) {
        uint32_t walk_row_sum = 0, fly_row_sum = 0, water_row_sum = 0, walk_water_row_sum = 0;
        FOR_LOOP(x, pathmap.width) {
            pathMapCell_t const *cell = &pathmap.original[x + y * pathmap.width];
            walk_row_sum += cell->nowalk ? 1 : 0;
            fly_row_sum += cell->nofly ? 1 : 0;
            water_row_sum += cell->nowater ? 1 : 0;
            walk_water_row_sum += cell->nowalk && cell->nowater ? 1 : 0;
            pathmap.obstacle_prefix[(x + 1) + (y + 1) * stride] =
                pathmap.obstacle_prefix[(x + 1) + y * stride] + walk_row_sum;
            pathmap.nofly_prefix[(x + 1) + (y + 1) * stride] =
                pathmap.nofly_prefix[(x + 1) + y * stride] + fly_row_sum;
            pathmap.nowater_prefix[(x + 1) + (y + 1) * stride] =
                pathmap.nowater_prefix[(x + 1) + y * stride] + water_row_sum;
            pathmap.walk_water_prefix[(x + 1) + (y + 1) * stride] =
                pathmap.walk_water_prefix[(x + 1) + y * stride] + walk_water_row_sum;
        }
    }
}

void CM_SetupPathMap(uint32_t width, uint32_t height, uint8_t const *cells) {
    uint32_t n = width * height;

    SAFE_DELETE(pathmap.data, MemFree);
    SAFE_DELETE(pathmap.terrain, MemFree);
    SAFE_DELETE(pathmap.original, MemFree);
    SAFE_DELETE(pathmap.heatmap, MemFree);
    SAFE_DELETE(pathmap.queue, MemFree);
    SAFE_DELETE(pathmap.pathnodes, MemFree);
    SAFE_DELETE(pathmap.pathheap, MemFree);
    SAFE_DELETE(pathmap.obstacle_prefix, MemFree);
    SAFE_DELETE(pathmap.nofly_prefix, MemFree);
    SAFE_DELETE(pathmap.nowater_prefix, MemFree);
    SAFE_DELETE(pathmap.walk_water_prefix, MemFree);
    SAFE_DELETE(pathmap.approach_mask, MemFree);
    SAFE_DELETE(pathmap.stamped, MemFree);
    SAFE_DELETE(pathmap.pathable, MemFree);
    FOR_LOOP(i, 4 * PATH_FOOTPRINT_MAX_CELLS) {
        SAFE_DELETE(static_components[i / PATH_FOOTPRINT_MAX_CELLS][i % PATH_FOOTPRINT_MAX_CELLS].label, MemFree);
        static_components[i / PATH_FOOTPRINT_MAX_CELLS][i % PATH_FOOTPRINT_MAX_CELLS].revision = 0;
    }
    SAFE_DELETE(heatmap_pending, MemFree);
    heatmap_pending_count = heatmap_pending_capacity = 0;
    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        SAFE_DELETE(heatmap_cache[i].prices, MemFree);
    }

    pathmap.width = width;
    pathmap.height = height;
    if (!n) {
        heatmap_cache_invalidate();
        return;
    }

    pathmap.data = MemAlloc(n);
    pathmap.terrain = MemAlloc(n);
    pathmap.original = MemAlloc(n);
    pathmap.heatmap = MemAlloc(n * sizeof(routeNode_t));
    pathmap.queue = MemAlloc((n + 1) * sizeof(uint32_t));
    pathmap.pathnodes = MemAlloc(n * sizeof(pathNode_t));
    pathmap.pathheap = MemAlloc((n + 1) * sizeof(uint32_t)); /* region labels count from 1 */
    pathmap.obstacle_prefix = MemAlloc((width + 1) * (height + 1) * sizeof(uint32_t));
    pathmap.nofly_prefix = MemAlloc((width + 1) * (height + 1) * sizeof(uint32_t));
    pathmap.nowater_prefix = MemAlloc((width + 1) * (height + 1) * sizeof(uint32_t));
    pathmap.walk_water_prefix = MemAlloc((width + 1) * (height + 1) * sizeof(uint32_t));
    pathmap.approach_mask = MemAlloc(n);
    pathmap.stamped = MemAlloc(n);
    pathmap.pathable = MemAlloc(width);

    if (cells) {
        memcpy(pathmap.terrain, cells, n);
    } else {
        memset(pathmap.terrain, 0, n);
    }
    memcpy(pathmap.original, pathmap.terrain, n);
    memcpy(pathmap.data, pathmap.original, n);
    dynamic_stamped = false;
    memset(pathmap.heatmap, 0, n * sizeof(routeNode_t));
    memset(pathmap.pathnodes, 0, n * sizeof(pathNode_t));
    memset(pathmap.approach_mask, 0, n);
    memset(pathmap.stamped, 0, n);
    static_prefix_dirty_y = 0;
    rebuild_static_obstacle_prefix();

    heatmap_cache_invalidate();
}

static point2_t LocationToPathMap(vec2_t const *location);

static int const dx[] = {-1, 1, 0, 0, -1, -1, 1, 1};
static int const dy[] = {0, 0, -1, 1, -1, 1, -1, 1};
static int const gv[] = {10, 10, 10, 10, 14, 14, 14, 14};

/* The straight distance from cell (x, y) to cell t, in the flood's price units (gv[0] per cell). */
static float cell_price_to(int x, int y, point2_t t) { return gv[0] * hypotf((float)(x - t.x), (float)(y - t.y)); }



inline static pathMapCell_t *path_node(uint32_t x, uint32_t y) {
    int const index = x + y * pathmap.width;
    return &pathmap.data[index];
}

inline static routeNode_t *heatmap(uint32_t x, uint32_t y) {
    int const index = x + y * pathmap.width;
    return &pathmap.heatmap[index];
}

inline static bool is_valid_point(uint32_t x, uint32_t y) {
    return x < pathmap.width && y < pathmap.height;
}

static bool path_cell_blocks(pathMapCell_t const *cell, uint8_t blocked_flags) {
    uint8_t const flags = normalize_blocked_flags(blocked_flags);
    uint8_t const selected = flags & (CM_PATHING_UNWALKABLE | CM_PATHING_UNFLYABLE | CM_PATHING_UNSWIMMABLE);

    if (!cell) return true;
    if (flags & CM_PATHING_REQUIRE_ALL)
        return selected &&
            (!(selected & CM_PATHING_UNWALKABLE) || cell->nowalk) &&
            (!(selected & CM_PATHING_UNFLYABLE) || cell->nofly) &&
            (!(selected & CM_PATHING_UNSWIMMABLE) || cell->nowater);
    return ((selected & CM_PATHING_UNWALKABLE) && cell->nowalk) ||
           ((selected & CM_PATHING_UNFLYABLE) && cell->nofly) ||
           ((selected & CM_PATHING_UNSWIMMABLE) && cell->nowater);
}

void CM_BeginPathingBatch(void) {
    dynamic_batch_depth++;
}

void CM_EndPathingBatch(void) {
    if (dynamic_batch_depth && !--dynamic_batch_depth) dynamic_stamped = false;
}

static void reset_pathmap_data(void) {
    if (pathmap.data && pathmap.original) {
        memcpy(pathmap.data, pathmap.original, pathmap.width * pathmap.height);
    }
}

static bool is_pathable_node_original_for_radius_cells_flags(int x, int y, int radius_cells, uint8_t blocked_flags);
static void pathable_row(uint8_t *out, int y, int radius_cells, uint8_t blocked_flags);

/* Reset every cell to "unreached" (price = INT_MAX) and out-of-queue before an SPFA build, and note where the mover
 * cannot stand: the flood asks that of each cell's eight neighbours, and working it out there was half its time. The
 * notes hold for the whole build, since a static change cancels it (heatmap_cache_invalidate). */
static void clear_heatmap(int radius_cells, uint8_t blocked_flags) {
    FOR_LOOP(y, pathmap.height) {
        routeNode_t *const row = &pathmap.heatmap[y * pathmap.width];
        pathable_row(pathmap.pathable, (int)y, radius_cells, blocked_flags);
        FOR_LOOP(x, pathmap.width)
            row[x] = (routeNode_t){ .price = INT_MAX, .blocked = !pathmap.pathable[x] };
    }
}

static bool is_pathable_node_original_for_radius_cells(int x, int y, int radius_cells);

static bool path_ok(int x, int y, int radius, uint8_t flags) {
    return is_pathable_node_original_for_radius_cells_flags(x, y, radius, flags);
}

static void begin_heatmap_build(heatmapJob_t *job, point2_t target, int radius_cells, uint8_t blocked_flags) {
    uint32_t const width = pathmap.width;
    uint32_t const ti = (uint32_t)target.x + (uint32_t)target.y * width;

    clear_heatmap(radius_cells, blocked_flags);
    job->target = target;
    job->radius_cells = radius_cells;
    job->blocked_flags = normalize_blocked_flags(blocked_flags);
    job->head = 0;
    job->tail = 1;
    job->work_done = 0;
    job->max_price = INT_MAX;
    job->started = true;
    pathmap.heatmap[ti].price = 0;
    pathmap.heatmap[ti].closed = true;
    pathmap.queue[0] = ti;
}

/* Advance one reverse shortest-path build by at most work_budget queue pops.
 * Returns true when the relaxation queue is empty.  Keeping the queue/head/tail
 * in heatmapJob_t lets game routing spread a large map flood over many frames,
 * while the synchronous test/tool API can run the same implementation to
 * completion in one call. */
static bool step_heatmap_build(heatmapJob_t *job, uint32_t work_budget) {
    uint32_t const width = pathmap.width;
    uint32_t const cap = pathmap.width * pathmap.height + 1;
    uint32_t *const q = pathmap.queue;
    uint32_t work = 0;

    while (job->head != job->tail && work < work_budget) {
        uint32_t const u = q[job->head];
        job->head = (job->head + 1) % cap;
        work++;
        PERF_INC(heatmap_iterations);
        routeNode_t *const un = &pathmap.heatmap[u];
        un->closed = false;
        int const up = un->price;
        int const ux = (int)(u % width);
        int const uy = (int)(u / width);
        /* Cardinal directions occupy slots 0-3; diagonals reuse those bits. */
        uint8_t pathable_neighbors = 0;
        FOR_LOOP(i, 8) {
            int const nx = ux + dx[i];
            int const ny = uy + dy[i];
            if (!is_valid_point(nx, ny) || pathmap.heatmap[nx + ny * width].blocked)
                continue;
            pathable_neighbors |= 1 << i;
            if (i >= 4) {
                bool const side_x = pathable_neighbors & (1 << (dx[i] < 0 ? 0 : 1));
                bool const side_y = pathable_neighbors & (1 << (dy[i] < 0 ? 2 : 3));
                if (!(side_x && side_y)) continue;
            }
            uint32_t const v = (uint32_t)nx + (uint32_t)ny * width;
            routeNode_t *const vn = &pathmap.heatmap[v];
            int const np = up + gv[i];
            /* 0.99: Euclidean distance drops 14.14 over a diagonal step that costs 14, so scaled down it never grows
             * a predecessor's bound past its successor's, and no cell inside the bound is cut off behind one outside. */
            if (job->max_price != INT_MAX && np + 0.99f * cell_price_to(nx, ny, job->toward) > job->max_price)
                continue;
            if (np < vn->price) {
                vn->price = np;
                if (!vn->closed) {
                    vn->closed = true;
                    q[job->tail] = v;
                    job->tail = (job->tail + 1) % cap;
                }
            }
        }
    }
    job->work_done += work;
    return job->head == job->tail;
}

static float pathmap_cell_world_size(void);

/* Radius of an entity's collision in whole pathing cells (>=1).  WC3's pathing
 * cell is 32 world units; the stamp/query must use that same size so a unit's
 * footprint is the right number of cells (the old hard-coded /24 inflated every
 * footprint ~33% and disagreed with the /32 used by the query paths). */
static uint32_t collision_radius_cells(float collision) {
    return MAX(1, (uint32_t)ceilf(collision / pathmap_cell_world_size()));
}

/* The square of pathing cells a mover of this collision radius needs free, cells per side ("radius_cells" below is
 * this count). 1.29.2 sorts collision into classes of half a cell: under 16 one cell, 16-31 two, 32-47 three, 48 and
 * up four; an even square reaches one cell further down and left of the mover's own cell than up and right
 * (retail capture in docs/games/warcraft-3/pathing-footprint.md). It used to be a ring of
 * ceil(radius / cell) cells round the mover's cell, 3x3 for collision 1..32, so a collision-20 mover stood a cell
 * further from a wall than in 1.29.2 and stopped short of trigger regions authored against the wall (#403). */
static int footprint_cells(float radius) { return CM_FootprintCellsForSize(radius, pathmap_cell_world_size()); }

/* The same square for the game, whose free-spot search keeps placed units apart by these squares, not circles. */
int CM_FootprintCells(float radius) { return footprint_cells(radius); }


static bool pathtex_pixel_blocks_walk(pathTex_t const *pt, int x, int y) {
    if (!pt || x < 0 || y < 0 || x >= (int)pt->width || y >= (int)pt->height)
        return false;
    return pt->map[x + y * pt->width].b != 0;
}

static bool pathtex_pixel_blocks_fly(pathTex_t const *pt, int x, int y) {
    if (!pt || x < 0 || y < 0 || x >= (int)pt->width || y >= (int)pt->height)
        return false;
    /* LoadTGA preserves file BGRA byte order in COLOR32, so Warcraft's green
     * pathing channel is COLOR32.g (Warsmash: green > 127 => UNFLYABLE). */
    return pt->map[x + y * pt->width].g > 127;
}

/* A live bridge path texture contains clear pixels both on the authored deck
 * and in padding outside its blocked rails.  Only clear pixels enclosed by
 * blocked pathing across either texture axis are bridge support cells that may
 * replace terrain no-walk; exterior clear padding must leave terrain intact.
 * This derives the deck from the authored pathing shape rather than model
 * bounds, collision radius, alpha, or a bridge-specific hard-coded width. */
static bool pathtex_clear_pixel_is_bridge_deck(pathTex_t const *pt, int x, int y) {
    bool low = false, high = false;

    if (!pt || pathtex_pixel_blocks_walk(pt, x, y))
        return false;

    for (int i = x - 1; i >= 0; --i) {
        if (pathtex_pixel_blocks_walk(pt, i, y)) { low = true; break; }
    }
    for (int i = x + 1; i < (int)pt->width; ++i) {
        if (pathtex_pixel_blocks_walk(pt, i, y)) { high = true; break; }
    }
    if (low && high)
        return true;

    low = high = false;
    for (int i = y - 1; i >= 0; --i) {
        if (pathtex_pixel_blocks_walk(pt, x, i)) { low = true; break; }
    }
    for (int i = y + 1; i < (int)pt->height; ++i) {
        if (pathtex_pixel_blocks_walk(pt, x, i)) { high = true; break; }
    }
    return low && high;
}

static pathTexTransform_t pathtex_identity_transform(pathTex_t const *pt) {
    return MAKE(pathTexTransform_t, .width = pt ? pt->width : 0, .height = pt ? pt->height : 0, .turn = 0);
}

pathTexTransform_t CM_GetPathTexTransform(edict_t const *ent) {
    pathTex_t const *pt = ent ? ent->pathtex : NULL;
    pathTexTransform_t result = pathtex_identity_transform(pt);
    pathTexTransformParams_t const params = MAKE(pathTexTransformParams_t, .ent = ent, .pathtex = pt);
    entity_pathtex_transform(&params, &result);
    return result;
}

static point2_t pathtex_transformed_point(pathTexPointParams_t const *params) {
    pathTex_t const *pt = params->pathtex;
    switch (params->turn) {
    case 1: return (point2_t){ (int)pt->height - 1 - (int)params->y, (int)params->x };
    case 2: return (point2_t){ (int)pt->width - 1 - (int)params->x, (int)pt->height - 1 - (int)params->y };
    case 3: return (point2_t){ (int)params->y, (int)pt->width - 1 - (int)params->x };
    default: return (point2_t){ (int)params->x, (int)params->y };
    }
}

/* Stamp a single entity's footprint into a pathmap byte array; walkable_surface is entity_is_live_walkable_surface,
 * asked once by the bake. Returns true when at least one pathing cell changed, and writes the lowest changed row. */
static bool stamp_entity_obstacle(edict_t const *ent, pathMapCell_t *target, bool walkable_surface, uint32_t *min_y) {
    point2_t p = LocationToPathMap(&ent->s.origin2);
    bool changed = false;
    uint32_t dirty_y = pathmap.height;
    if (ent->pathtex) {
        pathTex_t *pt = ent->pathtex;
        pathTexTransform_t const transform = CM_GetPathTexTransform(ent);
        FOR_LOOP(x, pt->width) {
            FOR_LOOP(y, pt->height) {
                point2_t const rp = pathtex_transformed_point(&MAKE(pathTexPointParams_t,
                    .pathtex = pt, .x = x, .y = y, .turn = transform.turn));
                int px = rp.x + p.x - transform.width / 2;
                int py = rp.y + p.y - transform.height / 2;
                if (is_valid_point(px, py)) {
                    pathMapCell_t *cell = &target[px + py * pathmap.width];
                    pathMapCell_t const before = *cell;
                    pathmap.stamped[px + py * pathmap.width] = 1;
                    uint8_t const blocked = pt->map[x + y * pt->width].b;
                    bool const blocks_fly = pathtex_pixel_blocks_fly(pt, (int)x, (int)y);
                    /* A live bridge may replace terrain no-walk only on the
                     * authored deck. Clear pixels outside the blocked rails are
                     * texture padding and must preserve the underlying river. */
                    if (walkable_surface) {
                        if (blocked) {
                            cell->nowalk = 1;
                            cell->nowater = 1;
                        } else if (pathtex_clear_pixel_is_bridge_deck(pt, (int)x, (int)y)) {
                            /* A bridge opens the land route over water without
                             * changing the underlying water-pathing channel. */
                            cell->nowalk = 0;
                        }
                    } else {
                        cell->nowalk |= blocked;
                        cell->nowater |= blocked;
                    }
                    cell->nofly |= blocks_fly;
                    /* COLOR32.r is the file's blue channel, the footprint's unbuildable bit. It was never stamped,
                     * so a walkable, unbuildable ring (two texels round a Town Hall's centre) took a building
                     * flush against the centre; 1.29.2 refuses that placement (pathfinding.md). */
                    cell->nobuild |= pt->map[x + y * pt->width].r != 0;
                    if (memcmp(&before, cell, sizeof(before)) != 0) {
                        changed = true;
                        if ((uint32_t)py < dirty_y) dirty_y = (uint32_t)py;
                    }
                }
            }
        }
    } else if (!(ent->svflags & SVF_MONSTER) && ent->collision > 0.0f) {
        uint32_t radius = collision_radius_cells(ent->collision);
        FOR_LOOP(x, MAX(1, radius * 2)) {
            FOR_LOOP(y, MAX(1, radius * 2)) {
                int px = (int)x + p.x - (int)radius;
                int py = (int)y + p.y - (int)radius;
                if (is_valid_point(px, py)) {
                    pathMapCell_t *cell = &target[px + py * pathmap.width];
                    pathMapCell_t const before = *cell;
                    cell->nowalk |= 1;
                    pathmap.stamped[px + py * pathmap.width] = 1;
                    if (memcmp(&before, cell, sizeof(before)) != 0) {
                        changed = true;
                        if ((uint32_t)py < dirty_y) dirty_y = (uint32_t)py;
                    }
                }
            }
        }
    }
    if (min_y) *min_y = dirty_y;
    return changed;
}

static bool entity_blocks_static_pathing(edict_t const *ent) {
    if (!ent || !ent->inuse || (ent->s.renderfx & RF_HIDDEN)) return false;
    if (ge->PathingEntityIsIgnored(ent)) return false;
    /* Unit buildings keep their authored path texture after death for entity
     * presentation/save state, but that alive footprint must no longer block.
     * Dead destructables may deliberately swap to a death path texture, so
     * their non-monster pathtex remains authoritative. */
    if ((ent->svflags & SVF_MONSTER) && (ent->svflags & SVF_DEADMONSTER)) return false;
    if (ent->pathtex) {
        /* Ancients retain their authored footprint texture while uprooted so
         * rooting can restore it without a model/path resource reload. */
        if (ent->svflags & SVF_MONSTER) return (ent->s.flags & EF_BUILDING) != 0;
        return true;
    }
    if (ent->svflags & SVF_DEADMONSTER) return false;
    return !(ent->svflags & SVF_MONSTER) && ent->collision > 0.0f;
}

#ifdef WC3_DEBUG_ROUTING
static void routing_debug_pathtex(edict_t const *ent, point2_t p, pathTexTransform_t const *transform) {
    uint32_t blocked = 0, deck = 0;
    pathTex_t const *pt;

    if (!ent || !(pt = ent->pathtex)) return;
    FOR_LOOP(y, pt->height) FOR_LOOP(x, pt->width) {
        if (pt->map[x + y * pt->width].b) blocked++;
        else if (pathtex_clear_pixel_is_bridge_deck(pt, x, y)) deck++;
    }
    fprintf(stderr, "WC3_DEBUG_ROUTING pathtex ent=%d pos=%.1f,%.1f angle=%.3f cell=%d,%d "
        "authored=%ux%u stamped=%dx%d turn=%d blocked=%u deck=%u surface=%d\n", ent->s.number,
        ent->s.origin2.x, ent->s.origin2.y, ent->s.angle, p.x, p.y, pt->width, pt->height,
        transform->width, transform->height, transform->turn, blocked, deck, entity_is_live_walkable_surface(ent));
}
#endif

/* What was worked out from pathmap.original before is out of date from row dirty_y onward. */
static void static_obstacles_changed_from(uint32_t dirty_y) {
    if (pathmap.data) memcpy(pathmap.data, pathmap.original, pathmap.width * pathmap.height);
    dynamic_stamped = false;
    if (!static_prefix_stale || dirty_y < static_prefix_dirty_y)
        static_prefix_dirty_y = dirty_y;
    static_prefix_stale = true;
    heatmap_cache_invalidate(); /* the next build uses the updated original */
}

static void static_obstacles_changed(void) {
    static_obstacles_changed_from(0);
}

/* Rebuild static obstacles from the terrain baseline (WPM plus script edits) whenever the
 * game publishes an authoritative footprint change. Ordinary live-unit
 * occupancy is transient and never triggers this shared cache rebuild. */
void CM_BakeStaticObstacles(void) {
    uint32_t const cells = pathmap.width * pathmap.height;
    uint32_t blockers = 0;

    if (!pathmap.terrain || !pathmap.original)
        return;
    if (bake_blocker_cap < (uint32_t)ge->max_edicts) {
        SAFE_DELETE(bake_blockers, MemFree);
        bake_blockers = MemAlloc(ge->max_edicts * sizeof(*bake_blockers));
        bake_blocker_cap = ge->max_edicts;
    }
    memcpy(pathmap.original, pathmap.terrain, cells);
    memset(pathmap.stamped, 0, cells);
    /* Lay walkable surfaces over terrain first. Ordinary blockers are stamped
     * afterwards so a bridge can open water without erasing an overlapping
     * building or destructable footprint due to edict iteration order. One pass
     * asks each edict once and keeps the blockers in edict order; two passes
     * asked the game's pathing callbacks up to five times per edict (#1268). */
    FOR_LOOP(i, ge->num_edicts) {
        edict_t *ent = EDICT_NUM(i);
        if (!entity_blocks_static_pathing(ent))
            continue;
        if (!entity_is_live_walkable_surface(ent)) {
            bake_blockers[blockers++] = i;
            continue;
        }
        stamp_entity_obstacle(ent, pathmap.original, true, NULL);
#ifdef WC3_DEBUG_ROUTING
        pathTexTransform_t const transform = CM_GetPathTexTransform(ent);
        routing_debug_pathtex(ent, LocationToPathMap(&ent->s.origin2), &transform);
#endif
    }
    FOR_LOOP(i, blockers)
        stamp_entity_obstacle(EDICT_NUM(bake_blockers[i]), pathmap.original, false, NULL);
    static_obstacles_changed();
}

/* Take in one new structure: what a whole bake would give, without stamping the level's thousands of trees again. A
 * blocker only ever adds to the map, in any order; a walkable surface may open it, and goes under the blockers. */
void CM_AddStaticObstacle(edict_t const *ent) {
    uint32_t dirty_y = pathmap.height;
    if (!pathmap.terrain || !pathmap.original) return;
    if (!entity_blocks_static_pathing(ent)) return;
    if (entity_is_live_walkable_surface(ent)) { CM_BakeStaticObstacles(); return; }
    if (stamp_entity_obstacle(ent, pathmap.original, false, &dirty_y))
        static_obstacles_changed_from(dirty_y);
}

/* Take in one changed terrain cell. What a whole bake would give, without asking every entity again: a script that
 * carves a cave changes hundreds of thousands of cells in one callback. */
void CM_BakeTerrainCell(int32_t cell) {
    if (!pathmap.terrain || !pathmap.original || cell < 0 || (uint32_t)cell >= pathmap.width * pathmap.height) return;
    if (pathmap.stamped[cell]) { CM_BakeStaticObstacles(); return; }
    pathmap.original[cell] = pathmap.data[cell] = pathmap.terrain[cell];
    dynamic_stamped = false;
    uint32_t const row = (uint32_t)cell / pathmap.width;
    if (!static_prefix_stale || row < static_prefix_dirty_y)
        static_prefix_dirty_y = row;
    static_prefix_stale = true;
    heatmap_cache_invalidate();
}

/* Apply only dynamic (unit/monster) obstacles into pathmap.data for
 * closest-pathable-point queries at command time.  Static obstacles are
 * already baked into pathmap.original and copied in by reset_pathmap_data(). */
static void apply_dynamic_obstacles(edict_t const *ignore, uint8_t mover_flags) {
    FOR_LOOP(i, ge->num_edicts) {
        edict_t *ent = EDICT_NUM(i);
        if (!ent->inuse || ent == ignore)
            continue;
        /* Only stamp units (SVF_MONSTER) — static obstacles are already in
         * pathmap.original and were restored by reset_pathmap_data(). */
        /* Dead units are hollow to move-time collision and must not be
         * resurrected as command-time pathing obstacles after construction
         * cancellation or ordinary death. */
        if (!(ent->svflags & SVF_MONSTER) || (ent->svflags & SVF_DEADMONSTER))
            continue;
        point2_t p = LocationToPathMap(&ent->s.origin2);
        uint32_t radius = collision_radius_cells(ent->collision);
        uint8_t const blocked_flags = entity_dynamic_pathing_flags(ent, mover_flags);
        FOR_LOOP(x, radius * 2) {
            FOR_LOOP(y, radius * 2) {
                int px = (int)x + p.x - (int)radius;
                int py = (int)y + p.y - (int)radius;
                if (is_valid_point(px, py)) {
                    pathMapCell_t *cell = path_node(px, py);
                    if (blocked_flags & CM_PATHING_UNWALKABLE) cell->nowalk |= 1;
                    if (blocked_flags & CM_PATHING_UNFLYABLE) cell->nofly |= 1;
                    if (blocked_flags & CM_PATHING_UNSWIMMABLE) cell->nowater |= 1;
                }
            }
        }
    }
}

static void pathmap_cell_world_dimensions(float *cell_x, float *cell_y) {
    *cell_x = FLT_MAX;
    *cell_y = FLT_MAX;

    if (pathmap.width > 0) {
        vec2_t a = CM_GetDenormalizedMapPosition(0, 0);
        vec2_t b = CM_GetDenormalizedMapPosition(1.f / pathmap.width, 0);
        *cell_x = fabsf(b.x - a.x);
    }
    if (pathmap.height > 0) {
        vec2_t a = CM_GetDenormalizedMapPosition(0, 0);
        vec2_t b = CM_GetDenormalizedMapPosition(0, 1.f / pathmap.height);
        *cell_y = fabsf(b.y - a.y);
    }
}

static float pathmap_cell_world_size(void) {
    float cell_x, cell_y;

    pathmap_cell_world_dimensions(&cell_x, &cell_y);
    return MAX(1.f, MIN(cell_x, cell_y));
}

float CM_PathCellWorldSize(void) {
    return pathmap_cell_world_size();
}

static bool is_pathable_node_for_radius_cells_flags(int x, int y, int radius_cells, uint8_t blocked_flags) {
    if (!is_valid_point(x, y) || path_cell_blocks(path_node(x, y), blocked_flags)) {
        return false;
    }
    for (int py = y - radius_cells / 2; py <= y + (radius_cells - 1) / 2; py++) {
        for (int px = x - radius_cells / 2; px <= x + (radius_cells - 1) / 2; px++) {
            if (!is_valid_point(px, py) || path_cell_blocks(path_node(px, py), blocked_flags)) {
                return false;
            }
        }
    }
    return true;
}

static bool closest_pathable_node_flags(vec2_t const *location, float radius, uint8_t blocked_flags, point2_t *out) {
    vec2_t n = CM_GetNormalizedMapPosition(location->x, location->y);
    float fx = n.x * pathmap.width;
    float fy = n.y * pathmap.height;
    int tx = (int)floorf(fx);
    int ty = (int)floorf(fy);
    int max_radius = (int)MAX(pathmap.width, pathmap.height);
    int radius_cells = footprint_cells(radius);
    float best_dist = FLT_MAX;
    point2_t best = { 0, 0 };
    bool found = false;
    nearbyAnswer_t const *known;

    if (!pathmap.data || !pathmap.original || !pathmap.width || !pathmap.height) {
        return false;
    }
    if (is_pathable_node_for_radius_cells_flags(tx, ty, radius_cells, blocked_flags)) {
        *out = (point2_t){ tx, ty };
        return true;
    }
    if (dynamic_batch_depth && (known = nearby_find((vec2_t){ fx, fy }, radius_cells))) {
        *out = (point2_t){ known->x, known->y };
        return true;
    }

    int const first_ring = dynamic_batch_depth ? nearby_first_ring(tx, ty, radius_cells) : 1;
    for (int search_radius = first_ring; search_radius <= max_radius && !found; search_radius++) {
        for (int y = ty - search_radius; y <= ty + search_radius; y++) {
            int const step = abs(y - ty) == search_radius ? 1 : 2 * search_radius; /* only the ring, not the square in it */
            for (int x = tx - search_radius; x <= tx + search_radius; x += step) {
                if (!is_pathable_node_for_radius_cells_flags(x, y, radius_cells, blocked_flags)) {
                    continue;
                }

                float cx = x + 0.5f;
                float cy = y + 0.5f;
                float dist = (cx - fx) * (cx - fx) + (cy - fy) * (cy - fy);
                if (!found || dist < best_dist) {
                    best_dist = dist;
                    best = (point2_t){ x, y };
                    found = true;
                }
            }
        }
    }

    if (found) {
        *out = best;
        if (dynamic_batch_depth)
            nearby_keep((nearbyAnswer_t){ { fx, fy }, radius_cells, MAX(abs(best.x - tx), abs(best.y - ty)), best.x, best.y });
    }
    return found;
}

bool CM_ClosestPathablePointForRadiusFlags(vec2_t const *location, float radius, uint8_t blocked_flags, vec2_t *out) {
    point2_t point;
    vec2_t n;
    int tx, ty, radius_cells;

    if (!location || !out) {
        return false;
    }
    if (!pathmap.data || !pathmap.original) {
        *out = *location;
        return true;
    }

    if (!dynamic_batch_depth || !dynamic_stamped || dynamic_stamp_flags != blocked_flags) {
        reset_pathmap_data();
        apply_dynamic_obstacles(NULL, blocked_flags);
        PERF_INC(unit_stamps);
        dynamic_stamped = dynamic_batch_depth > 0;
        dynamic_stamp_flags = blocked_flags;
        nearby_forget();
    }
    n = CM_GetNormalizedMapPosition(location->x, location->y);
    tx = (int)floorf(n.x * pathmap.width);
    ty = (int)floorf(n.y * pathmap.height);
    radius_cells = footprint_cells(radius);
    /* A legal click is already the most accurate destination; the old code snapped every
     * valid point to its cell center, changing straight orders into diagonal movement. */
    if (is_pathable_node_for_radius_cells_flags(tx, ty, radius_cells, blocked_flags)) {
        *out = *location;
        return true;
    }
    if (!closest_pathable_node_flags(location, radius, blocked_flags, &point)) {
        return false;
    }

    *out = CM_GetDenormalizedMapPosition((point.x + 0.5f) / pathmap.width,
                                         (point.y + 0.5f) / pathmap.height);
    return true;
}

bool CM_ClosestPathablePointForRadius(vec2_t const *location, float radius, vec2_t *out) {
    return CM_ClosestPathablePointForRadiusFlags(location, radius, CM_PATHING_UNWALKABLE, out);
}

bool CM_ClosestPathablePoint(vec2_t const *location, vec2_t *out) {
    return CM_ClosestPathablePointForRadius(location, 0, out);
}

/* Static-map (original) variants of the walkability tests.  These read
 * pathmap.original — terrain plus baked building footprints — and never touch
 * the dynamic unit stamping in pathmap.data.  The move-time collision test
 * (move_is_valid in g_ai.c) checks units precisely with their collision radii
 * via BoxEdicts, so CM_PointIsPathableForRadius only has to answer "does the
 * static world block a unit of this radius here?" without mutating the pathmap
 * on the per-frame hot path. */
inline static bool is_obstacle_original_flags(uint32_t x, uint32_t y, uint8_t blocked_flags) {
    int const index = x + y * pathmap.width;
    return !pathmap.original || path_cell_blocks(&pathmap.original[index], blocked_flags);
}

static bool is_pathable_node_original_flags(int x, int y, uint8_t blocked_flags) {
    return is_valid_point(x, y) && !is_obstacle_original_flags(x, y, blocked_flags);
}

/* The summed-area table of a kind of blocking, brought up to date, or NULL when it has none. */
static uint32_t const *static_prefix_for(uint8_t flags) {
    uint32_t const *prefix = flags == CM_PATHING_UNWALKABLE ? pathmap.obstacle_prefix
        : flags == CM_PATHING_UNFLYABLE ? pathmap.nofly_prefix
        : flags == CM_PATHING_UNSWIMMABLE ? pathmap.nowater_prefix
        : flags == (CM_PATHING_REQUIRE_ALL | CM_PATHING_UNWALKABLE | CM_PATHING_UNSWIMMABLE) ? pathmap.walk_water_prefix
        : NULL;
    if (prefix && static_prefix_stale) rebuild_static_obstacle_prefix();
    return prefix;
}

static bool is_pathable_node_original_for_radius_cells_flags(int x, int y, int radius_cells, uint8_t blocked_flags) {
    int const x0 = x - radius_cells / 2, y0 = y - radius_cells / 2; /* footprint_cells' square */
    int const x1 = x + (radius_cells - 1) / 2, y1 = y + (radius_cells - 1) / 2;
    uint32_t stride, blocked;
    uint32_t const *prefix;
    uint8_t const flags = normalize_blocked_flags(blocked_flags);

    PERF_INC(pathability_checks);

    if (x0 < 0 || y0 < 0 || x1 >= (int)pathmap.width || y1 >= (int)pathmap.height)
        return false;
    prefix = static_prefix_for(flags);
    if (!prefix) {
        for (int py = y0; py <= y1; py++)
            for (int px = x0; px <= x1; px++)
                if (!is_pathable_node_original_flags(px, py, flags))
                    return false;
        return true;
    }

    /* O(1) square-footprint test from the summed-area table.  Radius-aware
     * heatmap expansion previously re-scanned this whole square for every
     * neighbour of every visited cell. */
    stride = pathmap.width + 1;
    blocked = prefix[(x1 + 1) + (y1 + 1) * stride]
            - prefix[x0 + (y1 + 1) * stride]
            - prefix[(x1 + 1) + y0 * stride]
            + prefix[x0 + y0 * stride];
    return blocked == 0;
}

/* is_pathable_node_original_for_radius_cells_flags of every cell of row y: the same sums, each table row read once. */
static void pathable_row(uint8_t *out, int y, int radius_cells, uint8_t blocked_flags) {
    int const width = (int)pathmap.width, left = radius_cells / 2, right = (radius_cells - 1) / 2;
    uint32_t const *prefix = static_prefix_for(normalize_blocked_flags(blocked_flags));
    if (!prefix) {
        FOR_LOOP(x, width) out[x] = is_pathable_node_original_for_radius_cells_flags((int)x, y, radius_cells, blocked_flags);
        return;
    }
    memset(out, 0, (size_t)width);
    if (y - left < 0 || y + right >= (int)pathmap.height) return;
    uint32_t const *const low = prefix + (uint32_t)(y - left) * (pathmap.width + 1);
    uint32_t const *const high = prefix + (uint32_t)(y + right + 1) * (pathmap.width + 1);
    for (int x = left; x < width - right; x++)
        out[x] = high[x + right + 1] - high[x - left] - low[x + right + 1] + low[x - left] == 0;
}

static bool is_pathable_node_original_for_radius_cells(int x, int y, int radius_cells) {
    return is_pathable_node_original_for_radius_cells_flags(x, y, radius_cells, CM_PATHING_UNWALKABLE);
}

static bool closest_pathable_node_original_flags(vec2_t const *location, float radius, uint8_t blocked_flags, point2_t *out) {
    vec2_t n = CM_GetNormalizedMapPosition(location->x, location->y);
    float fx = n.x * pathmap.width;
    float fy = n.y * pathmap.height;
    int tx = (int)floorf(fx);
    int ty = (int)floorf(fy);
    int max_radius = (int)MAX(pathmap.width, pathmap.height);
    int radius_cells = footprint_cells(radius);
    float best_dist = FLT_MAX;
    point2_t best = { 0, 0 };
    bool found = false;

    if (is_pathable_node_original_for_radius_cells_flags(tx, ty, radius_cells, blocked_flags)) {
        *out = (point2_t){ tx, ty };
        return true;
    }
    for (int search_radius = 1; search_radius <= max_radius && !found; search_radius++) {
        for (int y = ty - search_radius; y <= ty + search_radius; y++) {
            int const step = abs(y - ty) == search_radius ? 1 : 2 * search_radius; /* only the ring, not the square in it */
            for (int x = tx - search_radius; x <= tx + search_radius; x += step) {
                float cx, cy, dist;
                if (!is_pathable_node_original_for_radius_cells_flags(x, y, radius_cells, blocked_flags))
                    continue;
                cx = x + 0.5f;
                cy = y + 0.5f;
                dist = (cx - fx) * (cx - fx) + (cy - fy) * (cy - fy);
                if (!found || dist < best_dist) {
                    best_dist = dist;
                    best = (point2_t){ x, y };
                    found = true;
                }
            }
        }
    }
    if (found)
        *out = best;
    return found;
}

/* The region a provisional label has been joined to so far; a region's root is its lowest label. */
static uint32_t label_root(uint32_t *joined, uint32_t label) {
    while (joined[label] != label) label = joined[label] = joined[joined[label]];
    return label;
}

/* Label every connected region of cells that one kind and size of mover can stand on. Four neighbours give the
 * routing flood's own regions: it takes a diagonal only when both cardinal cells are pathable. Row by row, a cell
 * takes the label to its left or below it, joining the two when they differ; a second pass numbers the regions in
 * the order of their first cells. Each felled tree and new building asks for this, and the flood from cell to cell
 * that gave the same numbers took five times as long. pathheap holds the joins; bounded A* uses it only within one
 * synchronous call. */
static void label_static_components(uint32_t *label, int radius_cells, uint8_t blocked_flags) {
    uint32_t const width = pathmap.width, n = width * pathmap.height;
    uint32_t *const joined = pathmap.pathheap;
    uint8_t const *const free_cell = pathmap.pathable;
    uint32_t count = 0, next = 0;

    PERF_INC(region_labels);
    joined[0] = 0;
    FOR_LOOP(y, pathmap.height) {
        uint32_t *const row = label + y * width;
        uint32_t const *const below = y ? row - width : NULL;
        uint32_t own = 0;
        bool met = false; /* the cell to the left touches a region below, which is this one */
        pathable_row(pathmap.pathable, (int)y, radius_cells, blocked_flags);
        FOR_LOOP(x, width) {
            uint32_t const under = below && free_cell[x] ? below[x] : 0;
            if (!free_cell[x]) {
                row[x] = own = 0, met = false;
                continue;
            }
            if (under && !own)
                own = label_root(joined, under);
            else if (under && !met) {
                uint32_t const a = label_root(joined, own), b = label_root(joined, under);
                own = MIN(a, b), joined[MAX(a, b)] = own;
            } else if (!own)
                own = ++count, joined[own] = own;
            met = under != 0;
            row[x] = own;
        }
    }
    /* A label is joined to a lower one, whose number is known by then. */
    for (uint32_t i = 1; i <= count; i++) joined[i] = joined[i] == i ? ++next : joined[joined[i]];
    FOR_LOOP(i, n) label[i] = joined[label[i]];
}

/* The labels for a mover of this size and kind, made again on the first query after a static footprint change, not on
 * every query. NULL for a kind without any. */
static uint32_t const *static_labels(int radius_cells, uint8_t blocked_flags) {
    FOR_LOOP(kind, 4) {
        if (label_kinds[kind] != blocked_flags) continue;
        uint32_t **label = &static_components[kind][radius_cells - 1].label;
        uint32_t *revision = &static_components[kind][radius_cells - 1].revision;
        if (!*label) *label = MemAlloc(pathmap.width * pathmap.height * sizeof(uint32_t));
        if (*revision != path_map_revision) label_static_components(*label, radius_cells, blocked_flags);
        *revision = path_map_revision;
        return *label;
    }
    return NULL;
}

/* The walkable region a mover of this size at this point is in (its closest pathable cell's), 0 for none. */
static uint32_t static_component_of(vec2_t const *location, float radius, int radius_cells) {
    point2_t cell;
    if (!pathmap.original || !closest_pathable_node_original_flags(location, radius, CM_PATHING_UNWALKABLE, &cell))
        return 0;
    return static_labels(radius_cells, CM_PATHING_UNWALKABLE)[cell.x + cell.y * pathmap.width];
}

/* The walkable region a mover of this size at this point is in, 0 for none: two points of one region are joined by
 * ground (buildings and trees count, units do not). A computer's expansion site needs that answer, not a straight
 * line: the open ground by a mine is often out of sight of every point beside it, behind the mine itself. */
uint32_t CM_StaticRegionForRadius(vec2_t const *location, float radius) {
    return location ? static_component_of(location, radius, footprint_cells(radius)) : 0;
}


/* Read-only test: can a unit with the given collision radius stand at this
 * world location without overlapping static terrain or a building footprint?
 * Used by the collision-aware move step. Returns true when no pathmap is
 * loaded (e.g. headless tests) so movement is never blocked by a missing map. */
bool CM_PointIsPathableForRadiusFlags(vec2_t const *location, float radius, uint8_t blocked_flags) {
    if (!location || !pathmap.original || !pathmap.width || !pathmap.height) {
        return true;
    }
    vec2_t n = CM_GetNormalizedMapPosition(location->x, location->y);
    int tx = (int)floorf(n.x * pathmap.width);
    int ty = (int)floorf(n.y * pathmap.height);
    int radius_cells = footprint_cells(radius);
    return is_pathable_node_original_for_radius_cells_flags(tx, ty, radius_cells, blocked_flags);
}

bool CM_PointIsPathableForRadius(vec2_t const *location, float radius) {
    return CM_PointIsPathableForRadiusFlags(location, radius, CM_PATHING_UNWALKABLE);
}

/* Cheap straight-line walkability test between two world points: walk the
 * pathmap cells along the segment (Bresenham) and fail on the first position
 * where the mover's full collision footprint would overlap static pathing.
 * O(cells on the line) — vastly cheaper than a full flow-field bake, so a unit
 * chasing a target in the open can steer directly instead of flood-filling. */

bool CM_GetPathingFlagsAt(vec2_t const *location, uint8_t *flags) {
    vec2_t n;
    int x, y;

    if (flags) *flags = 0;
    if (!location || !flags || !pathmap.original || !pathmap.width || !pathmap.height) return false;
    n = CM_GetNormalizedMapPosition(location->x, location->y);
    x = (int)floorf(n.x * pathmap.width);
    y = (int)floorf(n.y * pathmap.height);
    if (x < 0 || y < 0 || !is_valid_point((uint32_t)x, (uint32_t)y)) return false;
    memcpy(flags, &pathmap.original[x + y * pathmap.width], sizeof(*flags));
    return true;
}

/* Movement-mode classification must use the terrain WPM layer rather than
 * baked/static obstacles: amphibious units swim only where the authored terrain
 * is swimmable and not walkable, matching Warsmash's terrain-pathing check. */
static pathMapCell_t const *terrain_cell_at(vec2_t const *location) {
    vec2_t n;
    int x, y;

    if (!location || !pathmap.terrain || !pathmap.width || !pathmap.height) return NULL;
    n = CM_GetNormalizedMapPosition(location->x, location->y);
    x = (int)floorf(n.x * pathmap.width);
    y = (int)floorf(n.y * pathmap.height);
    if (x < 0 || y < 0 || !is_valid_point((uint32_t)x, (uint32_t)y)) return NULL;
    return &pathmap.terrain[x + y * pathmap.width];
}

bool CM_GetTerrainPathingFlagsAt(vec2_t const *location, uint8_t *flags) {
    pathMapCell_t const *cell = terrain_cell_at(location);
    if (flags) *flags = 0;
    if (!cell || !flags) return false;
    memcpy(flags, cell, sizeof(*flags));
    return true;
}

int32_t CM_SetTerrainPathingFlags(vec2_t const *location, uint8_t mask, bool blocked) {
    pathMapCell_t const *cell = terrain_cell_at(location);
    uint8_t *bits = (uint8_t *)cell;
    if (!cell) return -1;
    *bits = blocked ? *bits | mask : *bits & ~mask;
    return (int32_t)(cell - pathmap.terrain);
}

bool CM_TerrainPointIsWalkable(vec2_t const *location) {
    pathMapCell_t const *cell = terrain_cell_at(location);
    return cell ? !cell->nowalk : true;
}

bool CM_TerrainPointIsSwimmable(vec2_t const *location) {
    pathMapCell_t const *cell = terrain_cell_at(location);
    return cell ? !cell->nowater : false;
}

static vec2_t path_cell_centre_xy(int x, int y) {
    return CM_GetDenormalizedMapPosition(((float)x + 0.5f) / pathmap.width, ((float)y + 0.5f) / pathmap.height);
}

/* On obstruction, report the last open cell centre, or the start if the line never left its cell. */
bool CM_TracePathableLine(vec2_t const *a, vec2_t const *b, float radius, uint8_t blocked_flags, vec2_t *last) {
    if (!a || !b)
        return false;
    if (pathmap.width == 0 || pathmap.height == 0)
        return true;
    int radius_cells = footprint_cells(radius);
    vec2_t na = CM_GetNormalizedMapPosition(a->x, a->y);
    vec2_t nb = CM_GetNormalizedMapPosition(b->x, b->y);
    int ax = (int)(na.x * pathmap.width),  ay = (int)(na.y * pathmap.height);
    int bx = (int)(nb.x * pathmap.width),  by = (int)(nb.y * pathmap.height);
    int dx = abs(bx - ax), dy = abs(by - ay);
    int sx = ax < bx ? 1 : -1, sy = ay < by ? 1 : -1;
    int err = dx - dy;
    int x = ax, y = ay;
    int px = ax, py = ay;
    int guard = dx + dy + 2;
    while (guard-- > 0) {
        if (!is_pathable_node_original_for_radius_cells_flags(x, y, radius_cells, blocked_flags))
            break;
        if (x == bx && y == by) {
            return true;
        }
        px = x;
        py = y;
        int e2 = 2 * err;
        bool const step_x = e2 > -dy;
        bool const step_y = e2 < dx;
        /* A simultaneous Bresenham step crosses a cell corner.  Check both
         * cardinal neighbours so the direct shortcut cannot bypass the
         * flow-field rule and steer through touching obstacle corners. */
        if (step_x && step_y &&
            !(is_pathable_node_original_for_radius_cells_flags(x + sx, y, radius_cells, blocked_flags) &&
              is_pathable_node_original_for_radius_cells_flags(x, y + sy, radius_cells, blocked_flags)))
            break;
        if (step_x) { err -= dy; x += sx; }
        if (step_y) { err += dx; y += sy; }
    }
    if (last)
        *last = px == ax && py == ay ? *a : path_cell_centre_xy(px, py);
    return false;
}

bool CM_LineIsPathableForRadiusFlags(vec2_t const *a, vec2_t const *b, float radius, uint8_t blocked_flags) {
    return CM_TracePathableLine(a, b, radius, blocked_flags, NULL);
}

bool CM_LineIsWalkableForRadius(vec2_t const *a, vec2_t const *b, float radius) {
    return CM_LineIsPathableForRadiusFlags(a, b, radius, CM_PATHING_UNWALKABLE);
}

bool CM_LineIsWalkable(vec2_t const *a, vec2_t const *b) {
    return CM_LineIsWalkableForRadius(a, b, 0);
}

static int path_octile(int ax, int ay, int bx, int by) {
    int const x = abs(ax - bx), y = abs(ay - by);
    return 10 * MAX(x, y) + 4 * MIN(x, y);
}

static bool path_heap_less(uint32_t a, uint32_t b) {
    pathNode_t const *an = &pathmap.pathnodes[a], *bn = &pathmap.pathnodes[b];
    return an->f < bn->f || (an->f == bn->f && an->g > bn->g);
}

static void path_heap_swap(uint32_t a, uint32_t b) {
    uint32_t const tmp = pathmap.pathheap[a];
    pathmap.pathheap[a] = pathmap.pathheap[b]; pathmap.pathheap[b] = tmp;
    pathmap.pathnodes[pathmap.pathheap[a]].heap_pos = (int)a;
    pathmap.pathnodes[pathmap.pathheap[b]].heap_pos = (int)b;
}

static void path_heap_up(uint32_t pos) {
    while (pos) {
        uint32_t const parent = (pos - 1) / 2;
        if (!path_heap_less(pathmap.pathheap[pos], pathmap.pathheap[parent])) break;
        path_heap_swap(pos, parent); pos = parent;
    }
}

static uint32_t path_heap_pop(uint32_t *count) {
    uint32_t const result = pathmap.pathheap[0];
    pathmap.pathnodes[result].heap_pos = -1;
    if (!--*count) return result;
    pathmap.pathheap[0] = pathmap.pathheap[*count]; pathmap.pathnodes[pathmap.pathheap[0]].heap_pos = 0;
    for (uint32_t pos = 0;;) {
        uint32_t child = pos * 2 + 1;
        if (child >= *count) break;
        if (child + 1 < *count && path_heap_less(pathmap.pathheap[child + 1], pathmap.pathheap[child])) child++;
        if (!path_heap_less(pathmap.pathheap[child], pathmap.pathheap[pos])) break;
        path_heap_swap(pos, child); pos = child;
    }
    return result;
}

/* Run the existing bounded A* once; reconstruction is separate so callers
 * can request either a legacy single waypoint or a retained local route.
 * Scratch nodes are generation-stamped; they are never a persistent route. */
/* Test transient occupancy along the actual edge as well as at the
 * cell centres. A small body can sit between two centres on an otherwise
 * legal static segment. Never accept that shortcut without a swept veto. */
/* `to_clear`: the caller already knows *to is clear (the search's neighbour centre, path_dynamic_cell_ok), so a last
 * sample landing exactly on it is not asked again (#1270); a sample that rounds elsewhere still is. */
/* Precomputed cell-centre mapping and per-direction edge sample counts for one bounded search (#2775).
 * Hoisting these out of the 8-neighbour loop avoids calling CM_GetDenormalizedMapPosition and ceilf per edge. */
typedef struct {
    vec2_t origin, span;
    int samples_x, samples_y, samples_diag;
} pathSearchGeom_t;

static pathSearchGeom_t path_search_geom(float radius) {
    vec2_t const origin = CM_GetDenormalizedMapPosition(0.0f, 0.0f);
    vec2_t const far_corner = CM_GetDenormalizedMapPosition(1.0f, 1.0f);
    float cell_x, cell_y;
    pathmap_cell_world_dimensions(&cell_x, &cell_y);
    float const cell = (cell_x > 0.0f && cell_y > 0.0f) ? MIN(cell_x, cell_y) : MAX(cell_x, cell_y);
    float const step = MAX(1.0f, MIN(cell * 0.5f, MAX(1.0f, radius * 0.5f)));
    float const diag = sqrtf(cell_x * cell_x + cell_y * cell_y);
    return (pathSearchGeom_t){
        .origin = origin,
        .span = { far_corner.x - origin.x, far_corner.y - origin.y },
        .samples_x = MAX(1, (int)ceilf(cell_x / step)),
        .samples_y = MAX(1, (int)ceilf(cell_y / step)),
        .samples_diag = MAX(1, (int)ceilf(diag / step)),
    };
}

static inline vec2_t path_geom_centre(pathSearchGeom_t const *geom, int x, int y) {
    return (vec2_t){
        (((float)x + 0.5f) / pathmap.width) * geom->span.x + geom->origin.x,
        (((float)y + 0.5f) / pathmap.height) * geom->span.y + geom->origin.y,
    };
}

static bool path_dynamic_edge_clear(vec2_t const *from, vec2_t const *to, int samples,
                                    cmRouteBlocked_t blocked, void *context) {
    for (int i = 1; i <= samples; i++) {
        float const t = (float)i / (float)samples;
        vec2_t const point = { from->x + (to->x - from->x) * t, from->y + (to->y - from->y) * t };
        if (i == samples && !memcmp(&point, to, sizeof(point))) break;
        if (blocked(&point, context)) return false;
    }
    return true;
}

static bool path_dynamic_segment_clear(vec2_t const *from, vec2_t const *to,
                                       float radius, cmRouteBlocked_t blocked,
                                       void *context, bool to_clear) {
    if (!blocked) return true;
    float const distance = Vector2_distance(from, to);
    float const step = MAX(1.0f, MIN(pathmap_cell_world_size() * 0.5f,
                                      MAX(1.0f, radius * 0.5f)));
    int const samples = MAX(1, (int)ceilf(distance / step));
    for (int i = 1; i <= samples; i++) {
        float const t = (float)i / (float)samples;
        vec2_t const point = { from->x + (to->x - from->x) * t,
                               from->y + (to->y - from->y) * t };
        if (i == samples && to_clear && !memcmp(&point, to, sizeof(point)))
            break;
        if (blocked(&point, context)) return false;
    }
    return true;
}

/* Static footprint + optional caller veto, cached per cell for the running search (#1270, #2775).
 * Checking both once per cell eliminates repeated radius-footprint loops across all 8 neighbours and diagonal sides. */
static bool path_cell_passable(int x, int y, int radius_cells, uint8_t blocked_flags,
                               pathSearchGeom_t const *geom, cmRouteBlocked_t blocked, void *context) {
    if (x < 0 || y < 0 || !is_valid_point((uint32_t)x, (uint32_t)y)) return false;
    pathNode_t *node = &pathmap.pathnodes[(uint32_t)x + (uint32_t)y * pathmap.width];
    if (node->veto_stamp != path_search_stamp) {
        bool ok = is_pathable_node_original_for_radius_cells_flags(x, y, radius_cells, blocked_flags);
        if (ok && blocked) {
            vec2_t const centre = path_geom_centre(geom, x, y);
            ok = !blocked(&centre, context);
        }
        node->veto = !ok, node->veto_stamp = path_search_stamp;
    }
    return !node->veto;
}

static bool path_search_bounded_filtered(pathAccelParams_t const *params,
                                         uint32_t *end_index, bool *complete,
                                         cmRouteBlocked_t blocked, void *context) {
    point2_t start, target;
    uint32_t heap_count = 0, expanded = 0, cells = pathmap.width * pathmap.height;
    uint32_t best_index, start_index, target_index;
    int radius_cells, best_h = INT_MAX, best_g = INT_MAX;
    uint8_t blocked_flags;

    if (!params || !params->from || !params->target || !end_index || !complete ||
        !pathmap.pathnodes || !pathmap.pathheap || !cells)
        return false;
    *complete = false;
    blocked_flags = normalize_blocked_flags(params->blocked_flags);
    radius_cells = footprint_cells(params->radius);
    if (!closest_pathable_node_original_flags(params->from, params->radius, blocked_flags, &start) ||
        !closest_pathable_node_original_flags(params->target, params->radius, blocked_flags, &target))
        return false;
    /* A distant second obstruction used to force even a simple detour to wait for the full field (#2732).
     * Keep the 48-cell gate on repeated steering queries and the expansion cap on every search. */
    bool const distant = MAX(abs(start.x - target.x), abs(start.y - target.y)) > PATH_ACCEL_MAX_DISTANCE;
    if (distant && (!params->detour || blocked)) return false;

    pathSearchGeom_t const geom = blocked ? path_search_geom(params->radius) : (pathSearchGeom_t){ 0 };
    if (++path_search_stamp == 0) {
        FOR_LOOP(i, cells) pathmap.pathnodes[i].stamp = pathmap.pathnodes[i].veto_stamp = 0;
        path_search_stamp = 1;
    }
    start_index = (uint32_t)start.x + (uint32_t)start.y * pathmap.width;
    target_index = (uint32_t)target.x + (uint32_t)target.y * pathmap.width;
    best_index = start_index;
    pathNode_t *node = &pathmap.pathnodes[start_index];
    *node = (pathNode_t){ .parent = -1, .f = path_octile(start.x, start.y, target.x, target.y),
                         .g = 0, .heap_pos = 0, .stamp = path_search_stamp, .veto_stamp = node->veto_stamp,
                         .veto = node->veto };
    pathmap.pathheap[heap_count++] = start_index;

    while (heap_count && expanded++ < PATH_ACCEL_MAX_EXPANSIONS) {
        uint32_t const current = path_heap_pop(&heap_count);
        int const cx = (int)(current % pathmap.width), cy = (int)(current / pathmap.width);
        int const h = path_octile(cx, cy, target.x, target.y);
        node = &pathmap.pathnodes[current];
        node->closed = true;
        /* Deterministic closest explored progress, breaking equal-distance
         * ties by the shorter path, then stable heap/neighbor order. The
         * longer path used to win, which walked a unit round a closed shape
         * to its far face; 1.29.2 stops at the face toward it (#685). */
        if (h < best_h || (h == best_h && node->g < best_g)) {
            best_h = h;
            best_g = node->g;
            best_index = current;
        }
        if (current == target_index) {
            *end_index = current;
            *complete = true;
            return true;
        }
        vec2_t const a = blocked ? path_geom_centre(&geom, cx, cy) : (vec2_t){ 0, 0 };
        FOR_LOOP(dir, 8) {
            int const nx = cx + dx[dir], ny = cy + dy[dir];
            if (nx < 0 || ny < 0 || !is_valid_point((uint32_t)nx, (uint32_t)ny)) continue;
            /* Reject already-closed or non-improving neighbours before static/dynamic checks (#2775):
             * the old order ran path_dynamic_segment_clear on reverse edges back into closed cells. */
            uint32_t const next = (uint32_t)nx + (uint32_t)ny * pathmap.width;
            pathNode_t *next_node = &pathmap.pathnodes[next];
            int const next_g = node->g + gv[dir];
            if (next_node->stamp == path_search_stamp && (next_node->closed || next_g >= next_node->g)) continue;
            if (!path_cell_passable(nx, ny, radius_cells, blocked_flags, &geom, blocked, context)) continue;
            if (dir >= 4 && (!path_cell_passable(nx, cy, radius_cells, blocked_flags, &geom, blocked, context) ||
                             !path_cell_passable(cx, ny, radius_cells, blocked_flags, &geom, blocked, context)))
                continue;
            if (blocked) {
                vec2_t const b = path_geom_centre(&geom, nx, ny);
                int const samples = dir >= 4 ? geom.samples_diag : (dx[dir] ? geom.samples_x : geom.samples_y);
                if (!path_dynamic_edge_clear(&a, &b, samples, blocked, context))
                    continue;
            }
            if (next_node->stamp != path_search_stamp)
                *next_node = (pathNode_t){ .heap_pos = -1, .stamp = path_search_stamp,
                                           .veto_stamp = next_node->veto_stamp, .veto = next_node->veto };
            next_node->parent = (int)current; next_node->g = next_g;
            /* Prefer progress on the long axis. Weighting both axes pulled the walk into the grove
             * before it could reach the clear road around it. Local searches retain their cost ties. */
            int const span = MAX(abs(nx - target.x), abs(ny - target.y));
            next_node->f = next_g + (distant ? 2 * gv[0] * span : path_octile(nx, ny, target.x, target.y));
            if (next_node->heap_pos < 0) {
                next_node->heap_pos = (int)heap_count;
                pathmap.pathheap[heap_count++] = next; path_heap_up(heap_count - 1);
            } else path_heap_up((uint32_t)next_node->heap_pos);
        }
    }
    if (params->detour || best_index == start_index)
        return false; /* A pending field may still find a route. No movement yet. */
    *end_index = best_index;
    return true;
}

static bool path_search_bounded(pathAccelParams_t const *params,
                                uint32_t *end_index, bool *complete) {
    return path_search_bounded_filtered(params, end_index, complete, NULL, NULL);
}

/* A simplified segment must also clear temporary obstacles. Use subcell
 * samples so shortcuts cannot skip an occupied cell or slice a footprint. */
static bool path_segment_clear_filtered(pathAccelParams_t const *params,
                                        vec2_t const *from, vec2_t const *to,
                                        cmRouteBlocked_t blocked, void *context) {
    if (!CM_LineIsPathableForRadiusFlags(from, to, params->radius,
                                         normalize_blocked_flags(params->blocked_flags)))
        return false;
    return path_dynamic_segment_clear(from, to, params->radius, blocked, context, false);
}

/* The reconstruction buffer is the already-allocated path heap. Search is
 * finished before it is reused. Index 0 is the search endpoint; the last
 * index is the start. Parent links always move toward the start. */
static uint32_t path_reconstruct(uint32_t end_index) {
    uint32_t count = 0, cells = pathmap.width * pathmap.height;
    for (int at = (int)end_index; at >= 0 && count < cells; at = pathmap.pathnodes[at].parent)
        pathmap.pathheap[count++] = (uint32_t)at;
    return count;
}

static vec2_t path_cell_center(uint32_t index) {
    return CM_GetDenormalizedMapPosition(((float)(index % pathmap.width) + 0.5f) / pathmap.width,
                                          ((float)(index / pathmap.width) + 0.5f) / pathmap.height);
}

/* Deliberately leave the legacy single-waypoint contract in place. It still
 * returns only after a completed local search, never partial progress. */
bool CM_FindPathWaypoint(pathAccelParams_t const *params, vec2_t *out) {
    uint32_t end_index, count;
    bool complete;
    if (!out || !path_search_bounded(params, &end_index, &complete) || !complete)
        return false;
    count = path_reconstruct(end_index);
    for (uint32_t i = 0; i + 1 < count; i++) {
        vec2_t candidate = path_cell_center(pathmap.pathheap[i]);
        if (CM_LineIsPathableForRadiusFlags(params->from, &candidate, params->radius,
                                            normalize_blocked_flags(params->blocked_flags))) {
            *out = candidate;
            return true;
        }
    }
    return false;
}

/* Bounded route output is a collision-tested prefix, not an unbounded list
 * of raw A* cells. Direct legal endpoints are preferred; otherwise each
 * retained turn is the last path cell of the clear run from the one before.
 * Each cell is found clear once, so the work stays linear in the path. */
bool CM_FindBoundedPathWithBlockers(pathAccelParams_t const *params, vec2_t *points,
                                    uint32_t capacity, cmRoutePath_t *result,
                                    cmRouteBlocked_t blocked, void *context) {
    uint32_t end_index, count, cursor;
    bool complete;
    vec2_t previous, goal;
    uint8_t blocked_flags;

    if (!result) return false;
    memset(result, 0, sizeof(*result));
    result->map_revision = CM_GetPathRevision();
    if (!points || !capacity || !path_search_bounded_filtered(params, &end_index, &complete, blocked, context))
        return false;

    blocked_flags = normalize_blocked_flags(params->blocked_flags);
    count = path_reconstruct(end_index);
    if (!count) return false;
    goal = path_cell_center(end_index);
    if (complete && CM_PointIsPathableForRadiusFlags(params->target, params->radius, blocked_flags) &&
        path_segment_clear_filtered(params, &goal, params->target, blocked, context))
        goal = *params->target;
    result->navigation_goal = goal;
    result->goal_adjusted = complete && Vector2_distance(&goal, params->target) >= 0.01f;
    previous = *params->from;
    cursor = count - 1;

    while (result->count < capacity) {
        uint32_t best = cursor;
        vec2_t candidate;
        /* For an A* result with a legal endpoint, never turn a direct
         * collision-safe segment into gratuitous intermediate waypoints. */
        if (path_segment_clear_filtered(params, &previous, &goal, blocked, context)) {
            points[result->count++] = goal;
            result->endpoint = goal;
            result->status = complete ? CM_ROUTE_COMPLETE : CM_ROUTE_PARTIAL;
            return true;
        }
        if (!cursor) break;
        /* Walk on along the path while the segment stays clear (#1149). A 16-cell cap stopped a walker coming at a
         * 4 x 4 block from the north-west at the near corner, the end of the A* path's diagonal leg, and it walked
         * down the face from there; 1.29.2's Peasant walked straight to the far corner it passed (lt-tree-route.j). */
        for (uint32_t index = cursor; index-- > 0;) {
            candidate = path_cell_center(pathmap.pathheap[index]);
            if (!path_segment_clear_filtered(params, &previous, &candidate, blocked, context))
                break;
            best = index;
        }
        if (best == cursor) break;
        candidate = path_cell_center(pathmap.pathheap[best]);
        points[result->count++] = candidate;
        result->endpoint = candidate;
        previous = candidate;
        cursor = best;
    }
    if (result->count) {
        /* A full buffer can end exactly at the goal. Otherwise its last
         * waypoint is only a prefix, even if A* itself found the target. */
        result->truncated = cursor != 0 || Vector2_distance(&previous, &goal) >= 0.01f;
        result->status = complete && !result->truncated ? CM_ROUTE_COMPLETE : CM_ROUTE_PARTIAL;
        return true;
    }
    return false;
}

bool CM_FindBoundedPath(pathAccelParams_t const *params, vec2_t *points,
                        uint32_t capacity, cmRoutePath_t *result) {
    return CM_FindBoundedPathWithBlockers(params, points, capacity, result, NULL, NULL);
}

/*Synchronous point-to-point distance query for external/tool callers.  It
 *uses the same immutable static pathing, footprint expansion and diagonal
 *corner rule as unit routing, but never touches the resumable heatmap job.
 *Return zero when either endpoint is illegal or no route exists, matching
 *SC2 RequestQueryPathing semantics. */
static float path_query_distance(vec2_t const *from, vec2_t const *target, float radius, uint8_t blocked_flags) {
    vec2_t na, nb;
    uint32_t heap_count = 0, cells;
    int sx, sy, tx, ty, radius_cells;

    if (!from || !target) return 0.0f;
    if (!pathmap.width || !pathmap.height || !pathmap.original || !pathmap.pathnodes || !pathmap.pathheap)
        return Vector2_distance(from, target);

    blocked_flags = normalize_blocked_flags(blocked_flags);
    radius_cells = footprint_cells(radius);
    na = CM_GetNormalizedMapPosition(from->x, from->y);
    nb = CM_GetNormalizedMapPosition(target->x, target->y);
    sx = (int)floorf(na.x *pathmap.width);
    sy = (int)floorf(na.y *pathmap.height);
    tx = (int)floorf(nb.x *pathmap.width);
    ty = (int)floorf(nb.y *pathmap.height);
    if (!is_pathable_node_original_for_radius_cells_flags(sx, sy, radius_cells, blocked_flags) ||
        !is_pathable_node_original_for_radius_cells_flags(tx, ty, radius_cells, blocked_flags))
        return 0.0f;

    if (CM_LineIsPathableForRadiusFlags(from, target, radius, blocked_flags))
        return Vector2_distance(from, target);

    cells = pathmap.width *pathmap.height;
    if (++path_search_stamp == 0) {
        FOR_LOOP(i, cells) pathmap.pathnodes[i].stamp = pathmap.pathnodes[i].veto_stamp = 0;
        path_search_stamp = 1;
    }

    uint32_t const start_index = (uint32_t)sx + (uint32_t)sy *pathmap.width;
    uint32_t const target_index = (uint32_t)tx + (uint32_t)ty *pathmap.width;
    pathNode_t *node = &pathmap.pathnodes[start_index];
    *node = (pathNode_t){ .parent = -1, .f = path_octile(sx, sy, tx, ty),
                         .g = 0, .heap_pos = 0, .stamp = path_search_stamp };
    pathmap.pathheap[heap_count++] = start_index;

    while (heap_count) {
        uint32_t const current = path_heap_pop(&heap_count);
        int const cx = (int)(current % pathmap.width), cy = (int)(current / pathmap.width);
        node = &pathmap.pathnodes[current];
        node->closed = true;
        if (current == target_index) {
            return ((float)node->g / 10.0f) *pathmap_cell_world_size();
        }
        FOR_LOOP(dir, 8) {
            int const nx = cx + dx[dir], ny = cy + dy[dir];
            if (!is_pathable_node_original_for_radius_cells_flags(nx, ny, radius_cells, blocked_flags)) continue;
            if (dir >= 4) {
                bool const side_x = path_ok(nx, cy, radius_cells, blocked_flags);
                bool const side_y = path_ok(cx, ny, radius_cells, blocked_flags);
                if (!(side_x && side_y)) continue;
            }
            uint32_t const next = (uint32_t)nx + (uint32_t)ny *pathmap.width;
            pathNode_t *next_node = &pathmap.pathnodes[next];
            int const next_g = node->g + gv[dir];
            if (next_node->stamp == path_search_stamp && (next_node->closed || next_g >= next_node->g)) continue;
            if (next_node->stamp != path_search_stamp)
                *next_node = (pathNode_t){ .heap_pos = -1, .stamp = path_search_stamp };
            next_node->parent = (int)current;
            next_node->g = next_g;
            next_node->f = next_g + path_octile(nx, ny, tx, ty);
            if (next_node->heap_pos < 0) {
                next_node->heap_pos = (int)heap_count;
                pathmap.pathheap[heap_count++] = next;
                path_heap_up(heap_count - 1);
            } else {
                path_heap_up((uint32_t)next_node->heap_pos);
            }
        }
    }
    return 0.0f;
}

float CM_PathDistanceForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius, uint8_t blocked_flags) {
    pathNode_t *saved_nodes = pathmap.pathnodes;
    uint32_t *saved_heap = pathmap.pathheap;
    uint32_t const saved_stamp = path_search_stamp;
    uint32_t const cells = pathmap.width * pathmap.height;
    pathNode_t *nodes;
    uint32_t *heap;
    float distance;

    if (!from || !target || !isfinite(from->x) || !isfinite(from->y) ||
        !isfinite(target->x) || !isfinite(target->y) || !isfinite(radius) || radius < 0.0f ||
        !cells || !pathmap.original) return 0.0f;
    nodes = MemAlloc((size_t)cells * sizeof(*nodes));
    heap = MemAlloc((size_t)cells * sizeof(*heap));
    if (!nodes || !heap) {
        if (nodes) MemFree(nodes);
        if (heap) MemFree(heap);
        return 0.0f;
    }
    memset(nodes, 0, (size_t)cells * sizeof(*nodes));
    pathmap.pathnodes = nodes;
    pathmap.pathheap = heap;
    path_search_stamp = 0;
    distance = path_query_distance(from, target, radius, blocked_flags);
    pathmap.pathnodes = saved_nodes;
    pathmap.pathheap = saved_heap;
    path_search_stamp = saved_stamp;
    MemFree(nodes);
    MemFree(heap);
    return distance;
}

bool CM_FindDirectApproachPointForRadius(vec2_t const *from, vec2_t const *target,
                                             float range, float radius, vec2_t *out) {
    vec2_t n;
    float const cell_size = pathmap_cell_world_size();
    int tx, ty, search_cells, radius_cells;
    float best_dist2 = FLT_MAX;
    bool found = false;

    if (!from || !target || !out || range < 0.0f ||
        !pathmap.original || !pathmap.width || !pathmap.height)
        return false;

    n = CM_GetNormalizedMapPosition(target->x, target->y);
    tx = (int)floorf(n.x * pathmap.width);
    ty = (int)floorf(n.y * pathmap.height);
    search_cells = (int)ceilf(range / cell_size) + 1;
    radius_cells = footprint_cells(radius);

    /* A behavior needs an interaction point, not the blocked target centre.
     * Search only cells inside the small interaction disc and choose the
     * directly visible legal cell nearest the mover. */
    for (int y = ty - search_cells; y <= ty + search_cells; y++) {
        for (int x = tx - search_cells; x <= tx + search_cells; x++) {
            vec2_t candidate;
            float dxw, dyw, dist2;

            if (!is_pathable_node_original_for_radius_cells(x, y, radius_cells))
                continue;
            candidate = CM_GetDenormalizedMapPosition((x + 0.5f) / pathmap.width,
                                                       (y + 0.5f) / pathmap.height);
            if (Vector2_distance(&candidate, target) > range)
                continue;
            if (!CM_LineIsWalkableForRadius(from, &candidate, radius))
                continue;

            dxw = candidate.x - from->x;
            dyw = candidate.y - from->y;
            dist2 = dxw * dxw + dyw * dyw;
            if (!found || dist2 < best_dist2) {
                best_dist2 = dist2;
                *out = candidate;
                found = true;
            }
        }
    }
    return found;
}

/* Gap from a world point to the target's blocked footprint cells: Euclidean, or the larger axis gap (`square`), which
 * is how far a mover's square of pathing cells (footprint_cells) stands off it. */
static float footprint_gap(struct edict_s const *target, vec2_t const *point, uint8_t blocked_flags, bool square) {
    point2_t center;
    pathTex_t const *pt;
    float best = FLT_MAX;

    if (!target || !point || !(pt = target->pathtex) ||
        !pathmap.width || !pathmap.height)
        return FLT_MAX;

    center = LocationToPathMap(&target->s.origin2);
    FOR_LOOP(x, pt->width) {
        FOR_LOOP(y, pt->height) {
            int const px = (int)x + center.x - (int)pt->width / 2;
            int const py = (int)y + center.y - (int)pt->height / 2;
            vec2_t a, b;
            float min_x, max_x, min_y, max_y, dx = 0.0f, dy = 0.0f;

            if (!( ((blocked_flags & CM_PATHING_UNWALKABLE) && pathtex_pixel_blocks_walk(pt, x, y)) ||
                   ((blocked_flags & CM_PATHING_UNFLYABLE) && pathtex_pixel_blocks_fly(pt, x, y)) ||
                   ((blocked_flags & CM_PATHING_UNSWIMMABLE) && pathtex_pixel_blocks_walk(pt, x, y)) ) ||
                !is_valid_point(px, py))
                continue;

            /* Use the exact same cell placement as stamp_entity_obstacle(),
             * but measure to the blocked cell rectangle instead of reducing a
             * square/irregular footprint to one collision circle. */
            a = CM_GetDenormalizedMapPosition((float)px / pathmap.width,
                                               (float)py / pathmap.height);
            b = CM_GetDenormalizedMapPosition((float)(px + 1) / pathmap.width,
                                               (float)(py + 1) / pathmap.height);
            min_x = MIN(a.x, b.x); max_x = MAX(a.x, b.x);
            min_y = MIN(a.y, b.y); max_y = MAX(a.y, b.y);
            if (point->x < min_x) dx = min_x - point->x;
            else if (point->x > max_x) dx = point->x - max_x;
            if (point->y < min_y) dy = min_y - point->y;
            else if (point->y > max_y) dy = point->y - max_y;
            best = MIN(best, square ? MAX(dx, dy) : sqrtf(dx * dx + dy * dy));
        }
    }
    return best;
}

float CM_DistanceToPathingFootprintFlags(struct edict_s const *target, vec2_t const *point, uint8_t blocked_flags) {
    return footprint_gap(target, point, blocked_flags, false);
}

float CM_DistanceToPathingFootprint(struct edict_s const *target, vec2_t const *point) {
    return footprint_gap(target, point, CM_PATHING_UNWALKABLE, false);
}

float CM_SquareGapToPathingFootprint(struct edict_s const *target, vec2_t const *point) {
    return footprint_gap(target, point, CM_PATHING_UNWALKABLE, true);
}

static bool find_approach_point_to_footprint_for_radius(
        struct edict_s const *target, vec2_t const *from, float range,
        float radius, bool prefer_inner_edge, vec2_t *out) {
    pathTex_t const *pt;
    point2_t center;
    float cell_x, cell_y;
    float cell_size;
    float const range_sq = range * range;
    float best_direct_dist2 = FLT_MAX;
    float best_any_dist2 = FLT_MAX;
    uint8_t best_inner_rank = UCHAR_MAX;
    vec2_t best_direct = { 0, 0 };
    vec2_t best_any = { 0, 0 };
    int radius_cells, padding_cells, reach_x, reach_y;
    int min_x, max_x, min_y, max_y;
    uint32_t from_region;
    bool found_direct = false;
    bool found_any = false;
    bool best_reach = false;

    if (!target || !from || !out || range < 0.0f ||
        !(pt = target->pathtex) || !pathmap.original || !pathmap.approach_mask ||
        !pathmap.width || !pathmap.height) {
        return false;
    }

    pathmap_cell_world_dimensions(&cell_x, &cell_y);
    cell_x = MAX(1.0f, cell_x);
    cell_y = MAX(1.0f, cell_y);
    cell_size = MIN(cell_x, cell_y);
    center = LocationToPathMap(&target->s.origin2);
    radius_cells = footprint_cells(radius);
    from_region = static_component_of(from, radius, radius_cells);
    padding_cells = (int)ceilf(MAX(0.0f, range) / cell_size) + radius_cells + 1;
    min_x = MAX(0, center.x - (int)pt->width / 2 - padding_cells);
    max_x = MIN((int)pathmap.width - 1,
                center.x - (int)pt->width / 2 + (int)pt->width - 1 + padding_cells);
    min_y = MAX(0, center.y - (int)pt->height / 2 - padding_cells);
    max_y = MIN((int)pathmap.height - 1,
                center.y - (int)pt->height / 2 + (int)pt->height - 1 + padding_cells);
    if (min_x > max_x || min_y > max_y)
        return false;

    /* The previous implementation called CM_DistanceToPathingFootprint for
     * every candidate cell.  That helper scans every authored footprint pixel,
     * turning one small edge search into candidate_count * footprint_area work
     * every time a worker adjusted its lane.  Build one reusable mask of cells
     * that lie within range of any blocked footprint pixel instead.  The byte
     * value also stores a small monotonic proximity rank, allowing interaction
     * callers to request the innermost legal ring without rescanning the whole
     * authored footprint for every candidate.  Existing callers only test the
     * mask for non-zero and retain their nearest-from-worker behavior. */
    for (int y = min_y; y <= max_y; y++)
        memset(&pathmap.approach_mask[min_x + y * pathmap.width], 0,
               (size_t)(max_x - min_x + 1));

    reach_x = (int)ceilf(range / cell_x + 0.5f);
    reach_y = (int)ceilf(range / cell_y + 0.5f);
    FOR_LOOP(px_local, pt->width) {
        FOR_LOOP(py_local, pt->height) {
            int const px = (int)px_local + center.x - (int)pt->width / 2;
            int const py = (int)py_local + center.y - (int)pt->height / 2;
            int const x0 = MAX(min_x, px - reach_x);
            int const x1 = MIN(max_x, px + reach_x);
            int const y0 = MAX(min_y, py - reach_y);
            int const y1 = MIN(max_y, py + reach_y);

            if (!pt->map[px_local + py_local * pt->width].b ||
                !is_valid_point(px, py))
                continue;

            for (int y = y0; y <= y1; y++) {
                int const dy_cells = abs(y - py);
                float const dyw = dy_cells > 0
                    ? ((float)dy_cells - 0.5f) * cell_y : 0.0f;
                float const dy2 = dyw * dyw;

                if (dy2 > range_sq)
                    continue;
                for (int x = x0; x <= x1; x++) {
                    int const dx_cells = abs(x - px);
                    float const dxw = dx_cells > 0
                        ? ((float)dx_cells - 0.5f) * cell_x : 0.0f;
                    float const dist2 = dxw * dxw + dy2;

                    if (dist2 <= range_sq + 0.001f) {
                        uint8_t const rank = (uint8_t)MIN(
                            255,
                            1 + (int)(dist2 * 16.0f /
                                      MAX(1.0f, cell_size * cell_size)));
                        uint8_t *slot = &pathmap.approach_mask[x + y * pathmap.width];
                        if (!*slot || rank < *slot)
                            *slot = rank;
                    }
                }
            }
        }
    }

    /* Building interaction targets are blocked shapes, not reachable points.
     * Search the exact marked ring around the authored footprint. Prefer a
     * legal point with a direct static route; otherwise return the nearest
     * legal point and let the caller's collision-sized flow field route around
     * intervening terrain/buildings. */
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            vec2_t candidate;
            float dxw, dyw, dist2;
            uint8_t inner_rank = pathmap.approach_mask[x + y * pathmap.width];
            bool reach;

            if (!inner_rank ||
                !is_pathable_node_original_for_radius_cells(x, y, radius_cells))
                continue;
            /* Fix: a cell the mover's walkable region does not reach ranks below every cell it does. Return
             * Resources took the nearest inner-ring cell, which a row of Farms can seal into a pocket by the hall;
             * the workers walked in place at the end of a partial route and the hall's open faces were never used.
             * With no reachable cell at all the nearest one is kept, as before. */
            reach = !from_region || static_components[0][radius_cells - 1].label[x + y * pathmap.width] == from_region;
            candidate = CM_GetDenormalizedMapPosition((x + 0.5f) / pathmap.width,
                                                       (y + 0.5f) / pathmap.height);
            dxw = candidate.x - from->x;
            dyw = candidate.y - from->y;
            dist2 = dxw * dxw + dyw * dyw;

            /* Return-resource routing needs a different ordering from normal
             * footprint staging.  First minimize distance to the authored
             * footprint, then use worker distance only to choose the near side
             * among equally close cells.  Otherwise a worker approaching from
             * the left selects the OUTERMOST legal cell on the left simply
             * because it is closer to the worker, and can stop outside the
             * behavior's interaction boundary. */
            if (prefer_inner_edge) {
                /* Rank by the closest cell of the mover's whole footprint square, not its own cell: an even
                 * square reaches a cell further down and left, so ranking the cell put the innermost ring on the
                 * footprint's south and west faces only and walked a worker from the north-east round the hall. */
                int const sx0 = MAX(min_x, x - radius_cells / 2), sx1 = MIN(max_x, x + (radius_cells - 1) / 2);
                int const sy0 = MAX(min_y, y - radius_cells / 2), sy1 = MIN(max_y, y + (radius_cells - 1) / 2);
                for (int sy = sy0; sy <= sy1; sy++)
                    for (int sx = sx0; sx <= sx1; sx++) {
                        uint8_t const r = pathmap.approach_mask[sx + sy * pathmap.width];
                        inner_rank = r && r < inner_rank ? r : inner_rank;
                    }
                if (!found_any || reach > best_reach || (reach == best_reach && (inner_rank < best_inner_rank ||
                    (inner_rank == best_inner_rank && dist2 < best_any_dist2)))) {
                    best_reach = reach;
                    best_inner_rank = inner_rank;
                    best_any_dist2 = dist2;
                    best_any = candidate;
                    found_any = true;
                }
                continue;
            }

            if (!found_any || reach > best_reach || (reach == best_reach && dist2 < best_any_dist2)) {
                best_reach = reach;
                best_any_dist2 = dist2;
                best_any = candidate;
                found_any = true;
            }

            /* Once a direct point has been found, a farther candidate cannot
             * improve it, so avoid another line walkability trace. */
            if ((!found_direct || dist2 < best_direct_dist2) &&
                CM_LineIsWalkableForRadius(from, &candidate, radius)) {
                best_direct_dist2 = dist2;
                best_direct = candidate;
                found_direct = true;
            }
        }
    }

    if (!prefer_inner_edge && found_direct) {
        *out = best_direct;
        return true;
    }
    if (found_any) {
        *out = best_any;
        return true;
    }
    return false;
}

bool CM_FindApproachPointToFootprintForRadius(struct edict_s const *target,
                                                vec2_t const *from, float range,
                                                float radius, vec2_t *out) {
    return find_approach_point_to_footprint_for_radius(
        target, from, range, radius, false, out);
}

bool CM_FindInnerApproachPointToFootprintForRadius(struct edict_s const *target,
                                                     vec2_t const *from, float range,
                                                     float radius, vec2_t *out) {
    return find_approach_point_to_footprint_for_radius(
        target, from, range, radius, true, out);
}

/* #1430. Outside local routing range a column can defer its turn while a step
 * on the long axis still costs exactly as little as the best route. Blending
 * in diagonal neighbours here funnels every column into the same row early. */
bool CM_FlowStraightStep(uint32_t generation, vec2_t const *from, vec2_t *dir) {
    if (!CM_ActivateCachedFlow(generation)) return false;
    point2_t const p = LocationToPathMap(from);
    if (!is_valid_point(p.x, p.y) || !is_valid_point(active_heatmap->target.x, active_heatmap->target.y)) return false;
    int const x = active_heatmap->target.x - p.x, y = active_heatmap->target.y - p.y;
    if (MAX(abs(x), abs(y)) <= PATH_ACCEL_MAX_DISTANCE || abs(x) == abs(y)) return false;
    int const step = abs(x) > abs(y) ? (x > 0) : 2 + (y > 0);
    int const next = (p.y + dy[step]) * pathmap.width + p.x + dx[step];
    int const price = active_heatmap->prices[p.y * pathmap.width + p.x];
    if (price == INT_MAX || active_heatmap->prices[next] != price - gv[step]) return false;
    *dir = (vec2_t){ dx[step], dy[step] };
    return true;
}

static vec2_t compute_flow_at(int const *prices_field, uint32_t x, uint32_t y, int radius_cells, uint8_t blocked_flags) {
    int prices[8];
    int min_price = INT_MAX;
    int current_price;
    vec2_t direction = { 0, 0 };

    if (!prices_field || !is_valid_point(x, y))
        return direction;
    current_price = prices_field[x + y * pathmap.width];
    if (current_price == INT_MAX)
        return direction;

    PERF_INC(flow_cells_computed);
    FOR_LOOP(dir, 8)
        prices[dir] = INT_MAX;

    FOR_LOOP(dir, 8) {
        int new_x = (int)x + dx[dir];
        int new_y = (int)y + dy[dir];
        int new_price;

        if (!is_pathable_node_original_for_radius_cells_flags(new_x, new_y, radius_cells, blocked_flags))
            continue;
        new_price = prices_field[new_x + new_y * pathmap.width];
        if (new_price == INT_MAX)
            continue;
        /* A flow field must always descend toward its integration target.
         * Allowing a point route to blend equal/higher-cost neighbours makes
         * an adjusted target beside a blocked interaction object point back
         * out into the map, which can make every unit sharing that field orbit
         * the same off-target cell.  Interaction behaviors may continue from
         * the adjusted route end toward their real target; the field itself
         * must never direct them away from the route end. */
        if (new_price >= current_price)
            continue;
        if (dir >= 4 &&
            !(is_pathable_node_original_for_radius_cells_flags((int)x + dx[dir], (int)y, radius_cells, blocked_flags) &&
              is_pathable_node_original_for_radius_cells_flags((int)x, (int)y + dy[dir], radius_cells, blocked_flags)))
            continue;
        prices[dir] = new_price;
        min_price = MIN(new_price, min_price);
    }

    FOR_LOOP(dir, 8) {
        vec2_t dirvec;
        float k;
        if (prices[dir] == INT_MAX)
            continue;
        k = 10.f / MAX(1, 10 + (prices[dir] - min_price));
        dirvec = (vec2_t){ dx[dir], dy[dir] };
        Vector2_normalize(&dirvec);
        direction.x += dirvec.x * k;
        direction.y += dirvec.y * k;
    }
    return direction;
}

vec2_t get_flow_direction(uint32_t heatmapindex, float fnx, float fny) {
    vec2_t n, a, b, c, d, ab, cd;
    uint32_t cx, cy, cx1, cy1;
    float tx, ty;

    /* Cache only the integration prices.  Flow is derived for the four cells
     * around the current mover and interpolated on demand; route creation no
     * longer computes a vector for every reachable cell in the map. */
    if (!CM_ActivateCachedFlow(heatmapindex) || !active_heatmap ||
        !active_heatmap->prices || !pathmap.width || !pathmap.height)
        return (vec2_t){ 0, 0 };

    n = CM_GetNormalizedMapPosition(fnx, fny);
    n.x *= pathmap.width;
    n.y *= pathmap.height;
    cx = (uint32_t)floorf(n.x);
    cy = (uint32_t)floorf(n.y);
    if (!is_valid_point(cx, cy))
        return (vec2_t){ 0, 0 };

    cx1 = (cx + 1 < pathmap.width) ? cx + 1 : cx;
    cy1 = (cy + 1 < pathmap.height) ? cy + 1 : cy;
    tx = n.x - (float)cx;
    ty = n.y - (float)cy;
    a = compute_flow_at(active_heatmap->prices, cx,  cy,  active_heatmap->radius_cells, active_heatmap->blocked_flags);
    b = compute_flow_at(active_heatmap->prices, cx1, cy,  active_heatmap->radius_cells, active_heatmap->blocked_flags);
    c = compute_flow_at(active_heatmap->prices, cx1, cy1, active_heatmap->radius_cells, active_heatmap->blocked_flags);
    d = compute_flow_at(active_heatmap->prices, cx,  cy1, active_heatmap->radius_cells, active_heatmap->blocked_flags);
    ab = Vector2_lerp(&a, &b, tx);
    cd = Vector2_lerp(&d, &c, tx);
    return Vector2_lerp(&ab, &cd, ty);
}

static point2_t LocationToPathMap(vec2_t const *location) {
    vec2_t n_target = CM_GetNormalizedMapPosition(location->x, location->y);
    return (point2_t) { n_target.x * pathmap.width, n_target.y * pathmap.height };
}

/* Build the distance-to-goal field with SPFA (a queue-based Bellman-Ford):
 * relax each cell's neighbours and re-enqueue any whose cost improves, so the
 * octile (10 cardinal / 14 diagonal) costs yield true shortest paths.  The old
 * FIFO-BFS fixed each cell's cost on first visit with no relaxation, which is
 * wrong for mixed edge costs and produced visibly suboptimal, wandering routes.
 *
 * Diagonal moves are only taken when both adjacent cardinal cells are also
 * walkable, so the flow never cuts through the corner of a wall or building —
 * a corner a unit physically cannot squeeze through.
 *
 * The 'closed' flag means "currently queued"; since a cell is never queued
 * twice, at most width*height cells are queued at once and the ring buffer of
 * width*height+1 never overflows. */
static bool resolve_heatmap_request(vec2_t const *location, float radius, uint8_t blocked_flags,
                                    point2_t *target, int *radius_cells) {
    uint32_t const map_cells = pathmap.width * pathmap.height;

    if (!location || !target || !radius_cells || !pathmap.data ||
        !pathmap.original || !pathmap.heatmap || !map_cells)
        return false;

    *radius_cells = footprint_cells(radius);
    *target = LocationToPathMap(location);
    if (!is_pathable_node_original_for_radius_cells_flags(target->x, target->y, *radius_cells, blocked_flags)) {
        if (!closest_pathable_node_original_flags(location, radius, blocked_flags, target))
            return false;
    }
    return true;
}

/* One stand-point query of CM_ClosestReachablePointWithinForRadiusFlags: the target's cell, the centre of the mover's
 * cell (not its exact point: on a cell border 1.29.2 still ties the two faces), its footprint and blocking flags. */
typedef struct {
    point2_t goal;
    vec2_t from;
    int radius_cells;
    uint8_t flags;
    uint32_t const *labels; // of static_labels
    uint32_t region; // restrict an uncapped walk to this cached component, zero for an unrestricted scan
} standQuery_t;

/* Whether cell c beats cell b (b.x < 0: none yet): nearer the goal cell, then nearer the mover in a straight line,
 * then the higher y, then the higher x; 1.29.2's choice on every face of the #685 probe. */
static bool stand_cell_better(standQuery_t const *q, point2_t c, point2_t b) {
    int const d = (c.x - q->goal.x) * (c.x - q->goal.x) + (c.y - q->goal.y) * (c.y - q->goal.y);
    int const bd = (b.x - q->goal.x) * (b.x - q->goal.x) + (b.y - q->goal.y) * (b.y - q->goal.y);
    float const u = hypotf(c.x + 0.5f - q->from.x, c.y + 0.5f - q->from.y);
    float const bu = hypotf(b.x + 0.5f - q->from.x, b.y + 0.5f - q->from.y);
    if (b.x < 0 || d != bd)
        return b.x < 0 || d < bd;
    return u != bu ? u < bu : c.y != b.y ? c.y > b.y : c.x > b.x;
}

/* A cached component already excludes blocked cells and has the same diagonal rule as the routing flood. */
static bool stand_cell_allowed(standQuery_t const *q, point2_t c) {
    if (!q->region)
        return is_pathable_node_original_for_radius_cells_flags(c.x, c.y, q->radius_cells, q->flags);
    return is_valid_point(c.x, c.y) && q->labels[c.x + c.y * pathmap.width] == q->region;
}

/* The static cell nearest the goal cell that the mover can stand on: rings out from the goal until
 * no farther ring can hold a nearer cell (a Chebyshev ring's corners lie farther out than the next ring's sides). */
static bool nearest_stand_cell(standQuery_t const *q, point2_t *out) {
    int const maxr = (int)MAX(pathmap.width, pathmap.height);
    point2_t best = { -1, -1 }, c;
    for (int r = 0; r <= maxr && (best.x < 0 || r * r <= (best.x - q->goal.x) * (best.x - q->goal.x) +
                                                (best.y - q->goal.y) * (best.y - q->goal.y)); r++)
        for (c.y = q->goal.y - r; c.y <= q->goal.y + r; c.y++)
            for (c.x = q->goal.x - r; c.x <= q->goal.x + r; c.x += (!r || abs(c.y - q->goal.y) == r) ? 1 : 2 * r)
                if (stand_cell_allowed(q, c) && stand_cell_better(q, c, best))
                    best = c;
    *out = best;
    return best.x >= 0;
}

/* Keep a legal click exact. Only a corrected destination snaps to a cell centre. */
static vec2_t stand_endpoint(standQuery_t const *q, point2_t cell, vec2_t const *target) {
    return cell.x == q->goal.x && cell.y == q->goal.y ? *target : path_cell_centre_xy(cell.x, cell.y);
}

/* Resolve a click to the closest legal point in the mover's static connected component, as 1.29.2 does (#685,
 * move-unreachable-goal.md): a search from the mover heads for the stand cell nearest the target and, when it
 * gets there, that cell is the answer; when it cannot (another component, or reach), the answer is the cell nearest
 * the target the search touched. reach (world units, 0 for none) caps the search: a cell's walk plus its straight
 * distance to that stand cell stays within it, so a long walk round a wall is not taken. Ties go by
 * stand_cell_better. An uncapped walk can use the current component labels directly. */
bool CM_ClosestReachablePointWithinForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                                  uint8_t blocked_flags, float reach, vec2_t *out) {
    vec2_t n;
    point2_t start, stand, best = { -1, -1 }, c;
    heatmapJob_t job = { 0 };
    standQuery_t q;
    int price;

    if (!from || !target || !out || !pathmap.original || !pathmap.heatmap)
        return false;
    PERF_INC(closest_reachable_calls);
    blocked_flags = normalize_blocked_flags(blocked_flags);
    if (!closest_pathable_node_original_flags(from, radius, blocked_flags, &start))
        return false;
    n = CM_GetNormalizedMapPosition(target->x, target->y);
    q = MAKE(standQuery_t, .goal = { (int)floorf(n.x * pathmap.width), (int)floorf(n.y * pathmap.height) },
             .from = { start.x + 0.5f, start.y + 0.5f }, .radius_cells = footprint_cells(radius), .flags = blocked_flags);
    /* The labels answer for every unit of a group. Each used to flood its region again when a tree or a building had
     * changed since they were made, when it flew or when its place in the group lay off the map: a third of a second on
     * a console for twelve units, and the in-progress shared field was discarded. Only a price limit needs prices. */
    if (reach <= 0 && (q.labels = static_labels(q.radius_cells, blocked_flags)))
        q.region = q.labels[start.x + start.y * pathmap.width];
    if (q.region && nearest_stand_cell(&q, &best)) {
        *out = stand_endpoint(&q, best, target);
        return true;
    }
    q.region = 0;
    if (!nearest_stand_cell(&q, &stand))
        stand = q.goal;
    begin_heatmap_build(&job, start, q.radius_cells, blocked_flags);
    job.toward = stand;
    if (reach > 0.0f)
        job.max_price = (int)(reach * gv[0] / pathmap_cell_world_size());
    while (!step_heatmap_build(&job, UINT_MAX)) {
        /* UINT_MAX is already effectively unbounded for WC3 pathmap sizes. */
    }
    /* This flood used the prices and queue that the frame-budgeted job shares. That job used to resume on them and
     * publish a field rooted here instead of at its own goal, which sent its movers the wrong way; it now starts
     * over. */
    heatmap_job.started = false;
    price = is_valid_point(stand.x, stand.y) ? pathmap.heatmap[stand.x + stand.y * pathmap.width].price : INT_MAX;
    if (price != INT_MAX && price <= job.max_price &&
        is_pathable_node_original_for_radius_cells_flags(stand.x, stand.y, q.radius_cells, blocked_flags))
        best = stand;
    else
        for (c.y = 0; c.y < (int)pathmap.height; c.y++)
            for (c.x = 0; c.x < (int)pathmap.width; c.x++)
                if ((price = pathmap.heatmap[c.x + c.y * pathmap.width].price) != INT_MAX &&
                    (job.max_price == INT_MAX || price + cell_price_to(c.x, c.y, stand) <= job.max_price) &&
                    stand_cell_better(&q, c, best))
                    best = c;
    if (best.x < 0)
        return false;
    *out = stand_endpoint(&q, best, target);
    return true;
}

bool CM_ClosestReachablePointForRadiusFlags(vec2_t const *from, vec2_t const *target, float radius,
                                            uint8_t blocked_flags, vec2_t *out) {
    return CM_ClosestReachablePointWithinForRadiusFlags(from, target, radius, blocked_flags, 0.0f, out);
}

bool CM_ClosestReachablePointForRadius(vec2_t const *from, vec2_t const *target, float radius, vec2_t *out) {
    return CM_ClosestReachablePointForRadiusFlags(from, target, radius, CM_PATHING_UNWALKABLE, out);
}

static int find_cached_heatmap(point2_t target, int radius_cells, uint8_t blocked_flags) {
    blocked_flags = normalize_blocked_flags(blocked_flags);
    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        if (heatmap_cache[i].generation &&
            heatmap_cache[i].target.x == target.x &&
            heatmap_cache[i].target.y == target.y &&
            heatmap_cache[i].radius_cells == radius_cells &&
            heatmap_cache[i].blocked_flags == blocked_flags &&
            heatmap_cache[i].prices) {
            heatmap_lru[i] = heatmap_lru_clock++;
            active_heatmap = &heatmap_cache[i];
            return i;
        }
    }
    return -1;
}

static bool heatmap_request_matches(heatmapRequest_t const *request, point2_t target,
                                    int radius_cells, uint8_t blocked_flags) {
    return request->target.x == target.x && request->target.y == target.y &&
        request->radius_cells == radius_cells &&
        request->blocked_flags == normalize_blocked_flags(blocked_flags);
}

static void heatmap_job_start(heatmapRequest_t const *request) {
    heatmap_job = (heatmapJob_t){
        .active = true,
        .target = request->target,
        .requester = request->requester,
        .goalentity = request->goalentity,
        .radius_cells = request->radius_cells,
        .blocked_flags = normalize_blocked_flags(request->blocked_flags),
    };
}

/* A miss must remember its place in line. Otherwise the first entity visited
 * after every completed field can replace the next request forever, starving
 * later movers that keep retrying the same cache miss. */
static bool heatmap_request_enqueue(point2_t target, int radius_cells, uint8_t blocked_flags,
                                   edict_t *requester, edict_t *goalentity) {
    heatmapRequest_t request = {
        .target = target,
        .radius_cells = radius_cells,
        .blocked_flags = normalize_blocked_flags(blocked_flags),
        .requester = requester,
        .goalentity = goalentity,
    };

    FOR_LOOP(i, heatmap_pending_count) {
        heatmapRequest_t *pending = heatmap_pending + i;
        if (heatmap_request_matches(pending, target, radius_cells, blocked_flags))
            return false;
        /* Moving targets can change cells while queued. Keep their FIFO place,
         * but update the destination so we do not later bake an obsolete field. */
        if (goalentity && pending->goalentity == goalentity &&
            pending->radius_cells == radius_cells && pending->blocked_flags == request.blocked_flags) {
            pending->target = target;
            return false;
        }
    }

    if (heatmap_pending_count == heatmap_pending_capacity) {
        uint32_t const capacity = heatmap_pending_capacity ? heatmap_pending_capacity * 2 : 16;
        heatmapRequest_t *expanded;
        if (capacity < heatmap_pending_capacity ||
            (uint64_t)capacity * sizeof(*expanded) > LONG_MAX) {
            fprintf(stderr, "CM_RequestHeatmap: pending route queue capacity overflow\n");
            return false;
        }
        expanded = MemAlloc((long)(capacity * sizeof(*expanded)));
        if (!expanded) {
            fprintf(stderr, "CM_RequestHeatmap: unable to grow pending route queue to %u entries\n",
                    (unsigned)capacity);
            return false;
        }
        if (heatmap_pending_count)
            memcpy(expanded, heatmap_pending, heatmap_pending_count * sizeof(*expanded));
        SAFE_DELETE(heatmap_pending, MemFree);
        heatmap_pending = expanded;
        heatmap_pending_capacity = capacity;
    }
    heatmap_pending[heatmap_pending_count++] = request;
    return true;
}

static bool heatmap_job_start_next(void) {
    while (heatmap_pending_count) {
        heatmapRequest_t request = heatmap_pending[0];
        memmove(heatmap_pending, heatmap_pending + 1,
            (heatmap_pending_count - 1) * sizeof(*heatmap_pending));
        heatmap_pending_count--;
        if (find_cached_heatmap(request.target, request.radius_cells, request.blocked_flags) >= 0)
            continue;
        heatmap_job_start(&request);
        return true;
    }
    return false;
}

static int choose_heatmap_cache_slot(void) {
    int evict = 0;

    FOR_LOOP(i, HEATMAP_CACHE_SLOTS) {
        if (!heatmap_cache[i].generation)
            return i;
        if (heatmap_lru[i] < heatmap_lru[evict])
            evict = i;
    }
    return evict;
}

static uint32_t commit_heatmap(point2_t target, int radius_cells, uint8_t blocked_flags) {
    uint32_t const map_cells = pathmap.width * pathmap.height;
    int const evict = choose_heatmap_cache_slot();

    if (!heatmap_cache[evict].prices)
        heatmap_cache[evict].prices = MemAlloc(map_cells * sizeof(int));
    FOR_LOOP(i, map_cells)
        heatmap_cache[evict].prices[i] = pathmap.heatmap[i].price;

    heatmap_cache[evict].target = target;
    heatmap_cache[evict].radius_cells = radius_cells;
    heatmap_cache[evict].blocked_flags = normalize_blocked_flags(blocked_flags);
    heatmap_cache[evict].generation = heatmap_next_generation++;
    if (heatmap_next_generation == 0)
        heatmap_next_generation = 1;
    heatmap_lru[evict] = heatmap_lru_clock++;
    active_heatmap = &heatmap_cache[evict];
    return heatmap_cache[evict].generation;
}

/* Synchronous build retained for tests/tools and callers that explicitly need
 * a completed field now.  Game movement uses CM_RequestHeatmapForRadius() so a
 * large flood does not run to completion inside one unit think. */
uint32_t CM_BuildHeatmapForRadius(edict_t *goalentity, float radius) {
    point2_t target;
    int radius_cells;
    int cached;
    heatmapJob_t job = { 0 };

    if (!goalentity || !resolve_heatmap_request(&goalentity->s.origin2, radius, CM_PATHING_UNWALKABLE, &target,
                                                &radius_cells))
        return 0;

    cached = find_cached_heatmap(target, radius_cells, CM_PATHING_UNWALKABLE);
    if (cached >= 0) {
        PERF_INC(cache_hits);
        return heatmap_cache[cached].generation;
    }
    PERF_INC(cache_misses);

    /* The synchronous API and the resumable game job share one scratch map.
     * No production gameplay caller uses this path; cancel a pending job so a
     * direct test/tool build cannot leave its queue state half-valid. */
    heatmap_job_cancel();
    heatmap_pending_count = 0;
    begin_heatmap_build(&job, target, radius_cells, CM_PATHING_UNWALKABLE);
    while (!step_heatmap_build(&job, UINT_MAX)) {
        /* UINT_MAX is already effectively unbounded for WC3 pathmap sizes. */
    }
    return commit_heatmap(target, radius_cells, CM_PATHING_UNWALKABLE);
}

uint32_t CM_BuildHeatmap(edict_t *goalentity) {
    return CM_BuildHeatmapForRadius(goalentity, 0);
}

/* Request a game-routing field without doing a synchronous whole-map flood.
 * Cache misses take a place in the shared FIFO so an earlier entity visited
 * every frame cannot repeatedly claim the single build slot. */
static uint32_t request_heatmap(edict_t *requester, edict_t *goalentity, vec2_t const *location,
                                float radius, uint8_t blocked_flags) {
    point2_t target;
    int radius_cells;
    int cached;

    blocked_flags = normalize_blocked_flags(blocked_flags);
    if (!resolve_heatmap_request(location, radius, blocked_flags, &target, &radius_cells))
        return 0;

    cached = find_cached_heatmap(target, radius_cells, blocked_flags);
    if (cached >= 0) {
        PERF_INC(cache_hits);
        return heatmap_cache[cached].generation;
    }

    if (heatmap_job.active && heatmap_job.target.x == target.x &&
        heatmap_job.target.y == target.y && heatmap_job.radius_cells == radius_cells &&
        heatmap_job.blocked_flags == blocked_flags)
        return 0;

    if (heatmap_request_enqueue(target, radius_cells, blocked_flags, requester, goalentity))
        PERF_INC(cache_misses);
    if (!heatmap_job.active)
        (void)heatmap_job_start_next();
    return 0;
}

uint32_t CM_RequestHeatmapForMoverFlags(edict_t *requester, edict_t *goalentity,
                                        float radius, uint8_t blocked_flags) {
    return goalentity ? request_heatmap(requester, goalentity, &goalentity->s.origin2, radius, blocked_flags) : 0;
}

/* A field rooted at a bare point, for a mover's private route end that no entity marks (the closest reachable
 * point of an unreachable Move); it shares the cache and the FIFO with entity goals. */
uint32_t CM_RequestHeatmapForPointFlags(edict_t *requester, vec2_t const *point, float radius, uint8_t blocked_flags) {
    return request_heatmap(requester, NULL, point, radius, blocked_flags);
}

/* Where that field ends: at the point itself, or in the middle of the cell nearest to it that terrain and buildings leave
 * free for this mover. CM_ClosestPathablePointForRadiusFlags keeps clear of the units there too, for which it copies the
 * whole path map, and a field doesn't. */
bool CM_FlowEndForRadiusFlags(vec2_t const *point, float radius, uint8_t blocked_flags, vec2_t *out) {
    point2_t cell;
    int radius_cells;
    if (!resolve_heatmap_request(point, radius, normalize_blocked_flags(blocked_flags), &cell, &radius_cells)) return false;
    point2_t const own = LocationToPathMap(point);
    *out = cell.x == own.x && cell.y == own.y ? *point : path_cell_centre_xy(cell.x, cell.y);
    return true;
}

uint32_t CM_RequestHeatmapForRadiusFlags(edict_t *goalentity, float radius, uint8_t blocked_flags) {
    return CM_RequestHeatmapForMoverFlags(NULL, goalentity, radius, blocked_flags);
}

uint32_t CM_RequestHeatmapForRadius(edict_t *goalentity, float radius) {
    return CM_RequestHeatmapForRadiusFlags(goalentity, radius, CM_PATHING_UNWALKABLE);
}

void CM_ProcessPathJobs(uint32_t work_budget) {
    if (!heatmap_job.active || !work_budget || !pathmap.width || !pathmap.height)
        return;

    if (!heatmap_job.started)
        begin_heatmap_build(&heatmap_job, heatmap_job.target, heatmap_job.radius_cells, heatmap_job.blocked_flags);

    if (!step_heatmap_build(&heatmap_job, work_budget))
        return;

    commit_heatmap(heatmap_job.target, heatmap_job.radius_cells, heatmap_job.blocked_flags);
    heatmap_job_cancel();
    (void)heatmap_job_start_next();
}

void CM_GetPathJobStatus(cmPathJobStatus_t *status) {
    uint32_t const cap = pathmap.width * pathmap.height + 1;
    if (!status) return;
    memset(status, 0, sizeof(*status));
    status->active = heatmap_job.active;
    status->started = heatmap_job.started;
    status->target_cell_x = heatmap_job.target.x;
    status->target_cell_y = heatmap_job.target.y;
    status->radius_cells = heatmap_job.radius_cells;
    status->blocked_flags = heatmap_job.blocked_flags;
    status->work_done = heatmap_job.work_done;
    status->pending_jobs = heatmap_pending_count;
    if (heatmap_job.requester && heatmap_job.requester->inuse) {
        status->requester_number = heatmap_job.requester->s.number;
    }
    if (heatmap_job.goalentity && heatmap_job.goalentity->inuse) {
        status->goal_number = heatmap_job.goalentity->s.number;
    }
    if (heatmap_job.active && cap)
        status->pending_cells = heatmap_job.tail >= heatmap_job.head
            ? heatmap_job.tail - heatmap_job.head
            : cap - heatmap_job.head + heatmap_job.tail;
}

#if defined(TOOL_COMMON_NO_MPQ) || defined(BZ_TESTS)
/* Synthesize a pathmap from a raw byte array for unit tests.
 * Each byte is treated as a pathMapCell_t (bit 1 = nowalk, bit 2 = nofly,
 * bit 6 = nowater).
 * The world coordinate system is set up so cell (x,y) maps to
 * world position (x * cell_size, y * cell_size). */
void CM_SetupTestPathmap(uint32_t width, uint32_t height, uint8_t const *cells) {
    CM_SetupPathMap(width, height, cells);
}
#endif

/* WC3's mover-owned turn cache: retain the accelerated waypoint until reached or invalidated. */
bool CM_AccelerateRoute(routePath_t *path, pathAccelParams_t const *params, vec2_t *dir) {
    float const reached = CM_PathCellWorldSize();
    uint8_t const blocked_flags = params ? normalize_blocked_flags(params->blocked_flags) : CM_PATHING_UNWALKABLE;
    if (!path || !params || !dir) return false;
    if (path->valid && (Vector2_distance(&path->target, params->target) >= 1.0f ||
        fabsf(path->radius - params->radius) >= 0.01f ||
        Vector2_distance(params->from, &path->waypoint) <= reached ||
        !CM_LineIsPathableForRadiusFlags(params->from, &path->waypoint, params->radius, blocked_flags)))
        path->valid = false;
    if (!path->valid) {
        if (!CM_FindPathWaypoint(params, &path->waypoint)) return false;
        path->target = *params->target;
        path->radius = params->radius;
        path->valid = true;
    }
    *dir = Vector2_sub(&path->waypoint, params->from);
    return true;
}

/* Share WC3's bounded left/right deflection; each game supplies its movement collision policy. */
float CM_SlideRoute(routeSlide_t const *slide) {
    for (int ring = 1; ring <= slide->rings; ring++) {
        for (int sign = 1; sign >= -1; sign -= 2) {
            if (slide->side && sign != slide->side)
                continue;
            float angle = slide->angle + sign * ring * BZ_ROUTE_SLIDE_STEP;
            while (angle > (float)M_PI) angle -= 2.0f * (float)M_PI;
            while (angle < -(float)M_PI) angle += 2.0f * (float)M_PI;
            vec2_t cand = Vector2_mad(&slide->ent->s.origin2, slide->dist, &MAKE(vec2_t, cosf(angle), sinf(angle)));
            if (slide->valid(slide->ent, &cand)) return angle;
        }
    }
    return slide->angle; /* Boxed in; the caller's move-time check holds the unit in place. */
}
