#include "g_local.h"
#include "unit_state_death.h"
#include "skills/s_skills.h"
#include "units/death_timing.h"
#include "units/leave_orders.h"

/* The events of a unit's death in 1.29.2's order, whoever kills it and whatever a map registered first: its widget's,
 * which names no dying unit and no killer, then "undefend" reading level 1 (#3199), then the player's and the unit's own
 * with the killer. Ours had no widget's, and only a script's kill told the player before the unit. */
void G_PublishUnitDeath(edict_t *unit, edict_t *killer) {
    G_PublishEvent(unit, EVENT_WIDGET_DEATH);
    G_PublishLeaveOrders(unit);
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_DEATH, killer);
    G_PublishEventWithSource(unit, EVENT_UNIT_DEATH, killer);
}

/* 1.29.2 takes a removed unit's life once the script is over and reports that as its widget's death, a corpse's again,
 * and never as the unit's or its player's. A living one's off orders come with it, reading level 1 and life 0 (#3199).
 * Ours freed it without a death, so a map that counts by TriggerRegisterDeathEvent missed it. */
void G_PublishRemovedUnitDeath(edict_t *unit) {
    bool const living = !M_IsDead(unit);
    G_SetHealth(unit, 0.0f);
    G_PublishEvent(unit, EVENT_WIDGET_DEATH);
    if (living) G_PublishLeaveOrders(unit);
}

void G_RunJassUnitDeathEventsNow(edict_t *unit, uint32_t first) {
    /* The unit's death callback publishes its events together, and may skip them for reincarnation. */
    for (uint32_t n = MAX(first, level.events.read); n < level.events.write; n++) {
        gameEvent_t const *event = G_QueuedEvent(n);
        if (event->edict != unit || event->type != EVENT_WIDGET_DEATH) continue;
        S_AttackScriptDeath(unit, n);
        break;
    }
    G_RunEventsNow();
}

void G_JassUnitStateDeath(edict_t *unit) {
    uint32_t const start = level.events.write;
    G_SetHealth(unit, 0.0f);
    unit->die(unit, NULL);
    if ((unit->s.flags & EF_FOW_BLOCKER) && M_IsDead(unit)) G_FowMarkBlockersDirty();
    G_RunJassUnitDeathEventsNow(unit, start);
}

/* 1.29.2 takes no more than the unit's most: 9999 read back 420 on a Footman (item-life.j). */
void G_JassSetUnitLife(edict_t *unit, float value) {
    float const clamped = MIN(unit->health.max_value, value);
    bool const was_dead = M_IsDead(unit);
    if (!was_dead && clamped < UNIT_MIN_LIFE && unit->die) {
        G_JassUnitStateDeath(unit);
        return;
    }
    G_SetHealth(unit, clamped);
    if ((unit->s.flags & EF_FOW_BLOCKER) && was_dead != M_IsDead(unit)) G_FowMarkBlockersDirty();
}
