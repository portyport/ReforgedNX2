#ifndef S_SACRIFICE_H
#define S_SACRIFICE_H

#include "server/game.h"

/* Sacrifice (s_sacrifice.c): the Sacrificial Pit's `Asac` calls an Acolyte, whose own `Alam` begins the work there.
 * s_spell.c asks the first three on the way, s_train.c the others for the Pit's queue. */
bool S_SacrificeCalls(uint32_t code); /* the Pit's row, which casts nothing itself */
bool S_SacrificeCall(edict_t *pit, edict_t *worker); /* once the Pit's own order is published */
bool S_SacrificeInReach(edict_t const *worker, edict_t const *pit);
uint32_t S_SacrificeAbilityCode(void);
bool S_SacrificeSkipsFoodReservation(edict_t const *item);

#endif
