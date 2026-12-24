/*
 * hud_subgroup_commands.c — command-card aggregation for focused building-upgrade subgroups (issue #2757).
 * Measured in retail 1.29.2: when a focused subgroup mixes idle and upgrading or training buildings, the card keeps
 * upgrade buttons enabled while at least one peer is idle and also exposes Cancel while any peer is upgrading or
 * training; once every peer is upgrading, only Cancel remains.
 */
#include "hud/hud_subgroup_commands.h"
#include "hud/card_order.h"

static bool G_PeerIsTrainingOrReviving(edict_t *ent) {
    return ent && ent->build &&
           (G_HeroIsReviving(ent->build) || (G_UnitIsStructure(ent) && G_ProductionQueueCount(ent)));
}

static bool G_PeerCanIdleUpgrade(edict_t *ent) {
    return ent && !G_BuildingUpgradeActive(ent) && !G_GetConstruction(ent) && !G_BuildingIsUnsummoning(ent) &&
           !G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) && !ent->build;
}

/* Fix (#2757): Get_Commands_f built the card from G_GetMainSelectedUnit alone, so a partial upgrade or selecting an
 * already-upgrading/training building first hid or disabled upgrade buttons for idle peers in the same subgroup. */
uint8_t G_GetSelectedCommandButtons(gameClient_t *client, edict_t *selected,
                                    gameCommandButton_t *buttons, uint8_t max_buttons) {
    edict_t *ordered[WC3_SELECTION_MAX];
    edict_t *idle_peer = NULL, *non_upgrading = NULL, *upgrading_peer = NULL, *training_peer = NULL;
    uint32_t ordered_count, peer_count = 0;

    if (!client || !selected || !buttons || !max_buttons) return 0;
    ordered_count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    FOR_LOOP(i, ordered_count) {
        edict_t *ent = ordered[i];
        bool spendable;
        if (!ent || ent->class_id != selected->class_id || !G_UnitCanControl(client, ent)) continue;
        peer_count++;
        spendable = G_UnitCanSpendResources(client, ent);
        if (G_BuildingUpgradeActive(ent)) {
            if (!upgrading_peer && spendable) upgrading_peer = ent;
            continue;
        }
        if (G_GetConstruction(ent)) continue;
        if (spendable && !non_upgrading) non_upgrading = ent;
        if (spendable && !idle_peer && G_PeerCanIdleUpgrade(ent)) idle_peer = ent;
        if (!training_peer && spendable && G_PeerIsTrainingOrReviving(ent)) training_peer = ent;
    }
    if (peer_count <= 1 || (!upgrading_peer && !G_UnitProfile(selected->class_id)->upgrade))
        return G_GetCommandButtons(selected, buttons, max_buttons);

    /* The peer's Cancel takes its cell with the card's own buttons; added after them, it had none on a full card. */
    return G_BuildCard(&(cardRequest_t){
        .ent = idle_peer ? idle_peer : non_upgrading ? non_upgrading : selected,
        .cancel_owner = upgrading_peer ? upgrading_peer : training_peer,
        .cancel = upgrading_peer ? STR_CmdCancelBuild : training_peer ? STR_CmdCancel : NULL,
        .buttons = buttons, .max_buttons = max_buttons });
}
