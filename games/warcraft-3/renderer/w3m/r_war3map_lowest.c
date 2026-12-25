/* r_war3map_lowest.c - how low the ground of an area may lie, for the shadows that end on it (r_shadow.c). It is asked for
 * every caster of a view, so the lowest corner of each square of tiles is kept until the next view. */
#include "r_war3map.h"
#include "renderer/r_game.h"

#define LOWEST_TILES 4 // tiles along the side of a square
#define LOWEST_SPARE 8.0f // world units below its corners that ground is still taken to be

static struct {
    float *low;     /* of each square */
    uint32_t *view; /* that it was found for */
    uint32_t room, now;
} lowest;

void R_LowestGroundBegin(void) { lowest.now++; }

void R_ShutdownLowestGround(void) {
    SAFE_DELETE(lowest.low, ri.MemFree);
    SAFE_DELETE(lowest.view, ri.MemFree);
    lowest.room = 0;
}

static float R_LowestOfSquare(war3map_t const *map, uint32_t sx, uint32_t sy) {
    float low = 1e30f;
    for (uint32_t y = sy * LOWEST_TILES; y <= MIN((sy + 1) * LOWEST_TILES, map->height - 1); y++)
        for (uint32_t x = sx * LOWEST_TILES; x <= MIN((sx + 1) * LOWEST_TILES, map->width - 1); x++) {
            float const lift = w3_terrain_offsets_active ? R_W3TerrainOffsetAtPoint(map->center.x + x * TILE_SIZE, map->center.y + y * TILE_SIZE) : 0.0f;
            low = MIN(low, GetWar3MapVertexHeight(GetWar3MapVertex(map, x, y)) + lift);
        }
    return low - LOWEST_SPARE;
}

static uint32_t R_SquareAt(float at, float from, uint32_t squares) {
    float const square = floorf((at - from) / (TILE_SIZE * LOWEST_TILES));
    return square <= 0.0f ? 0 : square >= (float)(squares - 1) ? squares - 1 : (uint32_t)square;
}

float R_LowestGround(box2_t const *area) {
    war3map_t const *map = tr.world;
    float low = 1e30f;
    if (!map || !map->vertices || map->width < 2 || map->height < 2) return -1e30f;
    uint32_t const wide = (map->width - 2) / LOWEST_TILES + 1, high = (map->height - 2) / LOWEST_TILES + 1;
    if (lowest.room < wide * high) {
        R_ShutdownLowestGround();
        lowest.room = wide * high;
        lowest.low = ri.MemAlloc((long)(lowest.room * sizeof(*lowest.low)));
        lowest.view = ri.MemAlloc((long)(lowest.room * sizeof(*lowest.view)));
        memset(lowest.view, 0, lowest.room * sizeof(*lowest.view));
        lowest.now = MAX(lowest.now, 1u);
    }
    uint32_t const x1 = R_SquareAt(area->max.x, map->center.x, wide), y1 = R_SquareAt(area->max.y, map->center.y, high);
    for (uint32_t y = R_SquareAt(area->min.y, map->center.y, high); y <= y1; y++)
        for (uint32_t x = R_SquareAt(area->min.x, map->center.x, wide); x <= x1; x++) {
            uint32_t const i = y * wide + x;
            if (lowest.view[i] != lowest.now) lowest.view[i] = lowest.now, lowest.low[i] = R_LowestOfSquare(map, x, y);
            low = MIN(low, lowest.low[i]);
        }
    return low;
}
