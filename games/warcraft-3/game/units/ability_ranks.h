#ifndef WC3_ABILITY_RANKS_H
#define WC3_ABILITY_RANKS_H

#include "g_local.h"

/* unitState_t.ranks holds the levels of one unit's abilities: the skills a Hero learned and whatever level a script
 * set on an ability of its type, of UnitAddAbility or of a Spell Book. An ability without an entry is at level 1. */
heroability_t *G_FreeAbilityRank(edict_t *unit, uint32_t code); // a free entry, NULL with a line on stderr when none is
uint32_t G_AbilityRank(edict_t const *unit, uint32_t code); // the level kept for exactly this rawcode, 1 without one
uint32_t G_HeroSpentPoints(edict_t const *hero); // skill points in the Hero's own skills

#endif
