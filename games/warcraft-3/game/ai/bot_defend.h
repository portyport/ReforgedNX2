#ifndef BOT_DEFEND_H
#define BOT_DEFEND_H

#include "g_local.h"

/* A computer ally with SetDefendPlayer answers a hit on an allied building (ai/g_bot_defend.c, #1627). */
void G_BotAllyHit(edict_t *target, edict_t *attacker);
bool G_BotDefendGather(bot_t const *bot, botHoming_t *it, botCaptain_t const *captain);
void G_BotDefendArrive(botHoming_t *it);

#endif
