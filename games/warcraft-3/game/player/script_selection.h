#ifndef SCRIPT_SELECTION_H
#define SCRIPT_SELECTION_H

#include "g_local.h"

/* Selection events and what a script selects (player/script_selection.c, #3200). */
void G_PublishSelectionEvent(gameClient_t *client, edict_t *ent, bool selected);
void G_ScriptSelectUnit(player_t const *player, edict_t *unit, bool selected);
void G_ScriptClearSelection(player_t const *player);
void G_ScriptDropHidden(edict_t *unit);

#endif
