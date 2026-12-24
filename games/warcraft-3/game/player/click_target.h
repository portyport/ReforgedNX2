#ifndef CLICK_TARGET_H
#define CLICK_TARGET_H

#include "g_local.h"

/* The entity a player's click names by number, or NULL when it is not in that player's snapshot
 * (player/g_click_target.c, #2208). */
edict_t *G_ClickTarget(gameClient_t const *client, uint32_t number);
/* Extract trailing "at X Y" traced coordinates appended to a ground-surface "select" click (#2797),
 * and set *entity_argc to the count of preceding tokens so coordinates are never parsed as entity IDs. */
bool G_ParseSelectClickPoint(uint32_t argc, cstring_t argv[], vec2_t *point, uint32_t *entity_argc);

#endif
