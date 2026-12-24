#include "g_local.h"
#include "skills/s_skills.h"
#include "units/construction_finish.h"
#include "units/script_order.h"

/* A native's synchronous order dispatch can enter another script. Scope refusals to that dispatch and release the
 * scope before the native drains issued-order events. Deferred pickup keeps its provenance with the move. */
static unsigned script_order_depth;
static bool script_group_target; /* GroupTargetOrder is ordering a unit; saved and restored, as a dispatch can nest */

bool G_ScriptOrderActive(void) { return script_order_depth != 0; }

bool G_ScriptGroupTargetActive(void) { return script_group_target; }

bool G_ScriptImmediateOrder(edict_t *unit, uint32_t order) {
    bool accepted;
    if (G_HoldScriptOrder(unit, order, NULL, NULL, &accepted)) return accepted; /* stunned or paused (#3218) */
    if (unit && S_OrderCastGoesOn(unit, order)) return true; /* #3215, #3272 */
    script_order_depth++;
    accepted = G_IssueImmediateOrderById(unit, order);
    script_order_depth--;
    return accepted;
}

/* Fix (#3037): a script's Patrol at the unit's own place is over at once: 1.29.2 answers true, raises the point event and
 * reads no order right after the call (group-target-order.j). Ours patrolled on the spot for good. */
static void end_patrol_on_the_spot(edict_t *unit, uint32_t order, vec2_t const *point) {
    if (order != G_OrderId("patrol") || Vector2_distance(&unit->s.origin2, point) >= 1.0f ||
        G_GetCurrentOrderId(unit) != order) return;
    order_stop(unit);
    G_EndCurrentOrder(unit);
}

bool G_ScriptPointOrder(edict_t *unit, uint32_t order, vec2_t const *point, bool *held_for_construction) {
    bool accepted;
    bool const move = order == G_OrderId("move");
    *held_for_construction = move && G_HoldConstructionMove(unit, point, &accepted);
    if (*held_for_construction) return accepted;
    /* #3096: a Sheep refuses "attackonce" at a point too (order-table.j); it walked there. */
    if (unit && order == G_OrderId("attackonce") && !S_UnitWeaponsOn(unit)) return false;
    if (move && unit && (unit->s.renderfx & RF_HIDDEN) &&
        S_CargoIsEntangledHarvester(unit, G_GetIssuedOrderTarget(unit))) return false;
    if (G_HoldScriptOrder(unit, order, point, NULL, &accepted)) return accepted; /* stunned or paused (#3218) */
    script_order_depth++;
    accepted = G_IssuePointOrderById(unit, order, point);
    if (accepted) end_patrol_on_the_spot(unit, order, point);
    script_order_depth--;
    return accepted;
}

/* Whether a refused target order is tried at the target's place: Move, Attack and Patrol, whatever keeps them off the
 * target (an item, a dead unit, a flyer above a Footman), and a spell of the unit that takes a point. */
static bool order_takes_point(edict_t *unit, uint32_t order) {
    if (order == G_OrderId("move") || S_OrderIdAttacks(order) || order == G_OrderId("patrol")) return true;
    cstring_t const name = G_OrderId2String(order);
    uint32_t const code = name ? G_UnitSpellForOrder(unit, name) : 0;
    orderSpells_t all = { 0 };
    if (code) S_UnitSpellsForOrder(unit, name, code, &all);
    else if (!name) S_UnitSpellsForOrderId(unit, order, &all);
    FOR_LOOP(i, all.count) {
        ability_t const *spell = S_SpellAbilityForCode(all.codes[i]);
        spellTargetType_t const type = spell ? S_SpellTargetTypeForCode(spell, all.codes[i]) : SPELL_TARGET_NONE;
        if (type == SPELL_TARGET_POINT || type == SPELL_TARGET_UNIT_OR_POINT) return true;
    }
    return false;
}

/* Fix (#3037): the targets a click may take but a script's order does not, which are a point order at their place in
 * 1.29.2: the unit itself, an invulnerable unit for Attack, and for Patrol an enemy or a building. Ours took the target
 * (group-target-order.j; input-order-owners.j has the clicks). */
static bool order_goes_to_place(edict_t *unit, uint32_t order, edict_t *target) {
    if (order == G_OrderId("move")) return target == unit;
    if (S_OrderIdAttacks(order)) return target == unit || S_UnitInvulnerable(target);
    /* Fix (#3070): Attack Ground never takes the widget it is ordered at (1.29.2, attack-once.j); it was refused. */
    if (order == G_OrderId("attackground")) return true;
    return order == G_OrderId("patrol") &&
        (target == unit || G_UnitIsStructure(target) || S_SpellIsEnemy(unit, target));
}

/* Fix (#3065): a script's target order on a point spell ("flamestrike" at a Footman) was refused, as is one on a spell
 * that takes units or points at a widget outside its list. 1.29.2 issues the point order at the widget's place, which
 * the cast keeps while the unit walks off, dies or is removed, at any unit, item, tree or building
 * (tools/parity/probes/point-order-unit.j, spell-order-forms.j; script-spell-aims.md). */
bool G_ScriptTargetOrder(edict_t *unit, uint32_t order, edict_t *target) {
    bool const aimed = unit && target && target->inuse;
    /* Fix (#3037): 1.29.2 refuses a script's Smart at an invulnerable enemy, ours followed it. A right click follows. */
    if (aimed && order == G_OrderId("smart") && (target->svflags & SVF_MONSTER) && S_UnitInvulnerable(target) &&
        S_SpellIsEnemy(unit, target)) return false;
    /* #3070: a Sheep, without a weapon, refuses "attackonce", where its "attack" walks to the place (attack-once.j). */
    if (aimed && order == G_OrderId("attackonce") && !S_UnitWeaponsOn(unit)) return false;
    bool accepted;
    if (aimed && G_HoldScriptOrder(unit, order, NULL, target, &accepted)) return accepted; /* stunned or paused (#3218) */
    if (aimed && S_RepairGoesOn(unit, order, target)) return true; /* #3201: ours began the repair anew */
    script_order_depth++;
    bool const place = aimed && order_goes_to_place(unit, order, target);
    accepted = !place && G_IssueTargetOrderById(unit, order, target);
    if (!accepted && aimed && (place || order_takes_point(unit, order)) &&
        (accepted = G_IssuePointOrderById(unit, order, &target->s.origin2)))
        end_patrol_on_the_spot(unit, order, &target->s.origin2);
    script_order_depth--;
    return accepted;
}

/* Fix (#3037): GroupTargetOrder's Smart takes only the units with work at the target: an attack, a harvest, an item, a
 * load or a rally. 1.29.2 leaves the others standing, without an event; ours walked the whole group to it. Every other
 * order is each unit's own. */
bool G_ScriptGroupTargetOrder(edict_t *const *units, uint32_t count, uint32_t order, edict_t *target) {
    bool const outer = script_group_target;
    bool any = false;
    FOR_LOOP(i, count) {
        if (!units[i] || G_IsDeferredFree(units[i])) continue;
        script_group_target = true;
        any |= G_ScriptTargetOrder(units[i], order, target);
        script_group_target = outer;
    }
    return any;
}

bool G_ScriptGroupPointOrder(edict_t *const *units, uint32_t count, uint32_t order, vec2_t const *point) {
    script_order_depth++;
    bool const accepted = S_MoveScriptGroupOrder(units, count, order, point);
    script_order_depth--;
    return accepted;
}
