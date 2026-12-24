#ifndef s_timed_aura_h
#define s_timed_aura_h

#include "g_local.h"

#define AURA_CHECK_MS 500 // milliseconds between two checks of a carrier's aura, 1.29.2 (aura-provider-timing.j)
#define AURA_HELP_MS 4000 // milliseconds one application lasts, whatever becomes of its source (aura-ends.j)

bool S_AuraSourceActive(edict_t const *unit);    /* gives its auras: a hidden or paused unit does, an invisible not */
bool S_AuraRecipientActive(edict_t const *unit); /* can be helped: an invisible unit can, one inside another not */
void S_ResetTimedAuras(void);
timedAuraEffect_t const *S_TimedAuraEffect(edict_t *unit, auraOwnedSlot_t slot); /* NULL without */
uint32_t S_TimedAuraMask(edict_t *unit);                  /* a bit per auraOwnedSlot_t that helps the unit now */
void S_RemoveTimedAuras(edict_t *unit, uint32_t slots);   /* until its sources' next renewal */
void S_ForgetTimedAuras(edict_t *unit);                   /* its death ends them */
float S_ThornsAuraReturn(edict_t *unit);                  /* share of a melee hit */
float S_AuraFlatDamage(edict_t *unit);                    /* what attack aura rows with a Flat Bonus add to a hit */

#endif
