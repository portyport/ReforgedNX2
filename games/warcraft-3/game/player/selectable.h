#ifndef SELECTABLE_H
#define SELECTABLE_H

#include "g_local.h"

/* What stays selected while a unit is inside something (player/selectable.c, #3314). G_UnitCanBeSelected, for a unit
 * that is not selected yet, is in g_local.h. */
bool G_SelectionLastsInside(gameClient_t *client, edict_t const *ent);
bool G_UnitStaysSelected(gameClient_t *client, edict_t const *ent);
void G_SelectHolderOf(gameClient_t *client, edict_t const *unit);

#endif
