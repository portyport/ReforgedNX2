/* The ground a map's script paints while the game runs (SetTerrainType).
 *
 * The collision world holds the painted ground, so the scripts read it back; each player's client is sent the corners
 * that changed (svc_ground) and its renderer bakes those places again. Only the picture changes: what may walk or
 * build there is SetTerrainPathable's. */
#include "g_ground.h"
#include "games/warcraft-3/common/terrain.h"

#define CELLS_PER_MESSAGE 2048u // corners a player is sent in one server frame, 12 KB; the rest follow in the next ones
#define BRUSH_LIMIT 64 // corners from the middle; past any brush a map has

typedef struct {
    groundCell_t cell;
    uint32_t owed; /* bits of the clients that have it not yet */
} paintedCell_t;

static struct {
    paintedCell_t *cells;
    uint32_t count, room;
    uint32_t *place;     /* by corner of the map: its place in cells + 1, 0 for none */
    uint32_t width, height;
    uint32_t reset, pending; /* bits of clients */
    uint32_t seed;
} paint;

_Static_assert(MAX_CLIENTS <= 32, "a client is one bit of paintedCell_t.owed");

void G_ClearGround(void) {
    bool const painted = paint.count || paint.reset;
    SAFE_DELETE(paint.cells, gi.MemFree);
    SAFE_DELETE(paint.place, gi.MemFree);
    memset(&paint, 0, sizeof(paint));
    if (painted) paint.reset = paint.pending = ~0u; /* a client may keep the map drawn when it starts again */
}

static bool G_GroundRoom(void) {
    war3map_t const *const map = world.map;
    if (!paint.place) {
        if (!map || !map->width || !map->height) return false;
        paint.width = map->width, paint.height = map->height;
        paint.place = gi.MemAlloc((long)(paint.width * paint.height * sizeof(*paint.place)));
        memset(paint.place, 0, paint.width * paint.height * sizeof(*paint.place));
    }
    if (paint.count < paint.room) return true;
    uint32_t const room = paint.room ? paint.room * 2 : 256;
    paintedCell_t *const cells = gi.MemAlloc((long)(room * sizeof(*cells)));
    if (paint.count) memcpy(cells, paint.cells, paint.count * sizeof(*cells));
    SAFE_DELETE(paint.cells, gi.MemFree);
    paint.cells = cells, paint.room = room;
    return true;
}

static void G_PaintCell(groundCell_t const *cell) {
    if (!G_GroundRoom() || cell->x >= paint.width || cell->y >= paint.height || !CM_W3PaintGround(cell)) return;
    uint32_t *const place = paint.place + cell->x + cell->y * paint.width;
    if (!*place) *place = ++paint.count;
    paint.cells[*place - 1] = (paintedCell_t){ .cell = *cell, .owed = ~0u };
    paint.pending = ~0u;
}

/* A texture's cells as World Editor's brush draws them: the first column of an extended tile and the two plain ones
 * mostly, the last column hardly ever. The draw has its own seed, so it never moves GetRandomInt's. */
static uint8_t G_DrawGroundCell(void) {
    static uint8_t const weights[4] = { 85, 10, 4, 1 };
    paint.seed = paint.seed * 1664525u + 1013904223u;
    uint32_t pick = (paint.seed >> 8) % (4 * (85 + 10 + 4 + 1) + 2 * 85), id = 0;
    while (id < 16 && pick >= weights[id % 4]) pick -= weights[id++ % 4];
    return (uint8_t)(id < 16 ? id : 16 + (pick >= 85));
}

/* TODO: the brush's sizes and the round one's corners past size 1, which is all the shipped maps use, are not measured
 * in the game. */
void G_PaintGround(vec2_t const *point, groundBrush_t const *brush) {
    int const ground = CM_W3GroundIndex(brush->type), reach = MIN(MAX(brush->size, 1) - 1, BRUSH_LIMIT);
    uint32_t cx, cy;
    if (ground < 0) {
        static uint32_t told;
        if (told != brush->type) fprintf(stderr, "WC3: SetTerrainType: the map has no ground %.4s\n", (char const *)&brush->type);
        told = brush->type;
        return;
    }
    if (!CM_W3GroundCell(point, &cx, &cy)) return;
    for (int dy = -reach; dy <= reach; dy++) for (int dx = -reach; dx <= reach; dx++) {
        int const x = (int)cx + dx, y = (int)cy + dy;
        if (x < 0 || y < 0 || (!brush->square && dx * dx + dy * dy > reach * reach)) continue;
        G_PaintCell(&(groundCell_t){ .x = (uint16_t)x, .y = (uint16_t)y, .ground = (uint8_t)ground,
                                     .variation = brush->variation < 0 ? G_DrawGroundCell() : (uint8_t)(brush->variation & 31) });
    }
}

