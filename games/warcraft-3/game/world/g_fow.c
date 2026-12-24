#include "g_local.h"
#include "script/handle_ids.h"
#include "skills/s_skills.h"
#include "units/death_timing.h"
#include "common/game_options.h"

#define FOW_INVALID_CELL 0xffffffffu // sentinel; returned when a world point has no initialized FOW grid
#define FOW_PATHING_PIXEL_SIZE 32.0f // world units; size of one pathTex pixel
#define FOW_TREE_DILATION_CELLS 1 // FOW cells; extra reach of a blocker rim's look back past one footprint
#define FOW_TREE_REACH_TILES 64 // tiles; 8192 units, past any sight radius; bounds the tree walk's row buffers
#define FOW_BLOCKER_LIGHT_MARGIN_CELLS 1 // FOW cells; rim margin revealing front-facing blockers
#define FOW_REVEAL_CACHE_SLOTS 512 // entries; power-of-two open-addressed table for O(1) span lookup
#define FOW_REVEAL_CACHE_PROBE 8 // slots; bounded linear probe window before LRU eviction
#define FOW_REVEAL_CACHE_SPAN_BUDGET 131072 // spans; ~1 MB ceiling across cached visibility shapes
#define FOW_MAX_FAR_SIGHT_THINKERS 64 // thinkers; stack batch collected during the main edict scan
#define G_FOW_CELL_INDEX(x, y) ((y) * level.fow.width + (x))
#define G_FOW_SET_VISIBLE_CELL(grid, x, y) do { \
    uint32_t fow_index_ = G_FOW_CELL_INDEX((uint32_t)(x), (uint32_t)(y)); \
    if (!(grid)->visible[fow_index_]) { \
        (grid)->visible[fow_index_] = 1; \
        (grid)->visible_rows[(uint32_t)(y)] = 1; \
        if ((grid)->dirty_visible_rows) { \
            (grid)->dirty_visible_rows[(uint32_t)(y)] = 1; \
        } \
    } \
    if (!(grid)->explored[fow_index_]) { \
        (grid)->explored[fow_index_] = 1; \
        if ((grid)->dirty_explored_rows) { \
            (grid)->dirty_explored_rows[(uint32_t)(y)] = 1; \
        } \
    } \
} while (0)

static uint32_t g_fow_blocker_hash;
static uint32_t g_fow_blocker_count;
static bool g_fow_blockers_valid;
static bool g_fow_blockers_dirty = true;
static uint32_t g_fow_blocker_generation;
/* Contiguous inclusive horizontal span [x0, x1] on row y of a cached occluded reveal. */
typedef struct {
    uint16_t y, x0, x1;
} fowSpan_t;
/* Cached shadowcast + blocker-rim visibility shape keyed by (cell, radius, cliff level, blocker gen). */
typedef struct {
    uint32_t cx, cy, radius, blocker_generation;
    uint8_t viewer_level;
    uint32_t count;
    uint64_t last_used;
    fowSpan_t *spans;
} fowRevealCacheEntry_t;
static fowRevealCacheEntry_t g_fow_reveal_cache[FOW_REVEAL_CACHE_SLOTS];
static uint32_t g_fow_reveal_cache_span_count;
static uint64_t g_fow_reveal_cache_clock, g_fow_reveal_cache_hits, g_fow_reveal_cache_misses;
#define FOW_CAPTURE_STACK_BYTES 8192 // bytes; L1-resident padded uint8 scratch covering sight radii up to 43 cells
static fowSpan_t *g_fow_capture_spans;
static uint8_t *g_fow_capture_scratch;
static size_t g_fow_capture_scratch_cap;
static uint32_t g_fow_capture_span_cap;
static bool g_fow_reveal_cache_enabled = true;
/* Static terrain cliff level per FOW cell (from CM_GetCliffLevelAtPoint); skips cliff checks on flat maps. */
static uint8_t *g_fow_cliff_levels, *g_fow_row_max_cliff;
static bool g_fow_has_cliffs;
/* Optional counters aggregate fog workload into five-second windows. */
static bool g_fow_perf_enabled;
static uint32_t g_fow_perf_start, g_fow_perf_frames;
static uint64_t g_fow_perf_reveals, g_fow_perf_casts, g_fow_perf_cells;
static double g_fow_perf_update_ms, g_fow_perf_update_max_ms;
enum { FOW_PERF_SIGHT, FOW_PERF_FAERIE, FOW_PERF_TYPES = 256, FOW_PERF_TOP = 12 };
typedef struct {
    uint32_t code;
    uint8_t kind;
    uint32_t radius_max;
    uint64_t sources, radius_sum, casts, cells;
} fowPerfType_t;
static fowPerfType_t g_fow_perf_types[FOW_PERF_TYPES];
/* 1.29.2's radius fog modifiers of one and two whole tiles (#1401, tools/parity/probes/fog-modifier-radius.j), as
 * measured: rows from two tiles south of the centre tile to two north, bit 0 the tile two west, bit 4 two east. They
 * do not follow the circle larger modifiers write; two tiles light the 2x2 block of one tile plus four tips. */
static uint8_t const g_fow_small_modifier[2][5] = {
    { 0x00, 0x06, 0x06, 0x00, 0x00 },
    { 0x04, 0x06, 0x17, 0x00, 0x04 },
};
static uint32_t g_fow_perf_active_type = UINT32_MAX;
static uint8_t g_fow_perf_kind;
#ifdef BZ_TESTS
static bool g_fow_test_perf_enabled;
static double g_fow_test_perf_blockers_ms, g_fow_test_perf_clear_ms;
static double g_fow_test_perf_sources_ms, g_fow_test_perf_blocked_check_ms;
static double g_fow_test_perf_shadowcast_ms, g_fow_test_perf_blocker_rim_ms;
static double g_fow_test_perf_disk_ms;
static double g_fow_test_perf_other_reveals_ms, g_fow_test_perf_modifiers_ms;
static double g_fow_test_perf_cache_apply_ms;
static uint32_t g_fow_test_perf_frames;

void G_FowTestPerfBegin(void) {
    g_fow_test_perf_enabled = true;
    g_fow_test_perf_blockers_ms = g_fow_test_perf_clear_ms = 0.0;
    g_fow_test_perf_sources_ms = g_fow_test_perf_blocked_check_ms = 0.0;
    g_fow_test_perf_shadowcast_ms = g_fow_test_perf_blocker_rim_ms = 0.0;
    g_fow_test_perf_disk_ms = 0.0;
    g_fow_test_perf_cache_apply_ms = 0.0;
    g_fow_test_perf_other_reveals_ms = g_fow_test_perf_modifiers_ms = 0.0;
    g_fow_reveal_cache_hits = g_fow_reveal_cache_misses = 0;
    g_fow_test_perf_frames = 0;
}

void G_FowTestPerfEnd(void) {
    g_fow_test_perf_enabled = false;
    fprintf(stdout, "[BENCH DETAIL] FOW %u frames: blockers=%.3fms clear=%.3fms source_scan_inclusive=%.3fms blocked_check=%.3fms shadowcast=%.3fms cache_apply=%.3fms blocker_rim=%.3fms disk_reveals=%.3fms other_reveals=%.3fms modifiers=%.3fms cache_hits=%llu cache_misses=%llu\n",
            g_fow_test_perf_frames,
            g_fow_test_perf_blockers_ms, g_fow_test_perf_clear_ms,
            g_fow_test_perf_sources_ms, g_fow_test_perf_blocked_check_ms,
            g_fow_test_perf_shadowcast_ms, g_fow_test_perf_cache_apply_ms,
            g_fow_test_perf_blocker_rim_ms,
            g_fow_test_perf_disk_ms,
            g_fow_test_perf_other_reveals_ms, g_fow_test_perf_modifiers_ms,
            (unsigned long long)g_fow_reveal_cache_hits,
            (unsigned long long)g_fow_reveal_cache_misses);
}

void G_FowTestSetRevealCacheEnabled(bool enabled) {
    g_fow_reveal_cache_enabled = enabled;
}

void G_FowTestResetRevealCache(void) {
    FOR_LOOP(i, FOW_REVEAL_CACHE_SLOTS) {
        SAFE_DELETE(g_fow_reveal_cache[i].spans, gi.MemFree);
        memset(g_fow_reveal_cache + i, 0, sizeof(g_fow_reveal_cache[i]));
    }
    g_fow_reveal_cache_span_count = 0;
    g_fow_reveal_cache_clock = 0;
    g_fow_reveal_cache_hits = g_fow_reveal_cache_misses = 0;
}
#endif
/* One bit per blocker cell, grouped by row. Rebuilt together with blocked;
 * this is only a traversal accelerator, not authoritative fog state. */
static uint32_t *g_fow_blocker_words;
static uint32_t g_fow_blocker_word_stride;
/* #1189: one byte per terrain tile, set where a tree's origin lies. 1.29.2 shades trees per tile whatever their
 * footprint; G_FowCaptureTreeReach reads it. Rebuilt with blocked; trees never enter the fine cells. */
static uint8_t *g_fow_tree_tiles;
static uint32_t g_fow_tree_tiles_w, g_fow_tree_tiles_h, g_fow_num_trees;
#ifdef WC3_FOW_PACKED_MASK
static bool g_fow_fast;
#endif

static uint32_t G_FowCellCount(void) {
    return level.fow.width * level.fow.height;
}

static uint32_t G_FowCellIndex(uint32_t x, uint32_t y) {
    return G_FOW_CELL_INDEX(x, y);
}

static void G_FowRevealCacheReset(void) {
    FOR_LOOP(i, FOW_REVEAL_CACHE_SLOTS) {
        SAFE_DELETE(g_fow_reveal_cache[i].spans, gi.MemFree);
        memset(g_fow_reveal_cache + i, 0, sizeof(g_fow_reveal_cache[i]));
    }
    g_fow_reveal_cache_span_count = 0;
    g_fow_reveal_cache_clock = 0;
    g_fow_reveal_cache_hits = g_fow_reveal_cache_misses = 0;
    g_fow_reveal_cache_enabled = true;
    SAFE_DELETE(g_fow_capture_spans, gi.MemFree);
    SAFE_DELETE(g_fow_capture_scratch, gi.MemFree);
    g_fow_capture_span_cap = 0;
    g_fow_capture_scratch_cap = 0;
}

static uint32_t G_FowRevealCacheHash(uint32_t cx, uint32_t cy, uint32_t radius, uint8_t viewer_level) {
    uint32_t const h = cx * 73856093u ^ cy * 19349663u ^ radius * 83492791u ^ ((uint32_t)viewer_level * 2654435761u);
    return (h ^ (h >> 16)) & (FOW_REVEAL_CACHE_SLOTS - 1);
}

static fowRevealCacheEntry_t *G_FowRevealCacheFind(uint32_t cx, uint32_t cy, uint32_t radius, uint8_t viewer_level) {
    uint32_t const base = G_FowRevealCacheHash(cx, cy, radius, viewer_level);
    FOR_LOOP(probe, FOW_REVEAL_CACHE_PROBE) {
        fowRevealCacheEntry_t *const entry = g_fow_reveal_cache + ((base + probe) & (FOW_REVEAL_CACHE_SLOTS - 1));
        if (!entry->spans || entry->cx != cx || entry->cy != cy || entry->radius != radius ||
            entry->viewer_level != viewer_level || entry->blocker_generation != g_fow_blocker_generation)
            continue;
        entry->last_used = ++g_fow_reveal_cache_clock;
        if (g_fow_perf_enabled
#ifdef BZ_TESTS
            || g_fow_test_perf_enabled
#endif
            ) g_fow_reveal_cache_hits++;
        return entry;
    }
    if (g_fow_perf_enabled
#ifdef BZ_TESTS
        || g_fow_test_perf_enabled
#endif
        ) g_fow_reveal_cache_misses++;
    return NULL;
}

static void G_FowRevealCacheEvict(uint32_t slot) {
    fowRevealCacheEntry_t *const entry = g_fow_reveal_cache + slot;
    if (entry->spans) {
        g_fow_reveal_cache_span_count -= entry->count;
        gi.MemFree(entry->spans);
    }
    memset(entry, 0, sizeof(*entry));
}

static uint32_t G_FowRevealCacheLeastRecent(uint32_t exclude) {
    uint32_t oldest = UINT32_MAX;
    FOR_LOOP(i, FOW_REVEAL_CACHE_SLOTS) {
        if (i == exclude || !g_fow_reveal_cache[i].spans) continue;
        if (oldest == UINT32_MAX ||
            g_fow_reveal_cache[i].last_used < g_fow_reveal_cache[oldest].last_used)
            oldest = i;
    }
    return oldest;
}

static void G_FowRevealCacheStore(uint32_t cx, uint32_t cy, uint32_t radius, uint8_t viewer_level,
                                  fowSpan_t const *src, uint32_t count) {
    uint32_t const base = G_FowRevealCacheHash(cx, cy, radius, viewer_level);
    uint32_t slot = UINT32_MAX;
    fowSpan_t *spans;
    if (!count || count > FOW_REVEAL_CACHE_SPAN_BUDGET) return;
    FOR_LOOP(probe, FOW_REVEAL_CACHE_PROBE) {
        uint32_t const idx = (base + probe) & (FOW_REVEAL_CACHE_SLOTS - 1);
        fowRevealCacheEntry_t const *e = g_fow_reveal_cache + idx;
        if (!e->spans || e->blocker_generation != g_fow_blocker_generation) { slot = idx; break; }
        if (slot == UINT32_MAX || e->last_used < g_fow_reveal_cache[slot].last_used) slot = idx;
    }
    if (slot == UINT32_MAX) return;
    spans = gi.MemAlloc(count * sizeof(*spans));
    if (!spans) return;
    memcpy(spans, src, count * sizeof(*spans));
    G_FowRevealCacheEvict(slot);
    while (g_fow_reveal_cache_span_count + count > FOW_REVEAL_CACHE_SPAN_BUDGET) {
        uint32_t const oldest = G_FowRevealCacheLeastRecent(slot);
        if (oldest == UINT32_MAX) { gi.MemFree(spans); return; }
        G_FowRevealCacheEvict(oldest);
    }
    g_fow_reveal_cache[slot] = (fowRevealCacheEntry_t){
        .cx = cx, .cy = cy, .radius = radius, .blocker_generation = g_fow_blocker_generation,
        .viewer_level = viewer_level, .count = count, .last_used = ++g_fow_reveal_cache_clock, .spans = spans,
    };
    g_fow_reveal_cache_span_count += count;
}

/* Mark one inclusive horizontal span [x0, x1] visible and explored without per-cell division. */
static inline void G_FowMarkVisibleSpan(fowPlayerGrid_t *grid, uint32_t y, uint32_t x0, uint32_t x1) {
    uint32_t const off = y * level.fow.width + x0, len = x1 - x0 + 1;
    memset(grid->visible + off, 1, len);
    grid->visible_rows[y] = 1;
    if (grid->dirty_visible_rows) grid->dirty_visible_rows[y] = 1;
    if (!grid->dirty_explored_rows || grid->dirty_explored_rows[y]) {
        memset(grid->explored + off, 1, len);
    } else if (memchr(grid->explored + off, 0, len)) {
        memset(grid->explored + off, 1, len);
        grid->dirty_explored_rows[y] = 1;
    }
}

