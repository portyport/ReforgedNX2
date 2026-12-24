#include "s_skills.h"
#include "skills/train_group.h"
#include "s_sacrifice.h"
#include "s_train_refund.h"
#include "units/building_upgrade.h"
#include "units/production_tick.h"
#include "units/point_order.h"
#include "player/shortcuts.h"
#include "hud/command_card_refresh.h"

#define WC3_RESEARCH_REFUND_RATE 1.0 // fraction; 1.29.2's Misc ResearchRefundRate; used when the data has no key
#define WC3_REVIVE_REFUND_RATE 1.0 // fraction; 1.29.2's Misc ReviveRefundRate; used when the data has no key
#define WC3_MAX_REVIVE_GOLD 700 // gold; 1.29.2's Misc HeroMaxReviveCostGold; used when the data has no key
#define WC3_MAX_REVIVE_LUMBER 0 // lumber; 1.29.2's Misc HeroMaxReviveCostLumber; used when the data has no key
#define WC3_MAX_REVIVE_TIME 150 // seconds; 1.29.2's Misc HeroMaxReviveTime; used when the data has no key

/* The Misc (MiscGame.txt) keys that price a dead Hero's return, one row per heroReturn_t. Gold and lumber each have
 * a base and a per-level factor under one shared maximum factor; the Tavern's absolute caps are read as these keys,
 * the Altar's (which have stock defaults) by HeroReviveCap, and only the Altar's Revive takes time. Read by
 * HeroReviveValues. */
typedef struct {
    cstring_t base, level, lumberBase, lumberLevel, maxFactor, maxGold, maxLumber;
} heroCostKeys_t;

static heroCostKeys_t const hero_cost_keys[HERO_RETURN_COUNT] = {
    [HERO_RETURN_REVIVE] = {
        .base = "ReviveBaseFactor", .level = "ReviveLevelFactor",
        .lumberBase = "ReviveBaseLumberFactor", .lumberLevel = "ReviveLumberLevelFactor",
        .maxFactor = "ReviveMaxFactor" },
    [HERO_RETURN_AWAKEN] = {
        .base = "AwakenBaseFactor", .level = "AwakenLevelFactor",
        .lumberBase = "AwakenBaseLumberFactor", .lumberLevel = "AwakenLumberLevelFactor",
        .maxFactor = "AwakenMaxFactor", .maxGold = "HeroMaxAwakenCostGold", .maxLumber = "HeroMaxAwakenCostLumber" },
};

static void RefreshTrainingQueue(edict_t *producer) {
    gameClient_t *client;
    edict_t *clent;

    if (!producer) return;
    client = G_GetPlayerClientByNumber(producer->s.player);
    if (!client || client->ps.number != producer->s.player || !G_IsEntitySelected(client, producer)) return;
    clent = G_GetPlayerEntityByNumber(producer->s.player);
    if (clent) Get_Portrait_f(clent);
}

static bool ReserveTrainingFood(edict_t *producer, edict_t *unit) {
    gameClient_t *client;
    edict_t *clent;
    int32_t cost;
    bool was_waiting;

    if (!unit || !unit->data.UnitBalance) return false;
    /* Warsmash sacrifice queues do not reserve additional food while the
     * consumed worker still exists; the resulting Shade inherits the slot at
     * completion. The exception policy lives in s_sacrifice.c. */
    if (S_SacrificeSkipsFoodReservation(unit)) return true;
    was_waiting = G_UnitHasFlag(unit, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED);
    if (G_ReserveTrainingFood(unit)) {
        if (was_waiting) {
            G_SetUnitFlag(unit, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED, false);
            RefreshTrainingQueue(producer);
        }
        return true;
    }

    cost = MAX(0, unit->data.UnitBalance->foodUsed);
    client = G_GetPlayerClientByNumber(unit->s.player);
    if (cost <= 0 || !client || client->ps.number != unit->s.player ||
        G_PlayerHasFoodFor(client, cost) || G_UnitHasFlag(unit, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED)) {
        return false;
    }

    G_SetUnitFlag(unit, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED, true);
    clent = G_GetPlayerEntityByNumber(unit->s.player);
    if (clent && client->connected) {
        G_ShowCommandErrorKey(clent, G_FoodCommandErrorKey(client, cost), NULL);
    }
    return false;
}

static edict_t *ProductionNext(edict_t *item) {
    if (!item) return NULL;
    return G_HeroIsReviving(item) ? G_GetRevival(item)->queue_next : item->build;
}

static void ProductionSetNext(edict_t *item, edict_t *next) {
    if (!item) return;
    if (G_HeroIsReviving(item)) G_GetRevival(item)->queue_next = next;
    else item->build = next;
}

/* A queue holds at most MAX_BUILD_QUEUE entries, so a walk taking more steps is on a corrupt chain, such as an entry
 * linked after itself: it is logged and the walk stops. Footmen Frenzy's server thread spun forever on one. */
bool G_ProductionQueueOverrun(edict_t const *producer, uint32_t steps) {
    if (steps <= MAX_BUILD_QUEUE) return false;
    fprintf(stderr, "WC3: queue of entity %ld runs past %d entries: its chain is corrupt\n", (long)(producer - g_edicts), MAX_BUILD_QUEUE);
    return true;
}

/* The last entry of producer's queue, NULL when it is empty; a corrupt chain ends where the walk stopped. */
static edict_t *ProductionLast(edict_t *producer) {
    edict_t *last = producer->build;
    for (uint32_t steps = 1; ProductionNext(last) && !G_ProductionQueueOverrun(producer, steps); steps++)
        last = ProductionNext(last);
    return last;
}

/* Queue lifecycle ownership dispatch. Special queue types validate, complete
 * and cancel through their owning ability procedure; Train keeps allocation,
 * progress, ordering, placement and resource mechanisms. */
static intptr_t SacrificeQueueMessage(edict_t *producer, edict_t *item, abilityMsg_t msg) {
    abilityitem_t ab = S_AbilityItem(S_SacrificeAbilityCode());
    abilityCall_t call = MAKE(abilityCall_t, .item = &ab);
    if (!ab.ability || !ab.ability->proc) return false;
    call.entity = producer; call.queue_item = item;
    return S_AbilityMessage(producer, msg, &call);
}

