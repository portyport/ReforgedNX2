#include "g_local.h"
#include "g_destructable.h"
#include "skills/s_skills.h"

#define WC3_BLIGHT_PATH_CELL 32.0f // world units; authoritative Blight cell width; used by simulation and network mask
#define WC3_BLIGHT_TERRAIN_CELL 128.0f // world units; authored terrain-corner spacing; used by Blight rasterization
#define WC3_BLIGHT_TILE_CELLS 4 // cells; 32-unit cells along a 128-unit tile; a grid corner's cell is a multiple of it
#define WC3_BLIGHT_MAX_CIRCLE 1024 // corners; widest SetBlight circle walked, 131072 units: past any map's side

/* The corners a SetBlight radius takes: a centre corner, in world corner units, and a circle of n corners round it.
 * Built by G_BlightCircle, walked row by row with G_BlightCircleSpan by SetBlight and Blight dispel. */
typedef struct {
    int32_t cx, cy, n;
} blightCircle_t;

/* One Blight change, from SetBlight, a dispel or the map's own Blight: add or remove, the clients whose rows it
 * dirties, and the circles of the living sources whose corners a dispel keeps (none but for a dispel). */
typedef struct {
    bool add;
    uint32_t mask;
    blightCircle_t const *keep;
    uint32_t kept;
} blightPaint_t;

static uint32_t G_BlightCellCount(void) { return level.blight.width * level.blight.height; }

static uint32_t G_BlightConnectedMask(void) {
    uint32_t mask = 0;
    FOR_LOOP(i, game.max_clients) {
        uint32_t const player = game.clients[i].ps.number;
        if (game.clients[i].connected && player < MAX_PLAYERS) mask |= 1u << player;
    }
    return mask;
}

static bool G_BlightCell(vec2_t const *point, uint32_t *x, uint32_t *y) {
    if (!point || !level.blight.cells) return false;
    return TerrainMask_CellForPoint(level.blight.bounds.min, WC3_BLIGHT_PATH_CELL, level.blight.width, level.blight.height, point, x, y);
}

/* Which corners SetBlight takes, measured in 1.29.2 (tools/parity/probes/blight-grid.j, #932): round the corner
 * nearest the point, halves away from zero, a filled midpoint circle of n = round(radius / 128) corners, corner for
 * corner for n = 3 to 9. Radii under 192 take the centre alone, and n = 2 the corners within two of the centre but
 * the one two to the east. */
static blightCircle_t G_BlightCircle(vec2_t const *point, float radius) {
    int32_t const n = (int32_t)(radius / WC3_BLIGHT_TERRAIN_CELL + 0.5f);
    if (n > WC3_BLIGHT_MAX_CIRCLE)
        fprintf(stderr, "G_BlightCircle: radius %.0f walked as %d corners\n", radius, WC3_BLIGHT_MAX_CIRCLE);
    return MAKE(blightCircle_t, .cx = (int32_t)roundf(point->x / WC3_BLIGHT_TERRAIN_CELL),
                .cy = (int32_t)roundf(point->y / WC3_BLIGHT_TERRAIN_CELL), .n = MIN(n, WC3_BLIGHT_MAX_CIRCLE));
}

/* Row j's corners lo..hi in a circle; false when the row has none. The midpoint walk gives each row its half-width:
 * row y takes the widest x of its points, row x the y of its one point. */
static bool G_BlightCircleSpan(blightCircle_t const *c, int32_t j, int32_t *lo, int32_t *hi) {
    int32_t const dy = abs(j - c->cy);
    int32_t w = -1, x = 0, y = c->n, d = 1 - c->n;
    if (dy > c->n || (c->n < 2 && dy)) return false;
    if (c->n < 3)
        w = c->n < 2 ? 0 : 2 - dy;
    else for (; x <= y; x++) {
        if (y == dy) w = x;
        if (x == dy) w = MAX(w, y);
        if (d < 0) d += 2 * x + 3;
        else d += 2 * (x - y) + 5, y--;
    }
    *lo = c->cx - w; *hi = c->cx + w - (c->n == 2 && !dy);
    return true;
}

