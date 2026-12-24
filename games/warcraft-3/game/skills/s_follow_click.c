/* s_follow_click.c: the Move and Patrol buttons clicked on a unit (#3004). Played in 1.29.2 by
 * tools/parity/probes/input-order-targets.txt: Move follows any unit or building, an enemy's too, and Patrol a friendly
 * unit that is no building. A tree, an item, what Patrol does not follow, and the unit itself when it is the only one
 * ordered are no target: the click goes to the ground under the cursor. Ours had no target at all, so every such click
 * sent the units to the ground behind the one they were to follow. */
#include "s_skills.h"

static bool click_follows(edict_t *clent, edict_t *target, cstring_t order) {
    if (!(target->svflags & SVF_MONSTER) || M_IsDead(target)) return false;
    return strcmp(order, "patrol") || (!G_UnitIsStructure(target) && S_SpellIsFriend(clent, target));
}

/* The clicked unit is one of the group: the order reaches it as the others, and it stays where it is. The order is over
 * at once, so GetUnitCurrentOrder reads 0 in its event; 1.29.2's read "move" for another quarter second. */
static bool click_follows_itself(edict_t *ent, cstring_t order, uint32_t player) {
    if (S_SpellOrdersLocked(ent) || S_GoldMineWorkerIsInside(ent)) return false;
    order_stop(ent);
    G_PublishIssuedTargetOrder(ent, G_OrderId(order), ent, player, order);
    G_EndCurrentOrder(ent);
    return true;
}

/* The ring and the tint of the widget an accepted click names, for the player who clicked. */
void S_FlashClickTarget(edict_t *clent, edict_t *target) {
    gameClient_t *client = clent->client;
    G_SendWidgetIndicator(target, G_SmartTargetIndicatorColor(client->ps.number, target), &client->ps);
    G_AddTargetTint(target, client->ps.number);
}

bool S_FollowClick(edict_t *clent, edict_t *target, cstring_t order) {
    gameClient_t *client = clent->client;
    bool const queued = client->menu.order_queued;
    bool others = false, issued = false;

    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) others |= ent != target;
    if (!others || !click_follows(clent, target, order)) {
        client->menu.ground_click = true;
        return false;
    }
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        if (ent != target) issued |= G_IssueUnitTargetOrder(ent, order, target, queued, client->ps.number);
        else if (!queued) issued |= click_follows_itself(ent, order, client->ps.number);
    }
    if (issued) S_FlashClickTarget(clent, target);
    return issued;
}
