#ifndef WC3_ABILITY_OFF_H
#define WC3_ABILITY_OFF_H

#include "g_local.h"

/* What a script switched off for one unit alone: BlzUnitDisableAbility and BlzUnitHideAbility. An ability that is off
 * cannot be cast and gives no aura; its button is dark, or gone where it is hidden too. */
void G_SetUnitAbilityOff(edict_t *unit, uint32_t code, bool off);
void G_SetUnitAbilityHidden(edict_t *unit, uint32_t code, bool hidden);
bool G_UnitAbilityIsOff(edict_t const *unit, uint32_t code);
bool G_UnitAbilityShown(edict_t const *unit, uint32_t code); // to its owner, on the command card

/* The clock of a unit's walk clip: its speed over the one its walk was made for (UnitUI walk, UNIT_RF_ANIMATION_WALK_SPEED). */
float G_UnitWalkClipSpeed(edict_t const *unit);
float G_UnitWalkClipRate(edict_t *unit);

#endif
