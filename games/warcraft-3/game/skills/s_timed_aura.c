/*
 * s_timed_aura.c -- when an aura starts to help a unit, how long it does and how much it gives, for every family but
 * the three that regenerate (docs/games/warcraft-3/aura-targets-and-overlays.md).
 *
 * A carrier checks its surroundings every 0.5 s, first half a second after it got the ability. A check helps every
 * unit the last one did not find in reach, and every fourth check all of them. One application lasts 4 s, also when
 * the ability is taken, the carrier dies, vanishes or turns invisible, or the unit walks off.
 *
 * Fix (#3123): 1.29.2 does so for all ten families alike (aura-ends.j, aura-ends-dead.j). Only Devotion Aura and the
 * Ancient Janggo did here. The others came from each unit's own 2 s snapshot: they started at once, and ended at once
 * or up to 4 s later by family and by what became of the source.
 */
#include "skills/s_hero_aura.h"
#include "skills/s_timed_aura.h"

#define AURA_RENEWAL (AURA_UPDATE_MS / AURA_CHECK_MS) // checks; the fourth helps units already in reach again

/* One carrier's check of one family. */
typedef struct {
    edict_t *source;
    auraAbilityRef_t ability;
    auraOwnedSlot_t slot;
    uint32_t last; /* G_Time() of the check before */
    bool renews;   /* units already in reach get their 4 s again */
} auraCheck_t;

/* The G_Time() and the provider scan the checks were last made for: a carrier found later in the frame gets its own. */
static uint32_t auras_time = UINT32_MAX, auras_scan = UINT32_MAX;
static uint16_t aura_units[MAX_ENTITIES]; /* the units that can be helped now, in edict order */
static uint32_t aura_unit_count;

void S_ResetTimedAuras(void) { auras_time = auras_scan = UINT32_MAX; }

/* Starts the clock of a family the carrier just got and stops that of one it lost. The first check comes half a second
 * later and sees the completed frame at that moment, hence the frame on top. */
void S_TimedAuraOwnershipChanged(edict_t *unit, auraAbilityRef_t const owned[AURA_OWNED_COUNT]) {
    timedAuraProvider_t *carrier = G_GetTimedAuraProvider(unit);
    bool any = false;
    for (uint32_t slot = AURA_TIMED_FIRST; slot < AURA_OWNED_COUNT; slot++) any |= owned[slot].alias != 0;
    if (!any) {
        if (carrier) G_FreeTimedAuraProvider(unit);
        return;
    }
    if (!carrier) carrier = G_AddTimedAuraProvider(unit);
    for (uint32_t slot = AURA_TIMED_FIRST; slot < AURA_OWNED_COUNT; slot++) {
        if (owned[slot].alias && carrier->next[slot]) continue;
        carrier->next[slot] = owned[slot].alias ? G_Time() + AURA_CHECK_MS + FRAMETIME : 0;
        carrier->last[slot] = carrier->checks[slot] = 0;
    }
}

/* Whether a record still tells anything: help that runs or a contact a source's next check may compare with. */
static bool aura_state_used(timedAuraRecipient_t const *state) {
    uint32_t const now = G_Time();
    FOR_LOOP(i, AURA_OWNED_COUNT) if (state->effect[i].expires > now) return true;
    FOR_LOOP(i, AURA_CONTACTS) if (state->contact[i].slot && now - state->contact[i].seen < AURA_HELP_MS) return true;
    return false;
}

static void aura_collect_units(void) {
    aura_unit_count = 0;
    FILTER_EDICTS(unit, unit->inuse && unit->unit_state && unit->data.UnitBalance) {
        timedAuraRecipient_t const *state = G_GetTimedAuraRecipient(unit);
        if (state && !aura_state_used(state)) G_FreeTimedAuraRecipient(unit);
        if (S_AuraRecipientActive(unit)) aura_units[aura_unit_count++] = (uint16_t)unit->s.number;
    }
}

/* Notes that the check found the unit in reach; true when the source's last one did not. */
static bool aura_contact_new(edict_t *unit, auraCheck_t const *check) {
    timedAuraRecipient_t *state = G_GetTimedAuraRecipient(unit);
    uint32_t const now = G_Time();
    if (!state) state = G_AddTimedAuraRecipient(unit);
    timedAuraContact_t *oldest = state->contact;
    FOR_LOOP(i, AURA_CONTACTS) {
        timedAuraContact_t *contact = state->contact + i;
        if (contact->serial == check->source->serial && contact->slot == (uint32_t)check->slot) {
            bool const lost = contact->seen != check->last;
            contact->seen = now;
            return lost;
        }
        if (contact->seen < oldest->seen) oldest = contact;
    }
    *oldest = MAKE(timedAuraContact_t, .serial = check->source->serial, .slot = check->slot, .seen = now);
    return true;
}

