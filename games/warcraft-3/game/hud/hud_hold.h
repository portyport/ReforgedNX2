#ifndef HUD_HOLD_H
#define HUD_HOLD_H

#include "hud_local.h"

/* The panel of a selected holder with units aboard (hud_hold.c). */
bool HUD_HoldShown(edict_t *holder, gameClient_t *viewer);   /* does this player see who is aboard? */
bool HUD_HoldChanged(gameClient_t *viewer, edict_t *holder); /* since the last call for this view */
void HUD_WriteHold(edict_t *holder, cstring_t name);

#endif
