#ifndef S_IMMOLATION_H
#define S_IMMOLATION_H

#include "../g_local.h"

/* s_immolation.c: the fires that burn the units around their holder, and what puts one out and lights it again
 * (docs/games/warcraft-3/ability-and-item-effects.md, "The fires of Immolation"). */
bool S_UpdatePermanentImmolation(edict_t *ent);
heroabilitystatus_t *S_ImmolationStatus(edict_t *ent, bool permanent);
bool S_IsOwnFire(edict_t const *unit, heroabilitystatus_t const *status); // of any kind, not a mark it was burned with
bool S_FireDeadline(edict_t *ent, uint64_t *remaining); // for the hit clock, which then takes S_FireStep
void S_FireStep(edict_t *ent);
bool S_PutOutFire(edict_t *unit, uint32_t buff);
void S_RelightFire(edict_t *unit);
void S_RelightFires(uint32_t player);

#endif
