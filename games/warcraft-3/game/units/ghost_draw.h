/* units/ghost_draw.h - how 1.29.2 draws ghostly and invisible units; core/g_main.c marks each recipient's snapshot. */
#ifndef UNITS_GHOST_DRAW_H
#define UNITS_GHOST_DRAW_H

#include "g_local.h"

/* True while a Hero plays its Dissipate after its death time (m_unit.c owns the move). */
bool G_UnitIsDissipating(edict_t const *ent);

/* A dissipating Hero and an ethereal unit (Banish, the ethereal Spirit Walker) draw additively: EF_ADDITIVE
 * (docs/games/warcraft-3/ghost-draw.md). Their tint's alpha, from G_UnitTint, weighs the added light. */
bool G_UnitDrawsAdditive(edict_t const *ent);

/* Sets EF_ADDITIVE and EF_FADE_SHADOW in `player`'s copy of a unit's state. */
void G_CustomizeGhostDraw(uint32_t player, edict_t const *ent, entityState_t *state);

#endif
