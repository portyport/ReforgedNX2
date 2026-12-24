#ifndef BOT_SALVE_H
#define BOT_SALVE_H

#include "g_local.h"

bool G_BotReadingPortal(edict_t const *unit);
bool G_BotUnderItem(edict_t const *unit, uint32_t code);
void G_BotUpdateSalves(player_t *player);

#endif
