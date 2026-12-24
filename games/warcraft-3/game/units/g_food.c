#include "units/food.h"
#include "hud/upkeep_notice.h"
#include "player/shortcuts.h"
#include "skills/s_immolation.h"

static gameClient_t *G_FoodClient(uint32_t player) {
    gameClient_t *client = G_GetPlayerClientByNumber(player);
    return client && client->ps.number == player ? client : NULL;
}

bool G_FoodLimitsEnabled(void) {
    cstring_t value;

    value = gi.CvarString("wc3_food_limits", "1");
    return !value || atoi(value) != 0;
}

int32_t G_GetEffectiveFoodCap(gameClient_t *client) {
    int32_t cap, ceiling;

    if (!client) return 0;
    cap = (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_CAP];
    ceiling = (int32_t)client->ps.stats[PLAYERSTATE_FOOD_CAP_CEILING];
    if (ceiling > 0) cap = MIN(cap, ceiling);
    return MAX(0, cap);
}

static uint32_t G_UpkeepTierForFood(int32_t food) {
    uint32_t const count = game.constants.upkeepUsageCount;
    FOR_LOOP(i, count) {
        if ((float)food <= game.constants.upkeepUsage[i]) return i;
    }
    /* Thresholds delimit tiers; food above the final threshold enters the
     * following tier instead of remaining at the last bounded tier. */
    return count;
}

uint32_t G_GetPlayerUpkeepTier(gameClient_t *client) {
    return client ? G_UpkeepTierForFood((int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED]) : 0;
}

static int32_t G_UpkeepRate(float const *taxes, uint32_t count, uint32_t tier) {
    float tax;

    if (!taxes || !count) return 100;
    tier = MIN(tier, count - 1);
    tax = MAX(0.0f, MIN(taxes[tier], 1.0f));
    return MAX(0, MIN(100, (int32_t)(100.0f - tax * 100.0f + 0.5f)));
}

int32_t G_GetUpkeepGoldRateForTier(uint32_t tier) {
    return G_UpkeepRate(game.constants.upkeepGoldTax, game.constants.upkeepGoldTaxCount, tier);
}

int32_t G_GetUpkeepLumberRateForTier(uint32_t tier) {
    return G_UpkeepRate(game.constants.upkeepLumberTax, game.constants.upkeepLumberTaxCount, tier);
}

static void G_AdjustFoodStat(gameClient_t *client, uint32_t state, int32_t delta) {
    if (!client || !delta) return;
    int32_t const before = (int32_t)client->ps.stats[state];
    int64_t const value = (int64_t)before + delta;
    /* A map can set a negative used-food balance. Ordinary accounting still floors at zero. */
    int32_t const floor = state == PLAYERSTATE_RESOURCE_FOOD_USED && before < 0 ? INT32_MIN : 0;
    client->ps.stats[state] = (uint32_t)MAX(floor, MIN(value, INT32_MAX));
    if (state == PLAYERSTATE_RESOURCE_FOOD_USED || state == PLAYERSTATE_RESOURCE_FOOD_CAP) {
        G_PlayerScoreObserveFood(client);
    }
    if (state == PLAYERSTATE_RESOURCE_FOOD_USED) {
        G_UpdateUpkeepAfterFoodChange(client, before);
    }
    G_InvalidateCommands(client);
}

void G_RecomputePlayerUpkeep(gameClient_t *client) {
    uint32_t tier;

    if (!client) return;
    tier = G_GetPlayerUpkeepTier(client);
    client->ps.stats[PLAYERSTATE_GOLD_UPKEEP_RATE] = (uint16_t)G_GetUpkeepGoldRateForTier(tier);
    client->ps.stats[PLAYERSTATE_LUMBER_UPKEEP_RATE] = (uint16_t)G_GetUpkeepLumberRateForTier(tier);
}

void G_UpdateUpkeepAfterFoodChange(gameClient_t *client, int32_t previous_food) {
    G_RecomputePlayerUpkeep(client);
    if (client->connected && !client->ps.stats[PLAYERSTATE_OBSERVER] &&
        G_UpkeepTierForFood(previous_food) != G_GetPlayerUpkeepTier(client)) {
        UI_QueueUpkeepNotice(client->ps.number);
    }
}