/* The last row a change of the circle walks. Fix (#2726): clearing one of three corners or more leaves its northernmost
 * row, by SetBlight and by a dispel alike, where painting it and clearing a smaller one take every row
 * (blight-growth-death.j); a Farm's hole reached 128 farther north than in 1.29.2. */
static int32_t G_BlightTopRow(blightCircle_t const *c, bool add) { return c->cy + c->n - (!add && c->n >= 3); }

/* Whether one of the keepers' circles takes corner i, j. */
static bool G_BlightCornerKept(blightCircle_t const *keepers, uint32_t count, int32_t i, int32_t j) {
    int32_t lo, hi;
    FOR_LOOP(k, count)
        if (G_BlightCircleSpan(&keepers[k], j, &lo, &hi) && i >= lo && i <= hi) return true;
    return false;
}

static bool G_SetBlightCell(int32_t x, int32_t y, bool add, uint32_t mask) {
    uint32_t index;
    if (x < 0 || y < 0 || x >= (int32_t)level.blight.width || y >= (int32_t)level.blight.height) return false;
    index = (uint32_t)x + (uint32_t)y * level.blight.width;
    if (level.blight.cells[index] == (uint8_t)(add != 0)) return false;
    level.blight.cells[index] = add ? 1 : 0;
    if (level.blight.dirty_rows) level.blight.dirty_rows[y] |= mask;
    return true;
}

/* Tile tx, ty's read (in grid tiles): each of its cells but the one on its south-west corner, which holds that corner
 * (WC3_IsBlightedAt). A dispel leaves a tile with a corner a living source paints. */
static uint32_t G_SetBlightTile(int32_t tx, int32_t ty, blightPaint_t const *p) {
    int32_t const i = (int32_t)roundf(level.blight.bounds.min.x / WC3_BLIGHT_TERRAIN_CELL) + tx;
    int32_t const j = (int32_t)roundf(level.blight.bounds.min.y / WC3_BLIGHT_TERRAIN_CELL) + ty;
    int32_t const n = WC3_BLIGHT_TILE_CELLS;
    uint32_t changed = 0;
    FOR_LOOP(k, 4)
        if (G_BlightCornerKept(p->keep, p->kept, i + (int32_t)(k & 1), j + (int32_t)(k >> 1))) return 0;
    for (int32_t k = 1; k < n * n; k++) changed += G_SetBlightCell(tx * n + k % n, ty * n + k / n, p->add, p->mask);
    return changed;
}

/* Fix (#1029): a corner's Blight is its own cell, which the texture draws, and the read of the four tiles round it;
 * removing it clears those tiles even where a corner of them stays blighted, as 1.29.2 does (create-dispel-grid.j).
 * The 4x4 cells round the corner held it and a point read blighted while a corner of its tile was, so a corner removed
 * inside a disc left no hole. x, y is a corner of the grid. */
static uint32_t G_SetBlightCorner(float x, float y, blightPaint_t const *p) {
    uint32_t ux, uy, changed;
    int32_t tx, ty;
    if (!G_BlightCell(&MAKE(vec2_t, x, y), &ux, &uy)) return 0;
    changed = G_SetBlightCell((int32_t)ux, (int32_t)uy, p->add, p->mask);
    tx = (int32_t)ux / WC3_BLIGHT_TILE_CELLS - 1, ty = (int32_t)uy / WC3_BLIGHT_TILE_CELLS - 1;
    FOR_LOOP(k, 4) changed += G_SetBlightTile(tx + (int32_t)(k & 1), ty + (int32_t)(k >> 1), p);
    return changed;
}

static float G_NearestBlightCorner(float v) { return roundf(v / WC3_BLIGHT_TERRAIN_CELL) * WC3_BLIGHT_TERRAIN_CELL; }

static float G_SnapBlightCorner(float value, float minimum) {
    return minimum + floorf((value - minimum) / WC3_BLIGHT_TERRAIN_CELL) * WC3_BLIGHT_TERRAIN_CELL;
}

