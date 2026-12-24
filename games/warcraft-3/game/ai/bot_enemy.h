#ifndef BOT_ENEMY_H
#define BOT_ENEMY_H

#include "g_local.h"

/* What a computer's script is told of its enemies (ai/g_bot_enemy.c, #2139). */
bool G_BotIsHostile(player_t *, edict_t *);
void G_BotStartGetEnemyBase(player_t *);
bool G_BotWaitGetEnemyBase(player_t *);
edict_t *G_BotGetEnemyBase(player_t *);
edict_t *G_BotGetEnemyExpansion(player_t *);
edict_t *G_BotGetMegaTarget(player_t *);
edict_t *G_BotExpansionFoe(player_t *);
bool G_BotIsTowered(edict_t *target);
void G_BotEnemyTick(bot_t *);

/* ai/g_bot_creep_camp.c */
edict_t *G_BotGetCreepCamp(player_t *, int32_t least, int32_t most, bool flyers);

/* ai/g_bot.c */
bool G_BotIsHall(player_t *, edict_t *);

#endif
