#ifndef S_CARGO_QUERY_H
#define S_CARGO_QUERY_H

#include "s_skills.h"

uint32_t S_CargoActorAbilityAlias(edict_t *ent, uint32_t base_code);
uint32_t S_CargoLivingHoldAlias(edict_t *transport);
uint32_t S_CargoHoldAlias(edict_t *transport);
uint32_t S_CargoSeats(edict_t const *unit);           /* the seats this unit takes in a hold */
uint32_t S_CargoSeatsTaken(edict_t const *transport); /* the seats of this holder that are taken */
bool S_CargoButtonShown(edict_t *holder, ability_t const *ability); /* false for one that could do nothing now */
uint32_t S_CargoUnloadInterval(edict_t *transport); /* s_cargo.c: ms between two units let out */
void S_CargoBurrowsOrder(edict_t *clent, cstring_t order); /* s_cargo_drop_all.c: a Burrow button, by its order */
bool S_CorpseCargoTargetValid(edict_t *transport, edict_t *target); /* s_cargo.c: may Get Corpse take it now? */

/* s_cargo_leave.c: one unit let out on its own, by a script's "unload" at it or a click on its icon. */
bool S_CargoLetOut(edict_t *holder, edict_t *unit);
bool S_CargoIsLeaving(edict_t *holder, edict_t const *unit);
void S_CargoKeepAboard(edict_t *holder);
void S_CargoHolderPaused(edict_t *holder);
void S_CargoIconClicked(edict_t *holder, uint32_t slot);

#endif
