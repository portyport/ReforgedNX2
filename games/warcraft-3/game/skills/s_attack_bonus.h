#ifndef s_attack_bonus_h
#define s_attack_bonus_h

#include "g_local.h"

float S_AttackAverage(unitAttack_t const *atk); /* the mean of the weapon's white roll, equipment left out */
float S_AttackBonus(edict_t *unit, float average); /* what auras and statuses add to each of its hits */

#endif