static void G_FowApplySpans(fowPlayerGrid_t *grid, fowSpan_t const *spans, uint32_t count) {
    FOR_LOOP(i, count) G_FowMarkVisibleSpan(grid, spans[i].y, spans[i].x0, spans[i].x1);
}

/* Shadowcast slopes depend only on integer distance and delta_x. Cache the
 * common Warcraft sight radii so each visible candidate avoids two divisions. */
static bool G_FowReady(void) {
    return level.fow.width > 0 && level.fow.height > 0;
}

/* Item Reveal Entire Map is a temporary, player-local sight source. Its
 * deadline lives in map state so save/load preserves the remaining duration. */
void G_FowRevealEntireMapTimed(uint32_t player, float duration) {
    uint32_t until;
    if (player >= MAX_PLAYERS || !(duration > 0.0f)) return;
    until = G_Time() + (uint32_t)(duration * 1000.0f);
    if (until > level.fow.omniscience_until[player])
        level.fow.omniscience_until[player] = until;
    if (G_FowReady())
        G_FowSetStateRect(&(fogWrite_t){ player, WC3_FOG_STATE_VISIBLE, false },
                          &level.fow.bounds);
}

bool G_FowPlayersShareVision(uint32_t viewer, uint32_t owner) {
    if (viewer >= MAX_PLAYERS || owner >= MAX_PLAYERS) {
        return false;
    }
    /* SetPlayerAlliance(source, other, shared vision) means source shares its
     * sight with other.  The viewer therefore reads the owner's outgoing
     * alliance bit. */
    return viewer == owner ||
           (level.alliances[owner][viewer] & (1 << ALLIANCE_SHARED_VISION)) ||
           (level.alliances[owner][viewer] & (1 << ALLIANCE_SHARED_VISION_FORCED)) ||
           G_ObserverSharesVision(viewer, owner);
}

bool G_UnitSharesVisionWith(edict_t const *unit, uint32_t viewer) {
    return unit && unit->vision && viewer < MAX_PLAYERS && (unit->vision->shared & (1u << viewer));
}

void G_SetUnitSharedVision(edict_t *unit, uint32_t viewer, bool share) {
    if (!unit || viewer >= MAX_PLAYERS) return;
    if (!share && !unit->vision) return;
    G_InitVisibility(unit);
    if (share) unit->vision->shared |= 1u << viewer;
    else unit->vision->shared &= ~(1u << viewer);
}

void G_AddUnitForcedVisibility(edict_t *unit, uint32_t viewer) {
    if (!unit || viewer >= MAX_PLAYERS) return;
    G_InitVisibility(unit);
    if (unit->vision->forced[viewer] != 0xffffu) unit->vision->forced[viewer]++;
}

void G_RemoveUnitForcedVisibility(edict_t *unit, uint32_t viewer) {
    if (unit && unit->vision && viewer < MAX_PLAYERS && unit->vision->forced[viewer])
        unit->vision->forced[viewer]--;
}

bool G_UnitIsForcedVisibleToPlayer(edict_t const *unit, uint32_t viewer) {
    if (!unit || !unit->vision || viewer >= MAX_PLAYERS) return false;
    FOR_LOOP(owner, MAX_PLAYERS)
        if (unit->vision->forced[owner] && G_FowPlayersShareVision(viewer, owner)) return true;
    return false;
}

/* Faerie Fire temporarily shares the marked unit's sight with its caster.
 * Bfae records the applying player in status.data (+1). Reading the live
 * buff avoids a separate visibility reference which could survive dispel,
 * expiry, replacement, save/load, or a change of caster ownership. */
#ifdef BZ_TESTS
static uint32_t g_fow_test_faerie_scans; /* calls of G_FowFaerieFireRevealsUnit, for t_snapshot_visibility.c */
uint32_t G_FowTestFaerieScans(void) { return g_fow_test_faerie_scans; }
void G_FowTestResetFaerieScans(void) { g_fow_test_faerie_scans = 0; }
#endif

bool G_FowFaerieFireRevealsUnit(uint32_t viewer, edict_t const *unit) {
    uint32_t occupied;
#ifdef BZ_TESTS
    g_fow_test_faerie_scans++;
#endif
    if (!unit || !unit->unit_state || M_IsDead(unit) || viewer >= MAX_PLAYERS) return false;
    occupied = unit_status_occupied_mask(unit->unit_state);
    while (occupied) {
        uint32_t const i = (uint32_t)__builtin_ctz(occupied);
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        occupied &= occupied - 1;
        if (status->level && (status->code == MAKEFOURCC('B','f','a','e') ||
                              status->code == MAKEFOURCC('B','s','h','s')) &&
            (!status->timestamp || status->timestamp > G_Time()) &&
            status->data > 0 && status->data <= MAX_PLAYERS &&
            G_FowPlayersShareVision(viewer, status->data - 1)) return true;
    }
    return false;
}

uint32_t G_FowWorldToCellX(float x) {
    if (!G_FowReady()) {
        return FOW_INVALID_CELL;
    }
    int cell = (int)floorf((x - level.fow.bounds.min.x) / (float)FOW_CELL_SIZE);
    if (cell < 0) {
        return 0;
    }
    if ((uint32_t)cell >= level.fow.width) {
        return level.fow.width - 1;
    }
    return (uint32_t)cell;
}

uint32_t G_FowWorldToCellY(float y) {
    if (!G_FowReady()) {
        return FOW_INVALID_CELL;
    }
    int cell = (int)floorf((y - level.fow.bounds.min.y) / (float)FOW_CELL_SIZE);
    if (cell < 0) {
        return 0;
    }
    if ((uint32_t)cell >= level.fow.height) {
        return level.fow.height - 1;
    }
    return (uint32_t)cell;
}

static bool G_FowStateValid(uint32_t state) { return state && state <= WC3_FOG_STATE_VISIBLE && !(state & (state - 1)); }



/* Scripted fog states own both planes, so the three JASS states need no parallel cinematic map. */
static void G_FowSetCellState(fowPlayerGrid_t *grid, uint32_t index, uint32_t state) {
    uint32_t y, x;
    if (!grid || !grid->visible || !grid->explored || index >= G_FowCellCount()) return;
    y = index / level.fow.width;
    x = index - y * level.fow.width;
#ifdef WC3_FOW_PACKED_MASK
    if (g_fow_fast) {
        uint16_t *visible = grid->packed_visible + (x >> 4) + y * grid->packed_stride;
        uint16_t *explored = grid->packed_explored + (x >> 4) + y * grid->packed_stride;
        uint16_t bit = (uint16_t)(1u << (x & 15));
        /* Scripted fog writes must update the packed planes read in fast mode, not only the legacy byte planes. */
        if (state == WC3_FOG_STATE_VISIBLE) *visible |= bit, *explored |= bit;
        else if (state == WC3_FOG_STATE_FOGGED) *visible &= ~bit, *explored |= bit;
        else *visible &= ~bit, *explored &= ~bit;
    }
#endif
    if (state == WC3_FOG_STATE_VISIBLE) {
        G_FOW_SET_VISIBLE_CELL(grid, x, y);
        return;
    }
    if (grid->visible[index]) {
        grid->visible[index] = 0;
        if (grid->dirty_visible_rows) grid->dirty_visible_rows[y] = 1;
    }
    if (state == WC3_FOG_STATE_FOGGED) {
        if (!grid->explored[index]) {
            grid->explored[index] = 1;
            if (grid->dirty_explored_rows) grid->dirty_explored_rows[y] = 1;
        }
        return;
    }
    if (state == WC3_FOG_STATE_MASKED && grid->explored[index]) {
        grid->explored[index] = 0;
        if (grid->dirty_explored_rows) grid->dirty_explored_rows[y] = 1;
    }
}

static void G_FowSetBlocked(uint32_t x, uint32_t y) {
    uint32_t index;

    if (!level.fow.blocked || x >= level.fow.width || y >= level.fow.height) {
        return;
    }
    index = G_FowCellIndex(x, y);
    if (!level.fow.blocked[index]) {
        level.fow.blocked[index] = 1;
        level.fow.num_blocked++;
        if (g_fow_blocker_words) {
            g_fow_blocker_words[(size_t)y * g_fow_blocker_word_stride + (x >> 5)] |=
                1u << (x & 31);
        }
    }
}

static void G_FowClearVisible(fowPlayerGrid_t *grid) {
    if (!grid || !grid->visible || !grid->visible_rows) {
        return;
    }
    FOR_LOOP(y, level.fow.height) {
        if (!grid->visible_rows[y]) continue;
        /* Visibility writers mark occupied rows, so clearing no longer scans every cell of a mostly hidden map. */
        memset(grid->visible + y * level.fow.width, 0, level.fow.width);
#ifdef WC3_FOW_PACKED_MASK
        memset(grid->packed_visible + y * grid->packed_stride, 0, grid->packed_stride * sizeof(*grid->packed_visible));
#endif
        grid->visible_rows[y] = 0;
        if (grid->dirty_visible_rows) grid->dirty_visible_rows[y] = 1;
    }
}

static bool G_FowAnyBlockedInBox(int minx, int miny, int maxx, int maxy) {
    if (!level.fow.blocked || !level.fow.num_blocked) return false;
    minx = MAX(minx, 0);
    miny = MAX(miny, 0);
    maxx = MIN(maxx, (int)level.fow.width - 1);
    maxy = MIN(maxy, (int)level.fow.height - 1);
    if (minx > maxx || miny > maxy) return false;
    if (g_fow_blocker_words) {
        uint32_t const first = (uint32_t)minx >> 5, last = (uint32_t)maxx >> 5;
        uint32_t const lo_mask = 0xffffffffu << (minx & 31);
        uint32_t const hi_mask = 0xffffffffu >> (31 - (maxx & 31));
        for (int y = miny; y <= maxy; y++) {
            uint32_t const *words = g_fow_blocker_words + (size_t)y * g_fow_blocker_word_stride;
            if (first == last) {
                if (words[first] & lo_mask & hi_mask) return true;
                continue;
            }
            if ((words[first] & lo_mask) || (words[last] & hi_mask)) return true;
            for (uint32_t w = first + 1; w < last; w++)
                if (words[w]) return true;
        }
        return false;
    }
    for (int y = miny; y <= maxy; y++) {
        uint8_t const *row = level.fow.blocked + y * level.fow.width;
        for (int x = minx; x <= maxx; x++)
            if (row[x]) return true;
    }
    return false;
}

static bool G_FowTreeTileAt(int x, int y) {
    return x >= 0 && y >= 0 && x < (int)g_fow_tree_tiles_w && y < (int)g_fow_tree_tiles_h &&
           g_fow_tree_tiles[x + y * (int)g_fow_tree_tiles_w];
}

static bool G_FowAnyTreeInBox(int tx, int ty, int r) {
    if (!g_fow_num_trees) return false;
    for (int y = ty - r; y <= ty + r; y++)
        for (int x = tx - r; x <= tx + r; x++)
            if (G_FowTreeTileAt(x, y)) return true;
    return false;
}

static bool G_FowAnyHigherCliffInBox(int miny, int maxy, uint8_t viewer_level) {
    if (!g_fow_has_cliffs || !g_fow_row_max_cliff) return false;
    miny = MAX(miny, 0);
    maxy = MIN(maxy, (int)level.fow.height - 1);
    for (int y = miny; y <= maxy; y++)
        if (g_fow_row_max_cliff[y] > viewer_level) return true;
    return false;
}

static int G_FowRadiusCells(float radius) {
    return MAX(1, (int)ceilf(radius / (float)FOW_CELL_SIZE));
}

static uint32_t G_FowPerfTypeSlot(uint32_t code, uint8_t kind) {
    uint32_t empty = FOW_PERF_TYPES - 1;
    FOR_LOOP(i, FOW_PERF_TYPES - 1) {
        if (g_fow_perf_types[i].sources && g_fow_perf_types[i].code == code &&
            g_fow_perf_types[i].kind == kind) return i;
        if (!g_fow_perf_types[i].sources && empty == FOW_PERF_TYPES - 1) empty = i;
    }
    if (empty != FOW_PERF_TYPES - 1) {
        g_fow_perf_types[empty].code = code;
        g_fow_perf_types[empty].kind = kind;
        return empty;
    }
    return FOW_PERF_TYPES - 1; /* bounded overflow bucket */
}

#ifdef WC3_FOW_PACKED_MASK
/* Apply retail's packed horizontal spans; the byte plane is materialized once after all revealers. */
static void G_FowRevealPacked(fowPlayerGrid_t *grid, uint32_t cx, uint32_t cy, int radius_cells) {
    static uint16_t const bit[16] = {
        0x0001, 0x0002, 0x0004, 0x0008, 0x0010, 0x0020, 0x0040, 0x0080,
        0x0100, 0x0200, 0x0400, 0x0800, 0x1000, 0x2000, 0x4000, 0x8000,
    };
    int radius_sq = radius_cells * radius_cells;

    for (int dy = -radius_cells; dy <= radius_cells; dy++) {
        int y = (int)cy + dy;
        int max_dx;
        int min_x;
        int max_x;

        if (y < 0 || y >= (int)level.fow.height) continue;
        max_dx = (int)sqrtf((float)(radius_sq - dy * dy));
        min_x = MAX(0, (int)cx - max_dx);
        max_x = MIN((int)level.fow.width - 1, (int)cx + max_dx);
        for (int x = min_x; x <= max_x;) {
            int word = x >> 4;
            int first = x & 15;
            int last = MIN(15, max_x - (word << 4));
            uint16_t mask = 0;

            for (int bit_index = first; bit_index <= last; bit_index++) mask |= bit[bit_index];
            grid->packed_visible[word + y * grid->packed_stride] |= mask;
            grid->packed_explored[word + y * grid->packed_stride] |= mask;
            grid->visible_rows[y] = 1;
            if (grid->dirty_visible_rows) grid->dirty_visible_rows[y] = 1;
            grid->dirty_explored_rows[y] = 1;
            x = (word + 1) << 4;
        }
    }
}

static void G_FowRevealPackedBox(fowPlayerGrid_t *grid, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    FOR_LOOP(y, y1 - y0 + 1) {
        uint32_t const row = y + y0;
        uint32_t x = x0;
        while (x <= x1) {
            uint32_t const word = x >> 4;
            uint32_t const first = x & 15;
            uint32_t const last = MIN(15, x1 - (word << 4));
            uint16_t mask = 0;
            for (uint32_t bit_index = first; bit_index <= last; bit_index++) mask |= (uint16_t)(1u << bit_index);
            grid->packed_visible[word + row * grid->packed_stride] |= mask;
            grid->packed_explored[word + row * grid->packed_stride] |= mask;
            grid->visible_rows[row] = 1;
            if (grid->dirty_visible_rows) grid->dirty_visible_rows[row] = 1;
            grid->dirty_explored_rows[row] = 1;
            x = (word + 1) << 4;
        }
    }
}

