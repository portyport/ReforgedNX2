#ifndef SCRIPT_UNIT_STATE_DEATH_H
#define SCRIPT_UNIT_STATE_DEATH_H

#include "g_local.h"

/* The events of a death (unit_state_death.c, docs/games/warcraft-3/widget-death-events.md). */

/* One of a dying widget's events: they outlive a RemoveUnit that follows the kill. */
static inline bool G_IsDeathEvent(EVENTTYPE type) {
    return type == EVENT_WIDGET_DEATH || type == EVENT_PLAYER_UNIT_DEATH || type == EVENT_UNIT_DEATH;
}

/* An event of a unit's own that it still raises once RemoveUnit took it: its death, its bag's drops and, of its orders,
 * its toggles' off ones (G_LeaveOrderEvent). A trigger on the unit itself heard only the death (remove-own-events.j). */
static inline bool G_RemovedUnitRaises(EVENTTYPE type) {
    return G_IsDeathEvent(type) || type == EVENT_UNIT_DROP_ITEM || type == EVENT_UNIT_ISSUED_ORDER;
}

void G_PublishUnitDeath(edict_t *unit, edict_t *killer);

/* Ends the life of a unit RemoveUnit takes and reports it, before the unit is freed. */
void G_PublishRemovedUnitDeath(edict_t *unit);

/* The triggers of a native's kill have run when it returns. `first` is the queue's end before the kill. */
void G_RunJassUnitDeathEventsNow(edict_t *unit, uint32_t first);

/* Finish a death caused by a JASS life or maximum-life write before the setter returns. */
void G_JassUnitStateDeath(edict_t *unit);

/* Apply a clamped JASS unit-life write, invoking death under UNIT_MIN_LIFE. */
void G_JassSetUnitLife(edict_t *unit, float value);

#endif
