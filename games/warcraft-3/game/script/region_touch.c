#include "g_local.h"
#include "region_walk.h"
#include "jass/jass.h"

/* The region triggers one step of a unit runs, and their order (#3071, region-event-order.md).
 *
 * 1.29.2 keeps the regions of each 32x32 cell in a list, the one added to the cell last at its front. A unit that steps
 * from one cell to another asks the leave filters of the old cell's regions and then the enter filters of the new one's,
 * each in the order of its list and within a region in the order of the registrations. Ours asked in the order of the
 * registrations over all regions, enter and leave mixed. */

/* A registration whose region the step crosses, with what it was when the step was looked at. */
typedef struct {
    event_t *event;
    handle_t handle, region;
    uint32_t order; /* regionArea_t.order of the region where the unit crossed into or out of it */
} regionCrossing_t;

/* The region's order if the step crosses it the way the registration wants, otherwise 0. */
static uint32_t crossing_order(edict_t const *ent, vec2_t const *from, event_t const *evt) {
    region_t const *region = G_RegionFromHandle(evt->region);
    bool const enter = evt->type == EVENT_GAME_ENTER_REGION;
    vec2_t const *in = enter ? &ent->s.origin2 : from, *out = enter ? from : &ent->s.origin2;
    uint32_t const order = region && in ? G_RegionOrderAt(region, in) : 0;
    return order && !(out && G_RegionContains(region, out)) ? order : 0;
}

/* Counts the crossings and writes them to `out` unless it is NULL. Almost every step has none. */
static uint32_t find_crossings(edict_t const *ent, vec2_t const *from, regionCrossing_t *out) {
    uint32_t const words = (G_EventRegistryHighWater() + 63) / 64;
    uint32_t count = 0;
    FOR_LOOP(word, words) {
        uint64_t bits = level.events.touch_trigger_mask[word];
        while (bits) {
            event_t *evt = &level.events.handlers[word * 64 + (uint32_t)__builtin_ctzll(bits)];
            bits &= bits - 1;
            if (!evt->inuse || (evt->type != EVENT_GAME_ENTER_REGION && evt->type != EVENT_GAME_LEAVE_REGION)) continue;
            uint32_t const order = crossing_order(ent, from, evt);
            if (!order) continue;
            if (out) out[count] = MAKE(regionCrossing_t, .event = evt, .handle = G_EventHandle(evt),
                                       .region = evt->region, .order = order);
            count++;
        }
    }
    return count;
}

static int compare_crossings(void const *a, void const *b) {
    regionCrossing_t const *l = a, *r = b;
    if (l->event->type != r->event->type) return l->event->type == EVENT_GAME_LEAVE_REGION ? -1 : 1;
    if (l->order != r->order) return l->order > r->order ? -1 : 1;
    return (l->event > r->event) - (l->event < r->event); /* the handler table is in registration order */
}

/* A unit stepped from `from` to where it is, or is new there (`from` NULL). Its filters run now, the triggers of those
 * that pass after the other events of the moment (G_RegionEventsLast). A new unit's filter has a thread of its own, a
 * moved one's shares its caller's. */
void G_TouchRegions(edict_t *ent, vec2_t const *from) {
    /* Region events carry units, not items, destructables, or map entities. */
    if (!(ent->svflags & SVF_MONSTER)) return;
    uint32_t const count = find_crossings(ent, from, NULL), spawn_time = ent->spawn_time;
    if (!count) return;
    regionCrossing_t *list = gi.MemAlloc(count * sizeof(*list));
    if (!list) {
        fprintf(stderr, "Region events: out of memory for %u crossings of unit %u, its triggers do not run\n", count,
                (unsigned)ent->s.number);
        return;
    }
    find_crossings(ent, from, list);
    qsort(list, count, sizeof(*list), compare_crossings);
    vec2_t const at = ent->s.origin2;
    FOR_LOOP(i, count) {
        event_t *evt = list[i].event;
        /* An earlier filter can retire a registration, change a region, move the unit or remove it. */
        if (G_EventFromHandle(list[i].handle) != evt || evt->region != list[i].region ||
            !crossing_order(ent, from, evt)) continue;
        bool const pass = jass_evaluateeventfilter(level.vm, evt->filter,
            &MAKE(jassEventFilter_t, .unit = ent, .shares_thread = from != NULL));
        if (!ent->inuse || ent->spawn_time != spawn_time || G_IsDeferredFree(ent)) break;
        if (pass && G_EventFromHandle(list[i].handle) == evt && evt->region == list[i].region) {
            gameEvent_t *queued = G_PublishEventWithValue(ent, evt->type, NULL, REGION_EVENT_NEW);
            if (queued) queued->responseTo = evt;
        }
        if (memcmp(&at, &ent->s.origin2, sizeof(at))) break; /* the move inside the filter ran the crossings of its own */
    }
    gi.MemFree(list);
}
