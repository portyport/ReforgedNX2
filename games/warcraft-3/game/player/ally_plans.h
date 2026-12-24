#ifndef PLAYER_ALLY_PLANS_H
#define PLAYER_ALLY_PLANS_H

/* Ally Plans: a player who chose to sees its allies' pointers, what each is about to order and what each has selected,
 * of every ally that has not opted out (player/g_ally_plans.c, docs/games/warcraft-3/ally-plans.md). A machine is named
 * by its view's selection bit (G_ClientViewBit), so two that share a player have a plan each. Nothing here is saved. */

#include "g_local.h"

/* "userinfo <cvar> <0|1>", a box of the Options' Multiplayer page; false for a cvar that is none of them. */
bool G_SetPlanOption(edict_t *clent, cstring_t cvar, bool on);
void G_PlanPointer(edict_t *clent, inputCmd_t const *cmd); /* BZ_INPUT_POINTER */
void G_PlanCommand(edict_t const *clent, ability_t const *ability); /* a command is about to run; NULL when it has */
void G_PlanArmed(edict_t const *clent);                       /* its target mode opens: the card is Cancel now */
void G_PlanArea(edict_t const *clent, int32_t image, float radius); /* what the player's own pointer now carries */
void G_PlanCursor(gameClient_t *client);                      /* the view's own pointer was written */
void G_RunAllyPlans(bool paused);                             /* each tick, a paused game's too */
uint32_t G_WriteAllyPlans(edict_t const *clent, uint8_t *data, uint32_t size); /* BZ_GAME_DATAGRAM_PEERS, 0 for none */
void G_ForgetPlan(uint32_t view_bit);                         /* that machine left its player */
void G_ResetAllyPlans(void);

#endif
