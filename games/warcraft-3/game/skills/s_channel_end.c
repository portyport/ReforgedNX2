#include "s_channel_end.h"
#include "s_skills.h"
#include "units/script_order.h"

#ifdef BZ_TESTS
void (*S_TestChannelEnd)(gameEvent_t const *event);
#endif

static bool channel_end_current(edict_t const *entity, uint32_t serial) {
    return entity && entity->inuse && entity->serial == serial && !G_IsDeferredFree(entity);
}

/* A nested order in the player listener completes before the unit listener
 * runs. Removal ends dispatch and prevents an outer order reaching a new unit. */
bool S_RunChannelEnd(channelEnd_t *cut) {
    static EVENTTYPE const scopes[] = { EVENT_PLAYER_UNIT_SPELL_ENDCAST, EVENT_UNIT_SPELL_ENDCAST };
    gameEvent_t *event = &cut->event;
    edict_t *caster = event->edict;
    if (!caster->inuse || caster->serial != cut->caster_serial) return false;
    FOR_LOOP(i, sizeof(scopes) / sizeof(*scopes)) {
        if (G_IsDeferredFree(caster)) break;
        if (!channel_end_current(event->source, cut->target_serial)) event->source = NULL;
        event->type = scopes[i];
#ifdef BZ_TESTS
        if (S_TestChannelEnd) S_TestChannelEnd(event);
#endif
        G_RunChannelEndScope(event);
        if (!caster->inuse || caster->serial != cut->caster_serial) return false;
    }
    return true;
}

/* An accepted order ends the unit's channel, begun cast or work before it changes anything, so ENDCAST comes ahead of
 * the order's own event and sees the old order. Its listeners can remove or kill this unit.
 * Fix (#3278): a cast in its cast point or backswing was left to its thinker, which noticed the new order a frame later
 * and raised ENDCAST under it (tools/parity/probes/cut-cast-orders.j). An order on several spells has begun a cast for
 * each (#3128). They are counted first, as a listener may begin another. */
bool G_CutChannelForOrder(edict_t *self) {
    channelEnd_t end;
    for (uint32_t casts = MAX(S_SpellCastsBegun(self), 1u); casts-- > 0;) {
        if (!S_TakeChannelEnd(self, &end)) return true;
        if (!S_RunChannelEnd(&end) || M_IsDead(self)) return false;
        if (!G_IsDeferredFree(self)) continue;
        G_EndCurrentOrder(self); /* The handle remains readable until the deferred free. */
        return false;
    }
    return true;
}
