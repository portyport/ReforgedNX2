/* The Meat Wagon's two casts (#3215): Get Corpse (Amel) and Drop All Corpses (Amed).
 *
 * Both were commands of the cargo hold: a button that loaded or dropped at once, an autocast that walked and loaded, no
 * event, and a script's "loadcorpse" refused and "unloadallcorpses" taken for nothing. In 1.29.2 they are casts with
 * the wagon's cast point and backswing, their spell events and an order that lasts as long, so the shared cast path
 * (s_spell.c) runs them. What is their own is here: which corpse, and the corpses let out one by one.
 * Measured with tools/parity/probes/corpse-orders.j, corpse-orders-late.j, corpse-orders-reach.j and
 * input-corpse-buttons.j; see docs/games/warcraft-3/exhume-corpses.md. The hold itself is s_cargo.c's. */
#include <float.h>

#include "s_skills.h"
#include "s_cargo_query.h"

#define CORPSE_LOAD MAKEFOURCC('A','m','e','l') // rawcode; Get Corpse, the base of a map's copies
#define CORPSE_DROP MAKEFOURCC('A','m','e','d') // rawcode; Drop All Corpses, the base of a map's copies

/* The nearest corpse the wagon may take, its player sees and it notices: 1.29.2's button and autocast both look as far
 * as its acquisition range, edge to edge. Of corpses in plain sight they took one 1100 or 1200 away and none from 1260
 * on (corpse-orders-reach.j). The button took one at any distance here. */
static edict_t *corpse_nearest(edict_t *wagon) {
    float const reach = G_AcquisitionRange(wagon);
    edict_t *nearest = NULL;
    float best = FLT_MAX;
    FILTER_EDICTS(corpse, corpse != wagon && S_CorpseCargoTargetValid(wagon, corpse)) {
        float const distance = Vector2_distance(&wagon->s.origin2, &corpse->s.origin2);
        if (distance >= best || distance > reach + wagon->collision + corpse->collision ||
            !S_SpellCasterSees(wagon, corpse)) continue;
        nearest = corpse, best = distance;
    }
    return nearest;
}

/* Get Corpse's button: 1.29.2 opens no cursor. It issues "loadcorpseinstant" without a target, and the wagon goes to
 * the nearest corpse under that order. */
bool S_CorpseLoadNearest(edict_t *wagon) {
    cstring_t const order = "loadcorpseinstant";
    uint32_t const code = S_CargoActorAbilityAlias(wagon, CORPSE_LOAD);
    edict_t *const corpse = code ? corpse_nearest(wagon) : NULL;
    if (!corpse || !S_IssueSpellOrder(&MAKE(spellOrder_t, .caster = wagon, .code = code, .unit = corpse,
                                            .order = order, .unnamed = true))) return false;
    G_ClearUnitOrderQueue(wagon);
    G_CreepGuardExplicitOrder(wagon);
    S_UnitAbilityOrderAccepted(wagon, order);
    return true;
}

/* An idle wagon orders itself to the nearest corpse it notices. One ordered to attack left a corpse beside it alone
 * for the 9 s it was watched, so the combat turn (unit_combat_autocast) has none of this. */
static bool corpse_load_autocast(edict_t *wagon, uint32_t code) {
    edict_t *corpse;
    if (!wagon->currentmove || wagon->currentmove->think != ai_stand) return false;
    corpse = corpse_nearest(wagon);
    return corpse && S_IssueSpellOrder(&MAKE(spellOrder_t, .caster = wagon, .code = code, .unit = corpse,
                                             .order = "loadcorpse"));
}

/* The wagon's cast of `code` while it has a thinker: ordered and not yet ended. */
static channel_t const *corpse_cast(edict_t const *wagon, uint32_t code) {
    FILTER_EDICTS(cast, cast->inuse && cast->owner == wagon && cast->class_id == code &&
                  cast->think == S_SpellTargetApproachThink) return G_GetChannel(cast);
    return NULL;
}

/* Whether Get Corpse's events name no point: 1.29.2's did under "loadcorpse" alone, not under "loadcorpseinstant" and
 * not when the autocast gave the order. All of them name the corpse. */
