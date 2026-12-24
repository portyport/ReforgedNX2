#ifndef item_stack_h
#define item_stack_h

#include "../g_local.h"

/* The carried item whose place still has room for the item's charges, NULL without one. */
edict_t *G_ItemStackFor(edict_t const *unit, edict_t const *item);
/* A new item of the type would go into the unit's stacks whole: a shop can sell it to a full inventory. */
bool G_ItemTypeStacks(edict_t const *unit, uint32_t class_id, ItemData_t const *data);
/* Gives the item's charges to the unit's stacks of it. The item that took the last ones in; NULL when some are left. */
edict_t *G_StackItem(edict_t *unit, edict_t *item);
void G_PublishAbsorbed(edict_t *unit, edict_t *item, edict_t *absorbing); /* the pickup events of an item that is gone */

#endif