static bool G_FowPackedAt(uint16_t const *plane, fowPlayerGrid_t const *grid, uint32_t x, uint32_t y) {
    return plane[(x >> 4) + y * grid->packed_stride] & (1u << (x & 15));
}
#endif

typedef struct {
    uint8_t *buf;
    int min_x, max_x, min_y, max_y, stride;
    uint32_t span_count;
} fowScratch_t;

typedef struct {
    int cx, cy, radius, xx, xy, yx, yy;
    uint8_t viewer_level;
    fowScratch_t const *scratch;
} fowCast_t;

/* Shadowcast into an L1-resident padded uint8 scratch buffer so blocker rim and span compression
 * run once per unique source without map-wide stride misses. Higher cliff levels block ground
 * vision and stay unrevealed (retail 1.29.2), while same/lower blockers stay visible themselves. */
static void G_FowCastLightCapture(fowCast_t const *c, int row, float start, float end) {
    int const radius_sq = c->radius * c->radius;
    fowScratch_t const *const sc = c->scratch;

    if (g_fow_perf_enabled) {
        g_fow_perf_casts++;
        if (g_fow_perf_active_type < FOW_PERF_TYPES) g_fow_perf_types[g_fow_perf_active_type].casts++;
    }
    if (start < end) return;

    for (int distance = row; distance <= c->radius; distance++) {
        bool blocked = false;
        float next_start = start;
        int const delta_y = -distance;
        int const row_x = c->cx + delta_y * c->xy;
        int const row_y = c->cy + delta_y * c->yy;

        for (int delta_x = -distance; delta_x <= 0; delta_x++) {
            float const right_slope = ((float)delta_x + 0.5f) / ((float)delta_y - 0.5f);
            float left_slope;
            int x, y;
            bool in_bounds, higher_cliff, cell_blocked;
            uint32_t idx;

            if (start < right_slope) continue;
            left_slope = ((float)delta_x - 0.5f) / ((float)delta_y + 0.5f);
            if (end > left_slope) break;

            x = row_x + delta_x * c->xx;
            y = row_y + delta_x * c->yx;
            if (g_fow_perf_enabled) {
                g_fow_perf_cells++;
                if (g_fow_perf_active_type < FOW_PERF_TYPES) g_fow_perf_types[g_fow_perf_active_type].cells++;
            }
            in_bounds = x >= 0 && y >= 0 && x < (int)level.fow.width && y < (int)level.fow.height;
            idx = in_bounds ? G_FOW_CELL_INDEX((uint32_t)x, (uint32_t)y) : 0;
            /* TODO: #1614: whether 1.29.2 shades higher cliffs by the tree tile walk is unmeasured (Lost Temple has
             * no isolated raised tile to probe), so cliffs keep this per-cell shadowcast. */
            higher_cliff = in_bounds && g_fow_has_cliffs && g_fow_cliff_levels[idx] > c->viewer_level;
            cell_blocked = in_bounds && (higher_cliff || level.fow.blocked[idx] != 0);
            if (in_bounds && !higher_cliff && delta_x * delta_x + delta_y * delta_y <= radius_sq)
                sc->buf[(size_t)(y - sc->min_y + 1) * (size_t)sc->stride + (size_t)(x - sc->min_x + 1)] = 1;

            if (blocked) {
                if (cell_blocked) { next_start = right_slope; continue; }
                blocked = false;
                start = next_start;
            } else if (cell_blocked && distance < c->radius) {
                blocked = true;
                G_FowCastLightCapture(c, distance + 1, start, left_slope);
                next_start = right_slope;
            }
        }
        if (blocked) break;
    }
}

static void G_FowCaptureShadowcast(uint32_t cx, uint32_t cy, int radius_cells, uint8_t viewer_level,
                                   fowScratch_t const *sc) {
    static int const mult[8][4] = {
        { 1,  0,  0,  1 }, { 0,  1,  1,  0 }, { 0, -1,  1,  0 }, { -1, 0,  0,  1 },
        { -1, 0,  0, -1 }, { 0, -1, -1,  0 }, { 0,  1, -1,  0 }, { 1,  0,  0, -1 },
    };
    sc->buf[(size_t)((int)cy - sc->min_y + 1) * (size_t)sc->stride + (size_t)((int)cx - sc->min_x + 1)] = 1;
    FOR_LOOP(octant, 8) {
        fowCast_t const c = {
            (int)cx, (int)cy, radius_cells,
            mult[octant][0], mult[octant][1], mult[octant][2], mult[octant][3],
            viewer_level, sc,
        };
        G_FowCastLightCapture(&c, 1, 1.0f, 0.0f);
    }
}

/* Look back toward the viewer through at most one tree footprint, including its canopy
 * halo. Only direct sight (1) can light a rim (2), so neighboring trees cannot relay
 * light in scan order (#1142). Span extraction accepts either value. */
static void G_FowLightRimCell(uint8_t *cell, int stride, int dx, int dy) {
    int const width = TILE_SIZE / FOW_CELL_SIZE + 2 * FOW_TREE_DILATION_CELLS;
    int const distance = MAX(abs(dx), abs(dy));
    int const step = abs(dx) >= abs(dy) ? (dx > 0 ? -1 : 1) : (dy > 0 ? -stride : stride);
    for (int i = 1; i < width && i <= distance; i++) {
        if (cell[i * step] == 1) {
            *cell = 2;
            return;
        }
    }
}

/* Reveal front-facing blockers on same/lower cliff levels into the padded scratch buffer so cached
 * spans include the rim and cache hits pay zero blocker-rim cost. */
static void G_FowCaptureBlockerRim(uint32_t cx, uint32_t cy, int radius_cells, uint8_t viewer_level,
                                   fowScratch_t const *sc) {
    int const max_r = radius_cells + FOW_BLOCKER_LIGHT_MARGIN_CELLS;
    int const max_r_sq = max_r * max_r;
    int const stride = sc->stride;
    if (!level.fow.num_blocked) return;

    for (int y = sc->min_y; y <= sc->max_y; y++) {
        int const dy = y - (int)cy;
        uint32_t const row = (uint32_t)y * level.fow.width;
        uint8_t *const lrow = sc->buf + (size_t)(y - sc->min_y + 1) * (size_t)stride + 1;
        if (g_fow_blocker_words) {
            uint32_t const first_w = (uint32_t)sc->min_x >> 5, last_w = (uint32_t)sc->max_x >> 5;
            uint32_t const *words = g_fow_blocker_words + (size_t)y * g_fow_blocker_word_stride;
            for (uint32_t word = first_w; word <= last_w; word++) {
                uint32_t bits = words[word];
                if (word == first_w) bits &= 0xffffffffu << (sc->min_x & 31);
                if (word == last_w) bits &= 0xffffffffu >> (31 - (sc->max_x & 31));
                while (bits) {
                    int const x = (int)(word * 32 + (uint32_t)__builtin_ctz(bits));
                    int const lx = x - sc->min_x;
                    int const dx = x - (int)cx;
                    bits &= bits - 1;
                    if (dx * dx + dy * dy > max_r_sq || lrow[lx]) continue;
                    if (g_fow_has_cliffs && g_fow_cliff_levels[row + (uint32_t)x] > viewer_level) continue;
                    G_FowLightRimCell(lrow + lx, stride, dx, dy);
                }
            }
        } else {
            for (int x = sc->min_x; x <= sc->max_x; x++) {
                int const lx = x - sc->min_x;
                int const dx = x - (int)cx;
                uint32_t const idx = row + (uint32_t)x;
                if (!level.fow.blocked[idx] || dx * dx + dy * dy > max_r_sq || lrow[lx]) continue;
                if (g_fow_has_cliffs && g_fow_cliff_levels[idx] > viewer_level) continue;
                G_FowLightRimCell(lrow + lx, stride, dx, dy);
            }
        }
    }
}

static void G_FowDarkenTile(fowScratch_t const *sc, int tx, int ty) {
    int const n = FOW_CELLS_PER_TILE_SIDE;
    for (int y = MAX(ty * n, sc->min_y); y <= MIN(ty * n + n - 1, sc->max_y); y++)
        for (int x = MAX(tx * n, sc->min_x); x <= MIN(tx * n + n - 1, sc->max_x); x++)
            sc->buf[(size_t)(y - sc->min_y + 1) * (size_t)sc->stride + (size_t)(x - sc->min_x + 1)] = 0;
}

/* #1189: 1.29.2 shades trees per tile, not by line of sight. Walk each quadrant outward from the viewer's tile: an
 * axis tile takes sight from its inner neighbour, a diagonal tile from its inner diagonal one, and any other tile
 * needs both its inner neighbour along the longer axis and its inner diagonal one. Sight goes on through a tile only
 * when no tree stands in it; the tree's own tile is lit. One tree diagonal to the viewer so darkens its whole
 * quadrant beyond. Fitted point for point to grove-pair.j, grove-grid.j and sight-range.j on Lost Temple; the old
 * cone behind the tree's dilated footprint lit 8 to 24 points behind a tree half a tile off a tile corner. */
static void G_FowCaptureTreeReach(int tx, int ty, int tiles, fowScratch_t const *sc) {
    static uint8_t pass[2][FOW_TREE_REACH_TILES + 1];
    int const r = MIN(tiles, FOW_TREE_REACH_TILES);
    if (tiles > FOW_TREE_REACH_TILES)
        fprintf(stderr, "WC3 fog: sight of %d tiles, trees shade only the nearest %d\n", tiles, FOW_TREE_REACH_TILES);
    FOR_LOOP(quad, 4) {
        int const sx = quad & 1 ? -1 : 1, sy = quad & 2 ? -1 : 1;
        for (int j = 0; j <= r; j++) {
            uint8_t *cur = pass[j & 1];
            uint8_t const *prev = pass[!(j & 1)];
            for (int i = 0; i <= r; i++) {
                int const x = tx + sx * i, y = ty + sy * j;
                bool lit = !j ? !i || cur[i - 1] : !i ? prev[0] : prev[i - 1] && (i > j ? cur[i - 1] : i < j ? prev[i] : 1);
                cur[i] = (!i && !j) || (lit && !G_FowTreeTileAt(x, y));
                if (!lit) G_FowDarkenTile(sc, x, y);
            }
        }
    }
}

/* Read each tile at its low edge just as the source was snapped. Emit both fine
 * rows so a cast cannot leave a half-tile slit beside a canopy (#1171). */
static void G_FowCaptureRow(fowScratch_t *sc, int y, int end_y, int x0, int x1) {
    int const step = FOW_CELLS_PER_TILE_SIDE;
    uint8_t const *row = sc->buf + (size_t)(y - sc->min_y + 1) * sc->stride + 1;
    int x = x0 - sc->min_x, end = x1 - sc->min_x;
    while (x <= end) {
        while (x <= end && !row[x]) x += step;
        if (x > end) break;
        int const start = sc->min_x + x;
        while (x <= end && row[x]) x += step;
        int const last = MIN(sc->min_x + x - 1, x1);
        for (int i = y; i < end_y && sc->span_count < g_fow_capture_span_cap; i++)
            g_fow_capture_spans[sc->span_count++] = (fowSpan_t){ i, start, last };
    }
}

#ifdef BZ_TESTS
/* The authored light margin is one cell. Its disk consists of the center
 * and four orthogonal neighbours (not the diagonals). The rim caller has
 * already established that the center is invisible. Keep accepting the
 * temporary value 2, which allows contiguous blocker rims to propagate. */
static bool G_FowHasVisibleRimNeighbor(fowPlayerGrid_t const *grid, uint32_t x, uint32_t y,
                                       uint32_t index) {
    return (x > 0 && grid->visible[index - 1]) ||
           (x + 1 < level.fow.width && grid->visible[index + 1]) ||
           (y > 0 && grid->visible[index - level.fow.width]) ||
           (y + 1 < level.fow.height && grid->visible[index + level.fow.width]);
}

/* Commit only marked blockers; the old second square walk revisited over 10K cells per Human02 update. */
static void G_FowCommitRimCells(fowPlayerGrid_t *grid, uint32_t count) {
    FOR_LOOP(i, count) {
        uint32_t const index = level.fow.rim_cells[i];
        uint32_t const y = index / level.fow.width;
        uint32_t const x = index - y * level.fow.width;

        grid->visible[index] = 0;
        G_FOW_SET_VISIBLE_CELL(grid, x, y);
    }
}

/* Unlike the shadowcasting pass, the blocker rim needs to examine only
 * blocked cells. Visit the set bits from lowest x to highest x in each row;
 * the temporary value 2 must still propagate to subsequent blockers in
 * precisely the same order as the original rectangular scan. */
static void G_FowRevealBlockerRimWithMode(fowPlayerGrid_t *grid, uint32_t cx,
                                         uint32_t cy, int radius_cells,
                                         bool use_blocker_words) {
    int const max_radius = radius_cells + FOW_BLOCKER_LIGHT_MARGIN_CELLS;
    int const max_radius_sq = max_radius * max_radius;
    int const min_x = MAX(0, (int)cx - max_radius);
    int const max_x = MIN((int)level.fow.width - 1, (int)cx + max_radius);
    int const min_y = MAX(0, (int)cy - max_radius);
    int const max_y = MIN((int)level.fow.height - 1, (int)cy + max_radius);
    uint32_t rim_count = 0;

    if (min_x > max_x || min_y > max_y) return;
    for (int y = min_y; y <= max_y; y++) {
        int const dy = y - (int)cy;
        uint32_t const row = (uint32_t)y * level.fow.width;
        if (use_blocker_words && g_fow_blocker_words) {
            uint32_t const first_word = (uint32_t)min_x >> 5;
            uint32_t const last_word = (uint32_t)max_x >> 5;
            uint32_t const *words = g_fow_blocker_words +
                                    (size_t)y * g_fow_blocker_word_stride;
            for (uint32_t word = first_word; word <= last_word; word++) {
                uint32_t bits = words[word];
                if (word == first_word) bits &= 0xffffffffu << (min_x & 31);
                if (word == last_word) bits &= 0xffffffffu >> (31 - (max_x & 31));
                while (bits) {
                    /* ctz is only called for a nonzero word. */
                    int const x = (int)(word * 32 + (uint32_t)__builtin_ctz(bits));
                    uint32_t const index = row + (uint32_t)x;
                    int const dx = x - (int)cx;
                    if (dx * dx + dy * dy <= max_radius_sq &&
                        !grid->visible[index] &&
                        G_FowHasVisibleRimNeighbor(grid, (uint32_t)x, (uint32_t)y, index)) {
                        grid->visible[index] = 2;
                        level.fow.rim_cells[rim_count++] = index;
                    }
                    bits &= bits - 1;
                }
            }
        } else {
            /* Allocation-failure fallback, also used as the test oracle. */
            for (int x = min_x; x <= max_x; x++) {
                uint32_t const index = row + (uint32_t)x;
                int const dx = x - (int)cx;
                if (!level.fow.blocked[index] || dx * dx + dy * dy > max_radius_sq)
                    continue;
                if (!grid->visible[index] &&
                    G_FowHasVisibleRimNeighbor(grid, (uint32_t)x, (uint32_t)y, index)) {
                    grid->visible[index] = 2;
                    level.fow.rim_cells[rim_count++] = index;
                }
            }
        }
    }
    G_FowCommitRimCells(grid, rim_count);
}

