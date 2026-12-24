/*
 * production_early.c -- production that 1.29.2 finishes just before a computer's script wakes. The frame's scripts run
 * ahead of its entities here, so without this each one ended after them. See docs/games/warcraft-3/tick-clock.md.
 */
#include "units/production_early.h"
#include "core/g_tick_clock.h"
#include "skills/train_group.h"
#include "units/production_tick.h"

/* `done` of `total` seconds before this frame's step. The start follows from the frames it took, as no kind of
 * production but research keeps one; time spent paused or frozen moves it along. */
static bool done_by_now(float done, float total) {
    float const step = (float)FRAMETIME / 1000.0f;
    if (total <= 0 || !G_ProductionDue(done + step, total, step)) return false;
    uint32_t const took = (uint32_t)ceilf(total / step - 0.5f) * FRAMETIME;
    return took <= G_Time() && G_TicksDone(G_Time() - took, total, G_Time());
}

bool G_FinishProductionDue(edict_t *building) {
    float const rate = G_PlayerWorkRate(building->s.player); /* warpten: 16 times */
    research_t const *study = G_GetResearch(building);
    edict_t const *item = building->build;
    if (M_IsDead(building) || G_IsDeferredFree(building) || G_UnitHasFlag(building, UNIT_FLAG_PAUSED)) return false;
    if (G_BuildingUpgradeActive(building)) {
        if (!done_by_now(study->progress / rate, study->duration / rate)) return false;
        G_RunBuildingUpgradeFrame(building);
        return true;
    }
    /* With a second item queued the producer's own turn would give that one a step in the frame it starts. */
    if (!item || G_ProductionQueueCount(building) != 1 || !building->currentmove ||
        building->currentmove->think != ai_train_build || unit_hasstatusstate(building, WC3_STATUS_STATE_STUNNED))
        return false;
    float done, total;
    if (G_HeroIsReviving(item)) {
        done = G_GetRevival(item)->progress;
        total = G_HeroReviveTime(item);
    } else if (G_UnitIsResearching(item)) {
        done = G_GetResearch(item)->progress / rate;
        total = G_GetResearch(item)->duration / rate;
    } else {
        total = MAX(1.0f, (float)item->data.UnitBalance->buildTime) / rate;
        done = item->health.value / item->health.max_value * total;
    }
    if (!done_by_now(done, total)) return false;
    ai_train_build(building);
    return true;
}