static void RefundResearchCost(edict_t *item) {
    research_t *study = G_GetResearch(item);
    player_t *player;
    int32_t gold, lumber;

    if (!item || !(study && study->upgrade)) return;
    player = G_GetPlayerByNumber(item->s.player);
    if (!player) return;
    /* All of the charge came back whatever Misc said; ResearchRefundRate sets the share. */
    gold = (int32_t)player->stats[PLAYERSTATE_RESOURCE_GOLD] +
        G_CancelRefund("ResearchRefundRate", WC3_RESEARCH_REFUND_RATE, study->gold);
    lumber = (int32_t)player->stats[PLAYERSTATE_RESOURCE_LUMBER] +
        G_CancelRefund("ResearchRefundRate", WC3_RESEARCH_REFUND_RATE, study->lumber);
    player->stats[PLAYERSTATE_RESOURCE_GOLD] = G_ClampResource(gold);
    player->stats[PLAYERSTATE_RESOURCE_LUMBER] = G_ClampResource(lumber);
}

static void ShowResearchComplete(edict_t *producer, uint32_t upgrade_id, int32_t level_value) {
    gameClient_t *client;
    edict_t *clent;
    gameCommandButton_t button;
    char text[512];
    cstring_t completed;
    cstring_t sound;

    if (!producer) return;
    client = G_GetPlayerClientByNumber(producer->s.player);
    clent = G_GetPlayerEntityByNumber(producer->s.player);
    if (!client || !clent || !client->connected || client->ps.number != producer->s.player) return;

    if (G_BuildCommandButton(producer, GetClassName(upgrade_id), true, (uint32_t)level_value, &button)) {
        completed = UI_GetString("COLON_COMPLETED");
        snprintf(text, sizeof(text), "%s%s",
                 completed && strcmp(completed, "COLON_COMPLETED") ? completed : "Completed: ",
                 button.tooltip[0] ? button.tooltip : GetClassName(upgrade_id));
        UI_ShowText(clent, &MAKE(vec2_t, 0, 0), text, 2.0f);
    }
    sound = Theme_PlayerString(client, "ResearchComplete", NULL);
    if (sound && *sound) G_PlayUISoundForPlayer(clent, sound);
    G_SendOwnerMinimapAlert(producer);
}

/* TRAIN_START or RESEARCH_START for the producer's head item, the one that starts now. 1.29.2 fires them when an
 * item starts, not when it is queued: three Footmen queued at 1 s give train-start at 1, 21 and 41 s
 * (tools/parity/probes/econ-production.j, #1678). The trainee is the event source (GetTrainedUnitType) and the
 * upgrade the value (GetResearched). Revivals keep their own events; a Sacrifice raised none until #3075. */
void ProductionStarted(edict_t *producer) {
    edict_t *item = producer->build;
    if (!item || !G_UnitHasFlag(item, UNIT_FLAG_TRAINING) || G_HeroIsReviving(item)) return;
    if (G_UnitIsResearching(item)) {
        G_PublishEventWithValue(producer, EVENT_PLAYER_UNIT_RESEARCH_START, NULL, (int32_t)G_GetResearch(item)->upgrade);
        G_PublishEventWithValue(producer, EVENT_UNIT_RESEARCH_START, NULL, (int32_t)G_GetResearch(item)->upgrade);
        return;
    }
    G_PublishEventWithSource(producer, EVENT_PLAYER_UNIT_TRAIN_START, item);
    G_PublishEventWithSource(producer, EVENT_UNIT_TRAIN_START, item);
}

/* The producer is the triggering unit and the cancelled rawcode the event value (retail's GetTrainedUnitType;
 * GetTrainedUnit is a finish-only native). Publishing on the queue entity, freed right after, made the event queue drop
 * both events, so no train-cancel trigger ever ran. */
static void TrainingCancelled(edict_t *producer, edict_t const *item) {
    G_PublishEventWithValue(producer, EVENT_PLAYER_UNIT_TRAIN_CANCEL, NULL, (int32_t)item->class_id);
    G_PublishEventWithValue(producer, EVENT_UNIT_TRAIN_CANCEL, NULL, (int32_t)item->class_id);
}

static bool CancelTrainingQueueItem(edict_t *producer, uint32_t index, bool refund, bool activate_next) {
    edict_t *prev = NULL;
    edict_t *item;
    edict_t *next;
    gameClient_t *client;
    trainingRefund_t deferred_refund = {0};

    if (!producer) return false;
    item = producer->build;
    for (uint32_t i = 0; item && i < index; i++) {
        prev = item;
        item = ProductionNext(item);
    }
    if (!item) return false;
    if (G_HeroIsReviving(item)) return G_CancelHeroRevive(producer, item);
    if (!G_UnitHasFlag(item, UNIT_FLAG_TRAINING)) return false;

    next = ProductionNext(item);
    if (next == item) { /* linked after itself: the producer would keep naming it once it is freed */
        fprintf(stderr, "WC3: queue entry %ld at entity %ld is linked after itself\n", (long)(item - g_edicts), (long)(producer - g_edicts));
        next = NULL;
    }
    if (prev) ProductionSetNext(prev, next);
    else producer->build = next;
    ProductionSetNext(item, NULL);

    if (G_GetSacrifice(item)) {
        /* The input Acolyte was not charged and the owner restores it; Train
         * refunds only the resulting unit's authored cost, matching Warsmash. */
        SacrificeQueueMessage(producer, item, A_QUEUE_CANCEL);
        if (!M_IsDead(producer)) TrainingCancelled(producer, item); /* a killed Pit raised none in 1.29.2 (#3075) */
        if (refund) S_RefundTrainingCost(S_TrainingRefund(item));
        G_ClearUnitFood(item);
    } else if (G_UnitIsResearching(item)) {
        uint32_t const upgrade_id = G_GetResearch(item)->upgrade;
        if (refund) RefundResearchCost(item);
        G_AddPlayerTechInProgress(G_GetPlayerClientByNumber(item->s.player),
                                  upgrade_id, -1);
        /* The queue entity is freed immediately below, so carry the researched
         * rawcode as scalar event context instead of retaining its edict. */
        G_PublishEventWithValue(producer, EVENT_PLAYER_UNIT_RESEARCH_CANCEL, NULL, (int32_t)upgrade_id);
        G_PublishEventWithValue(producer, EVENT_UNIT_RESEARCH_CANCEL, NULL, (int32_t)upgrade_id);
    } else {
        TrainingCancelled(producer, item);
        if (refund) {
            trainingRefund_t const cost = S_TrainingRefund(item);
            if (activate_next && (cost.gold || cost.lumber)) deferred_refund = cost;
            else S_RefundTrainingCost(cost);
        }
        G_ClearUnitFood(item);
    }
    G_FreeEdict(item);

    client = G_GetPlayerClientByNumber(producer->s.player);
    if (client && client->ps.number == producer->s.player) G_InvalidateCommands(client);

    if (!producer->build) {
        if (activate_next && producer->stand) producer->stand(producer);
    } else if (!prev && activate_next && G_UnitHasFlag(producer->build, UNIT_FLAG_TRAINING) &&
               !G_UnitIsResearching(producer->build) && !G_HeroIsReviving(producer->build)) {
        /* A new ordinary-training head becomes active immediately. Research
         * and revival do not reserve Food Used. */
        ReserveTrainingFood(producer, producer->build);
    }
    if (deferred_refund.player) {
        edict_t *head = producer->build;
        uint32_t const producer_serial = producer->serial;
        uint32_t const head_serial = head ? head->serial : 0;
        /* Retail runs the train-cancel triggers before returning the paid resources (#1892). The removed item is
         * already retired, so a trigger can cancel or enqueue an order without acting on that item again. */
        G_RunEventsNow();
        S_RefundTrainingCost(deferred_refund);
        if (!producer->inuse || producer->serial != producer_serial || G_IsDeferredFree(producer) ||
            producer->build != head || (head && head->serial != head_serial)) return true;
    }
    if (producer->build && !prev && activate_next) ProductionStarted(producer); /* the next item starts now */
    return true;
}