bool G_PlayerHasFoodFor(gameClient_t *client, int32_t food_cost) {
    int32_t used, cap;

    if (!client) return false;
    /* pointbreak: training past the cap, the food still counted (1.29.2: 9 used of 0, issue #623). */
    if (food_cost <= 0 || !G_FoodLimitsEnabled() || G_PlayerChatCheat(client->ps.number, CHAT_CHEAT_FOOD)) return true;
    used = (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED];
    cap = G_GetEffectiveFoodCap(client);
    return (int64_t)used + food_cost <= cap;
}

cstring_t G_FoodCommandErrorKey(gameClient_t *client, int32_t food_cost) {
    int32_t used, ceiling;

    if (!client || food_cost <= 0) return "Nofood";
    used = (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED];
    ceiling = (int32_t)client->ps.stats[PLAYERSTATE_FOOD_CAP_CEILING];

    /* If the requested unit would exceed the absolute player-state ceiling,
     * another Farm/Burrow/Ziggurat/Moon Well cannot solve this shortage. */
    if (ceiling > 0 && (int64_t)used + food_cost > ceiling) return "Maxsupply";
    return "Nofood";
}

void G_SetUnitFoodUsed(edict_t *unit, int32_t amount) {
    food_t *ledger = G_GetFood(unit);
    gameClient_t *client;
    int32_t value, delta;

    if (!unit) return;
    if (!ledger && amount <= 0) return;
    ledger = G_AddFood(unit);
    value = ledger->nofood ? 0 : MAX(0, amount);
    delta = value - ledger->used;
    ledger->used = value;
    client = G_FoodClient(unit->s.player);
    G_AdjustFoodStat(client, PLAYERSTATE_RESOURCE_FOOD_USED, delta);
}

void G_SetUnitFoodMade(edict_t *unit, int32_t amount) {
    food_t *ledger = G_GetFood(unit);
    gameClient_t *client;
    int32_t value, delta;

    if (!unit) return;
    if (!ledger && amount <= 0) return;
    ledger = G_AddFood(unit);
    value = MAX(0, amount);
    delta = value - ledger->made;
    ledger->made = value;
    client = G_FoodClient(unit->s.player);
    G_AdjustFoodStat(client, PLAYERSTATE_RESOURCE_FOOD_CAP, delta);
}

/* SetUnitUseFood ("Enable/Disable Supply Usage"): off holds the unit's food used at zero through revival, owner
 * changes and upgrades; on charges the authored fused again, or at the unit's next activation if it is dead. */
void G_SetUnitUseFood(edict_t *unit, bool use) {
    if (!unit || !unit->data.UnitBalance) return;
    G_AddFood(unit)->nofood = !use;
    if (!use) G_SetUnitFoodUsed(unit, 0);
    else if (!(unit->svflags & SVF_DEADMONSTER) && !G_UnitHasFlag(unit, UNIT_FLAG_TRAINING))
        G_SetUnitFoodUsed(unit, unit->data.UnitBalance->foodUsed);
}

/* A unit that comes, dies, goes or changes its owner also lights its player's fires that a script had put out (#3216). */
void G_ActivateUnitFood(edict_t *unit) {
    if (!unit || !unit->data.UnitBalance || (unit->svflags & SVF_DEADMONSTER)) return;
    G_SetUnitFoodUsed(unit, unit->data.UnitBalance->foodUsed);
    G_SetUnitFoodMade(unit, unit->data.UnitBalance->foodMade);
    S_RelightFires(unit->s.player);
}

void G_ClearUnitFood(edict_t *unit) {
    if (!unit) return;
    G_SetUnitFoodMade(unit, 0);
    G_SetUnitFoodUsed(unit, 0);
    if (unit->data.UnitBalance) S_RelightFires(unit->s.player); /* a missile's end comes here too */
}

/* Bounded like every queue walk: Footmen Frenzy left a research linked after itself and this loop held the server
 * thread forever. */
