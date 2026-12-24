#ifndef UNITS_INCOME_H
#define UNITS_INCOME_H

#include "g_local.h"

/* Gold and lumber that come in, less upkeep (units/g_income.c). Both return the whole number that came in.
 * What was gathered shows it as a "+7" over `source`. Whoever credits another gain shows its text. */
int32_t G_CreditResourceIncome(player_t *player, edict_t *source, uint32_t resource_state, int32_t gross); /* gathered */
int32_t G_CreditTaxedGain(player_t *player, uint32_t resource_state, int32_t gross); /* any other */
bool G_KillBounty(edict_t const *victim, edict_t const *killer, int32_t *gold, int32_t *lumber); /* m_unit.c */

#endif
