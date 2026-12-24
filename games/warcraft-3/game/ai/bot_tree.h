#ifndef BOT_TREE_H
#define BOT_TREE_H

#include "g_local.h"

/* One search per HarvestWood pass, even if it has no free workers to send. */
void G_BotPrepareTrees(botTown_t *town);
/* Advance the cursor only for a worker actually sent to a tree. */
edict_t *G_BotNextTree(botTown_t *town);

#endif