void G_ClearTrainingQueueFood(edict_t *producer) {
    uint32_t steps = 0;
    if (!producer) return;
    for (edict_t *queued = producer->build; queued && G_UnitHasFlag(queued, UNIT_FLAG_TRAINING); queued = queued->build) {
        if (G_ProductionQueueOverrun(producer, ++steps)) return;
        G_SetUnitFoodUsed(queued, 0);
    }
}

void G_SetUnitPlayer(edict_t *unit, uint32_t player) {
    food_t *ledger = G_GetFood(unit);
    gameClient_t *old_client, *new_client;
    uint32_t old_player;

    if (!unit || unit->s.player == player) return;
    G_InvalidateUnitShortcutsForUnit(unit);
    /* Queue/upgrade charges belong to the original player. Cancel before
     * ownership changes so neither reservations nor refunds cross the transfer. */
    if (G_HeroIsReviving(unit)) G_CancelHeroRevive(G_GetRevival(unit)->producer, unit);
    G_CancelHeroRevives(unit);
    G_CancelTrainingQueue(unit, true);
    if (G_BuildingUpgradeActive(unit)) G_CancelBuildingUpgrade(unit);
    ledger = G_GetFood(unit); /* Cancelling the queue may have attached or rewritten the ledger. */
    old_player = unit->s.player;
    old_client = G_FoodClient(old_player);
    new_client = G_FoodClient(player);

    if (ledger && ledger->used) {
        G_AdjustFoodStat(old_client, PLAYERSTATE_RESOURCE_FOOD_USED, -ledger->used);
        G_AdjustFoodStat(new_client, PLAYERSTATE_RESOURCE_FOOD_USED, ledger->used);
    }
    if (ledger && ledger->made) {
        G_AdjustFoodStat(old_client, PLAYERSTATE_RESOURCE_FOOD_CAP, -ledger->made);
        G_AdjustFoodStat(new_client, PLAYERSTATE_RESOURCE_FOOD_CAP, ledger->made);
    }
    /* Ownership transfer must cancel an AI-owned return without resetting
     * the independent guard position to the creep's current one. */
    if (unit->orders && unit->orders->creep_guard_enabled &&
        unit->orders->creep_guard_phase == CREEP_GUARD_RETURNING)
        order_stop_cleanup(unit);
    unit->s.player = player;
    G_HeroShortcutJoins(unit);
    /* Stat recomputation reads the current owner, so swap it before applying
     * the old/new tech deltas; triggers must see the re-based unit afterward. */
    G_RebasePlayerUpgradesOnUnit(unit, old_client, new_client);
    /* A converted creep must not carry autonomous combat/return orders across
     * ownership. New Neutral Hostile units anchor at their conversion position;
     * units leaving Neutral Hostile discard the policy. */
    if (old_player == PLAYER_NEUTRAL_AGGRESSIVE || player == PLAYER_NEUTRAL_AGGRESSIVE) {
        G_CreepGuardExplicitOrder(unit);
        if (player == PLAYER_NEUTRAL_AGGRESSIVE)
            G_CreepGuardInit(unit);
        else
            G_CreepGuardSetEnabled(unit, false);
    }
    S_RelightFires(old_player);
    S_RelightFires(player);
    G_PublishChangeOwnerEvents(unit, old_player);
    G_InvalidateCommands(old_client);
    G_InvalidateCommands(new_client);
    G_InvalidateUnitInfoPanel(unit);
    G_InvalidateUnitShortcutsForUnit(unit);
}

bool G_ReserveTrainingFood(edict_t *unit) {
    food_t *ledger = G_GetFood(unit);
    gameClient_t *client;
    int32_t cost;

    if (!unit || !unit->data.UnitBalance) return false;
    cost = MAX(0, unit->data.UnitBalance->foodUsed);
    if (cost == 0 && !ledger) return true;
    ledger = G_AddFood(unit);
    if (ledger->used == cost) return true;
    if (ledger->used != 0) return false;
    if (cost == 0) return true;
    client = G_FoodClient(unit->s.player);
    if (!G_PlayerHasFoodFor(client, cost)) return false;
    G_SetUnitFoodUsed(unit, cost);
    return true;
}
