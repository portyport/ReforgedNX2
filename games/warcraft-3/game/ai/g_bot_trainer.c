#include "ai/bot_trainer.h"
#include "units/building_upgrade.h"
#include "units/production_early.h"

/* How a finished building of the player's town could train the unit, training or not (BUILD_COMMAND_ABSENT for any
 * other edict): a SetProduce request goes to an AVAILABLE one that is not busy. */
buildCommandState_t G_BotTrainer(player_t *player, edict_t *ent, uint32_t class_id, int32_t town_id) {
    if (!G_BotUnitAlive(ent) || ent->s.player != PLAYER_NUM(player) || G_GetConstruction(ent) ||
        !G_BotUnitAtTown(player, ent, town_id)) return BUILD_COMMAND_ABSENT;
    return G_GetTrainCommandState(G_GetPlayerClientByNumber(ent->s.player), ent, class_id, NULL, 0);
}

/* The frame's scripts run ahead of its entities, so a unit due on a pass was always still in training there and its
 * successor waited for the next pass. 1.29.2 wakes a script between two steps of its clock, and the step that finished
 * the unit fell up to 3 ms before the pass about as often as after it (#2342). Finish the ones that did come first. */
void G_BotFinishProduction(void) {
    bool done = false;
    FILTER_EDICTS(ent, ent->inuse && ent->s.player < MAX_PLAYERS && level.bots[ent->s.player].vm &&
        !level.bots[ent->s.player].paused && G_UnitIsStructure(ent) && G_FinishProductionDue(ent)) done = true;
    if (done) G_RunEventsNow(); /* a finish reaches its triggers before the script goes on */
}

bool G_BotTrainerBusy(edict_t *ent) { return G_UnitHasFlag(ent, UNIT_FLAG_TRAINING) || G_ProductionQueueCount(ent); }

/* 1.29.2's scripts have no revive native: common.ai's build loop asks SetProduce for a Hero the player owns dead
 * (n03_purple.ai: "revive Tichondrius as first priority", a Hero no Altar trains). This is that Hero for a requested
 * type: one an Altar can take now before one still dissipating or already in a queue, which only says that the
 * request is no order for a new Hero. */
edict_t *G_BotDeadHero(player_t *player, uint32_t class_id) {
    edict_t *dead = NULL;
    FILTER_EDICTS(ent, ent->inuse && ent->s.player == PLAYER_NUM(player) && ent->class_id == class_id &&
        (ent->svflags & SVF_DEADMONSTER) && G_UnitIsHero(ent) && !(ent->aiflags & AI_ILLUSION)) {
        if (G_HeroAwaitsRevival(ent) && !G_HeroIsReviving(ent)) return ent;
        dead = ent;
    }
    return dead;
}

/* Whether a SetProduce request that did not start in full still waits for something the player has, which 1.29.2
 * answers with true (tools/parity/probes/produce-answers.j, #2905). common.ai's OneBuildLoop ends its pass on false, so
 * the answer decides whether the rest of the build order is asked for in this pass. A trained unit waits while one
 * finished trainer of it stands idle (food, gold or a requirement is missing), a dead Hero until an Altar revives him.
 * A trainer at work, becoming another building or unfinished, or none at all, is nothing to wait for, and a building
 * never waits: its worker was sent or not. Fix: every request the player could ever serve answered true, only the
 * trained unit whose every trainer was busy did not (#1606, #2886), so a computer asked for units its retail twin was
 * still saving for. */
bool G_BotRequestWaits(player_t *player, uint32_t class_id, int32_t town_id) {
    edict_t const *dead = player ? G_BotDeadHero(player, class_id) : NULL;
    if (!player || G_UnitIsBuilding(class_id)) return false;
    if (dead) return !G_HeroIsReviving(dead);
    FILTER_EDICTS(ent, G_BotTrainer(player, ent, class_id, town_id) != BUILD_COMMAND_ABSENT && !G_ProducerOccupied(ent) &&
        !G_BotTrainerBusy(ent)) return true;
    return false;
}
