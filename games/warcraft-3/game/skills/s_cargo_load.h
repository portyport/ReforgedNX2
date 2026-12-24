#ifndef S_CARGO_LOAD_H
#define S_CARGO_LOAD_H

#include "s_skills.h"

/* s_cargo.c: `unit` may board or be taken by `transport` once it is in reach, and the load of an explicit order. */
bool S_CargoBoardTargetValid(edict_t *unit, edict_t *transport);
bool S_CargoTryLoadOrdered(edict_t *transport, edict_t *target);

/* s_cargo_load.c: a transport's Load order, from the walk to the unit to the order's end. */
bool S_CargoOrderLoad(edict_t *transport, edict_t *target);
bool S_CargoLoadMoveLeave(edict_t *transport, abilityCall_t const *call); /* A_MOVE_LEAVE; false: not a load's move */
void S_CargoOrderEnd(edict_t *transport); /* the order is done: no goal, standing */

#endif