/* Tests author blocker patterns directly. Reindex them through the same bit
 * layout that the live blocker writer updates during a terrain rebuild. */
bool G_FowTestReindexBlockers(void) {
    if (!g_fow_blocker_words) return false;
    memset(g_fow_blocker_words, 0,
           (size_t)g_fow_blocker_word_stride * level.fow.height * sizeof(uint32_t));
    FOR_LOOP(y, level.fow.height) {
        FOR_LOOP(x, level.fow.width) {
            if (level.fow.blocked[G_FOW_CELL_INDEX(x, y)]) {
                g_fow_blocker_words[(size_t)y * g_fow_blocker_word_stride + (x >> 5)] |=
                    1u << (x & 31);
            }
        }
    }
    return true;
}

void G_FowTestRevealBlockerRim(fowPlayerGrid_t *grid, uint32_t cx, uint32_t cy,
                               int radius_cells, bool use_blocker_words) {
    G_FowRevealBlockerRimWithMode(grid, cx, cy, radius_cells, use_blocker_words);
}
#endif

static void G_FowSightFootprint(uint32_t viewers, int cx, int cy, int r, bool flying, fowScratch_t *mask);

/* Compute or fetch cached visibility spans once and apply them across all consuming viewers. */
static void G_FowRevealOccludedToViewers(uint32_t cx, uint32_t cy, int tiles,
                                         uint8_t viewer_level, bool any_blocked, uint32_t viewers) {
    /* Cast through the outside corners of the final tile. Only the ordinary tile
     * footprint is emitted, so an off-axis tree cannot change the radius (#1171). */
    int const radius_cells = (tiles + 1) * FOW_CELLS_PER_TILE_SIDE;
    fowRevealCacheEntry_t *entry = g_fow_reveal_cache_enabled
        ? G_FowRevealCacheFind(cx, cy, (uint32_t)radius_cells, viewer_level) : NULL;
    fowSpan_t const *spans;
    uint32_t span_count;

    if (entry) {
        spans = entry->spans;
        span_count = entry->count;
    } else {
        uint8_t stack_buf[FOW_CAPTURE_STACK_BYTES];
        int const max_r = radius_cells + (any_blocked ? FOW_BLOCKER_LIGHT_MARGIN_CELLS : 0);
        fowScratch_t sc = {
            .min_x = MAX(0, (int)cx - max_r),
            .max_x = MIN((int)level.fow.width - 1, (int)cx + max_r),
            .min_y = MAX(0, (int)cy - max_r),
            .max_y = MIN((int)level.fow.height - 1, (int)cy + max_r),
        };
        sc.stride = sc.max_x - sc.min_x + 3;
        size_t const need = (size_t)sc.stride * (size_t)(sc.max_y - sc.min_y + 3);
        if (need <= sizeof(stack_buf)) {
            sc.buf = stack_buf;
        } else {
            if (need > g_fow_capture_scratch_cap) {
                uint8_t *grown = gi.MemAlloc(need);
                if (!grown) {
                    fprintf(stderr, "WC3 fog: cannot allocate %zu bytes for shadows, using open sight\n", need);
                    G_FowSightFootprint(viewers, cx, cy, tiles, false, NULL);
                    return;
                }
                SAFE_DELETE(g_fow_capture_scratch, gi.MemFree);
                g_fow_capture_scratch = grown;
                g_fow_capture_scratch_cap = need;
            }
            sc.buf = g_fow_capture_scratch;
        }
        memset(sc.buf, 0, need);
#ifdef BZ_TESTS
        double const shadowcast_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
        G_FowCaptureShadowcast(cx, cy, radius_cells, viewer_level, &sc);
#ifdef BZ_TESTS
        if (g_fow_test_perf_enabled)
            g_fow_test_perf_shadowcast_ms += gi.MonotonicMilliseconds() - shadowcast_start;
        double const blocker_rim_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
        if (any_blocked) G_FowCaptureBlockerRim(cx, cy, radius_cells, viewer_level, &sc);
        if (g_fow_num_trees) G_FowCaptureTreeReach((int)cx / FOW_CELLS_PER_TILE_SIDE, (int)cy / FOW_CELLS_PER_TILE_SIDE, tiles + 1, &sc);
#ifdef BZ_TESTS
        if (g_fow_test_perf_enabled)
            g_fow_test_perf_blocker_rim_ms += gi.MonotonicMilliseconds() - blocker_rim_start;
#endif
        G_FowSightFootprint(viewers, cx, cy, tiles, false, &sc);
        span_count = sc.span_count;
        spans = g_fow_capture_spans;
        if (g_fow_reveal_cache_enabled)
            G_FowRevealCacheStore(cx, cy, (uint32_t)radius_cells, viewer_level, spans, span_count);
    }

#ifdef BZ_TESTS
    double const apply_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
    FOR_LOOP(viewer, MAX_PLAYERS) {
        if (!(viewers & (1u << viewer))) continue;
        G_FowApplySpans(&level.fow.players[viewer], spans, span_count);
    }
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled && entry)
        g_fow_test_perf_cache_apply_ms += gi.MonotonicMilliseconds() - apply_start;
#endif
}

static float G_FowEntitySightRadius(edict_t const *ent, bool is_night) {
    float day, night, bonus;

    if (!ent) {
        return 0.0f;
    }
    day = ent->runtime.sight_radius.day;
    night = ent->runtime.sight_radius.night;
    /* Ultravision (Reuv) removes the nighttime sight penalty for eligible
     * units, but does not improve structures or grant true sight. Read the
     * owner's completed tech each time: research, JASS grants/revocation,
     * ownership changes and loaded games then share the same fog path.
     * Upgrades Used on UnitBalance controls which units benefit, including
     * custom units, instead of applying it to every unit owned by an Elf. */
    if (night <= 0.0f) night = day;
    if (day <= 0.0f) day = night;
    /* Held sight items (AIsi) widen day and night sight alike; the resolver drops them with the item. */
    bonus = unit_status_modifier_total(ent, WC3_STATUS_MOD_SIGHT_RANGE_FLAT);
    day += bonus; night += bonus;
    /* rauv "Add Ultravision" (Glyph of Ultravision, Rguv) has no number: every unit listing a researched upgrade with
     * it sees as far at night as by day. It went unread before, and the Glyph completed and changed nothing. */
    if (is_night && day > night && ent->s.player < MAX_PLAYERS &&
        G_UnitHasUpgradeEffect(ent, ID_UPGRADE_EFFECT_ULTRAVISION)) return day;
    if (is_night && day > night && ent->s.player < MAX_PLAYERS &&
        !G_UnitIsBuilding(ent->class_id) &&
        !(ent->runtime.flags & UNIT_BALANCE_BUILDING) &&
        G_UnitUsesUpgrade(ent, MAKEFOURCC('R', 'e', 'u', 'v'))) {
        gameClient_t *owner = G_GetPlayerClientByNumber(ent->s.player);
        if (owner && G_GetPlayerTechResearchedLevel(owner, MAKEFOURCC('R', 'e', 'u', 'v')) > 0)
            return day;
    }
    return is_night ? night : day;
}

static bool G_FowEntityCanRevealToOwner(edict_t const *ent) {
    if (!ent || ent->s.player >= MAX_PLAYERS) return false;
    /* Gameplay-invisible units still provide sight to their owner. Only
     * non-invisibility RF_HIDDEN states suppress a unit's fog reveal. */
    return !(ent->s.renderfx & RF_HIDDEN) ||
           !S_UnitIsHiddenFromPlayer(ent, ent->s.player);
}

static bool G_FowEntityIsBlocker(edict_t const *ent) {
    return ent && ent->inuse && (ent->s.flags & EF_FOW_BLOCKER) && !(ent->s.renderfx & RF_HIDDEN) &&
           !M_IsDead((edict_t *)ent);
}

static uint32_t G_FowHashMix(uint32_t hash, uint32_t value) {
    hash ^= value;
    hash *= 16777619u;
    return hash;
}

static uint32_t G_FowHashFloat(uint32_t hash, float value) {
    uint32_t bits;

    memcpy(&bits, &value, sizeof(bits));
    return G_FowHashMix(hash, bits);
}

static uint32_t G_FowHashPointer(uint32_t hash, void const *ptr) {
    uintptr_t value = (uintptr_t)ptr;

    hash = G_FowHashMix(hash, (uint32_t)value);
    return G_FowHashMix(hash, (uint32_t)(value >> 16 >> 16));
}

/* Blocker owners call this after a lifecycle change so steady updates avoid hashing every edict. */
void G_FowMarkBlockersDirty(void) { g_fow_blockers_dirty = true; }

static bool G_FowBlockersChanged(void) {
    uint32_t hash = 2166136261u;
    uint32_t count = 0;

    if (!g_fow_blockers_dirty) return false;
    g_fow_blockers_dirty = false;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = &g_edicts[i];

        if (!G_FowEntityIsBlocker(ent)) {
            continue;
        }

        count++;
        hash = G_FowHashMix(hash, i);
        hash = G_FowHashMix(hash, ent->s.flags);
        hash = G_FowHashMix(hash, ent->s.renderfx);
        hash = G_FowHashFloat(hash, ent->s.origin.x);
        hash = G_FowHashFloat(hash, ent->s.origin.y);
        hash = G_FowHashFloat(hash, ent->s.radius);
        hash = G_FowHashFloat(hash, ent->s.scale);
        hash = G_FowHashFloat(hash, ent->collision);
        hash = G_FowHashFloat(hash, ent->health.value);
        hash = G_FowHashMix(hash, ent->class_id);
        hash = G_FowHashMix(hash, ent->targtype);
        hash = G_FowHashPointer(hash, ent->pathtex);
        if (ent->pathtex) {
            hash = G_FowHashMix(hash, ent->pathtex->width);
            hash = G_FowHashMix(hash, ent->pathtex->height);
        }
    }

    if (g_fow_blockers_valid &&
        g_fow_blocker_hash == hash &&
        g_fow_blocker_count == count)
    {
        return false;
    }

    g_fow_blocker_hash = hash;
    g_fow_blocker_count = count;
    g_fow_blockers_valid = true;
    return true;
}

/* #1189, #1614: 1.29.2 shades sight behind trees and every occluder destructable (rocks, columns, gates, measured
 * with occluder-pair.j) by the tile walk of G_FowCaptureTreeReach, blocking the one tile holding the origin. Was: an
 * occluder destructable blocked its pathing footprint dilated by a canopy halo, shading 24-52 points too many or too
 * few behind one rock. TODO: #1614: units with an occluder height keep the footprint shadowcast; retail is unmeasured. */
static bool G_FowBlocksByTile(edict_t const *ent) {
    return ent->targtype == TARG_TREE || (!(ent->svflags & SVF_MONSTER) && G_IsDestructable(ent) &&
                                          G_GetDestructable(ent)->occluder_height > 0.0f);
}

static bool G_FowMarkBlockerPathTex(edict_t const *ent) {
    pathTex_t const *pathtex = ent->pathtex;
    float scale;
    bool marked = false;

    if (!pathtex || !pathtex->width || !pathtex->height) {
        return false;
    }

    scale = MAX(ent->s.scale, 0.01f);
    FOR_LOOP(py, pathtex->height) {
        FOR_LOOP(px, pathtex->width) {
            color32_t const *pixel = &pathtex->map[px + py * pathtex->width];
            float x;
            float y;
            uint32_t cx;
            uint32_t cy;

            if (!pixel->b) {
                continue;
            }

            x = ent->s.origin.x +
                ((float)px + 0.5f - (float)pathtex->width * 0.5f) *
                FOW_PATHING_PIXEL_SIZE * scale;
            y = ent->s.origin.y +
                ((float)py + 0.5f - (float)pathtex->height * 0.5f) *
                FOW_PATHING_PIXEL_SIZE * scale;
            cx = G_FowWorldToCellX(x);
            cy = G_FowWorldToCellY(y);
            if (cx == FOW_INVALID_CELL || cy == FOW_INVALID_CELL) {
                continue;
            }
            G_FowSetBlocked(cx, cy);
            marked = true;
        }
    }
    return marked;
}

static void G_FowMarkBlocker(edict_t const *ent) {
    uint32_t cx;
    uint32_t cy;
    float radius;
    int radius_cells;

    if (!G_FowEntityIsBlocker(ent)) {
        return;
    }
    /* A tree or an occluder destructable blocks the one tile holding its origin, not its pathing footprint. */
    if (G_FowBlocksByTile(ent)) {
        cx = G_FowWorldToCellX(ent->s.origin.x);
        cy = G_FowWorldToCellY(ent->s.origin.y);
        if (cx != FOW_INVALID_CELL && cy != FOW_INVALID_CELL && g_fow_tree_tiles) {
            uint8_t *tile = &g_fow_tree_tiles[cx / FOW_CELLS_PER_TILE_SIDE + cy / FOW_CELLS_PER_TILE_SIDE * g_fow_tree_tiles_w];
            g_fow_num_trees += !*tile;
            *tile = 1;
        }
        return;
    }

    if (G_FowMarkBlockerPathTex(ent)) {
        return;
    }

    cx = G_FowWorldToCellX(ent->s.origin.x);
    cy = G_FowWorldToCellY(ent->s.origin.y);
    if (cx == FOW_INVALID_CELL || cy == FOW_INVALID_CELL) {
        return;
    }

    radius = MAX(ent->s.radius, ent->collision);
    radius_cells = (int)floorf(radius / (float)FOW_CELL_SIZE);
    /* A point blocker with no authored footprint still occupies its sight tile.
     * Otherwise it can fall between two sampled rows and cast no shadow. */
    if (radius_cells <= 0) {
        cx -= cx % FOW_CELLS_PER_TILE_SIDE;
        cy -= cy % FOW_CELLS_PER_TILE_SIDE;
        FOR_LOOP(y, FOW_CELLS_PER_TILE_SIDE)
            FOR_LOOP(x, FOW_CELLS_PER_TILE_SIDE)
                G_FowSetBlocked(cx + x, cy + y);
        return;
    }
    for (int dy = -radius_cells; dy <= radius_cells; dy++) {
        int y = (int)cy + dy;
        if (y < 0 || y >= (int)level.fow.height) {
            continue;
        }
        for (int dx = -radius_cells; dx <= radius_cells; dx++) {
            int x = (int)cx + dx;
            if (x < 0 || x >= (int)level.fow.width) {
                continue;
            }
            if (dx * dx + dy * dy <= radius_cells * radius_cells) {
                G_FowSetBlocked((uint32_t)x, (uint32_t)y);
            }
        }
    }
}

