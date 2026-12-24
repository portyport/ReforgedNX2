#ifndef WC3_DEATH_TIMING_H
#define WC3_DEATH_TIMING_H

#include "g_local.h"

#define UNIT_MIN_LIFE 0.405014f // life points; a unit left with less by a script's write or by damage is dead (widget-death-limit.j)
#define WIDGET_MIN_LIFE 0.401f // life points; the same for a destructable and an item, by the same probe

void G_StartAuthoredUnitDeath(edict_t *unit);
bool G_UnitHasAuthoredDeath(edict_t const *unit);
bool G_DyingUnitSees(edict_t const *unit);
bool G_ModelHasAnimations(uint32_t modelindex);
bool G_UnitLacksDeathClip(edict_t const *unit);
void G_PlayDeathSpell(edict_t *unit);
void G_UnitDeathClearActiveState(edict_t *unit);
bool G_UnitBlowsUp(edict_t const *unit);
bool G_ArmArtilleryBlast(edict_t *victim);
void G_DisarmArtilleryBlast(edict_t *victim, uint32_t serial);

#endif
