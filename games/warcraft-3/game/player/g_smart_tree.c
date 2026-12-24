/*
 * g_smart_tree.c — a player's right-click on a tree with a unit that cannot gather (#1973). 1.29.2 refuses Smart on a
 * tree for a Footman or a Hero, for a script's IssueTargetOrder too (tools/parity/probes/smart-tree.j), yet its
 * right-click walks the unit up to the tree: smart for 2.2 s, then none, about 96 short of the tree's centre
 * (tools/parity/probes/input-smart.j). docs/games/warcraft-3/order-queue.md.
 */
#include "player/smart_tree.h"
#include "skills/s_skills.h"

/* The canopy is the picked widget, but the point below the cursor can be well clear of the trunk (#2732). */
bool G_SmartTreeWalk(edict_t *ent, edict_t *tree, pointOrderParams_t const *order) {
    if (tree->targtype != TARG_TREE || !G_IsDestructable(tree) || M_IsDead(tree)) return false;
    return unit_issue_point_order(ent, "smart", order);
}

/* Fix (#3088): the pointer passes through a tree to the unit behind it, but with Gather armed 1.29.2 sends the worker
 * to the tree clicked (tools/parity/probes/input-behind-tree.j s17 and s18). */
bool G_CommandTakesTrees(gameClient_t const *client) {
    menu_t const *menu = &client->menu;
    if (!menu->on_entity_selected) return false;
    if (S_GatherTargetMode(client)) return true;
    cstring_t const targs = menu->ability_code ? G_AbilityLevel(menu->ability_code, 1)->targs : NULL;
    return targs && S_SpellTargetHasType(targs, TARG_TREE);
}
