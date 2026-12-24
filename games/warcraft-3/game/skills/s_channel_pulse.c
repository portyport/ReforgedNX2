#include "s_skills.h"
#include "s_channel_pulse.h"
#include "s_hit_clock.h"

/* A damage trigger can end or replace this cast between two recipients.
 * Check identity without running the caster's per-frame AI for every hit. */
bool S_AreaChannelContinues(edict_t *area, uint32_t serial) {
    if (!area || !area->inuse || area->serial != serial || G_IsDeferredFree(area)) return false;
    edict_t *caster = S_SpellChannelOwner(area);
    if (!caster || G_IsDeferredFree(caster) || M_IsDead(caster)) return false;
    channel_t const *cast = G_GetChannel(caster);
    return cast && cast->code == area->class_id && cast->serial == G_GetChannel(area)->serial;
}

static bool pulse_contains(edict_t *area, edict_t *caster, edict_t *target) {
    if (!S_SpellIsAliveTarget(target) || G_IsDeferredFree(target)) return false;
    if (area->think == death_and_decay_think)
        return S_SpellAllowsAreaTarget(area->class_id, caster, target) &&
               S_SpellInArea(target, &area->s.origin2, area->collision);
    return target != caster && S_SpellHurtsSide(area->class_id, caster, target) &&
           (G_UnitTargetType(target) == TARG_GROUND || G_UnitTargetType(target) == TARG_AIR ||
            G_UnitIsStructure(target)) &&
           Vector2_distance(&target->s.origin2, &area->s.origin2) <= area->collision;
}

/* The interval histogram in channel-intervals.j is triangular around Esf2 + 0.1 s.
 * With Esf2 shorter than one second the lower tail clips before the second draw.
 * The distribution is measured. The exact random sequence differs between engines. */
static uint32_t pulse_interval(edict_t *area) {
    if (area->think == death_and_decay_think) return 1000;
    float const wait = area->velocity - S_ChannelRandom(&area->variation);
    float const fall = S_ChannelRandom(&area->variation);
    return 100u + (uint32_t)lroundf(1000 * (MAX(0.0f, wait) + fall));
}

static edict_t *pulse_target(edict_t *pulse) {
    edict_t *target = S_SpellChannelTarget(pulse);
    /* A replacement in the same frame can have the same spawn time. */
    return target && target->serial < pulse->serial ? target : NULL;
}

static void pulse_start(edict_t *area, edict_t *target) {
    edict_t *pulse = S_SpellIdentityThinker(area, area->class_id, target);
    if (!pulse) return;
    pulse->svflags |= SVF_NOCLIENT;
    G_GetChannel(pulse)->serial = area->serial;
    pulse->think = S_ChannelPulseThink;
    uint32_t const phase = (uint32_t)(1000 * S_ChannelRandom(&area->variation));
    pulse->freetime = G_Time() + phase + (area->think == starfall_think ? pulse_interval(area) : 10u);
}

static void decay_marker(edict_t *area, edict_t *target, cstring_t buff, uint32_t rank) {
    uint32_t const code = area->class_id, buff_code = buff ? FS_SLKKey(buff) : 0;
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        heroabilitystatus_t *slot = target->unit_state->statuses + i;
        if (!slot->level || slot->source != area || slot->source_ability != code ||
            slot->source_spawn_time != area->spawn_time) continue;
        if (buff_code && slot->code == buff_code) return;
        unit_removestatus(target, slot, STATUS_REMOVE_EXPIRE);
    }
    if (buff_code)
        unit_applystatus(target, &MAKE(status_application_t, .buff = buff, .level = 1,
            .source = area, .source_ability = code, .rank = rank, .stack_policy = WC3_STATUS_STACK_INDEPENDENT));
}

/* A half-second membership scan adds new arrivals without resetting anyone else's
 * clock. Keep damage independent of BUdd, which a custom ability can omit. */
