/* Cargo abilities that let every occupant out at once: Drop Instant (Adri) and the Burrow's Stand Down (Astd). They
 * use only the cargo API in s_skills.h; the hold itself, loading and timed unloading are in s_cargo.c. */
#include "s_skills.h"
#include "s_cargo_query.h"
#include "hud/command_card_refresh.h"
#include "units/script_order.h"

/* ---- Drop Instant (Adri): unload every occupant immediately ------------- */
BZ_COMMAND_PROC(AbilityCargoDropInstant) {
    edict_t *caster = G_GetMainSelectedUnit(clent->client);
    cargo_t *hold = G_GetCargo(caster);
    if (!caster || !hold || hold->count == 0) return;
    /* Retire timed unloading before a new passenger can board this frame. */
    order_stop_cleanup(caster);
    cargo_drop_all(caster);
    G_RefreshCommandCardPreservingMode(clent);
}

/* ---- Stand Down (Astd): unload all Burrow occupants --- */
static void standdown_release(edict_t *caster) {
    /* 1.29.2 fired two stop orders for each Peon that Stand Down let out (burrow-stations.j), one for a Peon an unload
     * order had on its way out (hold-unload-order.j, #3286). Each event reads its stop, so it runs before the next: the
     * second read none. A trigger there may empty the hold, so it is looked up again each time. */
    cargo_t const *hold;
    for (uint32_t i = 0; (hold = G_GetCargo(caster)) && i < hold->count; i++) {
        edict_t *peon = S_CargoUnitAt(caster, i);
        FOR_LOOP(n, S_CargoIsLeaving(caster, peon) ? 1 : 2)
            if (S_CargoUnitAt(caster, i) == peon) S_CargoPublishStop(peon), G_RunEventsNow();
    }
    /* #2273. Each Peon claims the next free exit in admission order, like the Stop events above. */
    while ((hold = G_GetCargo(caster)) && hold->count) S_CargoUnloadAt(caster, 0);
}

/* Stand Down of a Burrow whose data does not list it: the card shows the button all the same while it is occupied
 * (hud_unit.c), and there is no ability to cast. Stop first, as the cast does, so that a repeating attack, an
 * attack-move or a queued order does not go on without the Peons. */
void S_CargoStandDown(edict_t *caster) {
    if (!caster || !S_CargoIsBurrow(caster)) return;
    order_stop_cleanup(caster);
    caster->goalentity = NULL;
    standdown_release(caster);
}

/* The Burrow's two buttons: every selected Burrow gets the order, with its events (#3272); they raised none. */
void S_CargoBurrowsOrder(edict_t *clent, cstring_t order) {
    bool const down = !strcmp(order, "standdown");
    bool issued = false;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, burrow) {
        if (!S_CargoIsBurrow(burrow) || S_OrderCastGoesOn(burrow, G_OrderId(order))) continue;
        if (down && !G_UnitSpellForOrder(burrow, order)) S_CargoStandDown(burrow);
        else if (!unit_issueimmediateorder(burrow, order)) continue;
        issued = true;
    }
    if (issued) G_RefreshCommandCardPreservingMode(clent);
}

/* Fix (#3272): Stand Down let the Peons out without a word and stayed the Burrow's order. In 1.29.2 it is a cast with
 * its spell events, over after the Burrow's backswing, on an empty Burrow too (burrow-spell-events.j). */
BZ_ABILITY_PROC(CAbilityStandDown) {
    switch (msg) {
    case A_VALIDATE: return S_CargoIsBurrow(ent);
    case A_EXECUTE: standdown_release(ent); return true;
    case A_COMMAND: S_CargoBurrowsOrder(call && call->entity ? call->entity : ent, "standdown"); return true;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
