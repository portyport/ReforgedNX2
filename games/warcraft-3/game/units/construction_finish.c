#include "../g_local.h"
#include "../core/g_event_order.h"
#include "../skills/s_skills.h"
#include "construction_finish.h"

static constructionFinish_t *finishing;

bool G_ConstructionEntityCurrent(edict_t const *ent, uint32_t serial) {
    return ent && ent->inuse && ent->serial == serial && !G_IsDeferredFree(ent);
}

bool G_ConstructionUnitCurrent(edict_t const *unit, uint32_t serial) {
    return G_ConstructionEntityCurrent(unit, serial) && !M_IsDead((edict_t *)unit);
}

void G_PushConstructionFinish(constructionFinish_t *finish) {
    finish->outer = finishing;
    finishing = finish;
}

void G_PopConstructionFinish(constructionFinish_t const *finish) {
    assert(finishing == finish);
    finishing = finish->outer;
}

/* An unqueued Move replaces existing successors only after admission. The order remains unpublished
 * until the worker has left construction and the normal point-order activation can run. */
bool G_HoldConstructionMove(edict_t *unit, vec2_t const *point, bool *accepted) {
    for (constructionFinish_t *finish = finishing; finish; finish = finish->outer) {
        if (!finish->hold_move || !unit || finish->worker != unit || finish->worker_serial != unit->serial) continue;
        *accepted = false;
        if (point && G_ConstructionUnitCurrent(unit, finish->worker_serial) && !G_UnitIsSleeping(unit) &&
            !S_SpellOrdersLocked(unit) && S_AncientCanReceiveOrder(unit) && S_UnitCanTranslate(unit)) {
            G_ClearUnitOrderQueue(unit);
            *accepted = finish->move_held = G_QueueUnitOrder(unit, "move", UNIT_ORDER_TARGET_POINT,
                                                            point, NULL, unit->s.player, 0.0f, 0);
        }
        return true;
    }
    return false;
}

/* Orc Peons, non-Ancient Night Elf Wisps and Naga Mur'gul workers hide inside construction
 * without being consumed; retail 1.29.2 keeps them selected for Shift-queued orders (#2768). */
bool G_UnitIsBuildingInside(edict_t const *worker) {
    construction_t const *site;
    if (!worker || !worker->inuse || G_IsDeferredFree(worker) || !worker->build || !worker->build->inuse)
        return false;
    site = G_GetConstruction(worker->build);
    return site && site->worker == worker && site->worker_spawn_time == worker->spawn_time &&
           site->worker_inside && !site->consumes_worker && !site->restore_hidden;
}

/* The brief unnamed order is current for both listeners before an eligible Peon starts Harvest (#2340).
 * A callback can give another order or invalidate either lifetime during this handoff. */
void G_ResumeConstructionWorker(constructionFinish_t const *finish, bool auto_gold) {
    edict_t *worker = finish->worker;
    /* Fix (#2768): a Shift-queued build/move queued while inside construction used to be ignored
     * because only finish->move_held checked the queue before Orc auto-gold harvest. */
    if (G_UnitQueuedOrderCount(worker) && G_UnitStartNextQueuedOrder(worker)) return;
    if (auto_gold && (G_ActorHasSkill(worker, "Aaha") || G_ActorHasSkill(worker, "Awha"))) {
        if (harvest_auto_start_gold(worker)) {
            G_PublishIssuedImmediateOrder(worker, ORDER_ID_NAMELESS, worker->s.player, "");
            G_PublishIssuedTargetOrder(worker, G_OrderId("harvest"), S_HarvestAutoGoal(worker), worker->s.player, "harvest");
            return;
        }
    } else if (auto_gold) {
        edict_t *mine = S_HarvestFindOrdinaryGoldTarget(worker);
        if (mine && !G_IsDeferredFree(mine)) {
            uint32_t const mine_serial = mine->serial;
            G_PublishConstructionExitOrder(worker, NULL);
            if (!G_ConstructionUnitCurrent(worker, finish->worker_serial)) return;
            if (G_GetIssuedOrderId(worker) != ORDER_ID_NAMELESS) return;
            if (G_ConstructionEntityCurrent(mine, mine_serial) &&
                G_ConstructionUnitCurrent(finish->building, finish->building_serial) &&
                S_HarvestCanGold(worker) && harvest_gold_order(worker, mine)) {
                G_PublishConstructionExitOrder(worker, mine);
                return;
            }
        }
    }
    if (worker->stand) worker->stand(worker);
}
