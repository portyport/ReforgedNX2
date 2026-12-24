#include "s_skills.h"
#include "ai/bot_spawn_guard.h"

#define FLEE_STEP_MARGIN 100.0f // world units beyond the attacker's range, measured on four attackers (#2014)

/* A computer's unit and a creep step out of the attacker's reach, under a Move order to its range and
 * FLEE_STEP_MARGIN straight away from it (guard-flight.j, creep-flee.j). False without a weapon to keep away from. */
bool S_FleeStep(edict_t *unit, edict_t const *attacker, vec2_t *point) {
    if (!S_UnitAttackSlotEnabled(attacker, 0)) return false;
    unitAttack_t const *atk = &attacker->unit_state->attack1;
    if (atk->type == ATK_NONE || atk->range <= 0 ||
        !(atk->targetsAllowed & G_TargetFlagForType(G_UnitTargetType(unit)))) return false;
    vec2_t const away = Vector2_sub(&unit->s.origin2, &attacker->s.origin2);
    float const len = Vector2_len(&away);
    if (!len) return false;
    *point = Vector2_mad(&unit->s.origin2, (atk->range + FLEE_STEP_MARGIN) / len, &away);
    return unit_issueorder(unit, "move", point);
}

/* Fix (#2139): a creep went for an invulnerable enemy, and ran from a Gryphon Rider as a player's unit does. 1.29.2's
 * takes the step and stands at its end for good. */
static bool creep_flee(edict_t *unit, edict_t const *attacker) {
    vec2_t point;
    return unit->s.player == PLAYER_NEUTRAL_AGGRESSIVE && S_FleeStep(unit, attacker, &point);
}

/* A unit with nothing to answer a hit with runs from the enemy that hit it: the hit's retaliation, when T_Damage finds
 * no weapon that can reach the attacker (#1580). Measured in 1.29.2 (tools/parity/probes/flee-distance.j, flee-sight.j,
 * flee-cases.j, flee-order.j): an idle Footman without Aatk was given the Attack order of S_AttackHitBack, to the
 * point 300 straight away from the hitter (one point-order event, 851983, its current order until it stood there), whether the
 * hitter stood 100 or 700 away, and an armed one hit by a Gryphon Rider ran the same; one hit from beyond its sight at
 * night stood, unless a fog modifier showed it the hitter; a unit walking under a move order kept its move, and one on
 * Hold Position stood. UnitData canFlee 0 (Obsidian Statue) never runs. Fix (#2139): nor does a unit under a net, roots
 * or Purge's pause (net-hit.j); ours took the order and ran on the spot, from the net's own throw as well. The caller
 * has checked the unit was idle and the attacker an enemy. True when the unit runs. */
bool S_AttackFleeHit(edict_t *unit, edict_t *attacker) {
    if (!unit->data.UnitData || !unit->data.UnitData->canFlee || (unit->aiflags & AI_IMMOBILE) || S_UnitIsBound(unit) ||
        unit->orders->holding_position || S_SpellIsChanneling(unit) || S_SpellIsCasting(unit) ||
        !S_SpellCasterSees(unit, attacker)) return false;
    return G_BotFleeGuard(unit, attacker) || creep_flee(unit, attacker) ||
        S_AttackHitBack(unit, attacker, G_UnitIsWorker(unit) ? "move" : "attack");
}

/* Fix (#3001): an idle worker fought back. 1.29.2's answers only another worker's hit and runs from any other as an
 * unarmed unit does, but under a Move order (idle-worker-hit.j); from out of sight it is hit and stands. "Worker" is
 * the class, so UnitAddType makes one on either side. On Hold Position it strikes back, and so it does while it is held
 * where it is (net-hit.j, #2139). */
bool S_WorkerYields(edict_t const *unit, edict_t const *attacker) {
    return G_UnitIsWorker(unit) && !G_UnitIsWorker(attacker) && unit->currentmove &&
        unit->currentmove->think == ai_stand && !S_UnitIsBound(unit);
}