/* The corner i, j in world corner units (corner i at x = 128 i, as on every map: their corner grids start at a
 * multiple of 128), snapped onto the grid's own corners. */
static uint32_t G_SetBlightCornerAt(int32_t i, int32_t j, blightPaint_t const *p) {
    float const x = G_SnapBlightCorner((float)i * WC3_BLIGHT_TERRAIN_CELL, level.blight.bounds.min.x);
    float const y = G_SnapBlightCorner((float)j * WC3_BLIGHT_TERRAIN_CELL, level.blight.bounds.min.y);
    return G_SetBlightCorner(x, y, p);
}

/* A destructable reached by Blight, or by an Undead worker's chop, turns dead for good: 1.29.2 never takes the mark back
 * (0x6d2cd0). */
void G_BlightMarkDestructable(edict_t *ent) {
    destructable_t *dstr = G_GetDestructable(ent);
    if (!ent || !G_IsDestructable(ent) || dstr->blighted) return;
    dstr->blighted = true;
    G_SetDestructableBlightImage(ent);
}

/* Fix (#3142): 1.29.2 asks at the new destructable's own point (0x6d0d6b); every cell it blocks had to be blighted. */
void G_BlightInitializeDestructable(edict_t *ent) {
    if (G_IsPointBlighted(&ent->s.origin2)) G_BlightMarkDestructable(ent);
}

/* The destructables Blight reaches as it spreads. Fix (#3142): 1.29.2 takes those whose own point is in the area itself,
 * within n corners of a circle's middle (0x6d98d0), in the four tiles round a lone corner (0x6d9ab0) or between a
 * rectangle's corners (0x6d9cf0). A tree beside a circle stays green though its ground turns black. */
static void G_BlightMarkCircle(vec2_t const *middle, float radius) {
    FILTER_EDICTS(ent, ent->inuse && G_IsDestructable(ent) && Vector2_distance(middle, &ent->s.origin2) <= radius)
        G_BlightMarkDestructable(ent);
}

static void G_BlightMarkBox(box2_t const *box) {
    FILTER_EDICTS(ent, ent->inuse && G_IsDestructable(ent) && Box2_containsPoint(box, &ent->s.origin2))
        G_BlightMarkDestructable(ent);
}

void G_BlightShutdown(void) {
    SAFE_DELETE(level.blight.cells, gi.MemFree);
    SAFE_DELETE(level.blight.dirty_rows, gi.MemFree);
    memset(&level.blight, 0, sizeof(level.blight));
}

