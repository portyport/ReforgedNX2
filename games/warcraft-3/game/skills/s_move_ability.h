/* s_move_ability.c: the Move ability as a thing a unit has or loses, and the walkers no movement type holds. */
#ifndef S_MOVE_ABILITY_H
#define S_MOVE_ABILITY_H

#include "../g_local.h"
#include "../units/moving_building.h"

#define BZ_AMOV MAKEFOURCC('A','m','o','v') // ability id; Move, held through the type's speed, removable by script (s_move_ability.c)

void S_MoveCommand(edict_t *clent); /* s_move.c: the Move button's targeting */
bool M_MoveTypeIsNone(cstring_t movetp); /* s_move.c */
void G_ActorRestoreSkill(edict_t *ent, uint32_t code); /* s_harvest_lumber.c: a morph gives back a removed Attack or Move */
void S_MoveUnlock(edict_t *unit);
bool S_UnitWalksFreely(edict_t const *unit);
void S_MoveFreeWalker(edict_t *unit, uint32_t previous_type);

#endif
