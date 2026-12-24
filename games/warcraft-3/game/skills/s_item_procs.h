#ifndef s_item_procs_h
#define s_item_procs_h

#include "../g_local.h"

/* A blow landed on `target`: the attacker's Aoas items answer it and then the target's Atds items. `critical`: it was
 * a critical strike. Either unit may be dead or gone afterwards. */
void S_ItemProcsOnHit(edict_t *attacker, edict_t *target, bool critical);
void S_ItemProcsOnCast(edict_t *caster); /* Asas: a spell of the unit's own, not an item's, took effect */

#endif