void G_BlightInit(void) {
    uint32_t cells;
    uint32_t unavailable = 0;
    vec2_t sample;

    G_BlightShutdown();
    level.blight.bounds = CM_GetWorldBounds();
    level.blight.width = MAX(1u, (uint32_t)ceilf((level.blight.bounds.max.x - level.blight.bounds.min.x) / WC3_BLIGHT_PATH_CELL));
    level.blight.height = MAX(1u, (uint32_t)ceilf((level.blight.bounds.max.y - level.blight.bounds.min.y) / WC3_BLIGHT_PATH_CELL));
    /* The client refuses grids past TERRAIN_MASK_MAX_CELLS; refuse them here too rather than send chunks it drops.
     * The product is only taken once both sides are at most USHRT_MAX, so it cannot overflow. */
    if (level.blight.width > USHRT_MAX || level.blight.height > USHRT_MAX ||
        level.blight.width * level.blight.height > TERRAIN_MASK_MAX_CELLS) {
        fprintf(stderr, "G_BlightInit: Blight grid %ux%u exceeds datagram dimensions\n",
                (unsigned)level.blight.width, (unsigned)level.blight.height);
        G_BlightShutdown(); return;
    }
    cells = G_BlightCellCount();
    level.blight.cells = gi.MemAlloc(cells);
    if (!level.blight.cells) {
        fprintf(stderr, "G_BlightInit: failed to allocate %u-cell Blight grid\n", (unsigned)cells);
        G_BlightShutdown(); return;
    }
    memset(level.blight.cells, 0, cells);
    level.blight.dirty_rows = gi.MemAlloc(level.blight.height * sizeof(*level.blight.dirty_rows));
    if (!level.blight.dirty_rows) {
        fprintf(stderr, "G_BlightInit: failed to allocate %u Blight dirty rows\n", (unsigned)level.blight.height);
        G_BlightShutdown(); return;
    }
    memset(level.blight.dirty_rows, 0, level.blight.height * sizeof(*level.blight.dirty_rows));
    /* The terrain's Blight, which the pathing holds as each cell's nearest corner's (w3_pathing.c): the cell on a grid
     * corner gives that corner, laid as SetBlight lays one. */
    for (uint32_t y = 0; y < level.blight.height; y += WC3_BLIGHT_TILE_CELLS)
        for (uint32_t x = 0; x < level.blight.width; x += WC3_BLIGHT_TILE_CELLS) {
            float const cx = level.blight.bounds.min.x + (float)x * WC3_BLIGHT_PATH_CELL;
            float const cy = level.blight.bounds.min.y + (float)y * WC3_BLIGHT_PATH_CELL;
            uint8_t flags = 0;
            sample.x = cx + 0.5f * WC3_BLIGHT_PATH_CELL, sample.y = cy + 0.5f * WC3_BLIGHT_PATH_CELL;
            if (!CM_GetPathingFlagsAt(&sample, &flags))
                unavailable++;
            else if (flags & WC3_PATH_BLIGHTED)
                G_SetBlightCorner(cx, cy, &MAKE(blightPaint_t, .add = true));
        }
    BLIGHT_LOG("grid init dimensions=%ux%u cells=%u unavailable=%u\n",
            (unsigned)level.blight.width, (unsigned)level.blight.height,
            (unsigned)cells, (unsigned)unavailable);
    if (unavailable)
        fprintf(stderr, "G_BlightInit: pathing flags unavailable for %u Blight corners; leaving them clear\n",
                (unsigned)unavailable);
}

bool G_IsPointBlighted(vec2_t const *point) {
    terrainMask_t const mask = { .width = level.blight.width, .height = level.blight.height,
                                 .origin = level.blight.bounds.min, .cell_size = WC3_BLIGHT_PATH_CELL,
                                 .cells = level.blight.cells };
    return point && WC3_IsBlightedAt(&mask, point);
}

void G_SetBlightPoint(vec2_t const *point, bool add) {
    int32_t i, j;
    uint32_t changed;
    if (!point || !level.blight.cells) return;
    /* Fix (#932): 1.29.2 takes corner (int)(p / 128 + 0.5) on each axis, a C cast, so a point west or south of world 0
     * moves one corner up, even one on a corner (blight-grid.j); this took the corner below the point. */
    i = (int32_t)(point->x / WC3_BLIGHT_TERRAIN_CELL + 0.5f); j = (int32_t)(point->y / WC3_BLIGHT_TERRAIN_CELL + 0.5f);
    changed = G_SetBlightCornerAt(i, j, &MAKE(blightPaint_t, .add = add, .mask = G_BlightConnectedMask()));
    if (add && changed)
        G_BlightMarkBox(&MAKE(box2_t, .min = { (i - 1) * WC3_BLIGHT_TERRAIN_CELL, (j - 1) * WC3_BLIGHT_TERRAIN_CELL },
                              .max = { (i + 1) * WC3_BLIGHT_TERRAIN_CELL, (j + 1) * WC3_BLIGHT_TERRAIN_CELL }));
}