bool G_CancelTrainingQueueItem(edict_t *producer, uint32_t index, bool refund) {
    return CancelTrainingQueueItem(producer, index, refund, true);
}

/* An entry freed outside the queue's own paths (once, RemoveUnit on a JASS handle that outlived the unit) is cancelled
 * without refund, as a forced removal ends a structure upgrade: the cancel unlinks it, takes back its research in
 * progress and its food, and frees it. Entries do not record their producer (a revival does), so the producers'
 * queues are searched; completion and cancel unlink an entry before they free it and find nothing here. */
bool G_CancelQueuedEntry(edict_t *entry) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *producer = g_edicts + i;
        uint32_t index = 0;
        if (!producer->inuse || producer == entry || G_UnitHasFlag(producer, UNIT_FLAG_TRAINING)) continue;
        for (edict_t *item = producer->build; item && index < MAX_BUILD_QUEUE; item = ProductionNext(item), index++)
            if (item == entry) return CancelTrainingQueueItem(producer, index, false, true);
    }
    return false;
}

void G_CancelTrainingQueue(edict_t *producer, bool refund) {
    if (!producer || !producer->build || !G_UnitHasFlag(producer->build, UNIT_FLAG_TRAINING)) return;
    while (producer->build && G_UnitHasFlag(producer->build, UNIT_FLAG_TRAINING)) {
        if (!CancelTrainingQueueItem(producer, 0, refund, false)) break;
    }
}

/* An Altar's absolute cap ("// Max revival cost of a hero": HeroMaxReviveCostGold, HeroMaxReviveCostLumber,
 * HeroMaxReviveTime). Unlike the factors these have a stock value to fall back on, so data without them is capped as
 * 1.29.2 is rather than left uncapped. */
static float HeroReviveCap(cstring_t key, float stock) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    /* BZ_HARDCODED_DATA_FALLBACK: the stock cap, only when the active data set leaves the key out. */
    return value && *value ? (float)atof(value) : stock;
}

static bool HeroReviveMisc(cstring_t key, float *out) {
    cstring_t value;
    if (!key || !out) return false;
    value = Stb_IniCacheFind(&game.config.misc, "Misc", key);
    if (!value || !*value) {
        fprintf(stderr, "Hero revival: missing Misc.%s\n", key);
        return false;
    }
    *out = (float)atof(value);
    return true;
}

bool G_UnitCanReviveHeroes(edict_t const *altar) {
    cstring_t revive = altar && altar->data.UnitProfile ? altar->data.UnitProfile->revive : NULL;
    /* Reforged exposes this capability through UnitProfile.Revive. RoC 1.0
     * authors it as the Arev passive in UnitAbilities. Keep that legacy data
     * fallback opt-in with the compatibility workarounds. */
    if (revive && *revive && atoi(revive) != 0) return true;
#if BZ_COMPAT_WORKAROUNDS
    /* Use actor lookup so script-added/removed Arev follows runtime semantics. */
    return G_ActorHasSkill(altar, "Arev");
#else
    return false;
#endif
}

bool G_HeroCanBeRevivedAt(edict_t const *altar, edict_t const *hero) {
    return altar && hero && altar->inuse && hero->inuse &&
        !(altar->svflags & SVF_DEADMONSTER) && G_UnitCanReviveHeroes(altar) &&
        altar->s.player == hero->s.player && hero->data.UnitBalance &&
        G_UnitIsHero(hero) && (hero->svflags & SVF_DEADMONSTER) &&
        G_HeroAwaitsRevival(hero) && !G_HeroIsReviving(hero);
}

/* The Altar rounds each level-scaled amount down to a multiple of five before absolute caps (#1808).
 * Truncating to whole gold instead charged 212 for a level 2 Paladin instead of 210. */
static float altar_amount(float value) { return floorf(value / 5.0f) * 5.0f; }

/* What bringing this Hero back costs, and for an Altar how long it takes. The Altar and the Tavern share the formula
 * in MiscGame.txt's comments, cost * (base + perLevel * (level - 1)) held at cost * maxFactor, with their own keys;
 * the Tavern's price is also held at HeroMaxAwakenCostGold/Lumber, and its revival takes no time. */
