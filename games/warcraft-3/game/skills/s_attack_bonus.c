/*
 * s_attack_bonus.c -- the damage auras and statuses add to a weapon (docs/games/warcraft-3/attack-damage.md).
 *
 * Fix (#3125, #3124): 1.29.2 works out whole numbers from the weapon's average damage, shows their sum in green or red
 * beside the white range and adds that sum to every roll (input-damage-bonus.j). Here an aura or Roar took its share of
 * each roll, Inner Fire, Cripple and Howl of Terror theirs of the hit with its equipment, and the panel told of Roar
 * and Inner Fire alone, the latter as a percentage.
 */
#include "s_skills.h"
#include "skills/s_attack_bonus.h"
#include "skills/s_timed_aura.h"

#define BZ_HOWL_OF_TERROR_BUFF MAKEFOURCC('B', 'N', 'h', 't')

/* A die without sides rolls 1 (attack_roll_dice). */
float S_AttackAverage(unitAttack_t const *atk) {
    return atk->damageBase + atk->numberOfDice * (MAX(1u, atk->sidesPerDie) + 1u) * 0.5f;
}

/* Rounded half up: 9 for 25% of a Knight's 34, 10 for 30%. */
static float bonus_share(float average, float share) { return truncf(average * share + 0.5f); }

/* Cripple takes its share off once that is rounded, 17 for 50% of 34. Howl of Terror rounds a negative share the same
 * way up, so it takes one less than the share says: 9 for 30% of 34, 3, 4 and 5 for 30, 40 and 50% of 12.5. */
static float bonus_status(uint32_t code, float average, float share) {
    bool const off = share < 0.0f && code != BZ_HOWL_OF_TERROR_BUFF;
    return off ? -bonus_share(average, -share) : bonus_share(average, share);
}

static float bonus_statuses(unitState_t const *state, float average) {
    float total = 0.0f;
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        heroabilitystatus_t const *status = state->statuses + i;
        if (!status->level || (status->timestamp && status->timestamp <= G_Time())) continue;
        FOR_LOOP(j, MIN(status->modifier_count, WC3_STATUS_MAX_MODIFIERS))
            if (status->modifiers[j].type == WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT)
                total += bonus_status(status->code, average, status->modifiers[j].value);
    }
    FOR_LOOP(i, state->passive_count)
        if (state->passive[i].mod.type == WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT)
            total += bonus_status(state->passive[i].code, average, state->passive[i].mod.value);
    return total;
}

float S_AttackBonus(edict_t *unit, float average) {
    return S_AuraFlatDamage(unit) + bonus_share(average, S_TrueshotAttackBonus(unit)) +
           bonus_share(average, S_CommandAuraAttackBonus(unit)) + bonus_share(average, S_WarDrumsAttackBonus(unit)) +
           bonus_share(average, S_RoarDamageBonus(unit)) - bonus_share(average, S_SoulBurnDamageReduction(unit)) +
           bonus_statuses(unit->unit_state, average);
}
