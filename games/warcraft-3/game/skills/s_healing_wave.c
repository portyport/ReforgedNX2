/*
 * s_healing_wave.c -- Healing Wave: a bolt to a friend, a heal as it lands, then the next bolt (#3185).
 *
 * 1.29.2 heals each unit when its bolt gets there (tools/parity/probes/input-lightning-spells.j): with three targets,
 * bolts at 0, 0.25 and 0.5 s after the EFFECT event, heals at 0.25, 0.5 and 0.75. A heal sends the next bolt on at
 * once, to the friend in range that misses most life of those it has not healed. Ours healed every unit as the spell
 * was cast. See docs/games/warcraft-3/lightning.md#when-the-bolt-lands.
 */
#include "s_skills.h"
#include "s_hit_clock.h"

#define HEALING_WAVE_BOLT_MS 2000 // ms a bolt lasts and fades in 1.29.2, twice Chain Lightning's (#3165)
#define HEALING_WAVE_JUMP_MS 250  // ms from a bolt leaving to its heal in 1.29.2 (#3185)

/* The friend the wave goes to from `from`: the one that misses most life of those it has not healed, the nearest of
 * equals. 1.29.2 heals a Knight at 500 of 835 before a Footman at 320 of 420 and that before a Peasant at 150 of 220
 * (chain-reach.j, #3185). Ours took the nearest wounded one. */
static edict_t *healing_wave_next(edict_t *thinker, edict_t *caster, edict_t *from) {
    uint32_t const level = S_SpellLevel(caster, thinker->class_id);
    float const area = S_SpellNumber(thinker->class_id, ABILITY_NUMBER_AREA, level);
    edict_t *best = NULL;
    float best_missing = 0.0f, best_dist = 0.0f;
    FILTER_EDICTS(target, S_SpellBounceTargetAllowed(caster, thinker->class_id, from, target, area, true)) {
        if (S_BounceVisited(thinker, target)) continue;
        float const missing = target->health.max_value - target->health.value;
        float const dist = Vector2_distance(&from->s.origin2, &target->s.origin2);
        if (best && (missing < best_missing || (missing == best_missing && dist >= best_dist))) continue;
        best = target, best_missing = missing, best_dist = dist;
    }
    return best;
}

static void healing_wave_bolt(uint32_t code, edict_t *source, edict_t *target, bool jump) {
    G_SpawnAbilityLightning(&(abilityLightningParams_t){
        .ability_id = code, .index = jump ? 1 : 0, .source = source, .target = target, .linked = jump,
        .duration_ms = HEALING_WAVE_BOLT_MS, .fade_ms = HEALING_WAVE_BOLT_MS,
    });
}

/* The bolt to goalentity lands: heal it, and send the next bolt on. As in 1.29.2 (bolt-cut.j, #3185) the wave goes on
 * from a unit that died before its bolt landed, ends with one that was removed, and still heals the bolt's target when
 * the caster was removed, the last then. Ours ended at once in all three. */
void healing_wave_think(edict_t *thinker) {
    edict_t *const caster = S_SpellChannelOwner(thinker), *target = thinker->goalentity;
    if (!thinker->resources || !target || !target->inuse || target->spawn_time != thinker->damage ||
        G_IsDeferredFree(target) || (caster && !S_SpellIsFriend(caster, target))) {
        S_BounceFinish(thinker);
        return;
    }
    if (G_Time() < thinker->freetime) return;
    if (S_SpellIsAliveTarget(target)) {
        G_SpawnAbilityEffectTarget(thinker->class_id, WC3_EFFECT_TARGET, 0, target, NULL, true);
        S_SpellHealFrom(caster, target, thinker->wait);
    }
    edict_t *const next = caster && --thinker->resources && S_BounceMarkVisited(thinker, target) ?
        healing_wave_next(thinker, caster, target) : NULL;
    if (!next) {
        S_BounceFinish(thinker);
        return;
    }
    healing_wave_bolt(thinker->class_id, target, next, true);
    thinker->goalentity = next;
    thinker->damage = next->spawn_time;
    thinker->wait *= thinker->velocity;
    /* A frame may cross a deadline by 50 ms. Keep that lateness out of the next interval. */
    thinker->freetime += HEALING_WAVE_JUMP_MS;
}

/* Name=Healing Wave
 * Ubertip="Heals a target friendly unit and bounces to nearby friendlies, healing less each jump."
 */
BZ_SIMPLE_SPELL_PROC(AbilityHealingWave) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    uint32_t const count = MIN(MAX(1, (uint32_t)S_SpellData(spell->code, level, 2)), 32);
    edict_t *thinker;
    if (!st.entity || !S_SpellIsAliveTarget(st.entity) || !S_SpellIsFriend(caster, st.entity)) return;
    healing_wave_bolt(spell->code, caster, st.entity, false);
    if (!(thinker = G_Spawn())) return;
    thinker->class_id = spell->code;
    thinker->svflags |= SVF_NOCLIENT;
    thinker->owner = caster;
    G_AddChannel(thinker);
    G_GetChannel(thinker)->owner_spawn_time = caster->spawn_time;
    thinker->goalentity = st.entity;
    thinker->damage = st.entity->spawn_time;
    thinker->wait = S_SpellData(spell->code, level, 1);
    thinker->velocity = 1.0f - S_SpellData(spell->code, level, 3);
    thinker->resources = count;
    /* EFFECT can land inside a frame; the heal comes a jump after it, not after the frame. */
    thinker->freetime = S_CastTime() + HEALING_WAVE_JUMP_MS;
    thinker->think = healing_wave_think;
}