static bool HeroReviveValues(edict_t const *hero, heroReturn_t kind, heroCost_t *out) {
    heroCostKeys_t const *keys = &hero_cost_keys[kind];
    float goldBase, goldLevel, lumberBase, lumberLevel, maxFactor, maxGold = 0, maxLumber = 0;
    float timeFactor = 0, maxTimeFactor = 0, maxTime = 0, factor, cost;
    uint32_t level;
    bool capped = keys->maxGold != NULL;
    *out = (heroCost_t){0};
    if (!hero || !hero->data.UnitBalance || !G_UnitIsHero(hero)) return false;
    if (!HeroReviveMisc(keys->base, &goldBase) ||
        !HeroReviveMisc(keys->level, &goldLevel) ||
        !HeroReviveMisc(keys->lumberBase, &lumberBase) ||
        !HeroReviveMisc(keys->lumberLevel, &lumberLevel) ||
        !HeroReviveMisc(keys->maxFactor, &maxFactor)) return false;
    if (keys->maxGold &&
        (!HeroReviveMisc(keys->maxGold, &maxGold) || !HeroReviveMisc(keys->maxLumber, &maxLumber))) return false;
    if (kind == HERO_RETURN_REVIVE &&
        (!HeroReviveMisc("ReviveTimeFactor", &timeFactor) ||
         !HeroReviveMisc("ReviveMaxTimeFactor", &maxTimeFactor))) return false;
    /* The Altar's caps were not read, so a map's expensive or slow hero revived for its full formula price. The
     * lumber cap is literal: 1.29.2's 0 holds a revival's lumber at none, as its zero lumber factors already do. */
    if (kind == HERO_RETURN_REVIVE) {
        maxGold = HeroReviveCap("HeroMaxReviveCostGold", WC3_MAX_REVIVE_GOLD);
        maxLumber = HeroReviveCap("HeroMaxReviveCostLumber", WC3_MAX_REVIVE_LUMBER);
        maxTime = HeroReviveCap("HeroMaxReviveTime", WC3_MAX_REVIVE_TIME);
        capped = true;
    }

    level = MAX(1, hero->unit_state->hero.level);
    factor = goldBase + goldLevel * (float)(level - 1);
    if (maxFactor > 0.0f) factor = MIN(factor, maxFactor);
    cost = MAX(0.0f, (float)MAX(0, hero->data.UnitBalance->goldCost) * factor);
    if (kind == HERO_RETURN_REVIVE) cost = altar_amount(cost);
    out->gold = (uint32_t)(capped ? MIN(cost, MAX(0.0f, maxGold)) : cost);

    factor = lumberBase + lumberLevel * (float)(level - 1);
    if (maxFactor > 0.0f) factor = MIN(factor, maxFactor);
    cost = MAX(0.0f, (float)MAX(0, hero->data.UnitBalance->lumberCost) * factor);
    if (kind == HERO_RETURN_REVIVE) cost = altar_amount(cost);
    out->lumber = (uint32_t)(capped ? MIN(cost, MAX(0.0f, maxLumber)) : cost);

    factor = (float)MAX(0, hero->data.UnitBalance->buildTime) * (float)level * timeFactor;
    if (maxTimeFactor > 0.0f) {
        float const maximum = (float)MAX(0, hero->data.UnitBalance->buildTime) * maxTimeFactor;
        factor = MIN(factor, maximum);
    }
    /* Even a positive time below five seconds takes one second in 1.29.2. */
    if (kind == HERO_RETURN_REVIVE && factor > 0.0f) factor = MIN(MAX(1.0f, altar_amount(factor)), MAX(0.0f, maxTime));
    /* SetPlayerHandicapReviveTime scales the owner's revive times. */
    if (hero->s.player < MAX_PLAYERS) factor *= game.clients[hero->s.player].jass.handicap_revive;
    out->seconds = MAX(0.0f, factor);
    return true;
}

uint32_t G_HeroReviveGoldCost(edict_t const *hero) {
    heroCost_t cost;
    HeroReviveValues(hero, HERO_RETURN_REVIVE, &cost);
    return cost.gold;
}

uint32_t G_HeroReviveLumberCost(edict_t const *hero) {
    heroCost_t cost;
    HeroReviveValues(hero, HERO_RETURN_REVIVE, &cost);
    return cost.lumber;
}

float G_HeroReviveTime(edict_t const *hero) {
    heroCost_t cost;
    HeroReviveValues(hero, HERO_RETURN_REVIVE, &cost);
    return cost.seconds;
}

/* The Tavern's price for this Hero (s_awaken.c charges it); false when Misc lacks an Awaken key, which is logged. */
bool G_HeroAwakenCost(edict_t const *hero, uint32_t *gold, uint32_t *lumber) {
    heroCost_t cost;
    bool const priced = HeroReviveValues(hero, HERO_RETURN_AWAKEN, &cost);
    *gold = cost.gold;
    *lumber = cost.lumber;
    return priced;
}

/* The Hero a "revive:<entity>" (Altar) or "awaken:<entity>" (Tavern) command button names, and which of the two it
 * is. The entity number is the button's identity, so two dead Heroes of one type stay apart; NULL for any other
 * command and for a number that is no entity in use. */
edict_t *G_HeroReturnCommand(cstring_t command, heroReturn_t *kind) {
    static cstring_t const prefix[HERO_RETURN_COUNT] = {
        [HERO_RETURN_REVIVE] = "revive:",
        [HERO_RETURN_AWAKEN] = "awaken:",
    };
    FOR_LOOP(i, HERO_RETURN_COUNT) {
        size_t const skip = strlen(prefix[i]);
        char *end = NULL;
        unsigned long number;
        if (!command || strncmp(command, prefix[i], skip)) continue;
        number = strtoul(command + skip, &end, 10);
        if (end == command + skip || *end || number >= (unsigned long)globals.num_edicts) return NULL;
        if (kind) *kind = (heroReturn_t)i;
        return globals.edicts[number].inuse ? &globals.edicts[number] : NULL;
    }
    return NULL;
}

/* The price such a button shows in its tooltip: the Hero's, by the building's factors, never a unit type's. */
bool G_HeroReturnCommandCost(cstring_t command, uint32_t *gold, uint32_t *lumber) {
    heroReturn_t kind;
    heroCost_t cost;
    edict_t const *hero = G_HeroReturnCommand(command, &kind);
    if (!hero || !HeroReviveValues(hero, kind, &cost)) return false;
    *gold = cost.gold;
    *lumber = cost.lumber;
    return true;
}

uint32_t G_ProductionQueueCount(edict_t *producer) {
    uint32_t count = 0;
    for (edict_t *item = producer ? producer->build : NULL; item && count < MAX_BUILD_QUEUE; item = ProductionNext(item)) {
        count++;
        if (ProductionNext(item) == item) break;
    }
    return count;
}

/* Read the same FIFO traversed by Train and the production HUD. No queue
 * pointers or internal entity layout escape the game module. */
bool G_GetProductionQueueOrder(edict_t *producer, uint32_t index, uint32_t *ability_id, float *progress) {
    edict_t *item = producer ? producer->build : NULL;
    if (index >= MAX_BUILD_QUEUE || !ability_id || !progress) return false;
    for (uint32_t i = 0; item && i < index; i++) item = ProductionNext(item);
    if (!item || !G_UnitHasFlag(item, UNIT_FLAG_TRAINING) || G_HeroIsReviving(item)) return false;
    research_t const *study = G_GetResearch(item);
    *ability_id = study ? study->upgrade : item->class_id;
    *progress = 0.0f;
    if (!index) {
        if (study && study->duration > 0)
            *progress = study->progress / study->duration;
        else if (item->health.max_value > 0) *progress = item->health.value / item->health.max_value;
    }
    *progress = MAX(0.0f, MIN(1.0f, *progress));
    return *ability_id != 0;
}

