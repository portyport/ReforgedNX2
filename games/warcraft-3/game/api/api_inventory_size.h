#ifndef api_inventory_size_h
#define api_inventory_size_h

#include "jass/jass.h"
#include "units/inventory_size.h"

/* OwwSetUnitInventorySize(whichUnit, slots), beyond retail (#2141): the unit's inventory holds `slots` items, up to
 * MAX_INVENTORY, 0 handing it back to its inventory ability. Returns the slots the unit now has: its old count on a
 * melee map, which refuses the native, and 0 for a unit without an inventory. */
uint32_t OwwSetUnitInventorySize(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    int32_t const slots = jass_checkinteger(j, 2);
    return jass_pushinteger(j, unit ? (int32_t)G_SetUnitInventorySize(unit, slots) : 0);
}

#endif