void S_RefreshChannelPulses(edict_t *area, edict_t *caster) {
    uint32_t present[(MAX_ENTITIES + 31) / 32] = {0};
    bool const decay = area->think == death_and_decay_think;
    uint32_t const rank = decay && caster ? S_SpellLevel(caster, area->class_id) : 0;
    cstring_t const buff = rank ? S_SpellBuffToken(S_SpellBuffId(area->class_id, rank), 0) : NULL;
    FILTER_EDICTS(pulse, pulse->inuse && pulse->think == S_ChannelPulseThink && pulse->owner == area) {
        edict_t *target = pulse_target(pulse);
        if (!caster || G_GetChannel(pulse)->serial != area->serial || !target || !pulse_contains(area, caster, target)) {
            G_FreeEdict(pulse);
            continue;
        }
        uint32_t const id = target->s.number;
        present[id / 32] |= 1u << (id % 32);
    }
    FILTER_EDICTS(target, target->inuse && target->unit_state) {
        uint32_t const id = target->s.number;
        bool const retained = (present[id / 32] & (1u << (id % 32))) != 0;
        bool const inside = retained || (caster && pulse_contains(area, caster, target));
        if (decay) decay_marker(area, target, inside ? buff : NULL, rank);
        if (inside && !retained) pulse_start(area, target);
    }
}

static void starfall_strike(edict_t *area, edict_t *caster, edict_t *target) {
    uint32_t const victim = target->serial, serial = area->serial;
    uint32_t const rank = S_SpellLevel(caster, area->class_id);
    float const scale = S_SpellData(area->class_id, rank, 3), full = MAX(1.0f, S_SpellData(area->class_id, rank, 1));
    float const damage = G_UnitIsStructure(target) && scale > 0 ? MAX(1.0f, full * scale) : full;
    cstring_t art = S_SpellBuffId(area->class_id, rank);
#if BZ_COMPAT_WORKAROUNDS
    if (!art && G_AbilityCode(area->class_id) == MAKEFOURCC('A','E','s','f')) art = "AEsd";
#endif
    /* Spell immunity is pierced. Keep fractional building damage and the hero multiplier. */
    S_SpellDamageUltimate(target, caster, damage, false);
    if (S_AreaChannelContinues(area, serial) && target->inuse && target->serial == victim &&
        !G_IsDeferredFree(target) && art && strlen(art) >= 4)
        G_SpawnAbilityEffectTarget(FS_SLKKey(art), WC3_EFFECT_TARGET, 0, target, "origin", true);
}

/* Whether the unit is another cast's: 1.29.2 lets only the first Death and Decay, and only the first Starfall, hurt a unit
 * until that one ends (pulse-stack.j, #3202). Ours let every cast hit. The older pulse at the unit is the first's. */
static bool pulse_kept_off(edict_t *pulse, edict_t *area, edict_t *target) {
    FILTER_EDICTS(other, other->inuse && other->think == S_ChannelPulseThink && other->serial < pulse->serial) {
        edict_t *first = S_SpellChannelOwner(other);
        if (first && first != area && first->think == area->think && pulse_target(other) == target &&
            S_AreaChannelContinues(first, G_GetChannel(other)->serial)) return true;
    }
    return false;
}

void S_ChannelPulseThink(edict_t *pulse) {
    edict_t *area = S_SpellChannelOwner(pulse);
    edict_t *target = pulse_target(pulse);
    uint32_t const now = S_CastTime();
    if (!target || !S_AreaChannelContinues(area, G_GetChannel(pulse)->serial) || now >= area->spawn_time) {
        G_FreeEdict(pulse);
        return;
    }
    if (now < pulse->freetime) return;
    /* A unit that moves out between two scans still takes its pending hit.
     * Death and removal take effect immediately. */
    edict_t *caster = area->owner;
    if (!S_SpellIsAliveTarget(target) || G_IsDeferredFree(target)) {
        G_FreeEdict(pulse);
        return;
    }
    /* Advance before damage. A trigger can remove any of the three entities. */
    pulse->freetime += pulse_interval(area);
    if (pulse_kept_off(pulse, area, target)) return;
    if (area->think == starfall_think) {
        starfall_strike(area, caster, target);
        return;
    }
    float const scale = G_UnitIsStructure(target) ? S_SpellData(area->class_id, S_SpellLevel(caster, area->class_id), 2) : 1;
    float const armor = G_AttackTypeDamageMultiplier(ATK_SPELLS, target->unit_state->defense_type);
    S_SpellDamageUltimate(target, caster, MAX(1.0f, target->health.max_value * area->wait * scale) * armor, true);
}