static void RefreshReviveUI(edict_t *altar) {
    edict_t *clent;
    gameClient_t *client;
    if (!altar) return;
    client = G_GetPlayerClientByNumber(altar->s.player);
    clent = G_GetPlayerEntityByNumber(altar->s.player);
    if (client) G_InvalidateCommands(client);
    if (clent) {
        G_RefreshResourceBar(clent);
        G_RefreshCommandCardPreservingMode(clent);
        Get_Portrait_f(clent);
    }
}

static void RefundHeroRevive(edict_t *altar, edict_t *hero) {
    gameClient_t *client;
    revival_t const *revival = G_GetRevival(hero);
    if (!altar || !revival) return;
    client = G_GetPlayerClientByNumber(revival->player);
    if (!client || client->ps.number != revival->player) return;
    /* All of the charge came back whatever Misc said; ReviveRefundRate sets the share. */
    G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_GOLD, G_CancelRefund("ReviveRefundRate", WC3_REVIVE_REFUND_RATE, revival->gold));
    G_AddResource(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, G_CancelRefund("ReviveRefundRate", WC3_REVIVE_REFUND_RATE, revival->lumber));
}

static bool ShowTrainedUnit(edict_t *townhall, edict_t *unit) {
    vec2_t origin;
    float angle;

    if (!SP_FindUnitExitPosition(townhall, unit, &origin, &angle)) {
        return false;
    }
    unit->s.origin2 = origin;
    unit->s.angle = unit->facing = angle;
    G_SetUnitFlag(unit, UNIT_FLAG_TRAINING, false);
    G_SetUnitFlag(unit, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED, false);
    G_SetUnitFlag(unit, UNIT_FLAG_TRAINING_TOKEN, false);
    unit->s.renderfx &= ~RF_HIDDEN;
    G_GiveGroupId(unit);
    /* Freshly trained Heroes spawn with full mana (retail 1.29.2); mana0=100 applies only to Altar revival. */
    if (G_UnitIsHero(unit) && unit->mana.max_value > 0.0f) unit->mana.value = unit->mana.max_value;
    /* Food Used was already reserved on this queue entity. Completion only
     * activates Food Made; it must not charge Food Used a second time. */
    G_SetUnitFoodMade(unit, unit->data.UnitBalance->foodMade);
    unit->stand(unit);
    G_HeroShortcutJoins(unit);
    G_InvalidateUnitShortcutsForUnit(unit);
    /* 1.29.2 makes the unit here, so it enters its regions before the train-finish event. It entered them on the next
     * step. Not by the mark: a trainee queued in an older save has none. */
    G_UnitEnteredWorldNow(unit);
    return true;
}

static bool CompleteHeroRevive(edict_t *altar, edict_t *hero) {
    vec2_t origin;
    float angle;
    edict_t *next;
    revival_t *revival = G_GetRevival(hero);

    if (!altar || !hero || !hero->inuse || !revival || !revival->reviving || !revival->awaiting ||
        !(hero->svflags & SVF_DEADMONSTER)) return false;
    if (!SP_FindUnitExitPosition(altar, hero, &origin, &angle)) return false;

    next = revival->queue_next;
    altar->build = next;
    revival->reviving = false;
    revival->producer = NULL;
    revival->queue_next = NULL;
    revival->player = 0;
    hero->s.angle = hero->facing = angle;
    G_ReviveHero(hero, origin.x, origin.y);
    G_PublishEventWithSource(hero, EVENT_PLAYER_HERO_REVIVE_FINISH, altar);
    G_PublishEventWithSource(hero, EVENT_UNIT_HERO_REVIVE_FINISH, altar);
    G_ApplyRallyOrder(altar, hero);
    RefreshReviveUI(altar);
    if (!altar->build) altar->stand(altar);
    else ProductionStarted(altar);
    return true;
}

static bool CompleteResearch(edict_t *producer, edict_t *item) {
    research_t *study = G_GetResearch(item);
    gameClient_t *client;
    edict_t *next;
    uint32_t upgrade_id;
    int32_t level_value;

    if (!producer || !item || !(study && study->upgrade)) return false;
    client = G_GetPlayerClientByNumber(item->s.player);
    if (!client || client->ps.number != item->s.player) return false;

    upgrade_id = study->upgrade;
    level_value = study->level;
    next = item->build;
    producer->build = next;
    item->build = NULL;
    G_AddPlayerTechInProgress(client, upgrade_id, -1);
    G_SetPlayerTechResearched(client, upgrade_id, level_value);
    G_PublishEventWithValue(producer, EVENT_PLAYER_UNIT_RESEARCH_FINISH, NULL, (int32_t)upgrade_id);
    G_PublishEventWithValue(producer, EVENT_UNIT_RESEARCH_FINISH, NULL, (int32_t)upgrade_id);
    G_BOT_TRACE(producer->s.player, NULL, "upgrade_completed",
               "producer=%ld upgrade=%.4s level=%d", (long)(producer - g_edicts),
               (cstring_t)&upgrade_id, level_value);
    ShowResearchComplete(producer, upgrade_id, level_value);
    G_FreeEdict(item);
    ProductionStarted(producer);

    if (producer->build && G_UnitHasFlag(producer->build, UNIT_FLAG_TRAINING) &&
        !G_UnitIsResearching(producer->build) && !G_HeroIsReviving(producer->build)) {
        ReserveTrainingFood(producer, producer->build);
    }
    if (!producer->build && producer->stand) producer->stand(producer);
    RefreshTrainingQueue(producer);
    return true;
}

/* A train-finish trigger can register the new unit's order listener (#2471). Resolve the point again after
 * the callback, which may have changed the rally or removed either unit. */
static void train_rally(edict_t *producer, edict_t *unit) {
    vec2_t point;
    if (G_ResolveRallyTarget(producer, &point, NULL) == RALLY_TARGET_POINT) {
        uint32_t const producer_serial = producer->serial, unit_serial = unit->serial;
        G_RunEventsNow();
        if (!producer->inuse || producer->serial != producer_serial || G_IsDeferredFree(producer) ||
            !unit->inuse || unit->serial != unit_serial || G_IsDeferredFree(unit)) return;
        if (G_ResolveRallyTarget(producer, &point, NULL) == RALLY_TARGET_POINT) {
            unit_issue_point_order(unit, "smart", &MAKE(pointOrderParams_t, .point = &point,
                .issuer_player = unit->s.player, .movement_event_id = 851970));
            return;
        }
    }
    G_ApplyRallyOrder(producer, unit);
}

