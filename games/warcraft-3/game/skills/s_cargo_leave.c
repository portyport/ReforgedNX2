/* One unit let out of a hold on its own (#3286): by a script's "unload" at it (G_NamelessTargetOrder) or a click on its
 * icon in the info panel. The hold itself is in s_cargo.c.
 * In 1.29.2 the unit waits for its turn whatever the holder does next: an attack or a move ordered right after goes on
 * while it leaves, and only a `stop` or a pause keeps it aboard. The first is out a step after the order, the next the
 * hold's Dur later: 0.5 s from a Goblin Zeppelin or a Meat Wagon, at once from an Orc Burrow (hold-unload-order.j). Ours
 * gave the holder a move of its own for it, so a second order replaced the first and the next kept the unit aboard. */
#include "s_skills.h"
#include "s_cargo_query.h"

#define FILTER_LEAVERS(entry, holder) \
    FILTER_EDICTS(entry, entry->inuse && entry->owner == (holder) && entry->think == cargo_leave_think)

/* The entry of `holder` whose unit leaves next: the earliest due, among equals the one ordered first. */
static edict_t *cargo_leave_next(edict_t *holder) {
    edict_t *next = NULL;
    FILTER_LEAVERS(entry, holder)
        if (!next || entry->freetime < next->freetime ||
            (entry->freetime == next->freetime && entry->serial < next->serial)) next = entry;
    return next;
}

static void cargo_leave_out(edict_t *holder, edict_t *unit) {
    cargo_t const *hold = G_GetCargo(holder);
    FOR_LOOP(i, hold && unit ? hold->count : 0) {
        if (hold->units[i] != unit) continue;
        if (!S_CorpseCargoIsStored(unit)) S_CargoPublishStop(unit); /* a corpse gets none (corpse-orders.j) */
        S_CargoUnloadAt(holder, i);
        G_RunEventsNow(); /* a unit that thinks later in the frame may stand anew, which ends the stop unread */
        return;
    }
}

/* A waiting unit's entry (S_CargoLetOut): its owner is the holder, its target the unit, freetime when it is due. */
void cargo_leave_think(edict_t *entry) {
    edict_t *holder = S_SpellChannelOwner(entry), *next;
    if (!holder || M_IsDead(holder) || S_CargoTransportForUnit(S_SpellChannelTarget(entry)) != holder) {
        G_FreeEdict(entry); /* it is out already: Stand Down, unloadall or the holder's death (S_CargoHolderGone) */
        return;
    }
    while ((next = cargo_leave_next(holder)) && next->freetime <= G_Time()) {
        edict_t *unit = S_SpellChannelTarget(next);
        G_FreeEdict(next);
        cargo_leave_out(holder, unit);
    }
}

bool S_CargoIsLeaving(edict_t *holder, edict_t const *unit) {
    FILTER_LEAVERS(entry, holder)
        if (S_SpellChannelTarget(entry) == unit) return true;
    return false;
}

/* Lets `unit` out of `holder` when its turn comes. False: it is not aboard, or on its way out already. */
bool S_CargoLetOut(edict_t *holder, edict_t *unit) {
    uint32_t const alias = S_CargoHoldAlias(holder);
    uint32_t const gap = alias ? (uint32_t)(MAX(0.0f, G_AbilityLevel(alias, 1)->dur) * 1000.0f + 0.5f) : 0;
    uint32_t due = G_Time();
    edict_t *entry;
    if (!unit || S_CargoTransportForUnit(unit) != holder || S_CargoIsLeaving(holder, unit)) return false;
    FILTER_LEAVERS(other, holder) due = MAX(due, other->freetime + gap);
    if (!(entry = S_SpellIdentityThinker(holder, alias, unit))) return false;
    entry->freetime = due;
    entry->think = cargo_leave_think;
    return true;
}

/* The holder was given `stop`: everyone still waiting stays aboard. */
void S_CargoKeepAboard(edict_t *holder) {
    FILTER_LEAVERS(entry, holder) G_FreeEdict(entry);
}

/* PauseUnit did the same to a Zeppelin, and they stayed after the unpause too, but a Burrow's Peons left while it was
 * paused (hold-unload-pause.j). TODO: only these two were measured; a building without a Dur is taken for the reason. */
void S_CargoHolderPaused(edict_t *holder) {
    if (!(holder->aiflags & AI_IMMOBILE)) S_CargoKeepAboard(holder);
}

/* A click on a passenger's icon. 1.29.2 raises the holder's "unload" event at the unit and lets it out as the order does,
 * but the holder keeps its own order: a Burrow shot on, a Zeppelin flew on (input-cargo-slot.j). Ours raised nothing. */
void S_CargoIconClicked(edict_t *holder, uint32_t slot) {
    edict_t *unit = S_CargoUnitAt(holder, slot);
    if (!S_CargoLetOut(holder, unit)) return;
    G_PublishEventWithValue(holder, EVENT_PLAYER_UNIT_ISSUED_TARGET_ORDER, unit, (int32_t)G_OrderId("unload"));
    G_PublishEventWithValue(holder, EVENT_UNIT_ISSUED_TARGET_ORDER, unit, (int32_t)G_OrderId("unload"));
}
