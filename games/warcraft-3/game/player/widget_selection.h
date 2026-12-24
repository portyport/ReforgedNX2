#ifndef WIDGET_SELECTION_H
#define WIDGET_SELECTION_H

#include "g_local.h"

/* An item or a destructable a player has selected to read its panel (player/widget_selection.c, #3068). */
bool G_WidgetTakesPointer(uint32_t player, edict_t const *ent, entityState_t const *state);
bool G_WidgetCanBeSelected(gameClient_t const *client, edict_t const *ent);
edict_t *G_SelectedWidget(gameClient_t const *client);
void G_SelectWidget(gameClient_t *client, edict_t *ent);
void G_DropSelectedWidget(gameClient_t *client);

#endif