/* One message of the corners that have a bit of mask, from *next on; false when it was the last. */
static bool G_WriteGroundCells(edict_t *ent, uint32_t mask, bool reset, uint32_t *next) {
    int32_t const op = svc_ground, first = reset;
    uint32_t taken = 0, end = *next;
    for (; end < paint.count && taken < CELLS_PER_MESSAGE; end++) taken += (paint.cells[end].owed & mask) != 0;
    if (!taken && !reset) return *next = end, false;
    gi.Write(PF_BYTE, &op);
    gi.Write(PF_BYTE, &first);
    gi.Write(PF_SHORT, &(int32_t){ (int32_t)taken });
    for (uint32_t i = *next; i < end; i++) {
        groundCell_t const *const cell = &paint.cells[i].cell;
        if (!(paint.cells[i].owed & mask)) continue;
        gi.Write(PF_SHORT, &(int32_t){ cell->x });
        gi.Write(PF_SHORT, &(int32_t){ cell->y });
        gi.Write(PF_BYTE, &(int32_t){ cell->ground });
        gi.Write(PF_BYTE, &(int32_t){ cell->variation });
    }
    gi.unicast(ent);
    *next = end;
    return end < paint.count;
}

void G_SendGround(void) {
    if (!paint.pending) return;
    FOR_LOOP(i, MIN(game.max_clients, MAX_CLIENTS)) {
        gameClient_t const *const client = game.clients + i;
        uint32_t const bit = 1u << i;
        if (!(paint.pending & bit) || !client->connected) continue;
        edict_t *const ent = G_GetPlayerEntityByNumber(client->ps.number);
        if (!ent || ent->client != client) continue;
        uint32_t next = 0;
        if (!G_WriteGroundCells(ent, bit, (paint.reset & bit) != 0, &next)) paint.pending &= ~bit;
        FOR_LOOP(k, next) paint.cells[k].owed &= ~bit;
        paint.reset &= ~bit;
    }
}

void G_ResendGround(edict_t *ent) {
    uint32_t const index = ent->client ? (uint32_t)(ent->client - game.clients) : MAX_CLIENTS;
    if (index >= MIN(game.max_clients, MAX_CLIENTS) || !paint.count) return;
    FOR_LOOP(i, paint.count) paint.cells[i].owed |= 1u << index;
    paint.pending |= 1u << index, paint.reset |= 1u << index;
}

/* TODO: what a client is still owed goes out again after this; it is the same ground. */
void G_WriteGround(edict_t *ent) {
    uint32_t next = 0;
    bool more = true;
    FOR_LOOP(i, paint.count) paint.cells[i].owed |= 1u << 31;
    if (paint.count) for (bool reset = true; more; reset = false) more = G_WriteGroundCells(ent, 1u << 31, reset, &next);
}

bool G_SaveGround(FILE *f) {
    if (fwrite(&paint.count, sizeof(paint.count), 1, f) != 1 || fwrite(&paint.seed, sizeof(paint.seed), 1, f) != 1)
        return false;
    FOR_LOOP(i, paint.count) if (fwrite(&paint.cells[i].cell, sizeof(groundCell_t), 1, f) != 1) return false;
    return true;
}

bool G_LoadGround(FILE *f) {
    uint32_t count, seed;
    G_ClearGround();
    if (fread(&count, sizeof(count), 1, f) != 1 || fread(&seed, sizeof(seed), 1, f) != 1 || count > 1u << 20) return false;
    FOR_LOOP(i, count) {
        groundCell_t cell;
        if (fread(&cell, sizeof(cell), 1, f) != 1 || (world.map && cell.ground >= world.map->num_grounds)) return false;
        G_PaintCell(&cell);
    }
    paint.seed = seed, paint.reset = paint.pending = ~0u;
    return true;
}
