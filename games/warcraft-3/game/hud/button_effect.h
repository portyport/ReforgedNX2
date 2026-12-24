#ifndef HUD_BUTTON_EFFECT_H
#define HUD_BUTTON_EFFECT_H

/* A script's highlight on a command button and the event of its click (hud/button_effect.c). */

#include "g_local.h"

/* The name of the button an ability and an order mean: a train or build button is the unit's rawcode, a spell's its
 * own, a common order's "CmdMove" and so on. False, and out empty, when there is none. */
bool G_ButtonOfOrder(uint32_t ability, cstring_t order, buttonName_t out);
bool G_ButtonOfCode(uint32_t code, bool learn, buttonName_t out); /* an upgrade; learn: a hero skill to learn */

/* For the player whose turn it is in a GetLocalPlayer block (currentplayer), else for all. NULL without a name, for a
 * player who has no screen, or when all are in use. */
buttonEffect_t *G_AddButtonEffect(cstring_t button);
void G_RemoveButtonEffect(buttonEffect_t *effect);
bool G_ButtonHasEffect(gameClient_t const *viewer, gameCommandButton_t const *button);
void G_ButtonClicked(edict_t *unit, cstring_t command, bool research); /* queues EVENT_COMMAND_BUTTON_CLICK */

#endif
