#ifndef BOT_HIT_H
#define BOT_HIT_H

#include "g_local.h"

#define BOT_FLEE_HERO_FRACTION (1.0f / 3.0f) // life fraction for Hero flight (#868) and Invisibility on hit (#1651)

void G_BotFleeStep(edict_t *unit, edict_t const *foe);
void G_BotUseHitItems(edict_t *unit, edict_t *attacker);
bool G_BotWantsHitRestore(edict_t *unit, edict_t const *item);
bool G_BotNeedsSummon(edict_t *carrier);
edict_t *G_BotMainHall(player_t *player);
void G_BotTeleportHit(edict_t *unit, edict_t *attacker, float life);

#endif
