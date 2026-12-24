#ifndef SCRIPT_REGION_WALK_H
#define SCRIPT_REGION_WALK_H

#include "g_local.h"

/* What a newly made unit still owes the event triggers (edict_t.arrival, saved with it). One that was in play already,
 * raised or revived, owes nothing. */
typedef enum {
    ARRIVAL_NONE,
    ARRIVAL_ENTER /* just made: the filters of the regions it stands in have not run */
} unitArrival_t;

/* gameEvent_t.value of a region event until events_drain has moved it behind the other queued events. */
#define REGION_EVENT_NEW 1 // any value but 0, which a moved event has

void G_RemoveRegion(handle_t handle);
void G_LookForUnitsInRange(void);
bool G_RangeFinds(edict_t const *ent);
float G_RangeEdge(edict_t const *ent);
bool G_RegionEventsLast(gameEvent_t *reached);
void G_UnitCrossed(edict_t *ent, vec2_t const *old_position);
typedef struct { float first, stride; } walkTiming_t;
void G_RunEntityFrame(void);
void G_TouchRegions(edict_t *ent, vec2_t const *from);
void G_TouchWalkers(edict_t **walkers, uint32_t count);
vec2_t G_WalkCrossing(edict_t *unit, vec2_t end, walkTiming_t timing);

#endif