static void G_FowRebuildBlockers(void) {
    if (!level.fow.blocked) {
        return;
    }
    memset(level.fow.blocked, 0, G_FowCellCount());
    if (g_fow_blocker_words) {
        memset(g_fow_blocker_words, 0,
               (size_t)g_fow_blocker_word_stride * level.fow.height * sizeof(uint32_t));
    }
    level.fow.num_blocked = 0;
    if (g_fow_tree_tiles) memset(g_fow_tree_tiles, 0, (size_t)g_fow_tree_tiles_w * g_fow_tree_tiles_h);
    g_fow_num_trees = 0;
    FOR_LOOP(i, globals.num_edicts) {
        G_FowMarkBlocker(&g_edicts[i]);
    }
}

static void G_FowSightRow(uint32_t viewers, int x, int y, int left, int right, fowScratch_t *mask) {
    int const scale = FOW_CELLS_PER_TILE_SIDE;
    int const first = MAX(0, y * scale);
    int const end = MIN((int)level.fow.height, (y + 1) * scale);
    int const x0 = MAX(0, (x - left) * scale);
    int const x1 = MIN((int)level.fow.width, (x + right + 1) * scale) - 1;
    if (mask) {
        if (first < end) G_FowCaptureRow(mask, first, end, x0, x1);
        return;
    }
    while (viewers) {
        fowPlayerGrid_t *grid = &level.fow.players[__builtin_ctz(viewers)];
        viewers &= viewers - 1;
        for (int row = first; row < end; row++)
            G_FowMarkVisibleSpan(grid, row, x0, x1);
    }
}

/* The midpoint circle's half-width in tiles at row dy, stepping down from the previous row's width. */
static int G_FowCircleWidth(int width, int dy, int r) {
    while (width > 0 && width * width + dy * dy >= r * r + MAX(width, dy))
        width--;
    return width;
}

/* The open-ground footprint advances in whole terrain tiles (#1152, open-disk.j).
 * A midpoint circle includes (x,y) when the nearer half-step along the major axis
 * falls inside the radius. Ground sight omits the trailing tile of each octant
 * run. The northwest quadrant is the transpose of the northeast, not its mirror. */
static void G_FowSightFootprint(uint32_t viewers, int cx, int cy, int r, bool flying, fowScratch_t *mask) {
    int const scale = FOW_CELLS_PER_TILE_SIDE;
    int const x = cx / scale, y = cy / scale;
    int width = r;
    G_FowSightRow(viewers, x, y, r, r, mask);
    for (int dy = 1; dy <= r; dy++) {
        width = G_FowCircleWidth(width, dy, r);
        int east = width, west = width;
        if (!flying) {
            if (width > 0 && width < dy) east--;
            if (width > dy && width * width + (dy + 1) * (dy + 1) >= r * r + width) west--;
        }
        G_FowSightRow(viewers, x, y + dy, west, east, mask);
        G_FowSightRow(viewers, x, y - dy, east, west, mask);
    }
}

/* Reveal directly into viewer grids. Occluded sources shadowcast once across all viewers. */
static void G_FowRevealForViewers(edict_t const *ent, float radius, uint32_t viewers) {
    uint32_t perf_type = UINT32_MAX;
    uint32_t cx, cy;
    int radius_cells;
    bool unobstructed;

    if (!ent || !G_FowReady() || radius <= 0.0f) return;
    cx = G_FowWorldToCellX(ent->s.origin.x);
    cy = G_FowWorldToCellY(ent->s.origin.y);
    if (cx == FOW_INVALID_CELL || cy == FOW_INVALID_CELL) return;
    radius_cells = G_FowRadiusCells(radius);

    if (g_fow_perf_enabled) {
        fowPerfType_t *stats;
        perf_type = G_FowPerfTypeSlot(ent->class_id, g_fow_perf_kind);
        stats = &g_fow_perf_types[perf_type];
        g_fow_perf_reveals++;
        stats->sources++;
        stats->radius_sum += (uint32_t)radius_cells;
        stats->radius_max = MAX(stats->radius_max, (uint32_t)radius_cells);
        g_fow_perf_active_type = perf_type;
    }

#ifdef WC3_FOW_PACKED_MASK
    if (g_fow_fast) {
        FOR_LOOP(viewer, MAX_PLAYERS)
            if (viewers & (1u << viewer))
                G_FowRevealPacked(&level.fow.players[viewer], cx, cy, radius_cells);
        if (g_fow_perf_enabled) g_fow_perf_active_type = UINT32_MAX;
        return;
    }
#endif

    /* Flying units and Sentinel's perched owl ignore terrain blockers and higher cliffs (retail 1.29.2). */
    unobstructed = (ent->aiflags & AI_FLYING) != 0 ||
                   ent->summon_ability == MAKEFOURCC('A', 'e', 's', 'n');
    int const tiles = (int)roundf(radius / TILE_SIZE);
    if (!unobstructed) {
        cx -= cx % FOW_CELLS_PER_TILE_SIDE;
        cy -= cy % FOW_CELLS_PER_TILE_SIDE;
        radius_cells = (tiles + 1) * FOW_CELLS_PER_TILE_SIDE;
        uint8_t const viewer_level = g_fow_cliff_levels ? g_fow_cliff_levels[G_FOW_CELL_INDEX(cx, cy)] : 0;
#ifdef BZ_TESTS
        double const check_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
        bool const any_blocked = G_FowAnyBlockedInBox((int)cx - radius_cells, (int)cy - radius_cells,
                                                      (int)cx + radius_cells, (int)cy + radius_cells);
        bool const any_cliff = G_FowAnyHigherCliffInBox((int)cy - radius_cells, (int)cy + radius_cells,
                                                        viewer_level);
        bool const any_tree = G_FowAnyTreeInBox((int)cx / FOW_CELLS_PER_TILE_SIDE, (int)cy / FOW_CELLS_PER_TILE_SIDE, tiles + 1);
#ifdef BZ_TESTS
        if (g_fow_test_perf_enabled)
            g_fow_test_perf_blocked_check_ms += gi.MonotonicMilliseconds() - check_start;
#endif
        if ((any_blocked || any_cliff || any_tree) && g_fow_capture_spans) {
            G_FowRevealOccludedToViewers(cx, cy, tiles, viewer_level, any_blocked, viewers);
            if (g_fow_perf_enabled) g_fow_perf_active_type = UINT32_MAX;
            return;
        }
    }

#ifdef BZ_TESTS
    double const disk_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
    G_FowSightFootprint(viewers, cx, cy, tiles, unobstructed, NULL);
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled)
        g_fow_test_perf_disk_ms += gi.MonotonicMilliseconds() - disk_start;
#endif
    if (g_fow_perf_enabled) g_fow_perf_active_type = UINT32_MAX;
}

static void G_FowRefreshBlockers(void) {
    if (!G_FowBlockersChanged()) return;
    if (++g_fow_blocker_generation == 0) g_fow_blocker_generation = 1;
    G_FowRebuildBlockers();
}

static uint32_t G_FowTerrainViewers(void) {
    /* A computer or even an absent slot can receive sight (#1143, terrain-viewers.j).
     * The four neutral owners do not get ordinary terrain sight. */
    uint32_t viewers = (1u << MAP_WIDE_PLAYER_SLOTS) - 1u;
    FOR_LOOP(player, MAX_PLAYERS)
        if (level.fow.players[player].client_connected) viewers |= 1u << player;
    return viewers;
}

/* CreateUnit gives sight before returning to JASS. Do not advance the rest of the
 * fog grid here: movement and removal take effect on the next regular pass (#1136). */
void G_FowRevealCreatedUnit(edict_t *unit) {
    if (!G_FowReady() || !G_FowEntityCanRevealToOwner(unit) ||
        (unit->svflags & SVF_NOCLIENT) || M_IsDead(unit)) return;
    uint32_t viewers = G_FowTerrainViewers();
    FOR_LOOP(viewer, MAX_PLAYERS)
        if (!G_FowPlayersShareVision(viewer, unit->s.player)) viewers &= ~(1u << viewer);
    if (!viewers) return;
    G_FowRefreshBlockers();
    G_FowRevealForViewers(unit, G_FowEntitySightRadius(unit, G_IsNight()), viewers);
}

/* --- Fog modifiers ------------------------------------------------------- *
 * Direct state writes and started modifiers use the same three-state cell
 * contract. Modifiers are applied after unit sight so their state persists. */
#define MAX_FOG_MODIFIERS 2048 // handles; bounded active map-script fog modifiers (custom maps can allocate >256)

static fogModifier_t g_fog_modifier_pool[MAX_FOG_MODIFIERS];
static bool g_fog_modifier_used[MAX_FOG_MODIFIERS];
static fogModifier_t *g_fog_modifiers[MAX_FOG_MODIFIERS];
static uint32_t g_num_fog_modifiers;

/* JASS fog modifiers outlive any local or bj_lastCreatedFogModifier variable
 * that held them, until DestroyFogModifier or map shutdown frees them. */
fogModifier_t *G_FogModifierCreate(uint32_t player, uint32_t state, bool use_shared_vision) {
    FOR_LOOP(i, MAX_FOG_MODIFIERS) {
        if (!g_fog_modifier_used[i]) {
            fogModifier_t *mod = &g_fog_modifier_pool[i];
            g_fog_modifier_used[i] = true;
            *mod = (fogModifier_t){
                .player = player,
                .state = state,
                .use_shared_vision = use_shared_vision,
                .script_id = G_AllocJassObjectId(NULL),
            };
            return mod;
        }
    }
    fprintf(stderr, "G_FogModifierCreate: pool full (%u modifiers)\n", (unsigned)MAX_FOG_MODIFIERS);
    return NULL;
}

uint32_t *G_FogModifierScriptId(handle_t value) {
    uintptr_t const addr = (uintptr_t)value, base = (uintptr_t)g_fog_modifier_pool;
    if (addr < base || addr - base >= sizeof(g_fog_modifier_pool) || (addr - base) % sizeof(fogModifier_t))
        return NULL;
    return g_fog_modifier_used[(addr - base) / sizeof(fogModifier_t)] ? &((fogModifier_t *)value)->script_id : NULL;
}

void G_FogModifierDestroy(fogModifier_t *mod) {
    if (!mod) return;
    G_FogModifierStop(mod);
    if (mod >= g_fog_modifier_pool && mod < g_fog_modifier_pool + MAX_FOG_MODIFIERS) {
        size_t const idx = (size_t)(mod - g_fog_modifier_pool);
        memset(mod, 0, sizeof(*mod));
        g_fog_modifier_used[idx] = false;
    }
}

static void G_FowApplyModifierForPlayer(uint32_t player, fogModifier_t const *mod);

/* 1.29.2 writes once as soon as the shape is known, even before Start (#1096). Applying only on Start
 * lost exploration when DotA created and immediately destroyed a shared reveal. Only Start registers
 * a persistent sight source for later updates. */
void G_FowApplyModifierImmediately(fogModifier_t const *mod) {
    if (!mod || !G_FowReady() || !G_FowStateValid(mod->state) ||
        mod->player >= MAX_PLAYERS) {
        return;
    }
    FOR_LOOP(viewer, MAX_PLAYERS) {
        if (viewer != mod->player &&
            (!mod->use_shared_vision || !G_FowPlayersShareVision(viewer, mod->player))) {
            continue;
        }
        G_FowApplyModifierForPlayer(viewer, mod);
    }
}

void G_FogModifierStart(fogModifier_t *mod) {
    if (!mod) {
        return;
    }
    mod->started = true;
    FOR_LOOP(i, g_num_fog_modifiers) {
        if (g_fog_modifiers[i] == mod) {
            return;
        }
    }
    if (g_num_fog_modifiers < MAX_FOG_MODIFIERS) {
        g_fog_modifiers[g_num_fog_modifiers++] = mod;
        G_FowApplyModifierImmediately(mod);
    }
}

void G_FogModifierStop(fogModifier_t *mod) {
    if (!mod) {
        return;
    }
    mod->started = false;
    FOR_LOOP(i, g_num_fog_modifiers) {
        if (g_fog_modifiers[i] == mod) {
            g_fog_modifiers[i] = g_fog_modifiers[--g_num_fog_modifiers];
            return;
        }
    }
}

/* Rectangular writes use the same cell-state contract as circular reveals. */
static void G_FowSetBoxState(fowPlayerGrid_t *grid, box2_t const *box, uint32_t state) {
    uint32_t x0 = G_FowWorldToCellX(box->min.x);
    uint32_t y0 = G_FowWorldToCellY(box->min.y);
    uint32_t x1 = G_FowWorldToCellX(box->max.x);
    uint32_t y1 = G_FowWorldToCellY(box->max.y);

    if (x0 == FOW_INVALID_CELL || y0 == FOW_INVALID_CELL ||
        x1 == FOW_INVALID_CELL || y1 == FOW_INVALID_CELL) {
        return;
    }
#ifdef WC3_FOW_PACKED_MASK
    if (g_fow_fast && state == WC3_FOG_STATE_VISIBLE) {
        G_FowRevealPackedBox(grid, x0, y0, x1, y1);
        return;
    }
#endif
    bool const fast_vis = state == WC3_FOG_STATE_VISIBLE
#ifdef WC3_FOW_PACKED_MASK
        && !g_fow_fast
#endif
        ;
    for (uint32_t y = y0; y <= y1; y++) {
        if (fast_vis) {
            G_FowMarkVisibleSpan(grid, y, x0, x1);
            continue;
        }
        for (uint32_t x = x0; x <= x1; x++) G_FowSetCellState(grid, G_FowCellIndex(x, y), state);
    }
}

/* Immediate JASS writes persist in the target grid even when no client currently consumes it. */
void G_FowSetStateRect(fogWrite_t const *fog, box2_t const *box) {
    if (!fog || fog->player >= MAX_PLAYERS || !box ||
        !G_FowReady() || !G_FowStateValid(fog->state))
        return;
    FOR_LOOP(viewer, MAX_PLAYERS) {
        if (viewer != fog->player && (!fog->shared || !G_FowPlayersShareVision(viewer, fog->player)))
            continue;
        G_FowSetBoxState(&level.fow.players[viewer], box, fog->state);
    }
}

/* One radius write: the SetFogStateRadius natives, Far Sight, Flare and Crystal Ball. 1.29.2 lights the whole tiles a
 * radius modifier of the same area lights (tools/parity/probes/fog-state-radius.j, reveal-spells.j); this wrote a
 * disc of fine cells around the exact point, a tile wider than retail's on most sides. */
void G_FowSetStateRadius(fogWrite_t const *fog, vec2_t const *center, float radius) {
    if (fog && center)
        G_FowApplyModifierImmediately(&(fogModifier_t){ .player = fog->player, .state = fog->state, .center = *center, .radius = radius, .use_shared_vision = fog->shared });
}

/* A row of whole terrain tiles, tile indices x0..x1 at y (inclusive), clipped to the fog grid. */
static void G_FowSetTileRow(fowPlayerGrid_t *grid, box2_t const *tiles, uint32_t state) {
    box2_t const box = {
        .min = { MAX(tiles->min.x * TILE_SIZE, level.fow.bounds.min.x),
                 MAX(tiles->min.y * TILE_SIZE, level.fow.bounds.min.y) },
        .max = { MIN((tiles->max.x + 1) * TILE_SIZE, level.fow.bounds.max.x) - FOW_CELL_SIZE,
                 MIN((tiles->max.y + 1) * TILE_SIZE, level.fow.bounds.max.y) - FOW_CELL_SIZE },
    };
    if (box.min.x <= box.max.x && box.min.y <= box.max.y)
        G_FowSetBoxState(grid, &box, state);
}

