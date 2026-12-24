#ifndef UNITS_CREEP_CAMP_H
#define UNITS_CREEP_CAMP_H

#include "server/game.h"

void G_CreepCampJoin(edict_t *creep);
bool G_CreepInCamp(edict_t const *creep);
bool G_CreepsStandTogether(edict_t const *creep, edict_t const *other);
void G_CreepSawEnemy(edict_t *finder, edict_t *enemy);
void G_CreepGuardCallForHelp(edict_t *victim, edict_t *attacker, bool dies);

/* g_ai.c */
float G_CreepGuardMisc(cstring_t key, float fallback);
void G_CreepGuardProvoke(edict_t *creep, edict_t *target);
void G_CreepGuardDamaged(edict_t *);
bool G_CreepGuardReturnHit(edict_t const *unit, edict_t const *attacker);

#endif