/* A structure's training queue survives orders. A worker's build target, the self-link during
 * construction and the link from one hidden queue entry to the next are not producers. */
bool G_StructureHasTrainingQueue(edict_t const *producer) {
    edict_t const *head = producer ? producer->build : NULL;
    return head && head != producer && head->inuse && G_UnitHasFlag(head, UNIT_FLAG_TRAINING) &&
        !G_UnitHasFlag(producer, UNIT_FLAG_TRAINING) && G_UnitIsStructure(producer);
}

void ai_train_build(edict_t *ent) {
    /* RemoveUnit retires the producer at frame end. Finishing a trainee after a TRAIN_START
     * trigger sold the tower detached it from the queue before removal could cancel it. */
    if (G_IsDeferredFree(ent) || G_BuildingIsUnsummoning(ent)) return;
    if (!ent || !ent->build) {
        if (ent && ent->stand) ent->stand(ent);
        return;
    }
    if (S_UnitIsFreezingBreathFrozen(ent)) return;
    if (G_HeroIsReviving(ent->build)) {
        edict_t *hero = ent->build;
        revival_t *revival = G_GetRevival(hero);
        float required;

        if (!hero->inuse || !revival->awaiting || !(hero->svflags & SVF_DEADMONSTER)) {
            G_CancelHeroRevive(ent, hero);
            return;
        }
        if (G_PlayerInstantBuild(ent->s.player)) {
            CompleteHeroRevive(ent, hero);
            return;
        }
        required = G_HeroReviveTime(hero);
        if (required <= 0.0f) return;
        /* Orders run before the Altar thinks. Counting that frame finished a 35 s revival early,
         * while float drift hid the error at 110 s (#2067). */
        if (revival_just_started(&level.revival_starts, G_Time(), hero->s.number)) return;
        float const step = (float)FRAMETIME / 1000.0f;
        revival->progress += step;
        if (G_ProductionDue(revival->progress, required, step)) CompleteHeroRevive(ent, hero);
        return;
    }

    if (G_UnitIsResearching(ent->build)) {
        edict_t *research = ent->build;

        research_t *study = G_GetResearch(research);
        if (study->duration <= 0.0f || G_PlayerInstantBuild(ent->s.player)) {
            CompleteResearch(ent, research);
            return;
        }
        float const step = (float)FRAMETIME / 1000.0f * G_PlayerWorkRate(ent->s.player); /* warpten: 16 times */
        if (study->started != G_Time()) study->progress += step; /* queued this frame: first step next tick (#1720) */
        if (G_ProductionDue(study->progress, study->duration, step)) CompleteResearch(ent, research);
        return;
    }

    /* If the sacrificed worker disappears, the owner invalidates the result;
     * cancel and refund its authored cost instead of completing from stale. */
    if (G_GetSacrifice(ent->build) && !SacrificeQueueMessage(ent, ent->build, A_QUEUE_VALIDATE)) {
        CancelTrainingQueueItem(ent, 0, true, true);
        return;
    }
    if (!ReserveTrainingFood(ent, ent->build)) return;
    {
        float const duration = MAX(1.0f, (float)ent->build->data.UnitBalance->buildTime * 1000.0f);
        float const k = (float)FRAMETIME * G_PlayerWorkRate(ent->s.player) / duration; /* warpten: 16 times */
        edictStat_s *hp = &ent->build->health;
        /* 1.29.2 counts a unit queued at 1.00 from the next tick, so a 15 s Peasant ends at 16.00 (#1720); one that
         * follows another starts inside this think, after this tick's step, and needs no check. */
        if (G_PlayerInstantBuild(ent->s.player)) hp->value = hp->max_value;
        else if (ent->build->spawn_time != G_Time()) hp->value += hp->max_value * k;
        if (G_ProductionDue(hp->value, hp->max_value, hp->max_value * k)) {
            edict_t *clent = G_GetPlayerEntityByNumber(ent->s.player);
            edict_t *completed = ent->build;
            edict_t *next = completed->build;

            hp->value = hp->max_value; /* clamp; placement retries every tick until space clears */
            if (!ShowTrainedUnit(ent, completed)) {
                return;
            }
            /* Queued units use build as the next-item link, while unit_stand()
             * clears build for the completed unit. Preserve the producer's queue
             * link before revealing/standing the completed unit. */
            ent->build = next;
            if (ent->build && G_UnitHasFlag(ent->build, UNIT_FLAG_TRAINING) && !G_UnitIsResearching(ent->build))
                ReserveTrainingFood(ent, ent->build);
            G_InvalidateCommands(G_GetPlayerClientByNumber(ent->s.player));
            G_QueueReadySound(completed);
            G_SendOwnerMinimapAlert(completed);
            G_PlayerScoreUnitTrained(completed);
            /* The producer is the triggering unit and the finished unit the event
             * source, as for TRAIN_START. Publishing on the finished unit made
             * GetTriggerUnit the new unit, so Line Tower Wars' Sell trigger removed
             * the Sell unit and left the tower; the producer's own unit event never
             * fired. */
            G_PublishEventWithSource(ent, EVENT_PLAYER_UNIT_TRAIN_FINISH, completed);
            G_PublishEventWithSource(ent, EVENT_UNIT_TRAIN_FINISH, completed);
            if (ent->build) ProductionStarted(ent);
            G_BotUnitReady(completed);
#ifdef WC3_DEBUG_AI
            fprintf(stderr, "WC3_DEBUG_AI training complete producer=%ld unit=%ld id=%.4s player=%u\n",
                (long)(ent - g_edicts), (long)(completed - g_edicts), (cstring_t)&completed->class_id, completed->s.player);
#endif
            G_BOT_TRACE(completed->s.player, NULL, "unit_completed",
                       "producer=%ld unit=%ld type=%.4s", (long)(ent - g_edicts),
                       (long)(completed - g_edicts), (cstring_t)&completed->class_id);
            if (!ent->build && ent->currentmove && ent->currentmove->think == ai_train_build) {
                ent->stand(ent);
            }
            if (clent) Get_Portrait_f(clent);
            train_rally(ent, completed);
            /* Last, as its triggers can take either away: the Acolyte outlives the Shade's TRAIN_FINISH (#3075). */
            if (G_GetSacrifice(completed)) SacrificeQueueMessage(ent, completed, A_QUEUE_COMPLETE);
        }
    }
}