/* 1.29.2 writes a radius modifier in whole terrain tiles around the tile holding its centre, the radius rounded
 * down to tiles (#1401, tools/parity/probes/fog-modifier-radius.j): nothing under one tile, the measured shapes of
 * g_fow_small_modifier for one and two, and from three on the flying sight circle without its northmost row. We
 * wrote a disc of fine cells around the exact centre, which reached other tiles at every radius. */
static void G_FowSetModifierTiles(fowPlayerGrid_t *grid, fogModifier_t const *mod) {
    int const r = (int)floorf(mod->radius / TILE_SIZE);
    float const x = floorf(mod->center.x / TILE_SIZE), y = floorf(mod->center.y / TILE_SIZE);
    if (r == 1 || r == 2) {
        for (int dy = -2; dy <= 2; dy++)
            for (int dx = -2; dx <= 2; dx++)
                if (g_fow_small_modifier[r - 1][dy + 2] >> (dx + 2) & 1)
                    G_FowSetTileRow(grid, &(box2_t){ { x + dx, y + dy }, { x + dx, y + dy } }, mod->state);
        return;
    }
    for (int dy = 0, width = r; dy <= r && r >= 3; dy++) {
        width = G_FowCircleWidth(width, dy, r);
        if (dy < r)
            G_FowSetTileRow(grid, &(box2_t){ { x - width, y + dy }, { x + width, y + dy } }, mod->state);
        if (dy)
            G_FowSetTileRow(grid, &(box2_t){ { x - width, y - dy }, { x + width, y - dy } }, mod->state);
    }
}

static void G_FowApplyModifierForPlayer(uint32_t player, fogModifier_t const *mod) {
    fowPlayerGrid_t *grid = &level.fow.players[player];
    if (mod->is_rect) {
        /* 1.29.2 snaps both edges down to terrain tiles, excluding the upper edge (#1115).
         * The grid writer includes its last cell. A sub-tile rectangle can cover no tiles. */
        box2_t const box = {
            .min = { floorf(mod->rect.min.x / TILE_SIZE) * TILE_SIZE,
                     floorf(mod->rect.min.y / TILE_SIZE) * TILE_SIZE },
            .max = { floorf(mod->rect.max.x / TILE_SIZE) * TILE_SIZE - FOW_CELL_SIZE,
                     floorf(mod->rect.max.y / TILE_SIZE) * TILE_SIZE - FOW_CELL_SIZE },
        };
        if (box.min.x <= box.max.x && box.min.y <= box.max.y)
            G_FowSetBoxState(grid, &box, mod->state);
    } else {
        G_FowSetModifierTiles(grid, mod);
    }
}

static void G_FowApplyModifiers(uint32_t viewers, bool after_units) {
    FOR_LOOP(i, g_num_fog_modifiers) {
        fogModifier_t const *mod = g_fog_modifiers[i];
        if (!mod || !mod->started || mod->after_units != after_units || !G_FowStateValid(mod->state) ||
            mod->player >= MAX_PLAYERS) continue;
        FOR_LOOP(viewer, MAX_PLAYERS)
            if ((viewers & (1u << viewer)) &&
                (viewer == mod->player || (mod->use_shared_vision && G_FowPlayersShareVision(viewer, mod->player))))
                G_FowApplyModifierForPlayer(viewer, mod);
    }
}

static void G_FowInitCliffs(void) {
    uint32_t const cells = G_FowCellCount();
    uint8_t min_level = UINT8_MAX, max_level = 0;

    g_fow_cliff_levels = gi.MemAlloc(cells);
    g_fow_row_max_cliff = gi.MemAlloc(level.fow.height);
    g_fow_has_cliffs = false;
    if (!g_fow_cliff_levels || !g_fow_row_max_cliff) {
        SAFE_DELETE(g_fow_cliff_levels, gi.MemFree);
        SAFE_DELETE(g_fow_row_max_cliff, gi.MemFree);
        return;
    }
    FOR_LOOP(y, level.fow.height) {
        float const sy = level.fow.bounds.min.y + ((float)y + 0.5f) * (float)FOW_CELL_SIZE;
        uint8_t row_max = 0;
        FOR_LOOP(x, level.fow.width) {
            float const sx = level.fow.bounds.min.x + ((float)x + 0.5f) * (float)FOW_CELL_SIZE;
            int32_t const raw = CM_GetCliffLevelAtPoint(sx, sy);
            uint8_t const lvl = (uint8_t)MIN(MAX(raw, 0), UINT8_MAX);
            g_fow_cliff_levels[G_FOW_CELL_INDEX(x, y)] = lvl;
            if (lvl > row_max) row_max = lvl;
            if (lvl < min_level) min_level = lvl;
            if (lvl > max_level) max_level = lvl;
        }
        g_fow_row_max_cliff[y] = row_max;
    }
    g_fow_has_cliffs = max_level > min_level;
}

void G_FowShutdown(void) {
    G_FowRevealCacheReset();
    FOR_LOOP(player, MAX_PLAYERS) {
        fowPlayerGrid_t *grid = &level.fow.players[player];
        SAFE_DELETE(grid->visible, gi.MemFree);
        SAFE_DELETE(grid->prev_visible, gi.MemFree);
        SAFE_DELETE(grid->explored, gi.MemFree);
        SAFE_DELETE(grid->visible_rows, gi.MemFree);
        SAFE_DELETE(grid->prev_visible_rows, gi.MemFree);
        SAFE_DELETE(grid->dirty_visible_rows, gi.MemFree);
        SAFE_DELETE(grid->dirty_explored_rows, gi.MemFree);
#ifdef WC3_FOW_PACKED_MASK
        SAFE_DELETE(grid->packed_visible, gi.MemFree);
        SAFE_DELETE(grid->packed_explored, gi.MemFree);
        grid->packed_stride = 0;
#endif
    }
    SAFE_DELETE(level.fow.blocked, gi.MemFree);
    SAFE_DELETE(level.fow.rim_cells, gi.MemFree);
    SAFE_DELETE(g_fow_blocker_words, gi.MemFree);
    SAFE_DELETE(g_fow_tree_tiles, gi.MemFree);
    g_fow_tree_tiles_w = g_fow_tree_tiles_h = g_fow_num_trees = 0;
    SAFE_DELETE(g_fow_cliff_levels, gi.MemFree);
    SAFE_DELETE(g_fow_row_max_cliff, gi.MemFree);
    g_fow_has_cliffs = false;
    g_fow_blocker_word_stride = 0;
    memset(&level.fow, 0, sizeof(level.fow));
    memset(g_fog_modifier_pool, 0, sizeof(g_fog_modifier_pool));
    memset(g_fog_modifier_used, 0, sizeof(g_fog_modifier_used));
    memset(g_fog_modifiers, 0, sizeof(g_fog_modifiers));
    g_num_fog_modifiers = 0;
    g_fow_blocker_hash = 0;
    g_fow_blocker_count = 0;
    g_fow_blockers_valid = false;
    g_fow_blockers_dirty = true;
}

void G_FowInit(void) {
    uint32_t cells;

    G_FowShutdown();
    g_fow_blockers_valid = false;
    g_fow_blockers_dirty = true;
    if (++g_fow_blocker_generation == 0) g_fow_blocker_generation = 1;
    level.fow.bounds = CM_GetWorldBounds();
    level.fow.width = (uint32_t)ceilf((level.fow.bounds.max.x - level.fow.bounds.min.x) / (float)FOW_CELL_SIZE);
    level.fow.height = (uint32_t)ceilf((level.fow.bounds.max.y - level.fow.bounds.min.y) / (float)FOW_CELL_SIZE);
    level.fow.width = MAX(level.fow.width, 1);
    level.fow.height = MAX(level.fow.height, 1);
    cells = G_FowCellCount();
    level.fow.blocked = gi.MemAlloc(cells);
    level.fow.rim_cells = gi.MemAlloc(cells * sizeof(*level.fow.rim_cells));
    ARRAY_COUNT(level.fow.rim_cells) = cells;
    g_fow_tree_tiles_w = (level.fow.width + FOW_CELLS_PER_TILE_SIDE - 1) / FOW_CELLS_PER_TILE_SIDE;
    g_fow_tree_tiles_h = (level.fow.height + FOW_CELLS_PER_TILE_SIDE - 1) / FOW_CELLS_PER_TILE_SIDE;
    g_fow_tree_tiles = gi.MemAlloc((size_t)g_fow_tree_tiles_w * g_fow_tree_tiles_h);
    if (!level.fow.blocked || !level.fow.rim_cells || !g_fow_tree_tiles) {
        fprintf(stderr, "G_FowInit: failed to allocate %u-cell blocker grid, rim list and tree tiles\n", cells);
        G_FowShutdown();
        return;
    }
    g_fow_capture_spans = gi.MemAlloc((size_t)cells * sizeof(*g_fow_capture_spans));
    g_fow_capture_span_cap = g_fow_capture_spans ? cells : 0;
    memset(level.fow.blocked, 0, cells);
    memset(g_fow_tree_tiles, 0, (size_t)g_fow_tree_tiles_w * g_fow_tree_tiles_h);
    g_fow_blocker_word_stride = (level.fow.width + 31) >> 5;
    g_fow_blocker_words = gi.MemAlloc((size_t)g_fow_blocker_word_stride *
                                      level.fow.height * sizeof(uint32_t));
    /* Optional accelerator: allocation failure retains the original scan. */
    if (g_fow_blocker_words) {
        memset(g_fow_blocker_words, 0,
               (size_t)g_fow_blocker_word_stride * level.fow.height * sizeof(uint32_t));
    }
    G_FowInitCliffs();

    FOR_LOOP(player, MAX_PLAYERS) {
        fowPlayerGrid_t *grid = &level.fow.players[player];
        grid->visible = gi.MemAlloc(cells);
        grid->prev_visible = gi.MemAlloc(cells);
        grid->explored = gi.MemAlloc(cells);
        grid->visible_rows = gi.MemAlloc(level.fow.height);
        grid->prev_visible_rows = gi.MemAlloc(level.fow.height);
#ifdef WC3_FOW_PACKED_MASK
        grid->packed_stride = (level.fow.width + 15) >> 4;
        grid->packed_visible = gi.MemAlloc(grid->packed_stride * level.fow.height * sizeof(*grid->packed_visible));
        grid->packed_explored = gi.MemAlloc(grid->packed_stride * level.fow.height * sizeof(*grid->packed_explored));
#endif
        grid->dirty_visible_rows = gi.MemAlloc(level.fow.height);
        grid->dirty_explored_rows = gi.MemAlloc(level.fow.height);
        if (!grid->visible || !grid->prev_visible || !grid->explored ||
            !grid->visible_rows || !grid->prev_visible_rows ||
#ifdef WC3_FOW_PACKED_MASK
            !grid->packed_visible ||
            !grid->packed_explored ||
#endif
            !grid->dirty_visible_rows || !grid->dirty_explored_rows) {
            G_FowShutdown();
            return;
        }
        memset(grid->visible, 0, cells);
        memset(grid->prev_visible, 0, cells);
        memset(grid->explored, 0, cells);
#ifdef WC3_FOW_PACKED_MASK
        memset(grid->packed_visible, 0, grid->packed_stride * level.fow.height * sizeof(*grid->packed_visible));
        memset(grid->packed_explored, 0, grid->packed_stride * level.fow.height * sizeof(*grid->packed_explored));
#endif
        memset(grid->visible_rows, 0, level.fow.height);
        memset(grid->prev_visible_rows, 0, level.fow.height);
        memset(grid->dirty_visible_rows, 1, level.fow.height);
        memset(grid->dirty_explored_rows, 1, level.fow.height);
    }
}

/* Only connected clients need network deltas. */
void G_FowConnectPlayer(uint32_t player) {
    if (player < MAX_PLAYERS)
        level.fow.players[player].client_connected = true;
}

static void G_FowPerfPrintTypes(void) {
    bool printed[FOW_PERF_TYPES] = { false };
    FOR_LOOP(rank, FOW_PERF_TOP) {
        uint32_t best = UINT32_MAX;
        FOR_LOOP(i, FOW_PERF_TYPES) {
            if (printed[i] || !g_fow_perf_types[i].sources) continue;
            if (best == UINT32_MAX || g_fow_perf_types[i].cells > g_fow_perf_types[best].cells)
                best = i;
        }
        if (best == UINT32_MAX || !g_fow_perf_types[best].cells) break;
        printed[best] = true;
        fowPerfType_t const *stats = &g_fow_perf_types[best];
        char type_name[5];
        FOR_LOOP(c, 4) {
            unsigned char ch = (unsigned char)(stats->code >> (c * 8));
            type_name[c] = ch >= 32 && ch <= 126 ? (char)ch : '.';
        }
        type_name[4] = '\0';
        fprintf(stderr, "[WC3 PERF FOW TYPE] code=%08x type=%.4s kind=%s sources=%llu radius_cells_avg=%.1f radius_cells_max=%u cast_calls=%llu candidate_cells=%llu\n",
                stats->code, type_name, best == FOW_PERF_TYPES - 1 ? "other" :
                    (stats->kind == FOW_PERF_FAERIE ? "faerie" : "sight"),
                (unsigned long long)stats->sources,
                stats->sources ? (double)stats->radius_sum / stats->sources : 0.0,
                stats->radius_max, (unsigned long long)stats->casts,
                (unsigned long long)stats->cells);
    }
    FOR_LOOP(i, FOW_PERF_TYPES) {
        g_fow_perf_types[i].sources = g_fow_perf_types[i].radius_sum = 0;
        g_fow_perf_types[i].radius_max = 0;
        g_fow_perf_types[i].casts = g_fow_perf_types[i].cells = 0;
    }
}

#define FOW_MAX_FAR_SIGHT_THINKERS 64 // stack slots; avoids a second full edict scan in common games

/* Compare rebuilt visible plane against previous frame so unchanged rows send no delta packets. */
static void G_FowDiffVisibleRows(fowPlayerGrid_t *grid) {
    uint32_t const w = level.fow.width;
    FOR_LOOP(y, level.fow.height) {
        if (grid->dirty_visible_rows[y]) continue;
        if (grid->visible_rows[y] != grid->prev_visible_rows[y]) {
            grid->dirty_visible_rows[y] = 1;
        } else if (grid->visible_rows[y] &&
                   memcmp(grid->visible + (size_t)y * w, grid->prev_visible + (size_t)y * w, w) != 0) {
            grid->dirty_visible_rows[y] = 1;
        }
    }
}

/* A live area reveal: Far Sight's thinker, or the Flare's or Crystal Ball's (human_ability_think, the only of its
 * thinkers with an area in collision). Each holds its player and area and is applied again after every fog update.
 * Only Far Sight's was, so the Flare and Crystal Ball wrote their area visible in their think and the fog update at
 * the end of the same frame fogged it again (tools/parity/probes/reveal-spells.j: visible in 1.29.2). */