bool S_CorpseLoadUnplaced(edict_t *wagon, uint32_t code) {
    channel_t const *cast = corpse_cast(wagon, code);
    return (cast && cast->issued) || G_GetIssuedOrderId(wagon) == G_OrderId("loadcorpseinstant");
}

BZ_ABILITY_PROC(CAbilityCorpseLoad) {
    switch (msg) {
    case A_VALIDATE: return S_CorpseCargoTargetValid(ent, call->target->entity);
    case A_EXECUTE: return S_CorpseCargoTryLoad(ent, call->target->entity);
    case A_AUTOCAST_ACQUIRE: return corpse_load_autocast(ent, call->item->code);
    case A_COMMAND: {
        gameClient_t *client = call->entity ? call->entity->client : NULL;
        if (!client) return false;
        S_AbilityTargetModeExit(call->entity);
        return S_CorpseLoadNearest(G_GetMainSelectedUnit(client));
    }
    default: return CAbilityModalSpell(ent, msg, call);
    }
}

/* ---- Drop All Corpses ---- */

/* Lets the corpse that came first out; false when there was none. */
static bool corpse_drop_one(edict_t *wagon) {
    cargo_t const *hold = G_GetCargo(wagon);
    FOR_LOOP(i, hold ? hold->count : 0)
        if (S_CorpseCargoIsStored(hold->units[i])) return S_CargoUnloadAt(wagon, i);
    return false;
}

static void corpse_drop_end(edict_t *wagon) {
    FILTER_EDICTS(thinker, thinker->inuse && thinker->owner == wagon && thinker->think == corpse_drop_think)
        G_FreeEdict(thinker);
}

/* The corpses after the first come out one every Cargo Hold Dur, on a thinker of their own: the cast's order is over
 * before the third, and a wagon that drives off then still lets the rest out. */
void corpse_drop_think(edict_t *thinker) {
    edict_t *wagon = S_SpellChannelOwner(thinker);
    if (!wagon || M_IsDead(wagon)) {
        G_FreeEdict(thinker); /* its hold let them all out (S_CargoHolderGone) */
        return;
    }
    if (!G_UnitIsWorldActive(wagon)) thinker->freetime += FRAMETIME;
    if (G_Time() < thinker->freetime) return;
    thinker->freetime = G_Time() + S_CargoUnloadInterval(wagon);
    if (!corpse_drop_one(wagon)) G_FreeEdict(thinker);
}

/* The effect: the first corpse now, the others later. */
static void corpse_drop_begin(edict_t *wagon, uint32_t code) {
    edict_t *thinker;
    corpse_drop_end(wagon);
    if (!corpse_drop_one(wagon) || !(thinker = S_SpellIdentityThinker(wagon, code, NULL))) return;
    thinker->freetime = G_Time() + S_CargoUnloadInterval(wagon);
    thinker->think = corpse_drop_think;
}

static bool corpse_drop_goes_on(edict_t *wagon) {
    return G_GetCargo(wagon) && S_OrderCastGoesOn(wagon, G_OrderId("unloadallcorpses"));
}

BZ_ABILITY_PROC(CAbilityCorpseDrop) {
    switch (msg) {
    case A_EXECUTE: corpse_drop_begin(ent, call->item->code); return true;
    case A_COMMAND:
        if (call->entity && call->entity->client && corpse_drop_goes_on(G_GetMainSelectedUnit(call->entity->client))) return true;
        return CAbilitySimpleSpell(ent, msg, call);
    /* Any order that cuts the cast, its backswing too, keeps the rest aboard (#3278), and so does a stun, which only the
     * move's end tells of; a cast that ran out has no thinker there. */
    case A_CANCEL: corpse_drop_end(ent); return true;
    case A_MOVE_LEAVE:
        if (S_SpellIsCasting(ent) && corpse_drop_goes_on(ent)) corpse_drop_end(ent);
        return CAbilityCargoDrop(ent, msg, call);
    /* After the cast only a stop does. It is heard by every unit (AB_ENGINE_EVENTS), so ask for a hold first. */
    case A_ORDER_ACCEPTED:
        if (G_GetCargo(ent) && call->order && !strcmp(call->order, "stop")) corpse_drop_end(ent);
        return false;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
