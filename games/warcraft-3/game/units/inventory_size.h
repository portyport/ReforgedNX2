#ifndef units_inventory_size_h
#define units_inventory_size_h

#include "g_local.h"

/* A custom map's inventories past six slots (#2141, docs/games/warcraft-3/inventory-size.md). The inventory ability
 * gives a unit its slots, never more than CLASSIC_INVENTORY; the beyond-retail native OwwSetUnitInventorySize puts
 * inventory_t.size over that, up to MAX_INVENTORY, on any map but a melee one. */
uint32_t G_InventoryAbilitySlots(edict_t const *unit); /* units/g_items.c */
uint32_t G_SetUnitInventorySize(edict_t *unit, int32_t slots);
bool G_MoveItemInInventory(edict_t *unit, edict_t *item, uint32_t slot);
void G_RefreshInventoryUI(edict_t *unit); /* units/g_items.c: re-sends the panel to every player selecting the unit */

#endif
