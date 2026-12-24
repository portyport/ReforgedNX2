/*
 * s_sacrifice.c - Sacrifice: a Sacrificial Pit makes a Shade of an Acolyte.
 *
 * 1.29.2 (tools/parity/probes/sacrifice-order.j, #3075): the Pit casts nothing. Its `sacrifice` at an Acolyte is over
 * at once and gives the Acolyte `requestsacrifice` at the Pit. The Acolyte walks in, raises its spell events there and
 * vanishes at its cast point, as the Pit's TRAIN_START comes. When the Shade is done it enters, TRAIN_FINISH follows,
 * and then the Acolyte dies by the Pit. A `smart` or `requestsacrifice` of the Acolyte's own does the same.
 * Ours let the Pit cast it at an Acolyte beside it, refused one further off, raised no event of the training and freed
 * the Acolyte without a word.
 */
#include "s_skills.h"
#include "s_sacrifice.h"
#include "units/script_order.h"
#include "units/spent_unit.h"

#define ID_SACRIFICE_PIT MAKEFOURCC('A','s','a','c')
#define ID_SACRIFICE_ACOLYTE MAKEFOURCC('A','l','a','m')
#define ID_SHADE MAKEFOURCC('u','s','h','d')

/* Retail exposes the command from both ends: Asac on the Sacrificial Pit
 * targets an Acolyte, while Alam on an Acolyte targets a Sacrificial Pit.
 * Neither ability has object-data fields describing the result type; the
 * stock mechanic always creates a Shade. */
static bool sacrifice_pair(edict_t *caster, edict_t *target, uint32_t ability,
                           edict_t * *pit, edict_t * *worker) {
    uint32_t const code = G_AbilityCode(ability);

    if (!caster || !target || !S_SpellIsAliveTarget(caster) || !S_SpellIsAliveTarget(target) ||
        caster->s.player != target->s.player) return false;
    if (code == ID_SACRIFICE_PIT) {
        *pit = caster;
        *worker = target;
    } else if (code == ID_SACRIFICE_ACOLYTE) {
        *pit = target;
        *worker = caster;
    } else {
        return false;
    }
    if (!G_UnitIsStructure(*pit) || G_UnitIsStructure(*worker) ||
        G_UnitIsHero(*worker) || ((*worker)->s.renderfx & RF_HIDDEN)) return false;
    /* Counterpart abilities identify the two stock endpoints without coupling
     * the behavior to uaco/usap unit rawcodes. */
    if (!G_UnitAbilityLevel(*pit, ID_SACRIFICE_PIT) ||
        !G_UnitAbilityLevel(*worker, ID_SACRIFICE_ACOLYTE)) return false;
    return true;
}

static bool sacrifice_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *pit = NULL, *worker = NULL;
    if (!spell || st.type != SPELL_TARGET_UNIT || !st.entity ||
        !sacrifice_pair(caster, st.entity, spell->code, &pit, &worker)) return false;
    /* Warsmash's Sacrifice is a producer queue item and a pit can own only one
     * sacrifice worker.  Do not displace ordinary training/research state. */
    if (pit->build || G_GetConstruction(pit) || G_BuildingUpgradeActive(pit)) return false;
    return G_UnitBalance(ID_SHADE) != NULL;
}

bool S_SacrificeCalls(uint32_t code) { return G_AbilityCode(code) == ID_SACRIFICE_PIT; }

/* The Pit's order is over and the Acolyte gets its own; it casts at the Pit when it is there. */
bool S_SacrificeCall(edict_t *pit, edict_t *worker) {
    G_EndCurrentOrder(pit);
    return G_IssueUnitTargetOrder(worker, "requestsacrifice", pit, false, worker->s.player);
}

/* Has the Acolyte come far enough? Its row names no range. 1.29.2's began as its middle was over the Pit's pathing
 * texture, whose border is walkable: 189 east of the middle of 192, another 190 east and 179 north. */