static bool G_FowIsAreaReveal(edict_t const *ent) {
    return ent->inuse && (ent->think == far_sight_think || ent->think == human_ability_think) &&
           ent->s.player < MAX_PLAYERS && G_Time() < ent->spawn_time && ent->collision > 0.0f;
}

/* Scan all edicts once for unit sight, Faerie Fire vision sharing, and active area reveals. */
static bool G_FowScanSources(uint32_t viewers, uint32_t const owner_viewers[MAX_PLAYERS],
                             uint32_t const shared_viewers[MAX_PLAYERS], bool is_night,
                             edict_t const **far_sights, uint32_t *num_far_sights) {
    bool overflow = false;
    *num_far_sights = 0;

    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *ent = &g_edicts[i];
        if (!ent->inuse) continue;
        if (G_FowIsAreaReveal(ent)) {
            if (*num_far_sights < FOW_MAX_FAR_SIGHT_THINKERS) far_sights[(*num_far_sights)++] = ent;
            else overflow = true;
        }
        bool const candidate = !(ent->svflags & SVF_NOCLIENT) && (ent->s.player < MAX_PLAYERS || ent->unit_state);
        if (!candidate || (M_IsDead((edict_t *)ent) && !G_DyingUnitSees(ent))) continue;
        bool const owner_revealer = G_FowEntityCanRevealToOwner(ent);
        bool const faerie_candidate = ent->unit_state != NULL;
        float const radius = owner_revealer || faerie_candidate ? G_FowEntitySightRadius(ent, is_night) : 0.0f;
        if (radius <= 0.0f) continue;

        if (owner_revealer) {
            uint32_t unit_viewers = owner_viewers[ent->s.player] |
                                    (ent->vision ? ent->vision->shared & viewers : 0);
            if (ent->s.player == PLAYER_NEUTRAL_PASSIVE)
                unit_viewers |= G_ShopVisionViewers(ent, viewers & ~unit_viewers, shared_viewers);
            if (unit_viewers) {
                g_fow_perf_kind = FOW_PERF_SIGHT;
                G_FowRevealForViewers(ent, radius, unit_viewers);
            }
        }
        if (!faerie_candidate) continue;

        /* Faerie Fire temporarily lends the marked unit's ordinary sight to its caster without
         * altering ownership, alliance, or the target's own vision sharing. */
        uint32_t occupied = unit_status_occupied_mask(ent->unit_state);
        while (occupied) {
            uint32_t const status_index = (uint32_t)__builtin_ctz(occupied);
            occupied &= occupied - 1;
            heroabilitystatus_t const *status = ent->unit_state->statuses + status_index;
            uint32_t faerie_viewers = 0;
            if (!status->level || (status->code != MAKEFOURCC('B','f','a','e') &&
                                   status->code != MAKEFOURCC('B','s','h','s')) ||
                (status->timestamp && status->timestamp <= G_Time()) ||
                status->data <= 0 || status->data > MAX_PLAYERS) {
                continue;
            }
            FOR_LOOP(viewer, MAX_PLAYERS)
                if ((viewers & (1u << viewer)) && G_FowPlayersShareVision(viewer, status->data - 1))
                    faerie_viewers |= 1u << viewer;
            if (faerie_viewers) {
                g_fow_perf_kind = FOW_PERF_FAERIE;
                G_FowRevealForViewers(ent, radius, faerie_viewers);
            }
        }
    }
    return overflow;
}

static void G_FowApplySpecialReveals(uint32_t viewers, edict_t const *const *far_sights,
                                     uint32_t num_far_sights, bool overflow) {
    /* Area reveals ignore terrain line-of-sight blockers and apply after unit sight, before script modifiers. */
    if (overflow) {
        FOR_LOOP(i, globals.num_edicts) {
            edict_t const *ent = &g_edicts[i];
            if (!G_FowIsAreaReveal(ent)) continue;
            G_FowSetStateRadius(&(fogWrite_t){ ent->s.player, WC3_FOG_STATE_VISIBLE, true },
                                &ent->s.origin2, ent->collision);
        }
    } else {
        FOR_LOOP(i, num_far_sights)
            G_FowSetStateRadius(&(fogWrite_t){ far_sights[i]->s.player, WC3_FOG_STATE_VISIBLE, true },
                                &far_sights[i]->s.origin2, far_sights[i]->collision);
    }
    /* Glyph vision is bounded in simulation time and does not leak to other players. */
    FOR_LOOP(player, MAX_PLAYERS) {
        if (level.fow.omniscience_until[player] > G_Time() && (viewers & (1u << player)))
            G_FowSetStateRect(&(fogWrite_t){ player, WC3_FOG_STATE_VISIBLE, false }, &level.fow.bounds);
    }
}

static void G_FowPerfRecordUpdate(uint32_t viewers, double perf_update_start) {
    double const update_ms = gi.MonotonicMilliseconds() - perf_update_start;
    g_fow_perf_update_ms += update_ms;
    g_fow_perf_update_max_ms = MAX(g_fow_perf_update_max_ms, update_ms);
    if (!g_fow_perf_start) g_fow_perf_start = level.time;
    g_fow_perf_frames++;
    if ((uint32_t)(level.time - g_fow_perf_start) < 5000) return;
    fprintf(stderr, "[WC3 PERF] fow frames=%u viewers=%u reveal_sources=%llu cast_calls=%llu candidate_cells=%llu blockers=%u cache_hits=%llu cache_misses=%llu time_ms=%u\n",
            g_fow_perf_frames, (unsigned)__builtin_popcount(viewers),
            (unsigned long long)g_fow_perf_reveals, (unsigned long long)g_fow_perf_casts,
            (unsigned long long)g_fow_perf_cells, g_fow_blocker_count,
            (unsigned long long)g_fow_reveal_cache_hits,
            (unsigned long long)g_fow_reveal_cache_misses, level.time - g_fow_perf_start);
    fprintf(stderr, "[WC3 PERF] fow_update_ms_avg=%.3f fow_update_ms_max=%.3f window_ms=%.3f\n",
            g_fow_perf_frames ? g_fow_perf_update_ms / g_fow_perf_frames : 0.0,
            g_fow_perf_update_max_ms, g_fow_perf_update_ms);
    G_FowPerfPrintTypes();
    g_fow_perf_start = level.time;
    g_fow_perf_frames = 0;
    g_fow_perf_reveals = g_fow_perf_casts = g_fow_perf_cells = 0;
    g_fow_reveal_cache_hits = g_fow_reveal_cache_misses = 0;
    g_fow_perf_update_ms = g_fow_perf_update_max_ms = 0.0;
}

/* Record buildings in sight before a new fog pass retires temporary reveals. FOGGED alone
 * explores terrain without identifying a building (#1108, unseen-building.j). */
static void G_FowRememberBuildings(uint32_t viewers) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = &g_edicts[i];
        if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER) || (ent->svflags & SVF_NOCLIENT) || ent->s.player == PLAYER_NEUTRAL_PASSIVE ||
            !(ent->runtime.flags & UNIT_BALANCE_BUILDING)) continue;
        uint32_t pending = viewers & ~(ent->vision ? ent->vision->seen : 0u);
        while (pending) {
            uint32_t const viewer = __builtin_ctz(pending);
            pending &= pending - 1;
            if (!G_FowPointIsVisible(viewer, &ent->s.origin2) ||
                S_UnitIsHiddenFromPlayer(ent, viewer) || !G_FowPlayerCanHoverEntity(viewer, ent)) continue;
            G_InitVisibility(ent);
            ent->vision->seen |= 1u << viewer;
        }
    }
}

void G_FowUpdate(void) {
    uint32_t owner_viewers[MAX_PLAYERS] = { 0 };
    uint32_t shared_viewers[MAX_PLAYERS] = { 0 };
    uint8_t *saved_dirty[MAX_PLAYERS] = { 0 };
    edict_t const *far_sights[FOW_MAX_FAR_SIGHT_THINKERS];
    uint32_t num_far_sights = 0;
    bool far_sight_overflow;

    g_fow_perf_enabled = gi.CvarString && atoi(gi.CvarString("wc3_perf_log", "0"));
    if (!g_fow_perf_enabled) {
        g_fow_perf_start = g_fow_perf_frames = 0;
        g_fow_perf_reveals = g_fow_perf_casts = g_fow_perf_cells = 0;
        memset(g_fow_perf_types, 0, sizeof(g_fow_perf_types));
        g_fow_perf_active_type = UINT32_MAX;
        g_fow_perf_update_ms = g_fow_perf_update_max_ms = 0.0;
    }
    if (!G_FowReady()) return;
    double const perf_update_start = g_fow_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;

    uint32_t const viewers = G_FowTerrainViewers();
#ifdef WC3_FOW_PACKED_MASK
    g_fow_fast = atoi(gi.CvarString("wc3_fow_fast", "0"));
#endif
    /* A melee player exposed by CripplePlayer lends enemies its units' sight without sharing modifiers or invisibility. */
    FOR_LOOP(owner, MAX_PLAYERS) {
        owner_viewers[owner] = level.exposed[owner] & viewers;
        FOR_LOOP(viewer, MAX_PLAYERS)
            if ((viewers & (1u << viewer)) && G_FowPlayersShareVision(viewer, owner))
                shared_viewers[owner] |= 1u << viewer;
        owner_viewers[owner] |= shared_viewers[owner];
    }

#ifdef BZ_TESTS
    double test_phase_start = g_fow_test_perf_enabled ? gi.MonotonicMilliseconds() : 0.0;
#endif
    G_FowRefreshBlockers();
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled) {
        g_fow_test_perf_blockers_ms += gi.MonotonicMilliseconds() - test_phase_start;
        test_phase_start = gi.MonotonicMilliseconds();
    }
#endif
    G_FowRememberBuildings(viewers);
    bool const diff_dirty =
#ifdef WC3_FOW_PACKED_MASK
        !g_fow_fast;
#else
        true;
#endif
    FOR_LOOP(player, MAX_PLAYERS) {
        fowPlayerGrid_t *grid = &level.fow.players[player];
        if (!(viewers & (1u << player))) continue;
        if (diff_dirty && grid->prev_visible && grid->prev_visible_rows) {
            uint8_t *tmp = grid->visible; grid->visible = grid->prev_visible; grid->prev_visible = tmp;
            tmp = grid->visible_rows; grid->visible_rows = grid->prev_visible_rows; grid->prev_visible_rows = tmp;
            saved_dirty[player] = grid->dirty_visible_rows;
            grid->dirty_visible_rows = NULL;
        }
        G_FowClearVisible(grid);
    }
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled) {
        g_fow_test_perf_clear_ms += gi.MonotonicMilliseconds() - test_phase_start;
        test_phase_start = gi.MonotonicMilliseconds();
    }
#endif
    /* Retail 1.29.2 (fog-modifiers-sweep.j, #2794): afterUnits=false runs before unit sight so own units still
     * illuminate FOGGED/MASKED modifiers (including CreateFogModifierRectBJ); afterUnits=true runs after sight. */
    G_FowApplyModifiers(viewers, false);
    far_sight_overflow = G_FowScanSources(viewers, owner_viewers, shared_viewers, G_IsNight(), far_sights, &num_far_sights);
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled) {
        g_fow_test_perf_sources_ms += gi.MonotonicMilliseconds() - test_phase_start;
        test_phase_start = gi.MonotonicMilliseconds();
    }
#endif
    G_FowApplySpecialReveals(viewers, far_sights, num_far_sights, far_sight_overflow);
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled) {
        g_fow_test_perf_other_reveals_ms += gi.MonotonicMilliseconds() - test_phase_start;
        test_phase_start = gi.MonotonicMilliseconds();
    }
#endif
    G_FowApplyModifiers(viewers, true);
    FOR_LOOP(player, MAX_PLAYERS) {
        if (!saved_dirty[player]) continue;
        fowPlayerGrid_t *grid = &level.fow.players[player];
        grid->dirty_visible_rows = saved_dirty[player];
        G_FowDiffVisibleRows(grid);
    }
#ifdef BZ_TESTS
    if (g_fow_test_perf_enabled) {
        g_fow_test_perf_modifiers_ms += gi.MonotonicMilliseconds() - test_phase_start;
        g_fow_test_perf_frames++;
    }
#endif
    level.fow.updates++;
    if (g_fow_perf_enabled) G_FowPerfRecordUpdate(viewers, perf_update_start);
}

/* Retail 1.29.2 (fog-vis-combos.j, fog-blackmask-probe.j, #2794): FogEnable(false) alone clears fog on explored
 * ground while never-explored ground and units there stay masked until FogMaskEnable(false) is also set. */
static uint32_t G_FowPlayerRdflags(uint32_t player) {
    gameClient_t const *client = G_GetPlayerClientByNumber(player);
    return client ? client->ps.rdflags : 0;
}

/* Units are seen everywhere only when both fog and mask are off, or under iseedeadpeople (#623). */
static bool G_FowPlayerSeesUnits(uint32_t player) {
    gameClient_t const *client = G_GetPlayerClientByNumber(player);
    uint32_t const all_off = RDF_NOFOG | RDF_NOFOGMASK;
    return client && ((client->ps.rdflags & all_off) == all_off || (client->chat_cheats & CHAT_CHEAT_SEE_ALL));
}

/* war3map.w3i flag 0x0010 ("Masked areas are partially visible", #513); MAP_FOG_HIDE_TERRAIN disables it (#2794). */
bool G_FowDarkMask(void) {
    return level.mapinfo && (level.mapinfo->flags & masked_area_are_partially_visible) &&
           !(level.setup.map_flags & WC3_MAP_FOG_HIDE_TERRAIN);
}

/* Every view of the map is told each frame, so a load or a map change can never keep another map's mask. Under
 * iseedeadpeople 1.29.2's minimap draws no fog, also once a script's FogEnable(true) fogs the main view again
 * (issue #761); it was drawn from RDF_NOFOG alone, so it fogged with the main view. */
void G_FowAuthorMask(void) {
    bool const dark = G_FowDarkMask();
    FOR_LOOP(i, game.max_clients) {
        gameClient_t *client = &game.clients[i];
        SET_FLAG(client->ps.rdflags, RDF_DARKMASK, dark);
        SET_FLAG(client->ps.rdflags, RDF_NOMINIMAPFOG, client->chat_cheats & CHAT_CHEAT_SEE_ALL);
    }
}

/* Doodads.slk showInFog=0 (Tree Tag's lightning bolts and fires, birds, fish, banners): 1.29.2 draws such a doodad only
 * while its cell is visible, neither on fogged ground nor on never-explored ground under the dark mask (issue #1316,
 * tools/parity/probes/doodad-show-in-fog.j). They showed wherever other scenery does. */
static bool G_FowDoodadHidesInFog(edict_t const *ent) { return G_IsDoodad(ent) && !ent->data.Doodads->showInFog; }

