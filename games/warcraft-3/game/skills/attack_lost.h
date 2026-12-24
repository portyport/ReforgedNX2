#ifndef SKILLS_ATTACK_LOST_H
#define SKILLS_ATTACK_LOST_H

#include "g_local.h"

/* How far (world units) the target is beyond the attacker's weapon reach; s_attack.c. */
float S_AttackReachGap(edict_t const *ent, edict_t const *target);
/* An Attack order whose target died or was removed out of reach (#1737): whether its attacker walks on to it, and the
 * start of that walk. */
bool S_AttackWalksOn(edict_t const *ent, edict_t const *target);
bool S_AttackWalkOn(edict_t *ent, edict_t const *target);
/* Ends `unit`'s own attack without a blow more, its order too: in reach after the backswing, else once it is there. */
void S_AttackLetGo(edict_t *unit);
void S_AttackTargetRemoved(edict_t const *target); // RemoveUnit, while the target still has its place

#endif
