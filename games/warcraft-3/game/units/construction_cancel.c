/*
 * construction_cancel.c — what ends a building before it is finished: its cancel, and the death or removal of the
 * builder inside. Measured in 1.29.2 with tools/parity/probes/site-cancel.j and joins2.j.
 */
#include "units/construction_cancel.h"
#include "skills/s_skills.h"

#define WC3_CONSTRUCTION_REFUND_RATE 0.75 // fraction; 1.29.2's Misc ConstructionRefundRate; used when the data has no key

/* ConstructionDamageRefundPenalty (1.29.2: 1) takes the share of the site's full life that damage took while it was
 * built off the refund: paid * ConstructionRefundRate * (1 - damage / max life), the share in single precision and the
 * product rounded down once, as tools/parity/probes/construct-refund.j measured: a Barracks (160 gold, 60 lumber,
 * 1500 life) hit for 300 gives back 95 and 35, not the exact 96 and 36. A damaged site used to refund as an undamaged
 * one. */
static int32_t construction_refund(edict_t const *building, construction_t const *site, int32_t paid) {
    float const share = building->health.max_value > 0.0f ? site->damage / building->health.max_value : 0.0f;
    if (share <= 0.0f || G_MiscRate("ConstructionDamageRefundPenalty", 1.0) == 0.0)
        return G_CancelRefund("ConstructionRefundRate", WC3_CONSTRUCTION_REFUND_RATE, paid);
    return paid > 0 ? (int32_t)MAX(0.0, paid * G_MiscRate("ConstructionRefundRate", WC3_CONSTRUCTION_REFUND_RATE) * (1.0 - share)) : 0;
}

/* A cancel pays back the recorded base price and destroys the site by an ordinary death, for selection, food and the
 * death's own rules. Fix (#3326): 1.29.2 tells of that death first and of the cancel then, whatever cancelled it; ours
 * told of the cancel first. The site stops before it dies, so its builder comes out: a site that is killed instead takes
 * an Ancient's Wisp along (G_DeathAtSite). */
bool G_CancelStructureConstruction(edict_t *building) {
    construction_t *site = G_GetConstruction(building);
    gameClient_t *payer;
    int32_t gold, lumber;

    if (!building || !building->inuse || !site || (building->svflags & SVF_DEADMONSTER)) return false;
#ifdef WC3_DEBUG_BUILD
    fprintf(stderr, "WC3_BUILD construction-cancel building=%ld id=%.4s health=%.1f/%.1f progress=%.1f payer=%d\n",
            (long)(building - g_edicts), (cstring_t)&building->class_id, building->health.value,
            building->health.max_value, site->progress, site->payer);
#endif

    /* A fixed 75% before, so a map's ConstructionRefundRate (Units\MiscGame.txt: "for cancelled construction")
     * changed nothing. */
    gold = site->paid ? construction_refund(building, site, site->gold) : 0;
    lumber = site->paid ? construction_refund(building, site, site->lumber) : 0;
    payer = G_GetPlayerClientByNumber(site->payer);
    if (site->paid && payer && payer->ps.number == site->payer) {
        G_AddResource(&payer->ps, PLAYERSTATE_RESOURCE_GOLD, gold);
        G_AddResource(&payer->ps, PLAYERSTATE_RESOURCE_LUMBER, lumber);
        site->paid = false;
        G_InvalidateCommands(payer);
        G_MarkMultiboardPlayerDirty(payer->ps.number);
        if (payer->connected) G_RefreshResourceBar(G_GetPlayerEntityByNumber(payer->ps.number));
    }

    G_StopConstruction(building);
    unit_die(building, NULL);
    G_PublishEvent(building, EVENT_PLAYER_UNIT_CONSTRUCT_CANCEL);
    G_PublishEvent(building, EVENT_UNIT_CONSTRUCT_CANCEL);
    return true;
}

/* The builder inside `building`'s site, a Wisp an Ancient uses up too; NULL for a site that has none inside. */
static edict_t *builder_inside(edict_t *building) {
    construction_t const *const site = G_GetConstruction(building);
    edict_t *const worker = site && site->worker_inside ? site->worker : NULL;
    return worker && worker->inuse && worker->spawn_time == site->worker_spawn_time ? worker : NULL;
}

/* Fix (#3326): 1.29.2 cancels the site of a builder that is killed or removed inside it, with the cancel's events and
 * its refund, before the builder's own death and within KillUnit or RemoveUnit. Ours left the building standing and paid
 * nothing. The builder's queued orders go first: out of the site it would start them. */
bool G_CancelSiteOfBuilder(edict_t *worker) {
    edict_t *const building = worker->build && worker->build->inuse ? worker->build : NULL;
    if (!building || builder_inside(building) != worker) return false;
    G_ClearUnitOrderQueue(worker);
    return G_CancelStructureConstruction(building);
}

/* An Ancient killed while it grows takes its Wisp along in 1.29.2, the Wisp's death told first; ours let the Wisp out
 * alive. A Peon, a Wisp at a Moon Well and a Mur'gul Slave come out of their killed sites in both. */
void G_DeathAtSite(edict_t *dying) {
    construction_t const *const site = G_GetConstruction(dying);
    if (!site) {
        G_CancelSiteOfBuilder(dying);
        return;
    }
    edict_t *const wisp = site->consumes_worker ? builder_inside(dying) : NULL;
    if (!wisp) return;
    G_ClearUnitOrderQueue(wisp);
    G_StopConstruction(dying);
    unit_die(wisp, NULL);
}