/* Drawn, not known: where a player's never-explored ground is not black (the dark mask or FogMaskEnable(false)),
 * 1.29.2 draws its doodads and Neutral Passive buildings there, dimmed, while units and players' buildings stay hidden
 * (issue #513 probe: a Goblin Laboratory showed, an enemy Barracks, a Footman and an Ogre did not). For the snapshot
 * only: targeting, selection and triggers keep G_FowPlayerCanSeeEntity. */
bool G_FowPlayerSeesMasked(uint32_t player, edict_t const *ent) {
    gameClient_t const *client = G_GetPlayerClientByNumber(player);
    if (!ent || !client || !(client->ps.rdflags & (RDF_DARKMASK | RDF_NOFOGMASK)) || G_FowDoodadHidesInFog(ent))
        return false;
    return (ent->svflags & SVF_STATIC_SCENERY) ||
        ((ent->runtime.flags & UNIT_BALANCE_BUILDING) && ent->s.player == PLAYER_NEUTRAL_PASSIVE);
}

/* One cell of a player's grid under a world point: the visible plane, or the explored one; false off the map. Reads
 * the packed planes in fast mode, where the byte planes are not kept. */
static bool G_FowPointCell(uint32_t player, vec2_t const *point, bool explored) {
    uint32_t const x = G_FowWorldToCellX(point->x), y = G_FowWorldToCellY(point->y);
    fowPlayerGrid_t const *grid = &level.fow.players[player];
    uint8_t const *plane = explored ? grid->explored : grid->visible;
    if (x == FOW_INVALID_CELL || y == FOW_INVALID_CELL) return false;
#ifdef WC3_FOW_PACKED_MASK
    if (g_fow_fast) return G_FowPackedAt(explored ? grid->packed_explored : grid->packed_visible, grid, x, y);
#endif
    return plane && plane[y * level.fow.width + x];
}

/* External observations use this same authoritative grid when retiring a
 * remembered building after its last observed location becomes visible. */
bool G_FowPointIsVisible(uint32_t player, vec2_t const *point) {
    if (!point || player >= MAX_PLAYERS) return false;
    if (!G_FowReady()) return true;
    uint32_t const flags = G_FowPlayerRdflags(player);
    if ((flags & (RDF_NOFOG | RDF_NOFOGMASK)) == (RDF_NOFOG | RDF_NOFOGMASK)) return true;
    return G_FowPointCell(player, point, (flags & RDF_NOFOG) != 0);
}

/* The one WC3_FOG_STATE_* a point has for a player, which IsVisibleToPlayer, IsFoggedToPlayer and IsMaskedToPlayer
 * read (issue #762). 1.29.2 (probe fog-state-natives.j): a point is known once explored or with the black mask off
 * (FogMaskEnable(false)); a known point is visible in sight or with fog off (FogEnable(false)), else fogged. Fog off
 * alone leaves never-explored ground masked, and a point off the map is never explored. The dark mask
 * (masked_area_are_partially_visible) only draws: Lost Temple sets it and answered masked. No grid, no fog. */
uint32_t G_FowPointState(uint32_t player, vec2_t const *point) {
    gameClient_t const *client = player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
    uint32_t const flags = client ? client->ps.rdflags : 0;
    box2_t const *map = &level.fow.bounds;
    bool on_map;
    if (!G_FowReady()) return WC3_FOG_STATE_VISIBLE;
    if (player >= MAX_PLAYERS || !point) return WC3_FOG_STATE_MASKED;
    /* G_FowWorldToCell clamps to the edge cell; a point past it is no cell at all. */
    on_map = point->x >= map->min.x && point->x < map->max.x && point->y >= map->min.y && point->y < map->max.y;
    if (on_map && G_FowPointCell(player, point, false)) return WC3_FOG_STATE_VISIBLE;
    if (!(flags & RDF_NOFOGMASK) && !(on_map && G_FowPointCell(player, point, true))) return WC3_FOG_STATE_MASKED;
    return flags & RDF_NOFOG ? WC3_FOG_STATE_VISIBLE : WC3_FOG_STATE_FOGGED;
}

/* Hover information is interactive gameplay state, so unlike explored
 * scenery it is exposed only while the entity is actively visible. */
bool G_FowPlayerCanHoverEntity(uint32_t player, edict_t const *ent) {
    bool const world_item = G_IsItem(ent);
    if (!ent || player >= MAX_PLAYERS || !G_FowReady()) return true;
    /* World items have no owner; map-created items often retain player zero
     * from edict initialization and must still obey their position in fog. */
    if (!world_item && ent->s.player < MAX_PLAYERS && G_FowPlayersShareVision(player, ent->s.player)) return true;
    if (!world_item && G_UnitIsForcedVisibleToPlayer(ent, player)) return true;
    if (S_UnitIsInvisibleToPlayer(ent, player)) return false;
    /* Sight of the afflicted unit is not area reveal or true sight. */
    if (!world_item && !S_UnitIsHiddenFromPlayer(ent, player) &&
        G_FowFaerieFireRevealsUnit(player, ent)) return true;
    if (G_FowPlayerSeesUnits(player)) return true;
    return G_FowPointCell(player, &ent->s.origin2, (G_FowPlayerRdflags(player) & RDF_NOFOG) != 0);
}

bool G_FowPlayerCanSeeEntity(uint32_t player, edict_t const *ent) {
    /* The replay recorder's full view asks this for every edict as BZ_REPLAY_OBSERVER: answer it before the item
     * lookup (#1269). */
    if (!ent || player >= MAX_PLAYERS || !G_FowReady()) return true;
    bool const world_item = G_IsItem(ent);
    if (!world_item && ent->s.player < MAX_PLAYERS && G_FowPlayersShareVision(player, ent->s.player)) return true;
    if (!world_item && G_UnitIsForcedVisibleToPlayer(ent, player)) return true;
    bool const known = !(ent->svflags & SVF_DEADMONSTER) && (ent->runtime.flags & UNIT_BALANCE_BUILDING) &&
                       (ent->s.player == PLAYER_NEUTRAL_PASSIVE || (ent->vision && (ent->vision->seen & (1u << player))));
    bool const scenery = (ent->svflags & SVF_STATIC_SCENERY) && !G_FowDoodadHidesInFog(ent);
    bool const fixed = (ent->svflags & SVF_STATIC_SCENERY) != 0;
    if (G_FowPlayerSeesUnits(player) ||
        G_FowPointCell(player, &ent->s.origin2, scenery || known || (G_FowPlayerRdflags(player) & RDF_NOFOG) != 0))
        return fixed || !S_UnitIsInvisibleToPlayer(ent, player);
    return !world_item && !fixed && G_FowFaerieFireRevealsUnit(player, ent) && !S_UnitIsHiddenFromPlayer(ent, player);
}

static uint8_t *G_FowPlaneForFlags(fowPlayerGrid_t *grid, uint32_t flags, uint32_t plane) {
    if (plane == FOW_MSG_VISIBLE_PLANE && (flags & FOW_MSG_VISIBLE_PLANE)) {
        return grid->visible;
    }
    if (plane == FOW_MSG_EXPLORED_PLANE && (flags & FOW_MSG_EXPLORED_PLANE)) {
        return grid->explored;
    }
    return NULL;
}

typedef struct { fowPlayerGrid_t *grid; uint8_t *planes[2]; uint32_t plane_count, width, first_row, row_count, plane_bits, x, y, plane_index; uint8_t *plane; } fowPackCtx_t;

static uint8_t G_FowPackBit(uint32_t index, void *ctx) {
    fowPackCtx_t *c = ctx;
    uint8_t v;
    (void)index; /* MSG_EncodeRLE reads sequentially, so x/y/plane track the position with no division. */
#ifdef WC3_FOW_PACKED_MASK
    if (g_fow_fast && c->plane == c->grid->visible) v = G_FowPackedAt(c->grid->packed_visible, c->grid, c->x, c->y);
    else if (g_fow_fast && c->plane == c->grid->explored) v = G_FowPackedAt(c->grid->packed_explored, c->grid, c->x, c->y);
    else
#endif
        v = c->plane[c->y * level.fow.width + c->x] ? 1 : 0;
    if (++c->x == c->width) {
        c->x = 0;
        if (++c->y == c->first_row + c->row_count) {
            c->y = c->first_row;
            if (c->plane_index + 1 < c->plane_count) c->plane = c->planes[++c->plane_index];
        }
    }
    return v;
}

static uint32_t G_FowPackRows(fowPlayerGrid_t *grid,
                           uint32_t flags,
                           uint32_t first_row,
                           uint32_t row_count,
                           uint8_t *payload,
                           uint32_t payload_size)
{
    uint32_t planes[] = { FOW_MSG_VISIBLE_PLANE, FOW_MSG_EXPLORED_PLANE };
    fowPackCtx_t c;
    if (!payload || payload_size < 2) return 0;
    c.grid = grid; c.plane_count = 0; c.width = level.fow.width; c.first_row = first_row;
    c.row_count = row_count; c.plane_bits = level.fow.width * row_count;
    c.x = 0; c.y = first_row; c.plane_index = 0; c.plane = NULL;
    FOR_LOOP(plane_index, sizeof(planes) / sizeof(planes[0])) {
        uint8_t *plane = G_FowPlaneForFlags(grid, flags, planes[plane_index]);
        if (plane) c.planes[c.plane_count++] = plane;
    }
    if (!c.plane_count || !c.plane_bits) return 0;
    c.plane = c.planes[0];
    return MSG_EncodeRLE(payload, payload_size, c.plane_bits * c.plane_count, G_FowPackBit, &c);
}

static void G_FowWriteRows(edict_t *ent, uint32_t player, uint32_t flags, uint32_t first_row, uint32_t row_count) {
    uint8_t payload[FOW_CHUNK_TARGET_BYTES];
    uint32_t plane_count = 0;
    uint32_t payload_bytes;
    pfWriteData_t data;

    if (!ent || player >= MAX_PLAYERS || !G_FowReady() || row_count == 0 ||
        first_row >= level.fow.height) {
        return;
    }
    row_count = MIN(row_count, level.fow.height - first_row);
    if (flags & FOW_MSG_VISIBLE_PLANE) {
        plane_count++;
    }
    if (flags & FOW_MSG_EXPLORED_PLANE) {
        plane_count++;
    }
    if (plane_count == 0 || 1 + level.fow.width * row_count * plane_count > sizeof(payload)) {
        return;
    }

    payload_bytes = G_FowPackRows(&level.fow.players[player],
                                  flags,
                                  first_row,
                                  row_count,
                                  payload,
                                  sizeof(payload));
    if (!payload_bytes) {
        return;
    }

    gi.Write(PF_BYTE, &(int32_t){ svc_fogofwar });
    gi.Write(PF_BYTE, &(int32_t){ flags | FOW_MSG_RLE });
    gi.Write(PF_SHORT, &(int32_t){ level.fow.width });
    gi.Write(PF_SHORT, &(int32_t){ level.fow.height });
    gi.Write(PF_SHORT, &(int32_t){ first_row });
    gi.Write(PF_SHORT, &(int32_t){ row_count });
    gi.Write(PF_SHORT, &(int32_t){ payload_bytes });
    data = (pfWriteData_t){ payload, payload_bytes };
    gi.Write(PF_DATA, &data);
    gi.unicast(ent);
}

static uint32_t G_FowRowsPerChunk(uint32_t flags) {
    uint32_t plane_count = 0;

    if (flags & FOW_MSG_VISIBLE_PLANE) {
        plane_count++;
    }
    if (flags & FOW_MSG_EXPLORED_PLANE) {
        plane_count++;
    }
    if (!level.fow.width || plane_count == 0) {
        return 1;
    }
    return MAX(1, (FOW_CHUNK_TARGET_BYTES - 1) / (level.fow.width * plane_count));
}

/* The player's whole plane to ent, in chunks. */
static void G_FowSendPlane(edict_t *ent, uint32_t player) {
    uint32_t const rows_per_chunk = G_FowRowsPerChunk(FOW_MSG_VISIBLE_PLANE | FOW_MSG_EXPLORED_PLANE);
    for (uint32_t row = 0; row < level.fow.height; row += rows_per_chunk) {
        G_FowWriteRows(ent,
                       player,
                       FOW_MSG_FULL | FOW_MSG_VISIBLE_PLANE | FOW_MSG_EXPLORED_PLANE,
                       row,
                       MIN(rows_per_chunk, level.fow.height - row));
    }
}

void G_FowSendFull(edict_t *ent) {
    if (!ent || !ent->client || !G_FowReady() || ent->client->ps.number >= MAX_PLAYERS) return;
    G_FowConnectPlayer(ent->client->ps.number);
    G_FowSendPlane(ent, ent->client->ps.number);
}

/* The replay recorder records a computer player (game_export.RecordPlayer, docs/architecture/replays.md): its fog goes
 * to its entity, which no client plays, as a client's goes to its own (the whole plane, then G_FowSendDeltas each
 * frame), and the recorder keeps it as that player's events; when the recording ends it stops. */
void G_FowRecordPlayer(edict_t *ent, bool recorded) {
    uint32_t const player = ent->client->ps.number;
    if (player >= MAX_PLAYERS) return;
    level.fow.players[player].recorded = recorded; /* a consumer of its own, not a faked connection (player-ai.md) */
    if (recorded) G_FowWritePlane(ent);
}

/* The player's whole plane to ent once the fog is up, connecting nobody: what the replay recorder starts a computer's
 * fog with (G_FowRecordPlayer) and keeps in each STATE record (game_export.WritePlayerState). */
void G_FowWritePlane(edict_t *ent) {
    if (ent->client && ent->client->ps.number < MAX_PLAYERS && G_FowReady())
        G_FowSendPlane(ent, ent->client->ps.number);
}

static void G_FowSendDirtyPlane(edict_t *ent,
                                uint32_t player,
                                uint8_t *dirty_rows,
                                uint32_t plane_flag)
{
    uint32_t rows_per_chunk;
    uint32_t row = 0;

    if (!dirty_rows) {
        return;
    }
    rows_per_chunk = G_FowRowsPerChunk(plane_flag);
    while (row < level.fow.height) {
        while (row < level.fow.height && !dirty_rows[row]) {
            row++;
        }
        if (row >= level.fow.height) {
            break;
        }
        uint32_t first = row;
        uint32_t count = 0;
        while (row < level.fow.height && dirty_rows[row] && count < rows_per_chunk) {
            dirty_rows[row] = 0;
            row++;
            count++;
        }
        G_FowWriteRows(ent, player, plane_flag, first, count);
    }
}

void G_FowSendDeltas(void) {
    if (!G_FowReady()) {
        return;
    }

    FOR_LOOP(player, MIN((uint32_t)game.max_clients, (uint32_t)MAX_PLAYERS)) {
        edict_t *ent = G_GetPlayerEntityByNumber(player);
        fowPlayerGrid_t const *grid = &level.fow.players[player];
        if (!(grid->client_connected || grid->recorded) || !ent || !ent->client) {
            continue;
        }
        G_FowSendDirtyPlane(ent, player, grid->dirty_visible_rows, FOW_MSG_VISIBLE_PLANE);
        G_FowSendDirtyPlane(ent, player, grid->dirty_explored_rows, FOW_MSG_EXPLORED_PLANE);
    }
}
