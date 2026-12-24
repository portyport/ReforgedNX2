/*
 * hud_inventory_grid.c — where each inventory button sits on the console (docs/games/warcraft-3/inventory-size.md).
 *
 * Six slots or fewer keep 1.29.2's two columns of three bays, the sockets the console art paints. A custom map's
 * larger inventory (OwwSetUnitInventorySize, #2141) lays its slots out in three columns inside the same block, row by
 * row as retail numbers them: three rows for seven to nine slots, four for ten to twelve. No FDF names these native
 * buttons, so the values are inline (ui.md).
 */
#include "hud_local.h"

invSlotRect_t HUD_InventorySlotRect(uint32_t slot, uint32_t capacity) {
    /* The classic block: two 0.033 bays, 0.0394 apart across and 0.0384 down, from the first bay's top left. */
    float const x0 = UI_BASE_WIDTH * 0.5f + 0.1315f - 0.0165f, y0 = UI_BASE_HEIGHT - 0.0971f - 0.0165f;
    float const w = 0.0394f + 0.033f, h = 2.0f * 0.0384f + 0.033f;
    uint32_t const rows = (capacity + 2) / 3;
    float cw, ch, size;

    if (capacity <= CLASSIC_INVENTORY)
        return (invSlotRect_t){ x0 + (float)(slot % 2) * 0.0394f, y0 + (float)(slot / 2) * 0.0384f, 0.033f };
    /* Square cells, 0.002 apart: 0.022 a side (about 40 pixels at 1080p), two thirds of a classic bay. */
    cw = w / 3.0f; ch = h / (float)rows; size = MIN(cw, ch) - 0.002f;
    return (invSlotRect_t){ x0 + (float)(slot % 3) * cw + (cw - size) * 0.5f,
                            y0 + (float)(slot / 3) * ch + (ch - size) * 0.5f, size };
}