void G_SetBlightRadius(vec2_t const *point, float radius, bool add) {
    blightPaint_t paint = { .add = add };
    blightCircle_t c;
    int32_t lo, hi;
    uint32_t changed = 0;
    if (!point || !level.blight.cells || radius < 0.0f) return;
    /* Fix (#932): the corners 1.29.2 takes (G_BlightCircle); every corner within the radius of the point took a disc
     * one corner short at 192 and 256 and too wide at 128. */
    paint.mask = G_BlightConnectedMask(); c = G_BlightCircle(point, radius);
    for (int32_t j = c.cy - c.n; j <= G_BlightTopRow(&c, add); j++)
        if (G_BlightCircleSpan(&c, j, &lo, &hi))
            for (int32_t i = lo; i <= hi; i++) changed += G_SetBlightCornerAt(i, j, &paint);
    if (add && changed)
        G_BlightMarkCircle(&MAKE(vec2_t, c.cx * WC3_BLIGHT_TERRAIN_CELL, c.cy * WC3_BLIGHT_TERRAIN_CELL),
                           (float)c.n * WC3_BLIGHT_TERRAIN_CELL);
}

/* The circles of the living Abli sources that create Blight and reach the area: the corners a dispel there keeps.
 * Gathered once a dispel, as a dispel step walks up to a hundred corners. A unit RemoveUnit took this frame still
 * counts until the frame's deferred frees, as in 1.29.2 (#984). */
static uint32_t G_BlightKeepers(blightCircle_t const *area, blightCircle_t *out) {
    uint32_t count = 0;
    FILTER_EDICTS(source, source->inuse && !M_IsDead(source)) {
        blightGrowth_t const *growth = G_GetBlightGrowth(source);
        blightCircle_t c;
        if (!growth || !growth->ability || growth->radius <= 0.0f ||
            !G_IsUnitAbilityAvailable(source, growth->ability) ||
            /* Retail Bli2 (DataB) selects Creates Blight; Abds/Abdl (DataB=0) must not protect corners. */
            S_SpellData(growth->ability, MAX(1u, G_UnitAbilityLevel(source, growth->ability)), 2) == 0.0f)
            continue;
        c = G_BlightCircle(&source->s.origin2, growth->radius);
        if (abs(c.cx - area->cx) <= c.n + area->n && abs(c.cy - area->cy) <= c.n + area->n) out[count++] = c;
    }
    return count;
}

/* Dispel clears loose Blight over the corners a SetBlight of its radius would take, keeping the corners a living
 * Abli source that creates Blight still paints and the tiles round them (create-dispel-grid.j's living-kept, #1029):
 * magical dispel, and the steps of Blight Dispel (Abds, Abdl). The
 * raster has no source provenance, so unmaintained pre-placed Blight shares the loose-blight rule; strict Sacrificial
 * Skull-only removal needs authored source tracking. */
void G_DispelBlightRadius(vec2_t const *point, float radius) {
    static blightCircle_t keepers[MAX_ENTITIES]; // one per edict at most; static, as a dispel runs on the game thread
    blightPaint_t paint = { .keep = keepers };
    blightCircle_t c;
    int32_t lo, hi;
    if (!point || !level.blight.cells || !(radius >= 0.0f)) return;
    paint.mask = G_BlightConnectedMask(); c = G_BlightCircle(point, radius); paint.kept = G_BlightKeepers(&c, keepers);
    for (int32_t j = c.cy - c.n; j <= G_BlightTopRow(&c, false); j++)
        if (G_BlightCircleSpan(&c, j, &lo, &hi))
            for (int32_t i = lo; i <= hi; i++)
                if (!G_BlightCornerKept(keepers, paint.kept, i, j)) G_SetBlightCornerAt(i, j, &paint);
}

void G_SetBlightRect(box2_t const *rect, bool add) {
    blightPaint_t paint = { .add = add };
    float min_x, min_y;
    uint32_t changed = 0;
    if (!rect || !level.blight.cells) return;
    paint.mask = G_BlightConnectedMask();
    min_x = G_SnapBlightCorner(rect->min.x, level.blight.bounds.min.x);
    min_y = G_SnapBlightCorner(rect->min.y, level.blight.bounds.min.y);
    for (float y = min_y; y <= rect->max.y; y += WC3_BLIGHT_TERRAIN_CELL)
        for (float x = min_x; x <= rect->max.x; x += WC3_BLIGHT_TERRAIN_CELL)
            if (x >= rect->min.x && y >= rect->min.y)
                changed += G_SetBlightCorner(x, y, &paint);
    if (add && changed)
        G_BlightMarkBox(&MAKE(box2_t, .min = { G_NearestBlightCorner(rect->min.x), G_NearestBlightCorner(rect->min.y) },
                              .max = { G_NearestBlightCorner(rect->max.x), G_NearestBlightCorner(rect->max.y) }));
}

