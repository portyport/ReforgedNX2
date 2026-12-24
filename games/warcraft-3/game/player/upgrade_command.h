#ifndef PLAYER_UPGRADE_COMMAND_H
#define PLAYER_UPGRADE_COMMAND_H

#include "g_local.h"

/* Multi-selected building upgrade and cancel commands scoped to the focused subgroup (player/g_upgrade_command.c,
 * issue #2757). */
void G_ExecuteUpgradeCommand(edict_t *clent, cstring_t classname);
bool G_CancelSelectedBuildingUpgrades(edict_t *clent);

#endif
