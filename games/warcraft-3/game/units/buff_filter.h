#ifndef WC3_BUFF_FILTER_H
#define WC3_BUFF_FILTER_H

#include "g_local.h"

/* The buffs a script counts and takes away (buff_filter.c, docs/games/warcraft-3/status-effects.md, "The buffs a script
 * takes"). `sides` and `kinds` are the WC3_STATUS_BUFF_* flags that the natives' first four booleans ask for. */
typedef struct {
    uint32_t sides, kinds;
    bool timed_life, aura, auto_dispel;
} buffFilter_t;

int32_t G_CountBuffs(edict_t *unit, buffFilter_t const *filter);
void G_RemoveBuffs(edict_t *unit, buffFilter_t const *filter);
heroabilitystatus_t *G_UnitBuff(edict_t *unit, uint32_t buff);
bool G_RemoveUnitBuff(edict_t *unit, uint32_t buff); // UnitRemoveAbility of a buff; false when the unit has none
bool G_TakeTimedLife(edict_t *unit); // false when the unit has none

#endif
