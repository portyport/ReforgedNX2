/*
 * s_breath_of_frost.c -- Breath of Frost (ACbf): Breath of Fire's cone, and a buff that hurts each second (#3095).
 *
 * 1.29.2 (spell-order-rest.j, a Paladin given ACbf): ordered at an enemy Footman 300 away or at its point, the Footman
 * lost DataA1 (50) and then DataE1 (7) each second, 420 to 356 life in 2.2 s; own units in the cone were spared. The
 * row reads as Breath of Fire's does: Area1 the width at the start, DataC1 the length, DataD1 the width at the end,
 * DataB1 the cap on the cone's damage. Ours cast Frost Nova on the unit, took DataB1 (99999) as its damage and killed
 * it, and refused the point. The buff's slow and how the cone's edges fall are not measured.
 */
#include "s_skills.h"

#define BREATH_OF_FROST_TICK_MS 1000 // ms between the buff's hurts in 1.29.2

/* The buff (BuffID1, BCbf in stock data) on a unit the cone hit: DataE1 each second for Dur1, by the caster. */
void S_BreathOfFrostHit(edict_t *caster, edict_t *victim, uint32_t code, uint32_t level) {
    cstring_t const buff = S_SpellBuffId(code, level);
    heroabilitystatus_t *status;
    if (M_IsDead(victim) || !buff || strlen(buff) < 4) return;
    status = S_SpellApplyTimedTargetStatus(victim, code, level, buff, S_SpellResistantDuration(code, level, victim));
    if (!status) return;
    status->source = caster;
    status->source_spawn_time = caster->spawn_time;
    status->next_tick = G_Time() + BREATH_OF_FROST_TICK_MS;
}

static void breath_of_frost_tick(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *const source = S_SpellStatusSource(slot);
    uint32_t const code = slot->source_ability ? slot->source_ability : slot->data;
    float const damage = MAX(0.0f, S_SpellData(code, slot->rank, 5));
    if (!source) {
        unit_expirestatus(target, slot);
        return;
    }
    while (unit_status_take_due_tick(slot, BREATH_OF_FROST_TICK_MS, G_Time())) {
        if (damage > 0.0f) S_SpellTickDamage(target, source, damage, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

BZ_SIMPLE_SPELL_PROC(AbilityBreathOfFrostCone) { S_BrewmasterBreathOfFire(caster, &st.point, spell->code); }

/* Name=Breath of Frost
 * Ubertip="Breathes a cone of frost, damaging enemy units in front of the caster and hurting them over time."
 */
BZ_ABILITY_PROC(CAbilityBreathOfFrost) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        breath_of_frost_tick(ent, call->status.slot);
        return true;
    }
    return CAbilityBreathOfFrostCone(ent, msg, call);
}
