#ifndef S_WORK_CAST_H
#define S_WORK_CAST_H

#include "server/game.h"
#include "core/component.h"

/* The cast 1.29.2 raises the spell events of while a unit carries out a command that is no spell order here: a worker's
 * Repair, a transport's Load and Drop (#3201, s_work_cast.c), and inside the call that uses an item without a target
 * (#3291, units/g_item_order.c). Added as the work begins and freed as it ends or is cut, one a unit. The repair, cargo
 * and item code own the work; this only remembers what the last events name. */
typedef struct {
    component_t component;
    uint32_t code;         /* the ability the events name: Ahrp, Aloa, Adro or a map's own */
    uint32_t target;       /* edict number of the unit they name, 0 for none */
    uint32_t target_spawn; /* its spawn_time: a reused slot is not the target */
    vec2_t point;          /* world point they name */
    bool has_point;        /* false: GetSpellTargetX and Y read 0 */
    bool finished;         /* a repair whose target was no building site as it began: S_RepairPay sees it whole (#3274) */
} workCast_t;

bool S_WorkCastActive(edict_t const *unit);
/* SPELL_CHANNEL, CAST and EFFECT, their triggers run now. false: one of them ended the work or took the unit away. */
bool S_WorkCastBegin(edict_t *unit, uint32_t code, edict_t *target, vec2_t const *point);
/* SPELL_FINISH and ENDCAST naming no target, their triggers run now, under the work's order. false: one of them gave the
 * unit something else to do or took it away, so the caller must leave it alone. */
bool S_WorkCastFinish(edict_t *unit);
/* The same for an item used without a target (#3291): both still name what the begin named. */
void S_ItemCastFinish(edict_t *unit);
/* ENDCAST alone, still naming the target; it waits for its caller to run the events. false: nothing had begun. */
bool S_WorkCastCut(edict_t *unit);
/* Called once an accepted target order's own event is out: work in reach begins inside the order. */
void S_WorkStartNow(edict_t *unit);
bool S_RepairStartNow(edict_t *unit);    /* s_repair.c; false: the unit is not at repair work */
bool S_CargoLoadStartNow(edict_t *unit); /* s_cargo_load.c; false: the unit is on no load order */

#endif
