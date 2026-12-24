/* The ground a map's script paints while the game runs (docs/games/warcraft-3/terrain-tiles-and-water.md#painted-ground).
 * What comes before the renderer has the map waits here. */
#include "cl_ground.h"

static struct {
    groundCell_t *cells;
    uint32_t count;
    bool registered; /* the renderer has the map */
} waiting_ground;

void CL_ClearGround(void) {
    SAFE_DELETE(waiting_ground.cells, MemFree);
    waiting_ground.count = 0;
}

void CL_GroundMap(bool registered) {
    waiting_ground.registered = registered;
    if (!registered) return;
    if (waiting_ground.count && re.PaintGround) re.PaintGround(waiting_ground.cells, waiting_ground.count, false);
    CL_ClearGround();
}

void CL_ParseGround(sizeBuf_t *msg) {
    bool const reset = MSG_ReadByte(msg) > 0;
    uint32_t const count = (uint16_t)MSG_ReadShort(msg);
    if (msg->readcount > msg->cursize || count * GROUND_CELL_WIRE > msg->cursize - msg->readcount) {
        fprintf(stderr, "CL_ParseGround: malformed message\n");
        msg->readcount = msg->cursize;
        return;
    }
    if (reset) waiting_ground.count = 0;
    groundCell_t *const cells = MemAlloc((long)((waiting_ground.count + count + 1) * sizeof(*cells)));
    if (waiting_ground.count) memcpy(cells, waiting_ground.cells, waiting_ground.count * sizeof(*cells));
    FOR_LOOP(i, count) {
        groundCell_t *const cell = cells + waiting_ground.count++;
        cell->x = (uint16_t)MSG_ReadShort(msg), cell->y = (uint16_t)MSG_ReadShort(msg);
        cell->ground = (uint8_t)MSG_ReadByte(msg), cell->variation = (uint8_t)MSG_ReadByte(msg);
    }
    SAFE_DELETE(waiting_ground.cells, MemFree);
    waiting_ground.cells = cells;
    if (!waiting_ground.registered) return;
    if (reset && re.PaintGround) re.PaintGround(NULL, 0, true);
    CL_GroundMap(true);
}