uint32_t G_GetBlightStateSize(void) { return level.blight.cells ? G_BlightCellCount() : 0; }

bool G_GetBlightState(uint8_t *out, uint32_t size) {
    uint32_t const expected = G_GetBlightStateSize();
    if (size != expected || (size && !out)) return false;
    if (size) memcpy(out, level.blight.cells, size);
    return true;
}

bool G_SetBlightState(uint8_t const *data, uint32_t size) {
    uint32_t const expected = G_GetBlightStateSize();
    uint32_t const mask = G_BlightConnectedMask();
    if (size != expected || (size && !data)) return false;
    if (size) memcpy(level.blight.cells, data, size);
    if (level.blight.dirty_rows) FOR_LOOP(y, level.blight.height) level.blight.dirty_rows[y] |= mask;
    return true;
}

void G_BlightMarkClientFull(edict_t *ent) {
    uint32_t player;
    if (!ent || !ent->client || !level.blight.dirty_rows) return;
    player = ent->client->ps.number;
    if (player >= MAX_PLAYERS) return;
    FOR_LOOP(y, level.blight.height) level.blight.dirty_rows[y] |= 1u << player;
    level.blight.sweep_row[player] = 0;
}

static bool G_BlightSweepDue(uint32_t player) {
    (void)player;
    if (!level.blight.width || !level.blight.height) return false;
    if (level.framenum == 0 || level.framenum % BLIGHT_SWEEP_INTERVAL) return false;
    return true;
}

bool G_BlightDatagramPending(edict_t *ent) {
    uint32_t player;
    if (!ent || !ent->client || !level.blight.dirty_rows) return false;
    player = ent->client->ps.number;
    if (player >= MAX_PLAYERS) return false;
    FOR_LOOP(y, level.blight.height) if (level.blight.dirty_rows[y] & (1u << player)) return true;
    return G_BlightSweepDue(player);
}

typedef struct { uint32_t first_row, width; } blightPackCtx_t;

static uint8_t G_BlightPackBit(uint32_t index, void *ctx) {
    blightPackCtx_t *c = ctx;
    return level.blight.cells[c->first_row * c->width + index] ? 1 : 0;
}

/* Select the longest row-aligned payload without retrying compression for each
 * row removed from an oversized dirty/sweep band. We incrementally produce the
 * same RLE bytes as MSG_EncodeRLE and remember the last complete row that
 * leaves room for the pending final run byte. If bitpacking fits more rows,
 * overwrite that tentative RLE with the existing bitpack escape instead.
 * Thus row count and wire bytes match the former shrink-and-retry loop. */
