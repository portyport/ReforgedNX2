#include "../g_local.h"
#include "jass/jass.h"
#include "construction_events.h"
#include "event_filters.h"
#include "units/construction_finish.h"

/* Construction needs live state between its two scopes. Keep the existing event queue and its ordinals
 * untouched, and take each scope's subscriptions before its first callback can replace one. */
static void construction_event(gameEvent_t const *event, edict_t *subject, uint32_t serial) {
    struct { uint32_t slot, generation; } local[16], *refs = local;
    uint32_t const high_water = G_EventRegistryHighWater();
    uint32_t count = 0;
    FOR_LOOP(i, high_water) {
        event_t *registration = &level.events.handlers[i];
        if (!registration->inuse || registration->type != event->type || registration->subject != subject ||
            !G_EventSubjectIsCurrent(registration)) continue;
        if (count == sizeof(local) / sizeof(*local) && refs == local) {
            refs = gi.MemAlloc(high_water * sizeof(*refs));
            memcpy(refs, local, sizeof(local));
        }
        refs[count].slot = i;
        refs[count++].generation = registration->handle_generation;
    }
    uint32_t const source_serial = event->source ? event->source->serial : 0;
    FOR_LOOP(i, count) {
        if (!G_ConstructionUnitCurrent(event->edict, serial)) break;
        event_t *registration = &level.events.handlers[refs[i].slot];
        if (!registration->inuse || registration->handle_generation != refs[i].generation ||
            !G_EventSubjectIsCurrent(registration)) continue;
        gameEvent_t context = *event;
        if (context.source && !G_ConstructionEntityCurrent(context.source, source_serial)) context.source = NULL;
        if (G_EventFilterPasses(registration, &context)) jass_calltriggerevent_now(level.vm, registration->trigger, &context);
    }
    if (refs != local) gi.MemFree(refs);
}

static void construction_event_pair(gameEvent_t *event, EVENTTYPE direct_type) {
    edict_t *subject = event->edict;
    uint32_t const serial = subject->serial;
    uint32_t const source_serial = event->source ? event->source->serial : 0;
    event->player = subject->s.player + 1;
    construction_event(event, G_GetPlayerEntityByNumber(subject->s.player), serial);
    if (!G_ConstructionUnitCurrent(subject, serial)) return;
    if (event->source && !G_ConstructionEntityCurrent(event->source, source_serial)) event->source = NULL;
    event->type = direct_type;
    construction_event(event, subject, serial);
}

void G_RunConstructionFinishEvents(edict_t *building) {
    gameEvent_t event = { .edict = building, .type = EVENT_PLAYER_UNIT_CONSTRUCT_FINISH };
    construction_event_pair(&event, EVENT_UNIT_CONSTRUCT_FINISH);
}

void G_RunConstructionExitEvents(edict_t *worker, uint32_t order_id, edict_t *mine) {
    gameEvent_t event = { .edict = worker, .source = mine, .value = (int32_t)order_id,
        .type = mine ? EVENT_PLAYER_UNIT_ISSUED_TARGET_ORDER : EVENT_PLAYER_UNIT_ISSUED_ORDER };
    construction_event_pair(&event, mine ? EVENT_UNIT_ISSUED_TARGET_ORDER : EVENT_UNIT_ISSUED_ORDER);
}
