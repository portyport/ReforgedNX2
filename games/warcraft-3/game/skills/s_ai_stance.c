/*
 * s_ai_stance.c - Defend and Magic Defense of a unit that no user plays (S_AICastUnit; #3234, #581).
 *
 * In 1.29.2 a hit puts the stance up that lowers it, before its damage is worked out: Piercing hits Defend, Magic and
 * Spells hits Magic Defense, a weapon's and a script's alike. The stance ends 3 s after such a hit
 * (tools/parity/probes/stance-on-hit.j, grace-stack.j). Ours put Defend up in a fight turn, beside an attacker with a
 * Piercing weapon, so the first hit came through whole and a script's always; it stayed up for good. Magic Defense never
 * went up. Under a Rifleman's steady fire 1.29.2 issued "undefend" and "defend" at one moment every 6 s; here the stance
 * stays up. A spell's damage was not measured and calls for neither.
 */
#include "s_ai_stance.h"
#include "s_ai_cast.h"
#include "s_hit_clock.h"
#include "s_skills.h"

#define AI_STANCE_MS 3000 // milliseconds; from the hit to the stance's end, 1.29.2 measured it to 0.1 s

/* A stance's rawcode and the attack types that call for it, 1u << attackType_t. */
typedef struct { uint32_t code, atks; } aiStance_t;
static aiStance_t const ai_stances[] = {
    { MAKEFOURCC('A','d','e','f'), 1u << ATK_PIERCE },
    { MAKEFOURCC('A','m','d','f'), 1u << ATK_MAGIC | 1u << ATK_SPELLS },
};

static bool ai_stance_order(edict_t *unit, uint32_t code, bool up) {
    return G_IssueImmediateOrderById(unit, G_OrderId(S_ToggleOrder(code, up)));
}

/* A stance that is up without unitState_t.stance_until is a script's, which nothing here lowers. */
void S_AIStanceHit(edict_t *unit, uint32_t atk) {
    bool raised = false;
    if (!S_AICastUnit(unit) || M_IsDead(unit)) return;
    FOR_LOOP(i, sizeof(ai_stances) / sizeof(*ai_stances)) {
        abilityAliasRef_t const own = ai_stances[i].atks & 1u << atk ? S_ResolveAbilityAlias(unit, ai_stances[i].code)
                                                                     : MAKE(abilityAliasRef_t, 0);
        if (!own.level) continue;
        if (G_UnitStatusLevel(unit, own.alias)) {
            if (unit->unit_state->stance_until) unit->unit_state->stance_until = S_CastTime() + AI_STANCE_MS;
        } else if (ai_stance_order(unit, own.alias, true)) {
            unit->unit_state->stance_until = S_CastTime() + AI_STANCE_MS;
            raised = true;
        }
    }
    if (raised) G_RunEventsNow(); /* the order's event comes before the damage's */
}

/* Each frame: the stances a hit put up end when their time is over. */
void S_AIStanceFrame(edict_t *unit) {
    unitState_t *st = unit->unit_state;
    if (!st || !st->stance_until || G_Time() < st->stance_until) return;
    st->stance_until = 0;
    FOR_LOOP(i, sizeof(ai_stances) / sizeof(*ai_stances)) {
        abilityAliasRef_t const own = S_ResolveAbilityAlias(unit, ai_stances[i].code);
        if (own.level && G_UnitStatusLevel(unit, own.alias)) ai_stance_order(unit, own.alias, false);
    }
}