static uint32_t G_BlightPackRows(uint8_t *out, uint32_t capacity, uint32_t first_row,
    uint32_t max_rows, uint32_t *packed_rows) {
    uint32_t used = 0, best_used = 0, best_rows = 0, bitpack_rows;
    uint8_t value = 0, run = 0, best_run = 0;
    bool started = false;

    *packed_rows = 0;
    if (!out || !level.blight.cells || !level.blight.width || !max_rows || capacity < 2) return 0;
    /* Bitpack uses one marker byte followed by LSB-first bits. Calculate in
     * 64 bits so large synthetic maps cannot overflow the row fit limit. */
    bitpack_rows = (uint32_t)MIN((uint64_t)max_rows,
        ((uint64_t)(capacity - 1) * 8) / level.blight.width);

    for (uint32_t row = 0; row < max_rows; row++) {
        uint32_t const row_base = (first_row + row) * level.blight.width;
        FOR_LOOP(x, level.blight.width) {
            uint8_t const bit = level.blight.cells[row_base + x] ? 1 : 0;
            if (!started) {
                out[used++] = bit;
                value = bit;
                run = 1;
                started = true;
            } else if (bit == value) {
                if (run == 255) {
                    if (used >= capacity) goto select;
                    out[used++] = 255;
                    run = 0;
                }
                run++;
            } else {
                if (used >= capacity) goto select;
                out[used++] = run;
                if (run == 255) {
                    if (used >= capacity) goto select;
                    out[used++] = 0;
                }
                value = bit;
                run = 1;
            }
            /* One more byte is required to terminate the current run. Once
             * that cannot fit, no longer prefix can fit RLE either. */
            if (used >= capacity) goto select;
        }
        best_rows = row + 1;
        best_used = used;
        best_run = run;
    }
select:
    if (best_rows && best_rows >= bitpack_rows) {
        out[best_used] = best_run;
        *packed_rows = best_rows;
        return best_used + 1;
    }
    if (bitpack_rows) {
        blightPackCtx_t c = { first_row, level.blight.width };
        uint32_t const bits = bitpack_rows * level.blight.width;
        uint32_t const n = MSG_EncodeBitpack(out, capacity, bits, G_BlightPackBit, &c);
        if (n) *packed_rows = bitpack_rows;
        return n;
    }
    return 0;
}

uint32_t G_BlightWriteDatagram(edict_t *ent, uint8_t *data, uint32_t size) {
    uint32_t player, first = 0, rows, max_rows, available, payload_bytes;
    terrainMaskChunk_t chunk;
    uint8_t *payload;
    bool sweep = false;

    /* Smallest RLE payload is [init][run]. */
    if (!data || !G_BlightDatagramPending(ent) || size < sizeof(chunk) + 2) return 0;
    player = ent->client->ps.number;
    while (first < level.blight.height && !(level.blight.dirty_rows[first] & (1u << player))) first++;
    if (first < level.blight.height) {
        available = size - sizeof(chunk);
        /* Choose the largest contiguous dirty prefix that fits this packet. */
        max_rows = level.blight.height - first;
        if (!max_rows) return 0;
        rows = 1;
        while (rows < max_rows && (level.blight.dirty_rows[first + rows] & (1u << player))) rows++;
    } else {
        if (!G_BlightSweepDue(player)) return 0;
        first = level.blight.sweep_row[player] % level.blight.height;
        available = MIN(size - sizeof(chunk), BLIGHT_SWEEP_BYTES);
        /* Sweep bands have their own smaller payload reservation. */
        max_rows = level.blight.height - first;
        if (!max_rows) { level.blight.sweep_row[player] = 0; return 0; }
        rows = max_rows;
        sweep = true;
    }
    payload = data + sizeof(chunk);
    /* The chunk encodes a uint16_t payload length. Cap even oversized caller
     * reservations without changing the terrain-mask wire format. */
    available = MIN(available, (uint32_t)UINT16_MAX);
    payload_bytes = G_BlightPackRows(payload, available, first, rows, &rows);
    if (!payload_bytes) return 0;
    chunk = (terrainMaskChunk_t){
        .width = (uint16_t)level.blight.width, .height = (uint16_t)level.blight.height,
        .first_row = (uint16_t)first, .row_count = (uint16_t)rows,
        .payload_bytes = (uint16_t)payload_bytes, .reserved = 0,
        .min_x = level.blight.bounds.min.x, .min_y = level.blight.bounds.min.y,
        .cell_size = WC3_BLIGHT_PATH_CELL,
    };
    memcpy(data, &chunk, sizeof(chunk));
    if (sweep) level.blight.sweep_row[player] = (first + rows) % level.blight.height;
    else FOR_LOOP(y, rows) level.blight.dirty_rows[first + y] &= ~(1u << player);
    BLIGHT_LOG("datagram player=%u rows=%u..%u payload=%u sweep=%u\n",
            (unsigned)player, (unsigned)first, (unsigned)(first + rows - 1),
            (unsigned)payload_bytes, (unsigned)sweep);
    return sizeof(chunk) + payload_bytes;
}
