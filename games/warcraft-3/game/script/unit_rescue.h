#ifndef SCRIPT_UNIT_RESCUE_H
#define SCRIPT_UNIT_RESCUE_H

#include "server/game.h"
#include "core/component.h"

#define ABILITY_RESCUABLE MAKEFOURCC('A', 'r', 's', 'c') // rawcode; 1.29.2's CAbilityRescuable, level 1 on a marked unit

/* What became of a unit's mark. */
typedef enum {
    RESCUE_WAITING, /* looks for a rescuer */
    RESCUE_SHUT,    /* unmarked by the script: never rescued, and no later mark opens it again */
    RESCUE_DONE     /* its events are queued; the record goes on the next frame */
} rescueState_t;

/* A unit a script or its player's slot lets be rescued (unit_rescue.c): whom by, how near, and when it looks next. */
typedef struct {
    component_t component;
    uint32_t player; /* the one player whose units rescue it: the first it was marked for */
    float range;     /* world units from its middle to the rescuer's edge; 0 or less finds nobody */
    uint32_t look;   /* G_Time() of its next look */
    rescueState_t state;
} rescue_t;

void G_SetUnitRescuable(edict_t *unit, uint32_t player, bool rescuable);
void G_SetUnitRescueRange(edict_t *unit, float range);
void G_RescueUnitMade(edict_t *unit);
void G_RunRescues(void);

#endif
