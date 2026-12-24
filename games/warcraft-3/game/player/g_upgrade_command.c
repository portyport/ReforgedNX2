/*
 * g_upgrade_command.c — multi-selected building upgrade and upgrade-cancel commands (issue #2757).
 * Measured in retail 1.29.2: clicking an upgrade upgrades every eligible building in the focused subgroup in
 * selection order as resources and TechMaxAllowed allow, stays silent on partial affordability, reports one error
 * when zero buildings can upgrade, and cancels upgrading peers together on Cancel.
 */
#include "player/upgrade_command.h"
#include "hud/command_card_refresh.h"
#include "units/building_upgrade.h"

static void G_RefreshUpgradeCommandViewers(edict_t *clent, uint32_t owner_mask) {
    gameClient_t *client = clent ? clent->client : NULL;
    if (client) {
        G_InvalidateCommands(client);
        if (client->connected) {
            G_RefreshResourceBar(clent);
            G_RefreshCommandCardPreservingMode(clent);
            Get_Portrait_f(clent);
        }
        owner_mask &= ~(1u << client->ps.number);
    }
    FOR_LOOP(p, MAX_CLIENTS) if (owner_mask & (1u << p)) G_RefreshBuildingUpgradeUI(p);
}

/* Fix (#2757): CMD_Upgrade previously upgraded only G_GetMainSelectedUnit(client). Walk the focused subgroup in
 * canonical selection order, refreshing affected clients once and reporting an error once only when none started. */
void G_ExecuteUpgradeCommand(edict_t *clent, cstring_t classname) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *main = client ? G_GetMainSelectedUnit(client) : NULL;
    edict_t *ordered[WC3_SELECTION_MAX];
    uint32_t unit_id = 0, count, started = 0, owners = 0;
    buildCommandState_t error_state = BUILD_COMMAND_ABSENT;
    char error_reason[128] = {0};
    bool any_spendable = false;

    if (!client || !main || !G_UnitCanControl(client, main) || !G_ReadRawcode(classname, &unit_id)) return;
    count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    FOR_LOOP(i, count) {
        edict_t *ent = ordered[i];
        buildCommandState_t state = BUILD_COMMAND_ABSENT;
        char reason[128] = {0};

        if (!ent || !ent->inuse || M_IsDead(ent) || !G_IsEntitySelected(client, ent)) continue;
        if (ent->class_id != main->class_id || !G_UnitCanSpendResources(client, ent)) continue;
        any_spendable = true;
        if (G_TryStartBuildingUpgrade(&(buildingUpgradeStartParams_t){
                .building = ent, .unit_id = unit_id, .quiet = true,
                .state = &state, .reason = reason, .reason_size = sizeof(reason) })) {
            started++;
            if (ent->s.player < MAX_CLIENTS) owners |= 1u << ent->s.player;
        } else if (!started && !error_reason[0] && reason[0]) {
            error_state = state;
            strlcpy(error_reason, reason, sizeof(error_reason));
        }
    }
    if (!any_spendable) return;
    if (started) {
        G_RefreshUpgradeCommandViewers(clent, owners);
        return;
    }
    if (client->connected && error_reason[0]) G_ShowBuildCommandError(clent, error_state, error_reason);
    G_RefreshCommandCardPreservingMode(clent);
}

/* Cancel every actively upgrading building in the focused subgroup, matching retail 1.29.2 Escape/Cancel behavior
 * on multi-selected upgrading towers (including mixed idle + upgrading groups). */
bool G_CancelSelectedBuildingUpgrades(edict_t *clent) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *main = client ? G_GetMainSelectedUnit(client) : NULL;
    edict_t *ordered[WC3_SELECTION_MAX];
    uint32_t count, canceled = 0, owners = 0;

    if (!client || !main || !G_UnitCanControl(client, main)) return false;
    count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    FOR_LOOP(i, count) {
        edict_t *ent = ordered[i];
        if (!ent || !ent->inuse || M_IsDead(ent) || !G_IsEntitySelected(client, ent)) continue;
        if (ent->class_id != main->class_id || !G_UnitCanSpendResources(client, ent)) continue;
        if (G_BuildingUpgradeActive(ent)) {
            G_PublishEvent(ent, EVENT_PLAYER_UNIT_UPGRADE_CANCEL);
            G_PublishEvent(ent, EVENT_UNIT_UPGRADE_CANCEL);
            G_StopBuildingUpgradeQuiet(ent, true);
            canceled++;
            if (ent->s.player < MAX_CLIENTS) owners |= 1u << ent->s.player;
        }
    }
    if (!canceled) return false;
    G_RefreshUpgradeCommandViewers(clent, owners);
    return true;
}
