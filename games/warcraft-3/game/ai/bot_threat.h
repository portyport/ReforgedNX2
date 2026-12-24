#ifndef BOT_THREAT_H
#define BOT_THREAT_H

#include "g_local.h"

/* TownThreatened (ai/g_bot_threat.c, #2908). */
bool G_BotTownThreatened(player_t *);
void G_BotTownHit(edict_t *target, edict_t *attacker);
void G_BotThreatTick(bot_t *);

#endif
