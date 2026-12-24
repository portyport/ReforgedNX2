/* world/unit_tint.h - the colour one player sees a unit in; the world's tints and the portrait both use it. */
#ifndef WORLD_UNIT_TINT_H
#define WORLD_UNIT_TINT_H

#include "g_local.h"

/* The tint `viewer` (a player's client edict) sees `unit` in, or false when it is drawn plain. */
bool G_UnitTint(edict_t *viewer, edict_t const *unit, color32_t *out);

/* Whether a state such as invisibility or Banish draws the unit now, so a script's alpha does not count. */
bool G_UnitStateDraws(edict_t const *unit);

/* Once a frame and unit: ends the alpha a script gave a unit that a state draws. */
void G_SettleUnitTint(edict_t *unit);

/* The type's own colour in place of a script's (g_teamcolor.c). */
void G_DropUnitVertexColor(edict_t *unit);

#endif
