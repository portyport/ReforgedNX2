/* What a repair costs and when the player is asked for it, measured in 1.29.2 (tools/parity/probes/repair-cost.j).
 * See docs/games/warcraft-3/building-construction/repair-orders.md. */
#include "s_repair_cost.h"
#include "s_skills.h"

#define REPAIR_ROUNDING 1e-4f // seconds; what adding up 0.1 s steps loses, so no payment is a tick late
#define REPAIR_NEAR 1.0f // seconds; a payment this near stays when the helpers of a building site change (measured)
#define REPAIR_WHOLE_GAP 1.0f // hit points; with less missing the work is done: 1.29.2 left a Ziggurat at 549 of 550

/* The seconds between two payments of one gold and of one lumber; 0 for a resource the repair does not take. */
typedef struct { float gold, lumber; } repairPeriod_t;

float S_RepairSeconds(UnitBalance_t const *balance) {
    if (!balance) return 0.0f;
    if (balance->reptm > 0) return (float)balance->reptm;
    /* TODO: Current ROC/test rows can omit reptm. Preserve the old build-time
     * duration for those rows until the normalized unit-data import always
     * exposes the authoritative repair-time field. */
    return (float)balance->buildTime;
}

bool S_RepairHelps(edict_t const *ent, edict_t const *building) {
    buildwork_t const *work = G_GetBuildwork(ent);
    return ent->inuse && ent->build == building && !(ent->svflags & SVF_DEADMONSTER) && G_GetConstruction(building) &&
        work && work->ability && !work->primary && S_WorkCastActive(ent);
}

/* The shares of the price the helpers owe in the building's own time: DataC each, times the speed it goes up with, 1.0
 * by the first builder and DataD more by each helper. */
static float repair_site_share(edict_t const *building, AbilityData_t const *data) {
    uint32_t helpers = 0;
    FILTER_EDICTS(other, S_RepairHelps(other, building)) helpers++;
    helpers = MAX(1u, helpers); /* asked before the first one is at work */
    return (float)helpers * data->level[0].data[2].number * (1.0f + (float)helpers * data->level[0].data[3].number);
}

/* A finished target costs DataA of its repair price over the whole life. A building site costs DataC of the price for
 * each helper over the whole construction, however fast that goes, and nothing for its first builder. Fix (#3322): the
 * helper's share was taken over the building's own time, so five helpers paid a quarter of 1.29.2's price. */
static repairPeriod_t repair_period(edict_t const *building, uint32_t code, bool primary) {
    AbilityData_t const *data = G_AbilityData(code);
    UnitBalance_t const *balance = building->data.UnitBalance;
    float share, seconds;
    if (!data || !balance) return (repairPeriod_t){ 0 };
    if (G_GetConstruction(building)) {
        if (primary || G_BuildAllEnabled()) return (repairPeriod_t){ 0 };
        share = repair_site_share(building, data);
        seconds = (float)balance->buildTime;
    } else {
        share = data->level[0].data[0].number;
        seconds = S_RepairSeconds(balance) * data->level[0].data[1].number;
    }
    if (share <= 0.0f || seconds <= 0.0f) return (repairPeriod_t){ 0 };
    return (repairPeriod_t){ .gold = balance->goldRep > 0 ? seconds / ((float)balance->goldRep * share) : 0.0f,
                             .lumber = balance->lumberRep > 0 ? seconds / ((float)balance->lumberRep * share) : 0.0f };
}

static uint32_t *repair_stock(edict_t const *ent, uint32_t stat) {
    return &G_GetPlayerClientByNumber(ent->s.player)->ps.stats[stat];
}

static cstring_t repair_missing(edict_t const *ent, repairPeriod_t period) {
    if (period.gold > 0.0f && *repair_stock(ent, PLAYERSTATE_RESOURCE_GOLD) < 1) return "Nogold";
    if (period.lumber > 0.0f && *repair_stock(ent, PLAYERSTATE_RESOURCE_LUMBER) < 1) return "Nolumber";
    return NULL;
}

cstring_t S_RepairShort(edict_t const *ent, edict_t const *building, uint32_t code, bool primary) {
    return repair_missing(ent, repair_period(building, code, primary));
}

/* The time to one resource's next payment runs. true: a full second is over since its last one. */
static bool repair_second_over(float *wait, float period, float seconds) {
    if (period <= 0.0f) return false;
    float const before = period - *wait + REPAIR_ROUNDING, after = before + seconds;
    *wait -= seconds;
    return after >= 1.0f && floorf(after) > floorf(before);
}

/* Fix (#3322): the price was taken after the work it was for, so the last of it was never paid, and a worker went on
 * for seconds without a coin. 1.29.2 takes one of each resource as the work begins and the next one each time another
 * is owed. A payment, and a full second since a resource's last one, wants one of everything the repair costs.
 * Fix (#3274): only then does the worker see that its target is whole, too. A Farm 15 short, mended in 1.58 s, ended the
 * work at its second gold, 1.89 s, and one a script healed at the next full second (work-spell-events.j, worker-ends.j).
 * Ours ended it at once. A repair that costs nothing never looks, so it ends with the last of the damage. */
