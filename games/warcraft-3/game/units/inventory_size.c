/*
 * inventory_size.c — a unit's inventory past retail's six slots, for custom maps that ask (#2141).
 *
 * 1.29.2 holds at most six items: the World Editor caps the inventory ability's inv1 at six and the game never
 * shows more. Open Work Work lets a custom map give one unit up to MAX_INVENTORY slots with the beyond-retail native
 * OwwSetUnitInventorySize (Scripts\common.txt). A melee map refuses it, so melee and every map that does not call it
 * play with retail's slots. The size lives in the unit's inventory_t and the save keeps it with the raw record.
 */
#include "units/inventory_size.h"

/* The script's size, while the unit has an inventory ability to resize; the ability's own slots otherwise. */
uint32_t G_InventoryCapacity(edict_t const *unit) {
    uint32_t const slots = G_InventoryAbilitySlots(unit);
    return slots && unit->inventory && unit->inventory->size ? unit->inventory->size : slots;
}

/* An item in the bag does nothing, a worn one all it can. Those lie past the inventory's own places, so whoever looks
 * for an item with some ability goes through these; the places in between are empty. */
uint32_t G_EffectSlots(edict_t const *unit) {
    FOR_LOOP(i, WORN_SLOTS) if (G_InventoryItem(unit, FIRST_WORN + i)) return FIRST_BAG;
    return G_InventoryCapacity(unit);
}

/* Gives the unit `slots` slots (0: its ability's) and returns what it now has. Items in slots the unit loses drop at
 * its feet, as UnitRemoveItemFromSlot drops them, before the size shrinks: a slot past the size is out of every
 * order's and native's reach, so an item kept there would be lost to the player. */
uint32_t G_SetUnitInventorySize(edict_t *unit, int32_t slots) {
    uint32_t const base = G_InventoryAbilitySlots(unit);
    uint32_t size;

    if (!base) return 0;
    if (level.mapinfo && (level.mapinfo->flags & melee_map)) {
        fprintf(stderr, "OwwSetUnitInventorySize: refused on a melee map; %.4s keeps %u slots\n",
                (char const *)&unit->class_id, (unsigned)G_InventoryCapacity(unit));
        return G_InventoryCapacity(unit);
    }
    if (slots < 0 || slots > MAX_INVENTORY)
        fprintf(stderr, "OwwSetUnitInventorySize: %ld slots for %.4s clamped to 0..%d\n", (long)slots,
                (char const *)&unit->class_id, MAX_INVENTORY);
    size = (uint32_t)MIN(MAX(slots, 0), MAX_INVENTORY);
    for (uint32_t slot = size ? size : base; slot < MAX_INVENTORY; slot++) {
        if (G_InventoryItem(unit, slot) && !G_DropItemAtScripted(unit, slot, &unit->s.origin2))
            fprintf(stderr, "OwwSetUnitInventorySize: %.4s could not drop the item in slot %u\n",
                    (char const *)&unit->class_id, (unsigned)slot);
    }
    G_InitInventory(unit);
    unit->inventory->size = (uint8_t)size;
    G_RefreshInventoryUI(unit);
    return G_InventoryCapacity(unit);
}
