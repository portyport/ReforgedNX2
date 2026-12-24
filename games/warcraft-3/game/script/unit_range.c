#include "g_local.h"
#include "region_walk.h"
#include "skills/s_skills.h"

/* Units that come within a watched unit's range (TriggerRegisterUnitInRange, EVENT_UNIT_IN_RANGE).
 *
 * Fix (#3072): only a step across the range and a new unit counted, so a unit that stood there before the registration,
 * was shown there or came back to life there never raised it. 1.29.2 looks every 0.125 s and takes whoever it did not
 * find there at the look before (range-looks.j, event-filters.md#units-in-range). Ours looks once a frame, 0.1 s.
 *
 * Who stood there is not stored: each unit remembers where the last look saw it (edict_t.look), and a registration that
 * it has had its first one (event_t.limit_seen). */

/* Whether a look can find the unit. The watched unit itself may be hidden or dead. A worker in a mine and a passenger
 * are hidden, and Locust keeps a unit out as it does from the group natives. */
bool G_RangeFinds(edict_t const *ent) {
    return (ent->svflags & SVF_MONSTER) && !(ent->svflags & SVF_DEADMONSTER) && !G_IsDeferredFree((edict_t *)ent) &&
        !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) && G_UnitIsWorldActive(ent) && !G_ActorHasSkill((edict_t *)ent, "Aloc") &&
        (!(ent->s.renderfx & RF_HIDDEN) || S_UnitUsesInvisibilityRenderFlag(ent));
}

/* The range reaches the edge of the unit that comes: a Peasant (collision 16) raised a range of 300 from 310 and not
 * from 320, a Town Hall (176) from 440 and not from 480. A building's edict has its pathing core there instead. */
float G_RangeEdge(edict_t const *ent) {
    return G_UnitIsStructure(ent) ? G_UnitRowsCollision(ent->data.UnitBalance, ent->data.UnitData) : ent->collision;
}

static bool range_moved(edict_t const *ent) {
    return !ent->look.found || memcmp(&ent->look.origin, &ent->s.origin2, sizeof(vec2_t));
}

/* The units one look finds, both lists in the order the units were made. */
typedef struct {
    edict_t *found[MAX_ENTITIES], *moved[MAX_ENTITIES];
    uint32_t found_count, moved_count;
} rangeUnits_t;

/* One registration's look. A watched unit that stands still can only have gained a unit that moved or appeared. */
static void range_look(event_t *evt, rangeUnits_t const *units) {
    edict_t const *watched = evt->subject;
    bool const first = !evt->limit_seen;
    bool const all = first || memcmp(&watched->look.origin, &watched->s.origin2, sizeof(vec2_t));
    evt->limit_seen = 1.0f;
    FOR_LOOP(i, all ? units->found_count : units->moved_count) {
        edict_t *ent = all ? units->found[i] : units->moved[i];
        float const reach = evt->range + G_RangeEdge(ent);
        if (ent == watched || Vector2_distance(&watched->s.origin2, &ent->s.origin2) > reach) continue;
        if (!first && ent->look.found && Vector2_distance(&watched->look.origin, &ent->look.origin) <= reach) continue;
        G_PublishEventResponse(ent, EVENT_UNIT_IN_RANGE, evt);
    }
}

static event_t *range_registration(uint32_t slot) {
    event_t *evt = &level.events.handlers[slot];
    return evt->inuse && evt->type == EVENT_UNIT_IN_RANGE && evt->subject && evt->range >= 0.0f ? evt : NULL;
}

/* The frame's look, after the units have moved. The triggers run on the event pass, each unit's filter right before
 * its trigger, as 1.29.2 ran them. */
void G_LookForUnitsInRange(void) {
    static rangeUnits_t units;
    bool watched = false;
    uint32_t const words = (G_EventRegistryHighWater() + 63) / 64;
    FOR_LOOP(word, words) {
        for (uint64_t bits = level.events.touch_trigger_mask[word]; bits; bits &= bits - 1) {
            event_t *evt = range_registration(word * 64 + (uint32_t)__builtin_ctzll(bits));
            if (!evt) continue;
            if (!watched) {
                watched = true, units.found_count = units.moved_count = 0;
                FOR_LOOP(i, globals.num_edicts) {
                    edict_t *ent = globals.edicts + i;
                    if (!ent->inuse || !G_RangeFinds(ent)) continue;
                    units.found[units.found_count++] = ent;
                    if (range_moved(ent)) units.moved[units.moved_count++] = ent;
                }
            }
            if (G_EventSubjectIsCurrent(evt)) range_look(evt, &units);
        }
    }
    /* Without a registration nobody asks where a unit was: a new one takes in everyone who stands there. */
    if (!watched) return;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *ent = globals.edicts + i;
        if (ent->inuse && (ent->svflags & SVF_MONSTER)) ent->look = MAKE(rangeLook_t, .origin = ent->s.origin2, .found = G_RangeFinds(ent));
    }
}
