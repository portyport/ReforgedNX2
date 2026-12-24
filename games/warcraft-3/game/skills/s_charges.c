/*
 * s_charges.c — spells with charges (Withering Fire, Battering Ram's first talent).
 *
 * Every row names the most charges and the seconds one takes to come back. A unit starts with all of them, one comes
 * back at a time, and the next begins as the last one arrives. What is missing is kept in a timer of its own, an entity
 * that exists only while a charge is missing, so a unit that has not cast pays nothing, and a saved game holds the
 * timer as it holds any thinker. The timer goes by the unit's own ability, not by the talent's version of it, and asks
 * the version in force for its numbers, so taking or resetting a talent keeps what was spent. A spell without a charge
 * is on cooldown until the next one comes, which is what the button and the "not ready" message read.
 */
#include "s_forsaken.h"
#include "s_item_ratings.h"
#include "s_skills.h"

/* The Data columns of the two numbers. */
typedef struct { uint32_t base, max_column, seconds_column; } chargeRow_t;
static chargeRow_t const charge_rows[] = {
    { MAKEFOURCC('A','U','w','f'), 1, 2 }, /* Withering Fire */
    { MAKEFOURCC('A','U','b','r'), 9, 10 }, /* Battering Ram; only its first talent has a time */
};

typedef struct { uint32_t slot, max, ms; } charges_t; /* the unit's own ability; the most; one's time in milliseconds */

/* Whether the ability, as the unit has it now, has charges. A row without a time is an ordinary spell. */
static bool charges_of(edict_t const *unit, uint32_t code, charges_t *out) {
    uint32_t const owned = S_EngineeringOwnedBase(unit, code), slot = owned ? owned : code;
    uint32_t const now = S_EngineeringResolve(unit, slot), base = G_AbilityCode(now);
    FOR_LOOP(i, sizeof(charge_rows) / sizeof(*charge_rows)) {
        if (charge_rows[i].base != base) continue;
        uint32_t const level = G_UnitAbilityLevel(unit, now);
        float const max = level ? S_SpellData(now, level, charge_rows[i].max_column) : 0.0f;
        float const seconds = level ? S_SpellData(now, level, charge_rows[i].seconds_column) : 0.0f;
        if (max < 1.0f || seconds <= 0.0f) return false;
        *out = MAKE(charges_t, .slot = slot, .max = (uint32_t)max,
                    .ms = (uint32_t)MAX((float)FRAMETIME, S_RatedCooldown(unit, seconds) * 1000.0f));
        return true;
    }
    return false;
}

static edict_t *charge_timer(edict_t const *unit, uint32_t slot) {
    FILTER_EDICTS(timer, timer->think == charge_think && timer->class_id == slot && S_SpellChannelOwner(timer) == unit)
        return timer;
    return NULL;
}

uint32_t S_AbilityCharges(edict_t *unit, uint32_t code, uint32_t *max) {
    charges_t charges = { 0 };
    bool const has = unit && code && charges_of(unit, code, &charges);
    if (max) *max = charges.max;
    if (!has) return 0;
    edict_t const *timer = charge_timer(unit, charges.slot);
    return timer ? charges.max - MIN(charges.max, timer->resources) : charges.max;
}

void S_ChargeSpend(edict_t *unit, uint32_t code) {
    charges_t charges;
    if (!charges_of(unit, code, &charges)) return;
    edict_t *timer = charge_timer(unit, charges.slot);
    if (!timer) {
        if (!(timer = S_SpellIdentityThinker(unit, charges.slot, NULL))) return; /* no room: the charge is free */
        timer->svflags |= SVF_NOCLIENT;
        timer->freetime = G_Time() + charges.ms;
        timer->think = charge_think;
    }
    timer->resources++;
    if (timer->resources >= charges.max) S_SpellCoolUntil(unit, charges.slot, timer->freetime);
    G_InvalidateUnitCommands(unit);
}

/* Whether the cooldown that runs is the wait for the next charge, rather than the short one after a cast. */
static bool charge_holds(edict_t *unit, edict_t const *timer) {
    abilityCooldownWindow_t window;
    return S_SpellCooldownWindow(unit, timer->class_id, &window) && window.end_time == timer->freetime;
}

void S_ChargeHasten(edict_t *unit, uint32_t code, uint32_t ms) {
    charges_t charges;
    edict_t *timer = charges_of(unit, code, &charges) ? charge_timer(unit, charges.slot) : NULL;
    if (!timer) return;
    ms = MIN(ms, (uint32_t)MAX(0, (int32_t)(timer->freetime - G_Time())));
    if (charge_holds(unit, timer)) S_SpellHastenCooldown(unit, timer->class_id, ms);
    timer->freetime -= ms;
}

void S_ChargesRefill(edict_t *unit, uint32_t code) {
    charges_t charges;
    if (!unit || !unit->unit_state || (code && !charges_of(unit, code, &charges))) return;
    FILTER_EDICTS(timer, timer->think == charge_think && S_SpellChannelOwner(timer) == unit &&
                  (!code || timer->class_id == charges.slot)) {
        G_FreeEdict(timer);
        G_InvalidateUnitCommands(unit);
    }
}

void charge_think(edict_t *timer) {
    edict_t *unit = S_SpellChannelOwner(timer);
    charges_t charges;
    if (!unit || !charges_of(unit, timer->class_id, &charges)) { /* the unit, the ability or its talent is gone */
        G_FreeEdict(timer);
        return;
    }
    /* A new level brought a charge the spell was waiting for. */
    if (timer->resources < charges.max && charge_holds(unit, timer))
        S_SpellHastenCooldown(unit, timer->class_id, UINT32_MAX);
    if (timer->resources && (int32_t)(G_Time() - timer->freetime) < 0) return;
    if (timer->resources) timer->resources--;
    timer->freetime += charges.ms;
    timer->resources = MIN(timer->resources, charges.max - 1);
    G_InvalidateUnitCommands(unit);
    if (!timer->resources) G_FreeEdict(timer);
}