bool S_SacrificeInReach(edict_t const *worker, edict_t const *pit) {
    pathTex_t const *area = pit->pathtex;
    float const cell = CM_PathCellWorldSize() / 2.0f;
    vec2_t const off = Vector2_sub(&worker->s.origin2, &pit->s.origin2);
    if (!area) return Vector2_len(&off) <= worker->collision + pit->collision;
    return fabsf(off.x) <= area->width * cell && fabsf(off.y) <= area->height * cell;
}

/* Identity for Train's queue-lifecycle dispatch; policy stays in this file. */
uint32_t S_SacrificeAbilityCode(void) { return ID_SACRIFICE_PIT; }

/* The Shade result inherits the consumed worker's food slot, so Train must
 * not reserve additional food while the worker still exists. */
bool S_SacrificeSkipsFoodReservation(edict_t const *item) { return G_GetSacrifice(item) != NULL; }

/* The queued worker must be the same live edict owned by the same player.
 * Spawn-time comparison rejects edict slots reused after the worker died. */
static bool sacrifice_worker_valid(edict_t const *item) {
    edict_t const *worker;
    sacrifice_t const *queued = G_GetSacrifice(item);
    if (!queued || !(worker = queued->worker)) return false;
    return worker->inuse && worker->spawn_time == queued->worker_spawn_time &&
        !M_IsDead(worker) && worker->s.player == item->s.player;
}

/* Inverse of the queue-time hide/pause: restore exactly the stashed state. */
static void sacrifice_release_worker(edict_t *item) {
    edict_t *worker;
    sacrifice_t const *queued = G_GetSacrifice(item);
    if (!queued || !(worker = queued->worker)) return;
    if (worker->inuse && worker->spawn_time == queued->worker_spawn_time) {
        if (!queued->restore_hidden) worker->s.renderfx &= ~RF_HIDDEN;
        G_SetUnitFlag(worker, UNIT_FLAG_PAUSED, queued->restore_paused);
        G_InvalidateUnitShortcutsForUnit(worker);
    }
}

/* A_QUEUE_COMPLETE: the Shade stands beside the Pit and its TRAIN_FINISH is published. The triggers of that event find
 * the Acolyte alive, then it dies by the Pit. Its food goes before the Shade's counts, so nobody pays for both. */
static void sacrifice_queue_complete(edict_t *producer, edict_t *item) {
    sacrifice_t const queued = *G_GetSacrifice(item);
    G_FreeSacrifice(item);
    G_RunEventsNow();
    if (queued.worker && queued.worker->inuse && queued.worker->spawn_time == queued.worker_spawn_time &&
        !G_IsDeferredFree(queued.worker) && !M_IsDead(queued.worker)) G_SpendUnit(queued.worker, producer);
    if (item->inuse) G_ActivateUnitFood(item);
}

/* An Acolyte that dies or is removed inside ends the work there and then, ahead of its own death's event. The Pit
 * noticed on its next think. */
static void sacrifice_worker_lost(edict_t *worker) {
    FILTER_EDICTS(pit, pit->build && G_GetSacrifice(pit->build) && G_GetSacrifice(pit->build)->worker == worker) {
        G_CancelTrainingQueueItem(pit, 0, true);
        return;
    }
}

/* Sacrifice queue creation. Generic allocation/payment/queue-link/move/UI stay
 * Train-owned mechanisms; worker hiding and restore-state stashing are
 * Sacrifice policy owned here. */