/* What the row gives this unit: DataA and DataB, as the family reads them. */
static void aura_values(edict_t const *unit, auraCheck_t const *check, float value[2]) {
    abilityLevel_t const *row = G_AbilityLevel(check->ability.alias, check->ability.level);
    /* raud "Aura Data Bonus": the owner's research on the ability it names. Upgraded War Drums (Rwdm, 0.1 on Aakb)
     * makes the Kodo's 0.1 a 0.2. */
    value[0] = row->data[0].number +
        G_UnitUpgradeAbilityBonus(check->source, ID_UPGRADE_EFFECT_AURA_DATA, check->ability.alias);
    value[1] = row->data[1].number;
    switch (check->slot) {
    case AURA_OWNED_DEVOTION: /* DataB (Had2) makes it a share of the unit type's own Defense Base */
        if (value[1] != 0.0f) value[0] *= (float)unit->data.UnitBalance->baseArmor;
        break;
    case AURA_OWNED_UNHOLY: /* DataC (Uau3) makes the regeneration a share of its life */
        if (row->data[2].number != 0.0f) value[1] *= unit->health.max_value;
        break;
    case AURA_OWNED_SLOW: /* the Tornado's Aasl stores -0.60 */
        value[0] = fabsf(value[0]), value[1] = fabsf(value[1]);
        break;
    case AURA_OWNED_TRUESHOT: case AURA_OWNED_COMMAND: case AURA_OWNED_WAR_DRUMS:
        value[1] = row->data[3].number; /* DataD, Flat Bonus: DataA is damage, no share of it (#3124) */
        break;
    default:
        break;
    }
}

/* Of two sources the higher DataA wins while its help runs; a source replaces its own help, higher or not. */
static void aura_help(edict_t *unit, auraCheck_t const *check) {
    timedAuraEffect_t *effect = G_GetTimedAuraRecipient(unit)->effect + check->slot;
    float value[2];
    aura_values(unit, check, value);
    bool const runs = effect->expires > G_Time();
    if (runs && effect->value[0] > value[0] && effect->serial != check->source->serial) return;
    if (!runs || effect->alias != check->ability.alias || memcmp(effect->value, value, sizeof(value)))
        G_InvalidateUnitInfoPanel(unit);
    *effect = MAKE(timedAuraEffect_t, .expires = G_Time() + AURA_HELP_MS, .serial = check->source->serial,
                   .alias = check->ability.alias, .rank = check->ability.level, .value = { value[0], value[1] });
}

static void aura_check(auraCheck_t const *check) {
    abilityLevel_t const *row = G_AbilityLevel(check->ability.alias, check->ability.level);
    if (!S_AuraSourceActive(check->source)) return;
    FOR_LOOP(i, aura_unit_count) {
        edict_t *unit = g_edicts + aura_units[i];
        if (!S_AuraReaches(check->source, unit, row, check->slot == AURA_OWNED_SLOW) ||
            !S_AuraAttackAllows(unit, check->slot, row) ||
            (check->slot == AURA_OWNED_BRILLIANCE && unit->mana.max_value <= 0.0f)) continue;
        if (aura_contact_new(unit, check) || check->renews) aura_help(unit, check);
    }
}

/* Whether the family's check is due, and sets its clock for the next one: on the grid of the first, however late this
 * one comes. A carrier that no ownership change reported has no clock yet, and its first check is due at once. */
static bool aura_check_due(timedAuraProvider_t *clock, auraCheck_t *check) {
    uint32_t const slot = check->slot, now = G_Time(), due = clock->next[slot] ? clock->next[slot] : now;
    uint32_t const steps = now < due ? 0 : 1 + (now - due) / AURA_CHECK_MS, checks = clock->checks[slot] + steps;
    if (!steps) return false;
    check->last = clock->last[slot], check->renews = checks >= AURA_RENEWAL;
    clock->last[slot] = now;
    clock->next[slot] = due + steps * AURA_CHECK_MS;
    clock->checks[slot] = (uint8_t)(checks % AURA_RENEWAL);
    return true;
}

static void aura_carrier_checks(auraProvider_t const *carrier, bool *collected) {
    timedAuraProvider_t *clock = G_GetTimedAuraProvider(carrier->source);
    FOR_LOOP(slot, AURA_OWNED_COUNT) {
        auraCheck_t check = { .source = carrier->source, .ability = carrier->owned[slot], .slot = slot };
        if (slot < AURA_TIMED_FIRST || !check.ability.alias) continue;
        if (!clock) clock = G_AddTimedAuraProvider(carrier->source);
        if (!aura_check_due(clock, &check)) continue;
        if (!*collected) aura_collect_units();
        *collected = true;
        aura_check(&check);
    }
}

/* Makes the checks that are due, at the first question of a frame. */
static void auras_update(void) {
    uint32_t count, scan;
    auraProvider_t const *carriers = S_AuraProviders(&count, &scan);
    bool collected = false;
    if (auras_time == G_Time() && auras_scan == scan) return;
    auras_time = G_Time(), auras_scan = scan;
    FOR_LOOP(i, count) if (carriers[i].source->inuse) aura_carrier_checks(carriers + i, &collected);
}

