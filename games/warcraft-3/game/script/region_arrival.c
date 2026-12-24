#include "g_local.h"
#include "region_walk.h"
#include "jass/jass.h"

/* Units that come into play and the region-enter events they raise (#3045, trigger-events.md#region-enter-of-a-new-unit).
 *
 * 1.29.2 evaluates the enter filters of every newly made unit on the spot, before the event that tells of it (summoned,
 * trained, hired, construction started), and runs the enter actions after the other triggers of the moment. A unit that
 * only comes back (raised, revived, unloaded, shown) enters nothing unless it comes back in another region.
 *
 * SP_SpawnAtLocation marks each new unit ARRIVAL_ENTER. Whoever tells of it calls G_UnitEnteredWorld first;
 * G_RunEntities does it for the rest, in the frame the unit was made. */

/* Retail CreateUnit evaluates matching EVENT_GAME_ENTER_REGION filters before returning so UnitIndexer-style
 * scripts set GetUnitUserData(u) immediately, and queues the triggers that pass (#1275, probe create-unit-enter.j).
 * Setting old_origin here prevents G_RunEntities from replaying the crossing. */
void G_UnitEnteredWorldNow(edict_t *ent) {
    if (!ent || !ent->inuse || !(ent->svflags & SVF_MONSTER)) return;
    ent->old_origin = ent->s.origin2;
    ent->arrival = ARRIVAL_NONE;
    if (level.vm) G_TouchRegions(ent, NULL);
}

/* Reports a new unit once, from the place that tells of it. A unit that was in play already (a raised corpse, which
 * raises the summon event too) carries no mark and enters nothing. */
void G_UnitEnteredWorld(edict_t *ent) {
    if (ent && ent->arrival == ARRIVAL_ENTER) G_UnitEnteredWorldNow(ent);
}

/* A move made outside the entity pass: evaluate its crossings, then make the new place the next baseline. */
void G_UnitCrossed(edict_t *ent, vec2_t const *old_position) {
    ent->old_origin = *old_position;
    G_TouchRegions(ent, &ent->old_origin);
    ent->old_origin = ent->s.origin2;
}

/* A queued region event with its place in the queue, for grouping the events of one registration. */
typedef struct {
    gameEvent_t event;
    uint32_t ordinal, group; /* group: the ordinal of the registration's first event */
} regionEvent_t;

static bool event_is_new_region(gameEvent_t const *evt) {
    return (evt->type == EVENT_GAME_ENTER_REGION || evt->type == EVENT_GAME_LEAVE_REGION) &&
        evt->value == REGION_EVENT_NEW && evt->responseTo;
}

static int compare_registrations(void const *a, void const *b) {
    regionEvent_t const *l = a, *r = b;
    event_t const *left = l->event.responseTo, *right = r->event.responseTo;
    return left != right ? (left < right ? -1 : 1) : (l->ordinal > r->ordinal) - (l->ordinal < r->ordinal);
}

static int compare_groups(void const *a, void const *b) {
    regionEvent_t const *l = a, *r = b;
    return l->group != r->group ? (l->group < r->group ? -1 : 1) : (l->ordinal > r->ordinal) - (l->ordinal < r->ordinal);
}

/* The event pass reached a region event. Moves it and every other one in the queue behind the rest, each registration's
 * together, in the order in which the registrations first appear. 1.29.2 does so for every unit that is made, put
 * somewhere or walks (region-moment-order.j): the order, death and summon triggers of the moment run first, and a script
 * that puts 1 in, 2 out and 3 in runs the enter trigger for 1 and 3 and then the leave trigger for 2. Ours did it for new
 * units only, by the order of the registrations, and for walkers within one region.
 * The slots they leave stay, without a registration, so that no event moves to an ordinal a later trigger would not hear
 * (event_t.since). False when the event can run where it is. */
bool G_RegionEventsLast(gameEvent_t *reached) {
    uint32_t const first = level.events.read, end = level.events.write;
    uint32_t count = 0;
    if (!event_is_new_region(reached)) return false;
    reached->value = 0;
    if (first == end) return false;
    regionEvent_t *entries = gi.MemAlloc((end - first + 1) * sizeof(*entries));
    if (!entries) {
        fprintf(stderr, "Region events: out of memory ordering them, a region's trigger runs before later ones\n");
        return false;
    }
    entries[count] = (regionEvent_t){ .event = *reached, .ordinal = count }, count++;
    for (uint32_t i = first; i < end; i++) {
        gameEvent_t *evt = G_QueuedEvent(i);
        if (!event_is_new_region(evt)) continue;
        evt->value = 0;
        entries[count] = (regionEvent_t){ .event = *evt, .ordinal = count }, count++;
        evt->responseTo = NULL;
    }
    qsort(entries, count, sizeof(*entries), compare_registrations);
    FOR_LOOP(i, count)
        entries[i].group = i && entries[i].event.responseTo == entries[i - 1].event.responseTo ? entries[i - 1].group
                                                                                               : entries[i].ordinal;
    qsort(entries, count, sizeof(*entries), compare_groups);
    FOR_LOOP(i, count) {
        gameEvent_t *queued = G_PublishEvent(NULL, EVENT_GAME_ENTER_REGION);
        if (queued) *queued = entries[i].event;
    }
    gi.MemFree(entries);
    return true;
}

void G_PublishSummonEvents(edict_t *summoner, edict_t *summoned) {
    if (!summoner || !summoned) return;
    if (WC3_MISHA_DEBUG_ENABLED() && summoner->class_id == MAKEFOURCC('O','r','e','x'))
        fprintf(stderr, "WC3_MISHA publish-summon caster=%u id=%.4s summoned=%u id=%.4s owner=%u ability=%.4s\n",
                (unsigned)summoner->s.number, (cstring_t)&summoner->class_id,
                (unsigned)summoned->s.number, (cstring_t)&summoned->class_id,
                (unsigned)summoned->s.player,
                summoned->summon_ability ? (cstring_t)&summoned->summon_ability : "----");
    G_UnitEnteredWorld(summoned);
    G_PublishEventWithSource(summoner, EVENT_PLAYER_UNIT_SUMMON, summoned);
    G_PublishEventWithSource(summoner, EVENT_UNIT_SUMMON, summoned);
}
