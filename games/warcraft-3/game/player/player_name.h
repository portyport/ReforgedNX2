#ifndef PLAYER_NAME_H
#define PLAYER_NAME_H

#include "g_local.h"

/* A player's name at the map's start, and whether it has one to show over its units (player/g_player_name.c). */
void G_PlayerSlotName(gameClient_t *client, mapPlayer_t const *player, cstring_t name);
cstring_t G_PlayerOwnName(gameClient_t const *client);

#endif