static repairPay_t repair_pay(edict_t *ent, edict_t const *building, repairPeriod_t period, float seconds) {
    buildwork_t *work = G_GetBuildwork(ent);
    bool const gold_second = repair_second_over(&work->gold_wait, period.gold, seconds);
    bool const free_work = period.gold <= 0.0f && period.lumber <= 0.0f;
    bool const whole = !G_GetConstruction(building) &&
        building->health.max_value - building->health.value < (free_work ? REPAIR_ROUNDING : REPAIR_WHOLE_GAP);
    bool asks = repair_second_over(&work->lumber_wait, period.lumber, seconds) || gold_second, paid = false;
    while (true) {
        bool const gold = period.gold > 0.0f && work->gold_wait <= REPAIR_ROUNDING;
        bool const lumber = period.lumber > 0.0f && work->lumber_wait <= REPAIR_ROUNDING;
        if (whole && (free_work || asks || gold || lumber)) return REPAIR_WHOLE;
        bool const missing = (asks || gold || lumber) && repair_missing(ent, period);
        if (missing || (!gold && !lumber)) {
            if (paid) G_RefreshResourceBar(G_GetPlayerEntityByNumber(ent->s.player));
            return missing ? REPAIR_SHORT : REPAIR_GOES_ON;
        }
        if (gold) (*repair_stock(ent, PLAYERSTATE_RESOURCE_GOLD))--, work->gold_wait += period.gold;
        if (lumber) (*repair_stock(ent, PLAYERSTATE_RESOURCE_LUMBER))--, work->lumber_wait += period.lumber;
        asks = false, paid = true;
    }
}

/* The helpers of a building site have one meter between them in 1.29.2 (the probe's pair and trio). Each keeps a copy,
 * so it goes on whoever leaves. */
static void repair_share_meter(buildwork_t const *work, edict_t const *building) {
    float const gold = work->gold_wait, lumber = work->lumber_wait;
    FILTER_EDICTS(other, S_RepairHelps(other, building)) {
        buildwork_t *copy = G_GetBuildwork(other);
        copy->gold_wait = gold, copy->lumber_wait = lumber;
    }
}

static edict_t *repair_first_helper(edict_t const *building, edict_t const *except) {
    FILTER_EDICTS(other, other != except && S_RepairHelps(other, building)) return other;
    return NULL;
}

/* The resource is paid at once and its time starts over, unless the next payment is near or the player has none. */
static void repair_recount(uint32_t *stock, float *wait, float period) {
    if (period <= 0.0f || *wait <= REPAIR_NEAR || *stock < 1) return;
    (*stock)--;
    *wait = period;
}

/* The number of helpers at a building site has changed, and `ent` is one of them. */
static void repair_helpers_changed(edict_t *ent, edict_t const *building) {
    buildwork_t *work = G_GetBuildwork(ent);
    repairPeriod_t const period = repair_period(building, work->ability, false);
    repair_recount(repair_stock(ent, PLAYERSTATE_RESOURCE_GOLD), &work->gold_wait, period.gold);
    repair_recount(repair_stock(ent, PLAYERSTATE_RESOURCE_LUMBER), &work->lumber_wait, period.lumber);
    G_RefreshResourceBar(G_GetPlayerEntityByNumber(ent->s.player));
    repair_share_meter(work, building);
}

bool S_RepairPayFirst(edict_t *ent, edict_t const *building) {
    buildwork_t *work = G_GetBuildwork(ent);
    repairPeriod_t const period = repair_period(building, work->ability, work->primary);
    if (repair_missing(ent, period)) return false;
    edict_t const *other = S_RepairHelps(ent, building) ? repair_first_helper(building, ent) : NULL;
    if (!other) {
        work->gold_wait = work->lumber_wait = 0.0f;
        return repair_pay(ent, building, period, 0.0f) != REPAIR_SHORT;
    }
    work->gold_wait = G_GetBuildwork(other)->gold_wait, work->lumber_wait = G_GetBuildwork(other)->lumber_wait;
    repair_helpers_changed(ent, building);
    return true;
}

repairPay_t S_RepairPay(edict_t *ent, edict_t const *building, float seconds) {
    buildwork_t const *work = G_GetBuildwork(ent);
    bool const helps = S_RepairHelps(ent, building);
    if (helps && repair_first_helper(building, NULL) != ent) return REPAIR_GOES_ON; /* the first helper pays for all */
    repairPay_t const pay = repair_pay(ent, building, repair_period(building, work->ability, work->primary), seconds);
    if (helps && pay == REPAIR_GOES_ON) repair_share_meter(work, building);
    return pay;
}

void S_RepairHelperLeft(edict_t const *building) {
    edict_t *ent = building->inuse && !M_IsDead(building) ? repair_first_helper(building, NULL) : NULL;
    if (ent) repair_helpers_changed(ent, building);
}

/* 1.29.2's helpers stop for 0.3 s and begin again, one of them as the first builder, and the one left over pays a gold
 * and a lumber anew. TODO: ours go on without the pause and its order events (#3355). */
void S_RepairBuilderChanged(edict_t const *building) {
    repair_share_meter(&(buildwork_t){ 0 }, building);
}
