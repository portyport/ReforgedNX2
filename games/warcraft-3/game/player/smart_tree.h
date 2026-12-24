#ifndef SMART_TREE_H
#define SMART_TREE_H

#include "units/point_order.h"

/* A player's right-click on a tree for a unit whose Smart on the tree was refused (player/g_smart_tree.c, #1973). */
bool G_SmartTreeWalk(edict_t *ent, edict_t *tree, pointOrderParams_t const *order);
/* Whether the armed command takes trees: Gather, or an ability whose targets name them (Eat Tree, Sentinel). */
bool G_CommandTakesTrees(gameClient_t const *client);

#endif