static umove_t train_move_train = { "stand work", ai_train_build, NULL, CAbilityTrain };

/* Train-owned queue mechanisms shared with sacrifice queue creation. */
void TrainSetBuildMove(edict_t *producer) {
    if (producer) unit_setmove(producer, &train_move_train);
}

void G_RefreshTrainingQueue(edict_t *producer) { RefreshTrainingQueue(producer); }

void unit_add_build_queue(edict_t *self, edict_t *item) {
    edict_t *last = ProductionLast(self);

    /* Queued units must not run stand/birth callbacks, which clear build and used to sever the queue behind them. */
    item->currentmove = NULL;
    item->animation = NULL;
    /* The queue may already end in item's slot (it kept naming a freed entry): linking it there again made it its own
     * successor. */
    if (!last) self->build = item;
    else if (last != item) ProductionSetNext(last, item);
    else fprintf(stderr, "WC3: entity %ld is already queued at %ld\n", (long)(item - g_edicts), (long)(self - g_edicts));
}

bool G_QueueHeroRevive(edict_t *altar, edict_t *hero) {
    gameClient_t *client;
    uint32_t gold, lumber;
    heroCost_t cost;

    if (!G_HeroCanBeRevivedAt(altar, hero) || G_ProducerOccupied(altar) || G_ProductionQueueCount(altar) >= MAX_BUILD_QUEUE) return false;
    client = G_GetPlayerClientByNumber(altar->s.player);
    if (!client || client->ps.number != altar->s.player ||
        !HeroReviveValues(hero, HERO_RETURN_REVIVE, &cost) || cost.seconds <= 0.0f) return false;
    gold = cost.gold, lumber = cost.lumber;
    if (gold >client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] ||
        lumber > client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]) return false;
    /* 1.29.2 refuses a revival the player has no food for and takes the Hero's food as the revival queues, before
     * it stands (tools/parity/probes/revive-food.j); a cancel gives it back. The Altar used to charge only gold and
     * lumber, and the Hero took its food when it stood, over the cap. */
    if (!G_ReserveTrainingFood(hero)) {
        edict_t *clent = G_GetPlayerEntityByNumber(altar->s.player);
        if (clent && client->connected) G_ShowCommandErrorKey(clent, G_FoodCommandErrorKey(client, hero->data.UnitBalance->foodUsed), NULL);
        return false;
    }

    revival_t *revival = G_AddRevival(hero);
    *revival = (revival_t){ .component = revival->component, .awaiting = revival->awaiting, .reviving = true,
                            .producer = altar, .player = altar->s.player, .gold = (int32_t)gold, .lumber = (int32_t)lumber };
    revival_started(&level.revival_starts, G_Time(), hero->s.number);
    unit_add_build_queue(altar, hero);
    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;
    unit_setmove(altar, &train_move_train);
    G_PublishEventWithSource(hero, EVENT_PLAYER_HERO_REVIVE_START, altar);
    G_PublishEventWithSource(hero, EVENT_UNIT_HERO_REVIVE_START, altar);
    RefreshReviveUI(altar);
    return true;
}

bool G_CancelHeroRevive(edict_t *altar, edict_t *hero) {
    edict_t *prev = NULL;
    edict_t *item;
    edict_t *next;
    revival_t *revival = G_GetRevival(hero);
    uint32_t steps = 0;

    if (!altar || !revival || !revival->reviving || revival->producer != altar) return false;
    for (item = altar->build; item && item != hero; prev = item, item = ProductionNext(item))
        if (G_ProductionQueueOverrun(altar, ++steps)) return false;
    if (!item) return false;
    next = ProductionNext(item);
    if (prev) ProductionSetNext(prev, next);
    else altar->build = next;
    RefundHeroRevive(altar, hero);
    G_SetUnitFoodUsed(hero, 0); /* the food G_QueueHeroRevive took; the dead Hero holds none */
    *revival = (revival_t){ .component = revival->component, .awaiting = revival->awaiting }; /* The corpse still awaits revival. */
    G_PublishEventWithSource(hero, EVENT_PLAYER_HERO_REVIVE_CANCEL, altar);
    G_PublishEventWithSource(hero, EVENT_UNIT_HERO_REVIVE_CANCEL, altar);
    RefreshReviveUI(altar);
    if (!altar->build && !M_IsDead(altar) && altar->stand) altar->stand(altar);
    else if (!prev) ProductionStarted(altar);
    return true;
}

void G_CancelHeroRevives(edict_t *altar) {
    edict_t *visited[MAX_BUILD_QUEUE];
    edict_t *item;
    edict_t *next;
    uint32_t visited_count = 0;

    /* This cleanup is also called for ordinary units on death/removal. Their
     * build pointer can name a construction target, whose self-link is not a
     * production queue. Construction itself cannot own an active revive queue. */
    if (!altar || !G_UnitCanReviveHeroes(altar) || G_GetConstruction(altar) || altar->build == altar) return;
    item = altar->build;
    while (item) {
        for (uint32_t i = 0; i < visited_count; i++) {
            if (visited[i] == item) {
                fprintf(stderr, "WC3: cyclic Hero-revive queue at producer %ld (item %ld)\n",
                        (long)(altar - g_edicts), (long)(item - g_edicts));
                return;
            }
        }
        if (visited_count >= MAX_BUILD_QUEUE) {
            fprintf(stderr, "WC3: Hero-revive queue exceeds %d entries at producer %ld\n",
                    MAX_BUILD_QUEUE, (long)(altar - g_edicts));
            return;
        }
        visited[visited_count++] = item;
        next = ProductionNext(item);
        if (G_HeroIsReviving(item)) G_CancelHeroRevive(altar, item);
        item = next;
    }
}

