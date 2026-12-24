/* s_attack_misfit.c: an attack at a unit no weapon of the attacker hits, or at one inside its minimum range (#3082,
 * #3083), or at one out of its reach while a net, roots or Purge's pause holds it (#2139). Played in 1.29.2 by
 * tools/parity/probes/input-misfit.txt and input-held-clicks.txt. A click names the reason. The right button gives the
 * target order all the same, and the unit walks up to the target as a follower does. The Attack button orders nothing
 * while no selected unit can hit the target; with one that can, it gives the target order to all of them, and the others
 * walk up to it under that order. A script's order goes to the target's place instead (S_AttackOrderUsesPoint,
 * G_ScriptTargetOrder). Ours refused the click in silence, or stepped back from a target that was too near.
 * docs/games/warcraft-3/script-orders-at-targets.md has the table. */
#include "s_skills.h"
#include "units/script_order.h"

static bool click_orders_all; /* the Attack button orders a group right now (S_AttackClickUnits) */

bool S_AttackClickActive(void) { return click_orders_all && !G_ScriptOrderActive(); }

static bool misfit_armed(edict_t const *ent) { return S_UnitWeaponsOn(ent) && S_CargoAttacksEnabled(ent); }

/* The CommandStrings [Errors] key for why an armed unit cannot hit a living unit, NULL when it can or when the reason is
 * none of these (a target in a Cyclone, say). A weapon list without ground and air names no units at all (a Siege Engine
 * at a Footman or a Gryphon Rider), one with air alone asks for a flyer (a Flying Machine at a Footman or a Farm).
 * "Nostructure" and "Noward" are not measured: no stock unit that hits ground leaves them out. */
cstring_t S_AttackMisfitKey(edict_t const *ent, edict_t const *target) {
    unitAttack_t const *attacks[] = { &ent->unit_state->attack1, &ent->unit_state->attack2 };
    uint32_t const kind = G_TargetFlagForType(G_UnitTargetType(target));
    uint32_t list = 0;
    if (!(target->svflags & SVF_MONSTER) || M_IsDead((edict_t *)target) || !misfit_armed(ent)) return NULL;
    if (S_UnitInvulnerable(target)) return "Notinvulnerable";
    if (S_AttackCanTarget(ent, target)) {
        if (S_AttackTooClose(ent, target)) return "UnderRange";
        /* Fix (#2139): ours took the attack of a unit under a net, roots or Purge's pause at an enemy it cannot walk to,
         * and it marched on the spot without a word (input-held-clicks.j). */
        return S_UnitIsBound(ent) && S_AttackHeldShort(ent, target) ? "Notinrange" : NULL;
    }
    FOR_LOOP(i, 2) if (S_UnitAttackSlotEnabled(ent, i)) list |= attacks[i]->targetsAllowed;
    if (list & kind) return S_UnitSpellImmune(target) ? "Immunetomagic" : NULL;
    if (!(list & (WC3_TARGET_FLAG_GROUND | WC3_TARGET_FLAG_AIR))) return "Nounits";
    if (!(list & WC3_TARGET_FLAG_GROUND)) return "Targetair";
    if (kind == WC3_TARGET_FLAG_AIR) return "Noair";
    return kind == WC3_TARGET_FLAG_STRUCTURE ? "Nostructure" : kind == WC3_TARGET_FLAG_WARD ? "Noward" : NULL;
}

/* A click at `target` that no selected unit can carry out: shows the first one's reason and says so. The right button
 * attacks enemies only. */
bool S_AttackClickError(edict_t *clent, edict_t *target, bool button) {
    cstring_t why = NULL;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, ent) {
        if (ent == target) continue;
        cstring_t const key = button || S_SpellIsEnemy(ent, target) ? S_AttackMisfitKey(ent, target) : NULL;
        if (!key) return false;
        if (!why) why = key;
    }
    if (why) G_ShowCommandErrorKey(clent, why, NULL);
    return why != NULL;
}

/* The Attack button's order for every selected unit but the target. */
bool S_AttackClickUnits(edict_t *clent, edict_t *target) {
    gameClient_t *client = clent->client;
    bool issued = false;
    click_orders_all = true;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent)
        if (ent != target)
            issued |= G_IssueUnitTargetOrder(ent, "attack", target, client->menu.order_queued, client->ps.number);
    click_orders_all = false;
    return issued;
}

/* An attack on a unit, by Attack or by `smart` at an enemy. A click's order at one the unit cannot hit follows it.
 * Fix (#1602): so does the right click of a unit without a weapon, as 1.29.2's did (disarm-orders.j); S_OrderAttack
 * refused it, so the unit stood. A script's Smart inside the minimum range is refused, at a crate too (#3083,
 * attack-misfit.j, ground-near.j). */
bool S_OrderAttackOrFollow(edict_t *ent, edict_t *target, bool smart) {
    bool const unit = target->svflags & SVF_MONSTER, click = smart ? !G_ScriptOrderActive() : S_AttackClickActive();
    if (unit && ((smart && !misfit_armed(ent)) || (click && S_AttackMisfitKey(ent, target))))
        return order_follow(ent, target), ent->orders->follow_target == target;
    return !(smart && S_AttackTooClose(ent, target)) && S_OrderAttack(ent, target);
}

/* A follower under a clicked attack strikes once it can: 1.29.2's Mortar Team fired when its target was put 700 away,
 * from where it stood and with its order unchanged (input-misfit.txt, s11 and s12). */
bool S_AttackFollowStrikes(edict_t *ent, edict_t *target) {
    uint32_t const order = G_GetCurrentOrderId(ent);
    return G_GetIssuedOrderTarget(ent) == target && misfit_armed(ent) &&
        (S_OrderIdAttacks(order) || (order == G_OrderId("smart") && S_SpellIsEnemy(ent, target))) &&
        !S_AttackMisfitKey(ent, target) && S_OrderAttack(ent, target);
}