timedAuraEffect_t const *S_TimedAuraEffect(edict_t *unit, auraOwnedSlot_t slot) {
    if (!unit || !unit->inuse) return NULL;
    auras_update();
    timedAuraRecipient_t const *state = G_GetTimedAuraRecipient(unit);
    return state && state->effect[slot].expires > G_Time() && S_AuraRecipientActive(unit) ? state->effect + slot : NULL;
}

uint32_t S_TimedAuraMask(edict_t *unit) {
    uint32_t mask = 0;
    auras_update();
    timedAuraRecipient_t const *state = G_GetTimedAuraRecipient(unit);
    if (!state || !S_AuraRecipientActive(unit)) return 0;
    FOR_LOOP(i, AURA_OWNED_COUNT) if (state->effect[i].expires > G_Time()) mask |= 1u << i;
    return mask;
}

/* What a script takes off (UnitRemoveBuffs) comes back at the source's next renewal, at 3.05 s for an aura that began at
 * 1 s and lost its buff at 1.8 s: the contact stays, so no check before that one finds the unit new. */
void S_RemoveTimedAuras(edict_t *unit, uint32_t slots) {
    timedAuraRecipient_t *state = G_GetTimedAuraRecipient(unit);
    FOR_LOOP(i, state ? AURA_OWNED_COUNT : 0) if (slots & (1u << i)) state->effect[i].expires = 0;
}

void S_ForgetTimedAuras(edict_t *unit) {
    if (G_GetTimedAuraRecipient(unit)) G_FreeTimedAuraRecipient(unit);
}

static float aura_value(edict_t *unit, auraOwnedSlot_t slot, uint32_t i) {
    timedAuraEffect_t const *effect = S_TimedAuraEffect(unit, slot);
    return effect ? effect->value[i] : 0.0f;
}

float S_BrillianceManaRegen(edict_t *unit) { return aura_value(unit, AURA_OWNED_BRILLIANCE, 0); }
float S_DevotionArmorBonus(edict_t *unit) { return aura_value(unit, AURA_OWNED_DEVOTION, 0); }
float S_UnholyHealthRegen(edict_t *unit) { return aura_value(unit, AURA_OWNED_UNHOLY, 1); }
float S_UnholyMoveBonus(edict_t *unit) { return aura_value(unit, AURA_OWNED_UNHOLY, 0); }
float S_EnduranceMoveBonus(edict_t *unit) { return aura_value(unit, AURA_OWNED_ENDURANCE, 0); }
float S_EnduranceAttackBonus(edict_t *unit) { return aura_value(unit, AURA_OWNED_ENDURANCE, 1); }
float S_ThornsAuraReturn(edict_t *unit) { return aura_value(unit, AURA_OWNED_THORNS, 0); }

float S_SlowAuraMoveReduction(edict_t const *unit) {
    return MIN(0.9f, aura_value((edict_t *)unit, AURA_OWNED_SLOW, 0));
}

float S_SlowAuraAttackReduction(edict_t const *unit) {
    return MIN(0.9f, aura_value((edict_t *)unit, AURA_OWNED_SLOW, 1));
}

/* An attack aura's help while the unit still has a weapon its row names: it may have lost it within the 4 s. */
static timedAuraEffect_t const *aura_attack_effect(edict_t *unit, auraOwnedSlot_t slot) {
    timedAuraEffect_t const *effect = S_TimedAuraEffect(unit, slot);
    return effect && S_AuraAttackAllows(unit, slot, G_AbilityLevel(effect->alias, effect->rank)) ? effect : NULL;
}

float S_VampiricLifeSteal(edict_t *unit) {
    timedAuraEffect_t const *effect = aura_attack_effect(unit, AURA_OWNED_VAMPIRIC);
    return effect ? effect->value[0] : 0.0f;
}

/* The share of its damage the family adds, or with `flat` the damage of a row with a Flat Bonus. */
static float aura_attack_bonus(edict_t *unit, auraOwnedSlot_t slot, bool flat) {
    timedAuraEffect_t const *effect = aura_attack_effect(unit, slot);
    return effect && (effect->value[1] != 0.0f) == flat ? effect->value[0] : 0.0f;
}

float S_TrueshotAttackBonus(edict_t *unit) { return aura_attack_bonus(unit, AURA_OWNED_TRUESHOT, false); }
float S_CommandAuraAttackBonus(edict_t *unit) { return aura_attack_bonus(unit, AURA_OWNED_COMMAND, false); }
float S_WarDrumsAttackBonus(edict_t *unit) { return aura_attack_bonus(unit, AURA_OWNED_WAR_DRUMS, false); }

float S_AuraFlatDamage(edict_t *unit) {
    return aura_attack_bonus(unit, AURA_OWNED_TRUESHOT, true) + aura_attack_bonus(unit, AURA_OWNED_COMMAND, true) +
           aura_attack_bonus(unit, AURA_OWNED_WAR_DRUMS, true);
}