static bool sacrifice_queue(edict_t *producer, edict_t *worker, uint32_t result_id) {
    player_t *player;
    edict_t *result;
    bool restore_hidden;

    if (!producer || !worker || !result_id || producer->build || !worker->inuse || M_IsDead(worker) ||
        producer->s.player != worker->s.player) return false;
    player = G_GetPlayerByNumber(producer->s.player);
    if (!player) return false;
    result = SP_SpawnAtLocation(result_id, producer->s.player, &producer->s.origin2);
    if (!result) return false;
    if (!player_pay(player, result_id)) {
        G_FreeEdict(result);
        return false;
    }

    G_ReleaseGroupId(result);
    G_SetUnitFlag(result, UNIT_FLAG_TRAINING, true);
    G_SetUnitFlag(result, UNIT_FLAG_TRAINING_FOOD_WAIT_NOTIFIED, false);
    G_SetHealth(result, 0);
    result->s.renderfx |= RF_HIDDEN;
    sacrifice_t *queued = G_AddSacrifice(result);
    queued->worker = worker;
    queued->worker_spawn_time = worker->spawn_time;
    queued->restore_paused = G_UnitHasFlag(worker, UNIT_FLAG_PAUSED);
    restore_hidden = (worker->s.renderfx & RF_HIDDEN) != 0;
    queued->restore_hidden = restore_hidden;
    worker->s.renderfx |= RF_HIDDEN;
    G_SetUnitFlag(worker, UNIT_FLAG_PAUSED, true);
    G_InvalidateUnitShortcutsForUnit(worker);

    unit_add_build_queue(producer, result);
    TrainSetBuildMove(producer);
    G_RefreshTrainingQueue(producer);
    ProductionStarted(producer);
    return true;
}

/* The Acolyte's cast point is over. Its cast and its order end first, ENDCAST alone, then the Pit begins. */
static void sacrifice_execute(edict_t *worker, spellTarget_t st, abilityitem_t const *spell) {
    if (!sacrifice_validate(worker, st, spell) || !G_CutChannelForOrder(worker)) return;
    order_stop(worker);
    if (sacrifice_validate(worker, st, spell)) sacrifice_queue(st.entity, worker, ID_SHADE); /* no ENDCAST trigger filled the Pit */
}

/* `smart` at a Pit that is free sends the Acolyte in; at any other building it stays a follow or a repair. */
static abilityOrderResult_t sacrifice_smart(edict_t *worker, abilityCall_t const *call) {
    spellTarget_t const st = { .type = SPELL_TARGET_UNIT, .entity = call->entity };
    if (!call->order || strcmp(call->order, "smart") || S_SacrificeCalls(call->item->code) ||
        !sacrifice_validate(worker, st, call->item)) return ABILITY_ORDER_UNHANDLED;
    return S_IssueUnitTargetSpell(worker, call->item->code, call->entity) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_UNHANDLED;
}

/* Queue-lifecycle ownership for Train's dispatch (A_QUEUE_* messages). The
 * validated spell path owns targeting/cast; this concrete procedure owns the
 * queued worker lifecycle and delegates the rest to the shared spell
 * default, like a TFT override delegates to its parent. */
BZ_ABILITY_PROC(CAbilitySacrifice) {
    edict_t *producer, *item;
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (msg == A_QUEUE_VALIDATE || msg == A_QUEUE_COMPLETE || msg == A_QUEUE_CANCEL) {
        if (!call) return false;
        producer = call->entity; item = call->queue_item;
        if (!G_GetSacrifice(item)) return false;
        if (msg == A_QUEUE_VALIDATE) return sacrifice_worker_valid(item);
        if (msg == A_QUEUE_COMPLETE) { sacrifice_queue_complete(producer, item); return true; }
        sacrifice_release_worker(item); return true; /* Train refunds the result cost itself */
    }
    switch (msg) {
    case A_VALIDATE:
        /* 1.29.2 tells the player whose click this is (the call's entity) that the building is no pit (#2837); the
         * Acolyte's Sacrifice refused it in silence. */
        if (call && call->item && G_AbilityCode(call->item->code) == ID_SACRIFICE_ACOLYTE && target.entity &&
            G_UnitIsStructure(target.entity) && !G_UnitAbilityLevel(target.entity, ID_SACRIFICE_PIT))
            return G_ShowCommandErrorKey(call->entity, "Targetpit", NULL), false;
        return sacrifice_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: sacrifice_execute(ent, target, call ? call->item : NULL); return true;
    case A_ISSUED_TARGET_ORDER: return sacrifice_smart(ent, call);
    case A_MOVE_LEAVE:
        if (M_IsDead(ent)) sacrifice_worker_lost(ent);
        return false;
    case A_UNIT_REMOVE: sacrifice_worker_lost(ent); return false;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
