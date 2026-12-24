#ifndef BOT_TRAINER_H
#define BOT_TRAINER_H

#include "g_local.h"

/* What a SetProduce request may ask of one building (G_BotProduce), and whether one that did not start in full waits
 * (the native's answer); ai/g_bot_trainer.c. */
buildCommandState_t G_BotTrainer(player_t *player, edict_t *ent, uint32_t class_id, int32_t town_id);
bool G_BotTrainerBusy(edict_t *ent);
bool G_BotRequestWaits(player_t *player, uint32_t class_id, int32_t town_id);
edict_t *G_BotDeadHero(player_t *player, uint32_t class_id); // NULL while the player owns none dead
void G_BotFinishProduction(void); // what 1.29.2 had finished before the scripts of this frame
bool G_BotUnitAtTown(player_t *player, edict_t *unit, int32_t town_id); // ai/g_bot.c; town -1 is any

#endif