void unit_build(edict_t *self, uint32_t class_id) {
    bool was_empty;
    edict_t *ent;

    was_empty = self->build == NULL;
    ent = SP_SpawnAtLocation(class_id, self->s.player, &self->s.origin2);
    G_ReleaseGroupId(ent); /* 1.29.2 makes the unit when it is done: ShowTrainedUnit */
    G_SetUnitFlag(ent, UNIT_FLAG_TRAINING, true);
    G_SetUnitFlag(ent, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED, false);
    G_SetHealth(ent, 0);
    /* SP_SpawnAtLocation already ran birth; calling it twice reset the trained unit and crashed sparse fixtures. */
    ent->s.renderfx |= RF_HIDDEN;
    unit_add_build_queue(self, ent);
    /* Only a trainee that starts at once fires TRAIN_START here; a queued one fires it when it starts (#1678). */
    if (was_empty) ProductionStarted(self);
    G_BOT_TRACE(self->s.player, NULL, "unit_queued",
               "producer=%ld unit=%ld type=%.4s queue=%u",
               (long)(self - g_edicts), (long)(ent - g_edicts),
               (cstring_t)&class_id, G_ProductionQueueCount(self));
    if (was_empty) {
        /* Queue insertion makes this item active immediately. Food reservation
         * must therefore happen before a later Train command performs its
         * command-time food check. */
        ReserveTrainingFood(self, ent);
    }
    /* A tower keeps firing while training, including during a one-second Sell. Its ordinary
     * thinker advances the queue alongside combat, so leave acquisition and the current shot intact. */
    if (G_UnitIsStructure(self) && unit_has_attack(self) && self->currentmove &&
        (self->currentmove->think == ai_stand || self->currentmove->proc == CAbilityAttack ||
         self->currentmove->proc == CAbilityAttackGround)) return;
    unit_setmove(self, &train_move_train);
}

bool G_QueueResearchEx(edict_t *producer, uint32_t upgrade_id, bool report_errors) {
    gameClient_t *client;
    edict_t *clent;
    edict_t *item;
    buildCommandState_t state;
    int32_t level_value = 0;
    int32_t gold, lumber;
    float duration;
    char reason[128];

    if (!producer || !upgrade_id || G_ProductionQueueCount(producer) >= MAX_BUILD_QUEUE) return false;
    client = G_GetPlayerClientByNumber(producer->s.player);
    if (!client || client->ps.number != producer->s.player) return false;
    clent = G_GetPlayerEntityByNumber(producer->s.player);
    state = G_GetResearchCommandState(client, producer, upgrade_id, &level_value, reason, sizeof(reason));
    if (state != BUILD_COMMAND_AVAILABLE) {
        if (report_errors && clent && client->connected && reason[0]) G_ShowBuildCommandError(clent, state, reason);
        return false;
    }

    gold = G_UpgradeGoldCost(upgrade_id, level_value);
    lumber = G_UpgradeLumberCost(upgrade_id, level_value);
    duration = G_UpgradeResearchTime(upgrade_id, level_value);
    if (gold > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] ||
        lumber > (int32_t)client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]) return false;

    item = G_Spawn();
    if (!item) return false;
    /* This is queue state, not a world unit/tech entity. Keep class_id zero so
     * generic entity-count queries never mistake in-progress research for a
     * completed technology or owned unit of the same rawcode. */
    item->class_id = 0;
    item->s.player = producer->s.player;
    G_SetUnitFlag(item, UNIT_FLAG_TRAINING, true);
    item->s.renderfx |= RF_HIDDEN;
    research_t *study = G_AddResearch(item);
    *study = (research_t){ .component = study->component, .upgrade = upgrade_id, .level = level_value,
                           .gold = gold, .lumber = lumber, .duration = duration, .started = G_Time() };
    unit_add_build_queue(producer, item);

    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;
    G_AddPlayerTechInProgress(client, upgrade_id, 1);
    /* GetResearchingUnit is the producer and GetResearched the upgrade; a queued research fires RESEARCH_START when
     * it starts (#1678). */
    if (producer->build == item) ProductionStarted(producer);
    G_BOT_TRACE(producer->s.player, NULL, "upgrade_queued",
               "producer=%ld upgrade=%.4s level=%d", (long)(producer - g_edicts),
               (cstring_t)&upgrade_id, level_value);
    unit_setmove(producer, &train_move_train);
    if (clent && client->connected) {
        G_RefreshResourceBar(clent);
        G_RefreshCommandCardPreservingMode(clent);
        Get_Portrait_f(clent);
    }
    return true;
}

bool G_QueueResearch(edict_t *producer, uint32_t upgrade_id) { return G_QueueResearchEx(producer, upgrade_id, true); }

bool SP_TrainUnitEx(edict_t *townhall, uint32_t class_id, bool report_errors) {
    gameClient_t *client;
    edict_t *clent, *item;
    player_t *player;
    buildCommandState_t state;
    bool token;
    char reason[128];

    /* Reject overflow before paying or spawning: the active trainee already occupies the first slot. */
    if (!townhall || !class_id || G_ProductionQueueCount(townhall) >= MAX_BUILD_QUEUE) return false;
    client = G_GetPlayerClientByNumber(townhall->s.player);
    if (!client || client->ps.number != townhall->s.player) return false;
    clent = G_GetPlayerEntityByNumber(townhall->s.player);
    state = G_GetTrainCommandState(client, townhall, class_id, reason, sizeof(reason));
    if (state != BUILD_COMMAND_AVAILABLE) {
        if (report_errors && clent && client->connected && reason[0]) G_ShowBuildCommandError(clent, state, reason);
        return false;
    }
    player = G_GetPlayerByNumber(townhall->s.player);
    token = G_HeroTokenPays(player, class_id);
    if (player_pay(player, class_id)) {
        unit_build(townhall, class_id);
        /* unit_build appends, so the queue's tail is the new trainee: remember what paid for it for a cancel. */
        item = ProductionLast(townhall);
        G_SetUnitFlag(item, UNIT_FLAG_TRAINING_TOKEN, token);
        if (clent) {
            Get_Portrait_f(clent);
            G_RefreshCommandCardPreservingMode(clent);
        }
        return true;
    } else if (report_errors && clent && client->connected) {
        G_ShowCommandErrorText(clent, "Not enough resources");
    }
    return false;
}

bool SP_TrainUnit(edict_t *townhall, uint32_t class_id) { return SP_TrainUnitEx(townhall, class_id, true); }

BZ_ABILITY_PROC(CAbilityTrain) {
    /* With another move active the work animation no longer ticks the queue. Count one
     * production step, respecting the same pause and stun gates as the ordinary thinker. */
    if (msg == A_UPDATE) {
        if (!ent || M_IsDead(ent) || !ent->build || !ent->currentmove || ent->currentmove == &train_move_train ||
            !G_StructureHasTrainingQueue(ent) || G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) ||
            unit_hasstatusstate(ent, WC3_STATUS_STATE_STUNNED)) return false;
        ai_train_build(ent);
        return true;
    }
    return CAbilityNoop(ent, msg, call);
}
