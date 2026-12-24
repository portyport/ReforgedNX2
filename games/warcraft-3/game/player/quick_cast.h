#ifndef PLAYER_QUICK_CAST_H
#define PLAYER_QUICK_CAST_H

/* Quick Cast's player preference (player/g_quick_cast.c, docs/games/warcraft-3/quick-cast.md): the option a client
 * sends as "userinfo cl_quick_cast", the default for spells without a QuickCast of their own in the player's
 * CustomKeys.txt. Set by G_UserinfoCommand (hud/hud_game_timer.c). */

#include "g_local.h"

void G_SetQuickCast(edict_t const *clent, bool on);

#endif
