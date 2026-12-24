#ifndef HUD_SUBGROUP_COMMANDS_H
#define HUD_SUBGROUP_COMMANDS_H

#include "g_local.h"

/* Build the command card for the focused selection subgroup (hud/hud_subgroup_commands.c, issue #2757). Keeps upgrade
 * buttons usable while any peer in the subgroup is idle alongside upgrading or training peers, and shows Cancel while
 * any peer is upgrading or training. */
uint8_t G_GetSelectedCommandButtons(gameClient_t *client, edict_t *selected,
                                    gameCommandButton_t *buttons, uint8_t max_buttons);

#endif
