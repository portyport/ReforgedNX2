#include "s_skills.h"
#include "s_hit_clock.h"
#include "s_pulse_marks.h"
#include "ai/bot_spawn_guard.h"

#define ID_EARTHQUAKE MAKEFOURCC('A', 'O', 'e', 'q')
#define VOODOO_TAIL_MS 800u // milliseconds; #1786, BOvd outlives a completed channel by four polls
#define ID_EARTHQUAKE_BUFF MAKEFOURCC('B', 'O', 'e', 'q')
#define EARTHQUAKE_PULSE_MS 1000u // milliseconds; AOeq names no interval, its DataB is "Damage per Second to Buildings"
#define EARTHQUAKE_SLOW_SECS 2.0f // seconds; BOeq per pulse: 1.29.2's ended 2.0-2.2 s after the last pulse (0.2 s poll, #1790), was 1.5
/* HACK: retail Earthquake's ground shake has not been traced, so these are visual guesses chosen only to make
 * the deformation path observable in game. Replace them once the retail effect is measured. */
#define EARTHQUAKE_DEFORM_DURATION_MS 1000 // ms; one pulse spans the 1 s damage tick so pulses join without a gap
#define EARTHQUAKE_DEFORM_UPDATE_MS 200 // ms; five random height fields per pulse, slow enough to read as ground motion
#define EARTHQUAKE_DEFORM_MIN_DELTA -48.0f // world units; lowest random vertex offset, large enough to see at game zoom
#define EARTHQUAKE_DEFORM_MAX_DELTA 48.0f // world units; highest random vertex offset, symmetric with the minimum
#define BLADESTORM_TICK_MS 200u // milliseconds; 1.29.2 splits AOww's DataA (damage per second) into five ticks a second, the
                               // first one tick after the cast and the last on the expiry (#1789); AOww names no interval

void whirlwind_think(edict_t *ent);
static umove_t whirlwind_blade_storm_move = { "attack walk stand spin", NULL, NULL };

bool S_UnitHasStatus(edict_t const *unit, uint32_t code) {
    uint32_t occupied;
    if (!unit || !unit->unit_state) return false;
    occupied = unit_status_occupied_mask(unit->unit_state);
    while (occupied) {
        uint32_t const i = (uint32_t)__builtin_ctz(occupied);
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        occupied &= occupied - 1;
        if (status->level && status->code == code &&
            (!status->timestamp || status->timestamp > G_Time())) return true;
    }
    return false;
}

static cstring_t spell_buff_fallback(uint32_t code) {
    /* ROC omits BuffID; ACsl/AUsl share the TFT token. */
    if (G_AbilityCode(code) == MAKEFOURCC('A', 'U', 's', 'l')) return "BUsl";
    return NULL;
}

static cstring_t spell_buff(abilityitem_t const *spell, uint32_t level) {
    cstring_t buff = S_SpellBuffId(spell->code, level);
    return buff ? buff : spell_buff_fallback(spell->code);
}

static void target_status_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    cstring_t buff = spell_buff(spell, level);
    if (!st.entity || !buff) return;
    heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(st.entity, spell->code, level, buff,
                                  S_SpellResistantDuration(spell->code, level, st.entity));
    S_DisableSource(status, caster, spell->code);
}

/* Data cell `data` times `scale` to every enemy in the area: a per-second cell scaled to one tick. */
static void radial_damage_status(edict_t *caster, vec2_t point, abilityitem_t const *spell,
                                 uint32_t data, bool exclude_air, float scale) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    bool const is_whirlwind = spell && S_SpellAbilityForCode(spell->code)->proc == CAbilityWhirlwind;
    cstring_t buff = is_whirlwind ? NULL : spell_buff(spell, level);
    FILTER_EDICTS(target, S_SpellAreaReaches(target) && S_SpellIsEnemy(caster, target) &&
                  (!exclude_air || G_UnitTargetType(target) != TARG_AIR) &&
                  Vector2_distance(&target->s.origin2, &point) <= area) {
        float const dmg = MAX(1.0f, S_SpellData(spell->code, level, data)) * scale;
        if (!is_whirlwind) S_SpellDamage(target, caster, dmg);
        else S_PulseDamage(target, &MAKE(pulseHit_t, .source = caster, .buff = ID_BLADESTORM, .rank = level, .ms = BLADESTORM_TICK_MS,
                                         .kind = PULSE_BLADESTORM, .damage = dmg, .ultimate = true));
        if (buff && !M_IsDead(target))
            S_SpellApplyTimedStatus(target, buff, level, S_SpellResistantDuration(spell->code, level, target));
    }
}

/* Retail AOeq/SNeq masks author no relationship token, and the generic mask rule reads that as "any
 * player". That is the original release behaviour: Earthquake shook every building in the area, the
 * caster's own included. A later Blizzard patch stopped it hurting the caster's side without touching the
 * mask, so the patched rule lives here: with no authored relationship, only enemies are hit.
 * Build with WC3_EARTHQUAKE_FRIENDLY_FIRE=1 for the pre-patch behaviour, the authored mask as written. */
static bool earthquake_allows_unit(uint32_t code, cstring_t targets, edict_t *caster, edict_t *target) {
    if (!S_SpellIsAliveTarget(target) || !S_SpellAllowsAreaTarget(code, caster, target)) return false;
#ifdef WC3_EARTHQUAKE_FRIENDLY_FIRE
    (void)targets;
    return true;
#else
    return (S_SpellTargetMask(targets) & (BZ_TARG_BIT(TARG_FRIEND) | BZ_TARG_BIT(TARG_ALLIES) |
                                          BZ_TARG_BIT(TARG_ENEMIES) | BZ_TARG_BIT(TARG_NEUTRAL))) != 0 ||
           S_SpellIsEnemy(caster, target);
#endif
}

static bool earthquake_hits_destructable(edict_t *target, cstring_t targets, float radius, vec2_t const *origin) {
    if (!target || !target->inuse || (target->targtype != TARG_TREE && target->targtype != TARG_DEBRIS)) return false;
    if (!G_IsDestructable(target) || G_GetDestructable(target)->dead) return false;
    if (targets && *targets) {
        uint32_t const mask = S_SpellTargetMask(targets);
        if (target->targtype == TARG_TREE && !(mask & BZ_TARG_BIT(TARG_TREE))) return false;
        if (target->targtype == TARG_DEBRIS && !(mask & BZ_TARG_BIT(TARG_DEBRIS))) return false;
    }
    return Vector2_distance(&target->s.origin2, origin) <= radius;
}

float S_EarthquakeMoveReduction(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, ID_EARTHQUAKE_BUFF);
    if (!level) return 0.0f;
    return MIN(1.0f, MAX(0.0f, S_SpellData(ID_EARTHQUAKE, level, 3)));
}

edict_t *S_SpellBeginAreaPresentation(edict_t *owner, uint32_t code, uint32_t level,
                                     vec2_t const *point) {
    edict_t *effect;
    uint32_t effect_code = G_AbilityEffectCode(code, level);
    int loop_sound;
    if (G_AbilityEffectSoundIndex(code, false)) G_PlayAbilityEffectSound(code, point);
    else if (effect_code != code) G_PlayAbilityEffectSound(effect_code, point);
    effect = G_SpawnOwnedAbilityEffectAtPoint(owner, code, WC3_EFFECT_AREA_EFFECT, 0, point);
    if (!effect) effect = G_SpawnOwnedAbilityEffectAtPoint(owner, code, WC3_EFFECT_EFFECT, 0, point);
    if (!effect && effect_code != code)
        effect = G_SpawnOwnedAbilityEffectAtPoint(owner, effect_code, WC3_EFFECT_AREA_EFFECT, 0, point);
    if (!effect && effect_code != code)
        effect = G_SpawnOwnedAbilityEffectAtPoint(owner, effect_code, WC3_EFFECT_EFFECT, 0, point);
    loop_sound = G_AbilityEffectSoundIndex(code, true);
    if (!loop_sound && effect_code != code)
        loop_sound = G_AbilityEffectSoundIndex(effect_code, true);
    if (effect && loop_sound) effect->s.sound = (uint16_t)loop_sound;
    return effect;
}

void S_SpellEndAreaPresentation(edict_t *owner) {
    G_DestroyOwnedEffects(owner);
}

void earthquake_think(edict_t *ent) {
    if (!S_SpellChannelActive(ent)) { S_SpellEndAreaPresentation(ent); S_SpellEndChannel(ent); return; }
    uint32_t level = S_SpellLevel(ent->owner, ent->class_id), now = G_Time();
    abilityitem_t item = S_AbilityItem(ent->class_id);
    abilityitem_t const *spell = &item;
    cstring_t buff = spell_buff(spell, level);
    cstring_t structure_buff = S_SpellBuffToken(buff, 1);
    cstring_t targets = G_AbilityLevel(ent->class_id, level)->targs;
    float radius = S_SpellNumber(ent->class_id, ABILITY_NUMBER_AREA, level);
    float damage = S_SpellData(ent->class_id, level, 2);
    if (now >= ent->spawn_time) { S_SpellEndAreaPresentation(ent); S_SpellEndChannel(ent); return; }
    if (ent->freetime && now < ent->freetime) return;
    G_SendTerrainDeformation(&(terrainDeform_t){ .type = TERRAIN_DEFORM_RANDOM,
        .random = { .origin = ent->s.origin2, .radius = radius,
                    .min_delta = EARTHQUAKE_DEFORM_MIN_DELTA, .max_delta = EARTHQUAKE_DEFORM_MAX_DELTA },
        .duration_ms = EARTHQUAKE_DEFORM_DURATION_MS,
        .update_ms = EARTHQUAKE_DEFORM_UPDATE_MS });
    /* Fix (#1790): the patched side rule spares the caster's buildings only; the slow takes every ground unit the
     * mask allows. 1.29.2 put BOeq on the Far Seer and his own Footman as on the enemies; only enemies were slowed. */
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellAllowsAreaTarget(ent->class_id, ent->owner, target) &&
                  S_SpellInArea(target, &ent->s.origin2, radius)) {
        if (G_UnitIsStructure(target)) {
            /* The one-second structure buff is already visible to the damage callback. Friendly buildings
             * receive it too, even when the damage policy excludes them (#2064). */
            waveHit_t const hit = { .wave = ent, .buff = structure_buff, .rank = level, .secs = EARTHQUAKE_PULSE_MS / 1000.0f };
            if (S_WaveLands(target, &hit) && earthquake_allows_unit(ent->class_id, targets, ent->owner, target))
                S_SpellDamage(target, ent->owner, damage);
        } else if (G_UnitTargetType(target) == TARG_GROUND && buff) {
            /* Fix (#3178): a unit that began to shake stood there. 1.29.2's goes for the Far Seer, and so does its friend,
             * though no damage event is raised (buff-events.j). */
            bool const fresh = !unit_findstatus(target, FS_SLKKey(buff));
            (void)S_SpellApplyTimedStatus(target, buff, level, EARTHQUAKE_SLOW_SECS);
            if (fresh) S_SpellHoldAnswer(target, ent->owner);
        }
    }
    FILTER_EDICTS(target, earthquake_hits_destructable(target, targets, radius, &ent->s.origin2))
        G_DestructableApplyDamage(target, ent->owner, damage);
    ent->freetime = now + EARTHQUAKE_PULSE_MS;
}

void far_sight_think(edict_t *thinker) {
    if (G_Time() >= thinker->spawn_time || thinker->s.player >= MAX_PLAYERS) {
        S_SpellEndAreaPresentation(thinker);
        G_FreeEdict(thinker);
        return;
    }
    G_FowSetStateRadius(&(fogWrite_t){ thinker->s.player, WC3_FOG_STATE_VISIBLE, true },
                        &thinker->s.origin2, thinker->collision);
}

bool S_UnitWhirls(edict_t *unit) { return unit->unit_state && unit_findstatus(unit, MAKEFOURCC('B','O','w','w')); }
bool S_UnitWhirlsIdly(edict_t const *unit) { return unit->currentmove == &whirlwind_blade_storm_move; }

static void whirlwind_finish(edict_t *ent) {
    edict_t *caster = S_SpellChannelOwner(ent);
    if (caster) {
        heroabilitystatus_t *status = unit_findstatus(caster, MAKEFOURCC('B','O','w','w'));
        if (status) unit_removestatus(caster, status, STATUS_REMOVE_EXPIRE);
        if (!M_IsDead(caster) && G_AbilityCode(ent->class_id) == MAKEFOURCC('A','O','w','w') &&
            caster->currentmove == &whirlwind_blade_storm_move && caster->stand)
            caster->stand(caster);
        G_InvalidateUnitCommands(caster); /* and comes back after it */
    }
    S_SpellEndChannel(ent);
}

void whirlwind_think(edict_t *ent) {
    abilityitem_t const item = S_AbilityItem(ent->class_id);
    bool const is_bladestorm = item.ability && item.ability->proc == CAbilityWhirlwind;
    edict_t *caster = S_SpellChannelOwner(ent);
    /* Retail Bladestorm is non-channeled so the Blademaster moves freely while
     * spinning; it ends only when its duration expires or the caster dies. */
    bool const active = is_bladestorm ? (caster && !M_IsDead(caster)) : S_SpellChannelActive(ent);
    /* Fix (#1789): DataA per second in five ticks from 0.2 s to the expiry, the last tick on it; before, the whole
     * DataA landed at the cast and then once a second, and the tick due on the expiry was dropped. */
    if (!active || G_Time() > ent->spawn_time) {
        whirlwind_finish(ent);
        return;
    }
    if (G_Time() < ent->freetime) return;
    if (is_bladestorm)
        ent->s.origin2 = caster->s.origin2;
    radial_damage_status(caster, ent->s.origin2, &item, 1, is_bladestorm, BLADESTORM_TICK_MS / 1000.0f);
    if ((ent->freetime += BLADESTORM_TICK_MS) > ent->spawn_time) whirlwind_finish(ent);
}

static void whirlwind_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float duration = S_SpellDuration(spell->code, level, false);
    edict_t *thinker;
    (void)st;
    if (duration <= 0.0f) duration = S_SpellDuration(spell->code, level, true);
    thinker = S_SpellIdentityThinker(caster, spell->code, NULL);
    if (!thinker) return;
    thinker->spawn_time = G_Time() + (uint32_t)(duration * 1000.0f);
    if (G_AbilityCode(spell->code) == MAKEFOURCC('A','O','w','w')) {
        heroabilitystatus_t *status = S_SpellApplyTimedStatus(caster, "BOww", level, duration);
        if (status) {
            status->state_mask |= WC3_STATUS_STATE_MAGIC_IMMUNE;
            status->buff_flags |= WC3_STATUS_BUFF_UNDISPELLABLE;
        }
        G_InvalidateUnitCommands(caster); /* the button goes and Stop is framed while it whirls (hud/card_lit.c) */
        animation_t const *spin = G_GetUnitAnimation(caster, "attack walk stand spin");
        if (spin) {
            caster->currentmove = &whirlwind_blade_storm_move;
            G_SetUnitAnimation(caster, "attack walk stand spin");
        }
    }
    thinker->think = whirlwind_think;
    thinker->freetime = G_Time() + BLADESTORM_TICK_MS;
}

/* Chemical Rage uses the same Alchemist model in both forms.  Keep the
 * authored Morph / Morph Alternate clips live until their end callbacks,
 * rather than displaying an unanimated instant model switch. */
static void chemical_rage_enter_end(edict_t *unit) {
    G_AddUnitAnimationProperties(unit, "alternate", true);
    unit_stand(unit);
}
static void chemical_rage_leave_end(edict_t *unit) { unit_stand(unit); }
static umove_t chemical_rage_enter_move = {
    "morph", NULL, chemical_rage_enter_end, CAbilityMetamorphosis
};
static umove_t chemical_rage_leave_move = {
    "morph alternate", NULL, chemical_rage_leave_end, CAbilityMetamorphosis
};

/* A timed Hero morph's way back, in two steps. Fix (#1830): when its HeroDur runs out 1.29.2 fired the morph's EFFECT
 * again (free: mana and cooldown untouched) and dropped the buff, then turned the Hero back Dur later (hero-morphs.j:
 * Metamorphosis EFFECT at 62.5 s, Demon Hunter again at 64.0 s). The engine turned it back at once with no EFFECT.
 * freetime is the second step's time, 0 until the first; a row with no Dur turns back in the first. */
void morph_end(edict_t *thinker) {
    edict_t *owner = S_SpellChannelOwner(thinker);
    uint32_t const base = G_AbilityCode(thinker->class_id);
    if (G_Time() < thinker->spawn_time || (thinker->freetime && G_Time() < thinker->freetime)) return;
    if (!thinker->freetime && owner && (base == MAKEFOURCC('A','E','m','e') || base == MAKEFOURCC('A','N','c','r'))) {
        heroabilitystatus_t *status = unit_findstatus(owner, base == MAKEFOURCC('A','E','m','e') ?
            MAKEFOURCC('B','E','m','e') : MAKEFOURCC('B','N','c','r'));
        float const dur = S_SpellNumber(thinker->class_id, ABILITY_NUMBER_DURATION,
            MAX(1u, S_SpellLevel(owner, thinker->class_id)));
        if (!M_IsDead(owner)) S_SpellPublishEffect(owner, thinker->class_id);
        if (status) unit_removestatus(owner, status, STATUS_REMOVE_EXPIRE);
        if (base == MAKEFOURCC('A','N','c','r')) {
            G_AddUnitAnimationProperties(owner, "alternate", false);
            if (!M_IsDead(owner)) unit_setmove(owner, &chemical_rage_leave_move);
        }
        /* #2193. Count the return hold from the free EFFECT, including its fractional frame. */
        thinker->freetime = S_CastTime() + (uint32_t)(MAX(0.0f, dur) * 1000.0f + 0.5f);
        if (G_Time() < thinker->freetime) return;
    }
    if (owner && base == MAKEFOURCC('A','E','m','e')) G_AddUnitAnimationProperties(owner, "alternate", false);
    if (owner && G_TransformUnitType(owner, thinker->resources) && base == MAKEFOURCC('A','E','m','e') &&
        thinker->velocity > 0.0f)
        G_ApplyTemporaryMaxHealthBonus(owner, -thinker->velocity);
    G_InvalidateUnitCommands(owner);
    G_FreeEdict(thinker);
}

/* Is the Alchemist in the rage of `code`, or on his way back from it? Fix (#3315): the buff ends a Dur (0.35 s) before
 * he has his own form again, and ours took the next rage in between; 1.29.2 refuses it (own-buff-recast.j). */
static bool chemical_rage_running(edict_t *unit, uint32_t code) {
    if (unit_findstatus(unit, MAKEFOURCC('B','N','c','r'))) return true;
    if (!unit || unit->class_id != S_SpellUnitId(code, MAX(1u, S_SpellLevel(unit, code)))) return false;
    FILTER_EDICTS(ent, ent->inuse && ent->think == morph_end && ent->freetime && ent->class_id == code &&
                  S_SpellChannelOwner(ent) == unit) return true;
    return false;
}

/* Black Arrow is a per-hit attack modifier. Never consult a mutable
 * autocast toggle at impact: the shot's ability and rank are selected and
 * paid for at its weapon damage point, then carried on the missile. */
static bool black_arrow_ability(uint32_t code) {
    abilityitem_t const item = S_AbilityItem(code);
    return item.ability && item.ability->proc == CAbilityBlackArrow;
}

static bool black_arrow_mark_ability(uint32_t code) {
    abilityitem_t const item = S_AbilityItem(code);
    return item.ability && (item.ability->proc == CAbilityBlackArrow ||
                            item.ability->proc == CAbilityBlackArrowPassive);
}

bool S_BlackArrowIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability) {
    return attacker && target && attacker->unit_state && black_arrow_ability(ability) &&
        G_UnitAbilityLevel(attacker, ability) && S_AttackCanTarget(attacker, target) &&
        S_SpellIsEnemy(attacker, target) && S_SpellAllowsTarget(ability, attacker, target) &&
        S_AttackArmOneShot(attacker, target, ability);
}

bool S_BlackArrowPrepareAttack(edict_t *attacker, edict_t *target,
                               uint32_t *ability, uint32_t *rank) {
    heroabilitystatus_t *manual = NULL;
    uint32_t code = 0, level = 0;
    if (ability) *ability = 0;
    if (rank) *rank = 0;
    if (!attacker || !target || !attacker->unit_state || !ability || !rank) return false;
    FOR_LOOP(i, MAX_UNIT_STATUSES) {
        heroabilitystatus_t *status = attacker->unit_state->statuses + i;
        uint32_t const source = status->source_ability ? status->source_ability : status->code;
        if (!status->level || !(status->buff_flags & WC3_STATUS_BUFF_ONE_SHOT_ATTACK) ||
            (status->timestamp && status->timestamp <= G_Time()) ||
            !black_arrow_ability(source)) continue;
        manual = status;
        code = source;
        level = status->rank ? status->rank : status->level;
        break;
    }
    if (!code && attacker->unit_state->autocast &&
        black_arrow_ability(attacker->unit_state->autocast) &&
        G_UnitAutocastIsOn(attacker, attacker->unit_state->autocast)) {
        code = attacker->unit_state->autocast;
        level = G_UnitAbilityLevel(attacker, code);
    }
    /* An armed manual attack is one attempt even if the target has become
     * ineligible, mana is empty or the weapon swing was evaded. */
    if (manual) unit_removestatus(attacker, manual, STATUS_REMOVE_SCRIPT);
    if (!code || !level || !G_UnitAbilityLevel(attacker, code) ||
        S_UnitIsSilenced(attacker) ||
        !S_AttackCanTarget(attacker, target) || !S_SpellIsEnemy(attacker, target) ||
        !S_SpellAllowsAreaTarget(code, attacker, target) ||
        !S_SpellSpendMana(attacker, code, level)) return false;
    *ability = code;
    *rank = level;
    return true;
}

float S_BlackArrowDamageForShot(uint32_t ability, uint32_t level, float damage) {
    return ability && level && black_arrow_ability(ability) ? damage + S_SpellData(ability, level, 1) : damage;
}

/* Black Arrow raises a Dark Minion only from a corpse-producing unit. The
 * shared UnitData deathType bit 0 marks raisable remains; units with no corpse,
 * structures, Heroes, illusions and already-unraisable victims are excluded.
 * A legal hit still inflicts its ordinary damage when conversion is ineligible. */
static bool black_arrow_corpse_eligible(edict_t const *victim) {
    UnitData_t const *data;
    if (!victim || !victim->inuse || !(victim->svflags & SVF_MONSTER) ||
        G_UnitIsHero(victim) || G_UnitIsStructure(victim) || victim->summon_ability ||
        (victim->aiflags & (AI_CORPSE_UNRAISABLE | AI_SCRIPT_EXPLODED | AI_ILLUSION)))
        return false;
    data = victim->data.UnitData ? victim->data.UnitData : G_UnitData(victim->class_id);
    return data && (data->deathType & 1u) != 0;
}

/* This is called after the authoritative attack shields, Spirit Link and
 * immunities accept positive damage, but before the damage can kill its unit.
 * The status uses existing serialized source/alias/rank/timestamp fields, so
 * save/load preserves the mark without adding a new entity/save contract. */
void S_BlackArrowMarkHit(edict_t *attacker, edict_t *victim,
                         uint32_t ability, uint32_t level) {
    cstring_t buff;
    float duration;
    heroabilitystatus_t *mark;
    if (!attacker || !attacker->inuse || !victim || M_IsDead(victim) ||
        !ability || !level || !black_arrow_mark_ability(ability) ||
        !black_arrow_corpse_eligible(victim)) return;
    buff = S_SpellBuffId(ability, level);
    /* RoC/custom aliases can omit a BuffID. Use the stock Black Arrow marker
     * identity rather than making such projectiles lose conversion entirely. */
    if (!buff || strlen(buff) < 4) buff = "BNba";
    duration = S_SpellDuration(ability, level, false);
    /* Some old ability tables omit Dur for an attack modifier. The documented
     * original Black Arrow mark lasts two seconds. */
    if (duration <= 0.0f) duration = 2.0f;
    mark = unit_applystatus(victim, &(status_application_t){
        .buff = buff, .level = level, .duration = duration,
        .source_ability = ability, .rank = level, .source = attacker,
        .buff_flags = WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_UNDISPELLABLE
    });
    if (mark) {
        mark->source_ability = ability;
        mark->rank = level;
        mark->source = attacker;
        mark->source_spawn_time = attacker->spawn_time;
    }
}

/* A_STATUS_DEATH runs during the ordinary unit_die lifecycle, including when
 * an unrelated attacker delivers the finishing blow during the mark's life.
 * Consume first so nested death events can never create a second skeleton. */
static bool black_arrow_summon_on_death(edict_t *victim, heroabilitystatus_t *mark) {
    edict_t *source;
    uint32_t ability, rank, unit_id;
    float duration;
    if (!victim || !mark || !mark->level ||
        (mark->timestamp && mark->timestamp <= G_Time())) return false;
    ability = mark->source_ability;
    rank = mark->rank ? mark->rank : mark->level;
    source = S_SpellStatusSource(mark);
    /* If multiple custom Black Arrow buffs coexist, the most recent landed
     * mark is authoritative; earlier marks cannot produce another summon. */
    FOR_LOOP(i, victim->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *other = victim->unit_state->statuses + i;
        if (other != mark && other->level && other->instance_id > mark->instance_id &&
            (!other->timestamp || other->timestamp > G_Time()) &&
            black_arrow_mark_ability(other->source_ability)) {
            unit_removestatus_deferred(victim, mark, STATUS_REMOVE_DEATH);
            return true;
        }
    }
    unit_removestatus_deferred(victim, mark, STATUS_REMOVE_DEATH);
    if (!source || !black_arrow_mark_ability(ability) || !black_arrow_corpse_eligible(victim)) return true;
    unit_id = S_SpellUnitId(ability, rank);
    duration = S_SpellData(ability, rank, 3);
    /* Some creep/custom aliases omit their UnitID/lifetime and inherit the
     * base Black Arrow row. Keep the concrete alias for summon ownership. */
    if (!unit_id && G_AbilityCode(ability) != ability) {
        uint32_t const base = G_AbilityCode(ability);
        unit_id = S_SpellUnitId(base, rank);
        if (duration <= 0.0f) duration = S_SpellData(base, rank, 3);
    }
    if (unit_id && S_SummonAbilityAt(source, ability, unit_id, &victim->s.origin2,
                                     duration > 0.0f ? duration : 0.0f)) {
        /* Successful conversion consumes raisable remains. The unit's normal
         * Death animation still plays; its corpse is removed afterward. */
        victim->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
    }
    return true;
}

/* Resolve an ANbs passive Black Arrow proc from either a direct ANbs ability or
 * an Orb of Darkness (AIdf / AIsb alias whose UnitID1 points to ANbs). */
static uint32_t black_arrow_orb_proc(edict_t *attacker, edict_t *target, uint32_t code) {
    abilityitem_t const item = S_AbilityItem(code);
    if (item.ability && item.ability->proc == CAbilityBlackArrowPassive) return code;
    if (G_AbilityCode(code) == MAKEFOURCC('A','I','s','b')) {
        uint32_t const proc_id = G_AbilityLevel(code, 1)->unitID;
        abilityitem_t const proc = proc_id ? S_AbilityItem(proc_id) : MAKE(abilityitem_t, 0);
        if (proc.ability && proc.ability->proc == CAbilityBlackArrowPassive) {
            float const chance = G_UnitIsHero(target) ? S_SpellData(code, 1, 3)
                               : target->owner        ? S_SpellData(code, 1, 4)
                                                      : S_SpellData(code, 1, 2);
            if ((float)(G_Rand() % 100) < chance) return proc_id;
        }
    }
    return 0;
}

void S_BlackArrowOrbOnHit(edict_t *attacker, edict_t *target) {
    uint32_t proc_code = 0, level = 1;
    abilityAliasRef_t ref;
    if (!attacker || !target || !S_SpellIsEnemy(attacker, target) || (attacker->aiflags & AI_ILLUSION)) return;
    ref = S_ResolveAbilityAlias(attacker, MAKEFOURCC('A','N','b','s'));
    if (ref.alias && ref.level) { proc_code = ref.alias; level = ref.level; }
    if (!proc_code) {
        ref = S_ResolveAbilityAlias(attacker, MAKEFOURCC('A','I','s','b'));
        if (ref.alias && ref.level) proc_code = black_arrow_orb_proc(attacker, target, ref.alias);
    }
    if (!proc_code && G_InventoryCanUseItems(attacker)) {
        FOR_LOOP(slot, G_EffectSlots(attacker)) {
            edict_t *item = G_InventoryItem(attacker, slot);
            cstring_t abilities = item ? G_ItemAbilityList(item) : NULL;
            if (!abilities) continue;
            PARSE_LIST(abilities, name, parse_segment) {
                uint32_t const code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
                if (code && (proc_code = black_arrow_orb_proc(attacker, target, code))) break;
            }
            if (proc_code) break;
        }
    }
    if (proc_code && S_SpellAllowsAreaTarget(proc_code, attacker, target))
        S_BlackArrowMarkHit(attacker, target, proc_code, level);
}

static void death_coil_projectile_hit(edict_t *missile);
static umove_t death_coil_projectile_move = { "stand", NULL, death_coil_projectile_hit, CAbilityDeathCoil };

static bool death_coil_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    (void)spell;
    if (!S_SpellIsAliveTarget(st.entity) || st.entity == caster) return false;
    if (G_UnitIsUndead(st.entity) && S_SpellIsFriend(caster, st.entity))
        return st.entity->health.value < st.entity->health.max_value;
    /* targs' "invu" admits an invulnerable undead ally; 1.29.2 refused the enemy coil on an invulnerable unit
     * (spell-immunity.md), which was taken before issue #725. */
    /* Fix (#2931): a living unit the player is only passive to, or Neutral Passive's, is hurt, an undead one healed
     * (alliance-spells.j); ours refused the living. */
    return !G_UnitIsUndead(st.entity) && !S_SharesSpells(caster, st.entity) && !S_UnitInvulnerable(st.entity);
}

static float death_coil_missile_speed(uint32_t code) {
    cstring_t value = S_SpellString(code, "Missilespeed", 0);
    float speed;

    if (!value && G_AbilityCode(code) != code) value = S_SpellString(G_AbilityCode(code), "Missilespeed", 0);
    speed = value ? atof(value) : 0.0f;
    return speed > 0.0f ? speed : 1000.0f;
}

static void death_coil_projectile_hit(edict_t *missile) {
    edict_t *target = S_SpellProjectileTarget(missile), *caster = S_SpellProjectileOwner(missile);
    float const amount = MAX(0.0f, S_SpellData(missile->class_id, missile->resources, 1));
    bool applied = false;

    if (caster && caster->inuse && S_SpellIsAliveTarget(target) &&
        !S_TryBlockSpellShield(caster, missile->class_id, target)) {
        if (G_UnitIsUndead(target) && S_SpellIsFriend(caster, target)) {
            /* An undead unit of a player who is only passive gets the zero before its life (#3103, buff-events.j). */
            if (S_SpellTouch(target, caster)) S_SpellHealFrom(caster, target, amount), applied = true;
        } else if (!G_UnitIsUndead(target) && !S_SharesSpells(caster, target) && !S_UnitSpellImmune(target) &&
                   !S_UnitInvulnerable(target)) {
            applied = S_SpellTouch(target, caster) && S_SpellDamage(target, caster, amount * 0.5f);
        }
        if (applied) G_SpawnAbilityEffectTarget(missile->class_id, WC3_EFFECT_SPECIAL, 0, target, NULL, true);
    }
    G_FreeEdict(missile);
}

static void death_coil_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *missile = S_SpawnUnitTargetSpellMissile(caster, spell->code, st.entity,
                                                     death_coil_missile_speed(spell->code),
                                                     &death_coil_projectile_move);

    if (missile) missile->resources = level; /* the hit reads its amount; edict_t.damage cut the fraction off (#3182) */
}

static edict_t *reincarnation_spawn_tombstone(vec2_t const *point) {
    edict_t *tombstone;
    uint32_t model;

    if (!point) return NULL;
    model = G_RegisterModel("Doodads\\Northrend\\Props\\NorthrendTombstone\\NorthrendTombStone0.mdx");
    if (!model) return NULL;
    tombstone = G_Spawn();
    if (!tombstone) return NULL;
    tombstone->s.model = model;
    tombstone->s.flags |= EF_NOT_SELECTABLE;
    tombstone->s.origin2 = *point;
    tombstone->s.origin.x = point->x;
    tombstone->s.origin.y = point->y;
    tombstone->s.origin.z = CM_GetHeightAtPoint(point->x, point->y);
    tombstone->movetype = MOVETYPE_NONE;
    gi.LinkEntity(tombstone);
    return tombstone;
}

static umove_t reincarnation_return_effect_move = { "death", NULL, G_FreeEdict };

void S_SpawnReincarnationReturnEffect(edict_t *hero, uint32_t ability_id,
                                      wc3EffectType_t effect_type) {
    edict_t *effect;
    cstring_t art;

    if (!hero) return;
    art = G_AbilityEffectArt(ability_id, effect_type, 0);
    if (!art || !*art)
        art = "Abilities\\Spells\\Orc\\Reincarnation\\ReincarnationTarget.mdx";
    effect = G_SpawnModelEffect(art, NULL, hero, "origin", false);
    if (!effect) return;
    /* The authored Birth/Stand sequences are only a thin marker beam; the
     * bright gold return flare is the model's Death sequence. */
    unit_setmove(effect, &reincarnation_return_effect_move);
    if (!effect->animation) G_FreeEdict(effect);
}

void reincarnation_think(edict_t *thinker) {
    edict_t *owner = S_SpellChannelOwner(thinker);
    if (!owner) {
        if (thinker->goalentity && thinker->goalentity->inuse) G_FreeEdict(thinker->goalentity);
        G_FreeEdict(thinker);
        return;
    }
    if (G_Time() < thinker->spawn_time) return;
    if (thinker->goalentity && thinker->goalentity->inuse) G_FreeEdict(thinker->goalentity);
    thinker->goalentity = NULL;
    if (M_IsDead(owner)) {
        abilityitem_t const item = S_AbilityItem(thinker->class_id);
        float const mana = owner->mana.value;
        bool revived;
        if (G_UnitIsHero(owner)) {
            revived = G_ReviveHero(owner, thinker->s.origin2.x, thinker->s.origin2.y);
        } else {
            /* A neutral creep is not a hero. Revive the existing corpse so
             * handles and the original unit's orders/ownership remain stable. */
            G_ReviveCorpse(owner, 1.0f);
            owner->s.origin2 = thinker->s.origin2;
            owner->s.origin.x = thinker->s.origin2.x;
            owner->s.origin.y = thinker->s.origin2.y;
            owner->s.origin.z = CM_GetHeightAtPoint(owner->s.origin.x, owner->s.origin.y);
            owner->s.renderfx |= RF_NO_SHADOW; /* 1.29.2's reincarnated creep stays without its shadow; a Hero has it */
            gi.LinkEntity(owner);
            revived = !M_IsDead(owner);
        }
        /* An Ankh (AIrc) restores its own DataB life and DataC mana, -1 keeping the mana the unit died with.
         * Hero Reincarnation (AOre/ACrn/ANrn) restores full HP and full mana in Retail 1.29.2. */
        if (revived && item.ability && item.ability->proc == CAbilityItemReincarnation) {
            float const life = S_SpellData(item.code, 1, 2), restored = S_SpellData(item.code, 1, 3);
            G_SetHealth(owner, MAX(1.0f, MIN(owner->health.max_value, life)));
            owner->mana.value = MAX(0.0f, MIN(owner->mana.max_value, restored < 0.0f ? mana : restored));
        } else if (revived && G_UnitIsHero(owner)) {
            G_SetHealth(owner, owner->health.max_value);
            owner->mana.value = owner->mana.max_value;
        }
        if (revived) S_SpawnReincarnationReturnEffect(owner, thinker->class_id, WC3_EFFECT_EFFECT);
    }
    G_FreeEdict(thinker);
}

/* A carried Item Reincarnation (AIrc, the Ankh) whose item cooldown is ready, first in slot order. */
static edict_t *reincarnation_item(edict_t const *unit, uint32_t *code) {
    FOR_LOOP(slot, FIRST_BAG) {
        edict_t *item = G_InventoryItem(unit, slot);
        cstring_t list = G_ItemAbilityList(item);
        if (!list) continue;
        PARSE_LIST(list, ability, parse_segment) {
            abilityitem_t const entry = S_AbilityItem(FS_SLKKey(ability));
            if (!entry.ability || entry.ability->proc != CAbilityItemReincarnation ||
                !S_SpellCooldownReady((edict_t *)unit, G_ItemCooldownCode(item, entry.code))) continue;
            *code = entry.code;
            return item;
        }
    }
    return NULL;
}

/* The reincarnation a dying unit has ready: its own Reincarnation first, a carried Ankh only when that is absent or
 * cooling down. Returns its rawcode, 0 for none, with its level and the Ankh (NULL for the unit's own). Reads only,
 * so the death path can ask before it publishes the death and act after. */
static uint32_t reincarnation_pick(edict_t const *unit, uint32_t *level, edict_t **item) {
    static uint32_t const codes[] = { MAKEFOURCC('A','O','r','e'), MAKEFOURCC('A','C','r','n'), MAKEFOURCC('A','N','r','n') };
    uint32_t code = 0;
    *level = 0, *item = NULL;
    if (!unit || (unit->aiflags & AI_ILLUSION)) return 0;
    FOR_LOOP(i, sizeof(codes) / sizeof(*codes)) if ((*level = G_UnitAbilityLevel(unit, codes[i]))) { code = codes[i]; break; }
    if (*level && S_SpellCooldownReady((edict_t *)unit, code)) return code;
    *level = 1;
    return (*item = reincarnation_item(unit, &code)) ? code : 0;
}

bool S_UnitWillReincarnate(edict_t const *unit) {
    uint32_t level;
    edict_t *item;
    return reincarnation_pick(unit, &level, &item) != 0;
}

/* The Ankh's charge is used at death, so a perishable one leaves the inventory before the unit comes back. Returns
 * whether the unit will come back; the death path asks before it publishes the death, since a unit that reincarnates
 * does not die for triggers. With the edict table full there is no timer to bring it back (issue #493: this wrote
 * through G_Spawn's NULL), so the death is an ordinary one and Reincarnation or the Ankh stays unused. */
bool S_ReincarnationOnDeath(edict_t *unit) {
    uint32_t level;
    edict_t *thinker, *item;
    uint32_t const code = reincarnation_pick(unit, &level, &item);
    if (!code) return false;
    if (!(thinker = G_Spawn())) {
        fprintf(stderr, "WC3 Reincarnation: no edict for %.4s on %u; dies\n", (cstring_t)&code, unit->s.number);
        return false;
    }
    thinker->owner = unit; thinker->class_id = code; thinker->s.origin2 = unit->s.origin2;
    thinker->goalentity = reincarnation_spawn_tombstone(&unit->s.origin2);
    G_AddChannel(thinker);
    G_GetChannel(thinker)->owner_spawn_time = unit->spawn_time;
    thinker->spawn_time = G_Time() + (uint32_t)(S_SpellData(code, level, 1) * 1000.0f);
    thinker->think = reincarnation_think;
    if (!item) {
        S_SpellStartCooldown(unit, code, level);
        return true;
    }
    G_StartItemCooldown(unit, item, code, level);
    G_ConsumeItemCharge(item);
    return true;
}

/* Mass Teleport keeps its channel-owned area effects on the thinker so cancel,
 * target death, save/load continuation and successful completion all use the
 * same cleanup path. */
static void mass_teleport_cleanup(edict_t *thinker) {
    edict_t *target;
    bool newer_pause_owner = false;

    if (!thinker) return;
    target = S_SpellChannelTarget(thinker);
    /* A_CANCEL can clean this thinker before its next scheduled tick. When a
     * new Mass Teleport is cast on the same destination, the retired thinker's
     * later cleanup must not release the new channel's pause. Check the live
     * channel identity without invoking S_SpellChannelActive() (which can
     * itself cancel channels while iterating thinkers). */
    if (target && thinker->wait < 0.5f) {
        FILTER_EDICTS(other, other != thinker && other->think == mass_teleport_think && other->goalentity == target) {
            channel_t const *other_cast = G_GetChannel(other);
            edict_t *owner;
            channel_t const *owner_cast;
            if (!other_cast || other_cast->target_spawn_time != target->spawn_time) continue;
            owner = S_SpellChannelOwner(other);
            owner_cast = G_GetChannel(owner);
            if (owner && owner_cast && owner_cast->code == other->class_id &&
                owner_cast->serial == other_cast->serial && !M_IsDead(owner)) {
                newer_pause_owner = true;
                break;
            }
        }
        if (!newer_pause_owner) G_SetUnitFlag(target, UNIT_FLAG_PAUSED, false);
    }
    /* Release Scroll of Town Portal channel invulnerability owned by this cast. */
    if (thinker->owner && thinker->owner->inuse && thinker->owner->unit_state &&
        G_AbilityCode(thinker->class_id) == MAKEFOURCC('A','I','t','p')) {
        FOR_LOOP(i, MAX_UNIT_STATUSES) {
            heroabilitystatus_t *st = thinker->owner->unit_state->statuses + i;
            if (st->level && st->code == MAKEFOURCC('B','v','u','l') && st->source_ability == thinker->class_id)
                unit_expirestatus(thinker->owner, st);
        }
    }
    /* Owned effects are keyed to the thinker and may be retired repeatedly. */
    G_DestroyOwnedEffects(thinker);
}

static void mass_teleport_move_unit(edict_t *unit, uint32_t code, vec2_t const *requested) {
    vec2_t position;

    if (!unit || !requested) return;
    /* SetUnitPosition keeps the requested point as a fallback when no spiral
     * candidate is open.  Mass Teleport uses the same relocation contract. */
    (void)G_FindUnitUnstuckPosition(unit, requested, &position);
    S_SpellRelocateUnit(unit, code, &position);
}

#define MASS_TELEPORT_SNAP_RADIUS 1000.0f // world units; retail 1.29.2 point-to-target snap radius for AHmt/AImt/AItp

/* Shared destination validation for AHmt, AImt, and AItp (direct clicks, point snapping, and
 * channel ticks). Previously A_VALIDATE used S_SpellAllowsAreaTarget while mass_teleport_think
 * used S_SpellAllowsTarget, and AItp hardcoded UnitData.buffType == "townhall" only on literal
 * AItp instead of UNIT_TYPE_TOWNHALL + targs on any AItp alias (#2779). */
static bool mass_teleport_destination_valid(uint32_t code, edict_t *caster, edict_t *target) {
    uint32_t const base = G_AbilityCode(code);
    if (!caster || !target || target == caster || !S_SpellIsAliveTarget(target)) return false;
    if (!S_SpellAllowsTarget(code, caster, target)) return false;
    if (base == MAKEFOURCC('A','I','t','p'))
        return S_UnitIsTownHall(target) && !G_GetConstruction(target) && S_SharesSpells(caster, target);
    /* Retail 1.29.2: Mass Teleport / Staff of Teleportation never accepts flying destinations. */
    if (G_UnitTargetType(target) == TARG_AIR) return false;
    /* Nor a creep, a critter, a shop or a gold mine, though the list names `neutral`: alone, a neutral Footman is refused
     * at a click, at a point and by order (mass-teleport-aims.j). #1710 read the opposite from a scene with an own unit
     * near the creep, which was the destination. Ours sent the army to a creep or a mine near the click. */
    if (target->s.player >= PLAYER_NEUTRAL_AGGRESSIVE) return false;
#if BZ_COMPAT_WORKAROUNDS
    /* RoC AHmt has no player/ally relationship tokens in targs, so retain
     * its retail friendly-destination rule explicitly. */
    if (base == MAKEFOURCC('A','H','m','t')) {
        abilityLevel_t const *row = G_AbilityLevel(code, S_SpellLevel(caster, code));
        if (row && row->targs &&
            !(S_SpellTargetMask(row->targs) & (BZ_TARG_BIT(TARG_PLAYERUNITS) | BZ_TARG_BIT(TARG_ALLIES))) &&
            !S_SpellIsFriend(caster, target)) return false;
    }
#endif
    return true;
}

/* Snap a ground or minimap click to the nearest visible legal destination within 1000 units. */
static edict_t *mass_teleport_snap_point(uint32_t code, edict_t *caster, vec2_t const *point) {
    edict_t *best = NULL;
    float best_dist = MASS_TELEPORT_SNAP_RADIUS;
    if (!caster || !point) return NULL;
    FILTER_EDICTS(cand, cand != caster && mass_teleport_destination_valid(code, caster, cand) &&
                  S_SpellCasterSees(caster, cand)) {
        float const dist = Vector2_distance(&cand->s.origin2, point);
        if (dist > MASS_TELEPORT_SNAP_RADIUS) continue;
        if (!best || dist < best_dist || (dist == best_dist && cand->s.number < best->s.number)) {
            best = cand;
            best_dist = dist;
        }
    }
    return best;
}

/* Resolve either a clicked unit or a ground/minimap point to its authoritative destination unit. */
static edict_t *mass_teleport_resolve_destination(uint32_t code, edict_t *caster, spellTarget_t const *st) {
    if (!caster || !st) return NULL;
    if (st->type == SPELL_TARGET_POINT) return mass_teleport_snap_point(code, caster, &st->point);
    if (st->type != SPELL_TARGET_UNIT || !st->entity) return NULL;
    /* Retail 1.29.2: AHmt/AImt ordered onto the caster snaps to the nearest other valid unit within 1000. */
    if (st->entity == caster && G_AbilityCode(code) != MAKEFOURCC('A','I','t','p'))
        return mass_teleport_snap_point(code, caster, &caster->s.origin2);
    return mass_teleport_destination_valid(code, caster, st->entity) ? st->entity : NULL;
}

void mass_teleport_think(edict_t *thinker) {
    edict_t *caster = thinker ? thinker->owner : NULL;
    edict_t *target = S_SpellChannelTarget(thinker);
    channel_t const *tc;
    uint32_t now = G_Time(), level, limit, count = 1;
    float area;
    bool cluster;
    vec2_t src, dst;

    if (!thinker) return;
    if (!S_SpellChannelActive(thinker)) {
        mass_teleport_cleanup(thinker);
        S_SpellEndChannel(thinker);
        return;
    }
    if (!mass_teleport_destination_valid(thinker->class_id, caster, target)) {
        mass_teleport_cleanup(thinker);
        S_SpellEndChannel(thinker);
        return;
    }
    if (thinker->freetime && now < thinker->freetime) return;

    level = thinker->variation ? thinker->variation : 1;
    area = S_SpellNumber(thinker->class_id, ABILITY_NUMBER_AREA, level);
    limit = (uint32_t)S_SpellData(thinker->class_id, level, 1);
    /* Retail AItp puts Use Teleport Clustering in DataB (slot 2); AHmt puts it in DataC (slot 3). */
    cluster = G_AbilityCode(thinker->class_id) == MAKEFOURCC('A','I','t','p')
        ? S_SpellData(thinker->class_id, level, 2) != 0.0f
        : S_SpellData(thinker->class_id, level, 3) != 0.0f;
    src = caster->s.origin2;
    dst = target->s.origin2;

    /* The caster relocates first, matching SetUnitPosition-based Mass
     * Teleport behavior; payload units then find collision-safe positions
     * around that authoritative destination. */
    mass_teleport_move_unit(caster, thinker->class_id, &dst);

    /* The gameplay description owns nearby units of the caster's player. Do
     * not drag allied-player armies or structures merely because the target
     * relation for the destination is friendly. */
    FILTER_EDICTS(unit, count < limit && unit != caster && S_SpellIsAliveTarget(unit) &&
                  unit->s.player == caster->s.player && !G_UnitIsStructure(unit) &&
                  unit->targtype != TARG_WARD && !S_UnitIsCycloned(unit) &&
                  G_UnitIsWorldActive(unit) &&
                  Vector2_distance(&unit->s.origin2, &src) <= area) {
        vec2_t offset = Vector2_sub(&unit->s.origin2, &src);
        vec2_t requested = cluster ? dst : Vector2_add(&dst, &offset);
        mass_teleport_move_unit(unit, thinker->class_id, &requested);
        count++;
    }
    /* Retail 1.29.2: AItp and perishable AImt consume their item charge at completion, not channel start. */
    tc = G_GetChannel(thinker);
    if (tc && tc->source_item && tc->source_item->inuse &&
        tc->source_item->spawn_time == tc->source_item_spawn_time) {
        item_t const *rec = G_ItemState(tc->source_item);
        if (rec && rec->carrier == caster && !rec->in_world)
            G_CompleteItemUse(caster, tc->source_item);
    }
    mass_teleport_cleanup(thinker);
    S_SpellEndChannel(thinker);
}

/* Name=Mass Teleport
 * Ubertip="Teleports the caster and nearby friendly units to a target location."
 */
BZ_ABILITY_PROC(CAbilityMassTeleport) {
    abilityitem_t const *spell = call ? call->item : NULL;

    if (msg == A_VALIDATE)
        return spell && ent && call && call->target &&
               mass_teleport_resolve_destination(spell->code, ent, call->target) != NULL;
    if (msg == A_CANCEL) {
        uint32_t code = spell ? spell->code : 0;
        FILTER_EDICTS(thinker, thinker->inuse && S_SpellChannelOwner(thinker) == ent &&
                      thinker->class_id == code && thinker->think == mass_teleport_think)
            mass_teleport_cleanup(thinker);
        return true;
    }
    if (msg == A_EXECUTE) {
        spellTarget_t st = call && call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
        edict_t *target = spell ? mass_teleport_resolve_destination(spell->code, ent, &st) : NULL, *thinker;
        uint32_t level;
        float delay;

        if (!spell || !target) {
            if (ent) S_SpellCancelChannel(ent);
            return false;
        }
        level = S_SpellLevel(ent, spell->code);
        bool const is_tp = G_AbilityCode(spell->code) == MAKEFOURCC('A','I','t','p');
        /* Retail AItp channels for Cast1 (5s) and grants invulnerability during the channel;
         * AHmt Mass Teleport channels for DataB (3s) without invulnerability. */
        delay = MAX(0.0f, is_tp ? G_AbilityLevel(spell->code, level)->cast : S_SpellData(spell->code, level, 2));
        thinker = S_SpellChannelTargetThinker(ent, spell->code, target);
        thinker->variation = level;
        /* Retail 1.29.2: AItp does not pause its destination Town Hall; AHmt/AImt holds its destination. */
        thinker->wait = is_tp || G_UnitHasFlag(target, UNIT_FLAG_PAUSED) ? 1.0f : 0.0f;
        thinker->freetime = G_Time() + (uint32_t)(delay * 1000.0f);
        thinker->think = mass_teleport_think;
        if (call && call->source_item) {
            channel_t *tc = G_GetChannel(thinker);
            tc->source_item = call->source_item;
            tc->source_item_spawn_time = call->source_item_spawn_time;
        }
        if (is_tp && delay > 0.0f) {
            unit_applystatus(ent, &(status_application_t){
                .buff = "Bvul", .level = 1, .duration = delay + 0.5f,
                .source_ability = spell->code, .state_mask = WC3_STATUS_STATE_INVULNERABLE
            });
        }

        G_SpawnOwnedAbilityEffectAtPoint(thinker, spell->code, WC3_EFFECT_AREA_EFFECT, 0, &ent->s.origin2);
        G_SpawnOwnedAbilityEffectAtPoint(thinker, spell->code, WC3_EFFECT_AREA_EFFECT, 0, &target->s.origin2);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, ent, NULL, true);
        if (!is_tp) G_SetUnitFlag(target, UNIT_FLAG_PAUSED, true);
        mass_teleport_think(thinker);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

static bool dark_summoning_unit_valid(uint32_t code, edict_t *caster, edict_t *unit, vec2_t const *center, float radius) {
    return unit != caster && S_SpellIsAliveTarget(unit) && unit->s.player == caster->s.player &&
           !G_UnitIsStructure(unit) && S_SpellAllowsAreaTarget(code, caster, unit) &&
           Vector2_distance(center, &unit->s.origin2) <= radius;
}

/* Diamond of Summoning selects a point, then pulls up to the authored number
 * of the caster's nearby living units to the caster. Each relocation uses the
 * shared unstuck placement path, so a group receives distinct landing cells. */
BZ_ABILITY_PROC(CAbilityDarkSummoning) {
    abilityitem_t const *spell = call ? call->item : NULL;
    spellTarget_t target;
    if (msg != A_VALIDATE && msg != A_EXECUTE) return CAbilitySimpleSpell(ent, msg, call);
    target = call && call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (!spell || !ent || target.type != SPELL_TARGET_POINT || ent->s.player >= MAX_PLAYERS) return false;
    uint32_t const code = spell->code, level = S_SpellLevel(ent, code);
    float const radius = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    uint32_t const limit = (uint32_t)MAX(0, (int)S_SpellData(code, level, 1));
    if (!(radius >= 0.0f) || !limit) return false;
    if (msg == A_VALIDATE) {
        /* Retail 1.29.2 refuses Dark Summoning on an empty area without starting cooldown. */
        FILTER_EDICTS(unit, dark_summoning_unit_valid(code, ent, unit, &target.point, radius)) return true;
        return false;
    }
    if (msg == A_EXECUTE) {
        uint32_t moved = 0;
        vec2_t const destination = ent->s.origin2;
        FILTER_EDICTS(unit, moved < limit && dark_summoning_unit_valid(code, ent, unit, &target.point, radius)) {
            float const placement_radius = MAX(128.0f,
                (unit->collision * 2.0f + 24.0f) * limit / (2.0f * (float)M_PI));
            float const angle = 2.0f * (float)M_PI * moved / limit;
            vec2_t requested = { destination.x + cosf(angle) * placement_radius,
                                 destination.y + sinf(angle) * placement_radius };
            vec2_t position = requested;
            (void)G_FindUnitUnstuckPosition(unit, &requested, &position);
            S_SpellRelocateUnit(unit, code, &position);
            moved++;
        }
        return moved > 0;
    }
    return false;
}
/* Name=Bladestorm
 * Ubertip="Causes a Blademaster to spin violently, damaging nearby enemy units."
 */
BZ_SIMPLE_SPELL_PROC(AbilityWhirlwind) { whirlwind_execute(caster, st, spell); }
/* Name=Tornado
 * Ubertip="Creates a tornado that damages and disables enemy units."
 */
/* Name=Banish
 * Ubertip="Turns a target unit ethereal, making it unable to attack or be attacked by physical attacks."
 */
BZ_SIMPLE_SPELL_PROC(AbilityBanish) { target_status_execute(caster, st, spell); }
/* Name=Phoenix
 * Ubertip="Summons a Phoenix to fight for the caster."
 */
BZ_SIMPLE_SPELL_PROC(AbilitySummonPhoenix) { S_SummonPhoenix(caster, spell->code); }
/* Carrion Beetles consume one targeted corpse, spawn authored DataC beetles,
 * and cap living beetles per Crypt Lord using DataE. DataA is beetles per cast;
 * Dur=0 makes each beetle permanent until killed. */
static uint32_t carrion_scarab_count(edict_t *caster, uint32_t code) {
    uint32_t count = 0;
    if (!caster) return 0;
    FILTER_EDICTS(beetle, beetle->inuse && !M_IsDead(beetle) && beetle->owner == caster &&
                  beetle->summon_ability && G_AbilityCode(beetle->summon_ability) == G_AbilityCode(code))
        count++;
    return count;
}

static bool carrion_scarab_corpse_valid(edict_t *caster, edict_t *corpse, abilityitem_t const *spell) {
    if (!caster || !corpse || !spell || !G_UnitIsRaisableCorpse(corpse) ||
        G_UnitIsHero(corpse) || G_UnitIsStructure(corpse) ||
        !S_SpellAllowsTarget(spell->code, caster, corpse)) return false;
    return carrion_scarab_count(caster, spell->code) <
        (uint32_t)MAX(0.0f, S_SpellData(spell->code, S_SpellLevel(caster, spell->code), 5));
}

static bool carrion_scarab_validate(edict_t *caster, spellTarget_t target, abilityitem_t const *spell) {
    return target.type == SPELL_TARGET_UNIT &&
        carrion_scarab_corpse_valid(caster, target.entity, spell);
}

static void carrion_scarab_execute(edict_t *caster, spellTarget_t target, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t beetle_id = S_SpellDataId(spell->code, level, 3); /* DataC */
    uint32_t limit = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 5)); /* DataE */
    uint32_t remaining = limit > carrion_scarab_count(caster, spell->code) ?
        limit - carrion_scarab_count(caster, spell->code) : 0;
    uint32_t count = (uint32_t)MAX(1.0f, S_SpellData(spell->code, level, 1)); /* DataA */
    edict_t *corpse = target.entity;
    vec2_t position;
    uint32_t spawned = 0;

    if (!carrion_scarab_corpse_valid(caster, corpse, spell) || !beetle_id || !remaining) return;
    position = corpse->s.origin2;
    count = MIN(count, remaining);
    FOR_LOOP(i, count) {
        edict_t *beetle = S_SummonAbilityAt(caster, spell->code, beetle_id, &position,
                                             S_SpellDuration(spell->code, level, false));
        if (beetle) {
            spawned++;
        }
    }
    if (spawned) G_FreeEdict(corpse);
}

static bool carrion_scarab_autocast_acquire(edict_t *caster, uint32_t code) {
    abilityitem_t spell = S_AbilityItem(code);
    edict_t *nearest = NULL;
    float best = FLT_MAX;
    float range;

    if (!caster || !spell.ability || carrion_scarab_count(caster, code) >=
        (uint32_t)MAX(0.0f, S_SpellData(code, S_SpellLevel(caster, code), 5))) return false;
    range = S_SpellRange(code, S_SpellLevel(caster, code));
    FILTER_EDICTS(corpse, G_UnitIsRaisableCorpse(corpse) && !G_UnitIsHero(corpse) &&
                  !G_UnitIsStructure(corpse) && S_SpellAllowsTarget(code, caster, corpse)) {
        float distance = Vector2_distance(&corpse->s.origin2, &caster->s.origin2);
        if (distance <= range && distance < best) {
            nearest = corpse;
            best = distance;
        }
    }
    return nearest && S_CastUnitTargetSpell(caster, code, nearest);
}

BZ_ABILITY_PROC(CAbilityCarrionScarabs) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : MAKEFOURCC('A','U','c','b');
    switch (msg) {
    case A_VALIDATE: return carrion_scarab_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: carrion_scarab_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return carrion_scarab_autocast_acquire(ent, code);
    default: return CAbilityModalSpell(ent, msg, call);
    }
}
/* Name=Black Arrow
 * Ubertip="Adds bonus damage to attacks and summons a skeleton when an attacked unit dies."
 * Untip="Right-click to activate auto-casting."
 * Unubertip="Right-click to deactivate auto-casting."
 */
BZ_ABILITY_PROC(CAbilityBlackArrow) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    bool const active = ent && ent->unit_state && ent->unit_state->autocast == code;
    switch (msg) {
    case A_TOGGLE_ON: return active;
    case A_AUTOCAST_ON: return active;
    case A_AUTOCAST_SET: return true;
    case A_ORDER: return S_SpellToggleOrder(ent, call, true);
    case A_ISSUED_TARGET_ORDER: return S_SpellArrowOrder(ent, call, S_BlackArrowIssueOrder);
    case A_STATUS_DEATH:
        return black_arrow_summon_on_death(ent, call ? call->status.slot : NULL);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

BZ_ABILITY_PROC(CAbilityBlackArrowPassive) {
    if (msg == A_STATUS_DEATH)
        return black_arrow_summon_on_death(ent, call ? call->status.slot : NULL);
    return CAbilityPassive(ent, msg, call);
}

static bool silence_spell_eligible(edict_t const *unit, uint32_t code) {
    uint32_t const rank = G_UnitAbilityLevel(unit, code);
    ability_t const *spell = rank ? S_SpellAbilityForCode(code) : NULL;
    if (!spell) return false;
    if (spell->proc == CAbilityChannel)
        return !((uint32_t)S_SpellData(code, rank, 3) & CHANNEL_UNIVERSAL);
    switch (G_AbilityCode(code)) {
    case MAKEFOURCC('A', 'd', 'e', 'f'): /* Defend */
    case MAKEFOURCC('A', 'b', 's', 'k'): /* Berserk */
    case MAKEFOURCC('A', 's', 't', 'n'): /* Stone Form */
        return false;
    default:
        return true;
    }
}

/* Heroes qualify even before learning a spell. Other units qualify by their current abilities (#1852). */
static bool silence_has_eligible_spell(edict_t const *unit) {
    if (G_UnitIsHero(unit)) return true;
    if (unit->data.UnitAbilities && unit->data.UnitAbilities->abilList) {
        PARSE_LIST(unit->data.UnitAbilities->abilList, token, parse_segment) {
            if (strlen(token) == 4 && silence_spell_eligible(unit, FS_SLKKey(token))) return true;
        }
    }
    FOR_LOOP(i, unit->unit_state ? ARRAY_COUNT(unit->unit_state->overrides.added) : 0)
        if (silence_spell_eligible(unit, unit->unit_state->overrides.added[i])) return true;
    return false;
}

/* Name=Silence
 * Ubertip="Stops enemy units in an area from casting spells."
 */
BZ_SIMPLE_SPELL_PROC(AbilitySilence) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    cstring_t buff = spell_buff(spell, level);

    /* The ability's EffectArt is a one-shot ground burst; the buff's TargetArt
     * is persistent overhead art and belongs to the timed BNsi status. */
    G_SpawnAbilityEffectAtPoint(spell->code, WC3_EFFECT_EFFECT, 0, &st.point, true);
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && !S_SharesSpells(caster, target) &&
                  S_SpellAllowsAreaTarget(spell->code, caster, target) &&
                  Vector2_distance(&target->s.origin2, &st.point) <= area && silence_has_eligible_spell(target)) {
        heroabilitystatus_t *status = buff ? S_SpellApplyTimedStatusFromAbility(
            target, spell->code, level, buff, S_SpellResistantDuration(spell->code, level, target)) : NULL;
        if (status) {
            status->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
            unit_status_enabletargetart(target, status, "overhead");
        }
    }
}
/* Corpse ultimates prefer higher-level units before lower-level ones. Equal-level
 * ties retain the stable entity-enumeration order until a stricter retail tie-break
 * is established. */
static bool corpse_preferred(edict_t const *candidate, edict_t const *current, edict_t const *caster, bool nearest_tie) {
    int32_t candidate_level, current_level;

    if (!current) return true;
    candidate_level = G_CorpseUnitLevel(candidate); current_level = G_CorpseUnitLevel(current);
    if (candidate_level != current_level) return candidate_level > current_level;
    return nearest_tie && caster &&
        Vector2_distance(&candidate->s.origin2, &caster->s.origin2) <
        Vector2_distance(&current->s.origin2, &caster->s.origin2);
}

/* Name=Animate Dead
 * Ubertip="Raises a number of corpses to serve the caster for a limited time."
 */
static bool animate_dead_target(edict_t *caster, edict_t *unit, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    return G_UnitIsRaisableCorpse(unit) && !G_UnitIsHero(unit) && !G_UnitIsStructure(unit) &&
        Vector2_distance(&unit->s.origin2, &caster->s.origin2) <= area;
}

static bool animate_dead_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    (void)st;
    FILTER_EDICTS(unit, animate_dead_target(caster, unit, spell)) return true;
    return false;
}

static void animate_dead_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code), count = 0;
    uint32_t limit = (uint32_t)S_SpellData(spell->code, level, 1);
    bool raised_invulnerable = S_SpellData(spell->code, level, 2) != 0.0f;
    float duration = S_SpellDuration(spell->code, level, false);
    (void)st;

    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    while (count < limit) {
        edict_t *selected = NULL;
        FILTER_EDICTS(unit, animate_dead_target(caster, unit, spell))
            if (corpse_preferred(unit, selected, caster, false)) selected = unit;
        if (!selected) break;

        /* Animated Dead reuses the corpse handle but does not reactivate food.
         * The shared temporary-revival primitive retires decay/order ownership
         * and consumes the original corpse so the timed summon cannot be raised
         * again when it later dies or expires. */
        G_ReviveCorpseAsSummon(selected, 1.0f);
        /* Hre2 / ABILITY_BLF_RAISED_UNITS_ARE_INVULNERABLE is authored
         * per Resurrection-family ability. Grant it when requested without
         * forcibly clearing other invulnerability sources when it is false. */
        if (raised_invulnerable) G_SetUnitFlag(selected, UNIT_FLAG_INVULNERABLE, true);
        selected->s.player = caster->s.player; selected->owner = caster;
        selected->summon_ability = spell->code;
        /* #1786: the reused corpse also needs the spell's visible buff until death. */
        cstring_t buff = S_SpellBuffToken(S_SpellBuffId(spell->code, level), 0);
        if (S_SpellApplyTimedLife(selected, level, duration) && buff)
            unit_addstatus(selected, buff, level);
        selected->vertex_color = MAKE(color32_t, 255, 0, 0, 255);
        G_SetUnitFlag(selected, UNIT_FLAG_VERTEX_COLOR_SET, true);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, selected, NULL, true);
        G_PublishSummonEvents(caster, selected); /* 1.29.2 fires SUMMON for each raised unit at EFFECT (#1379) */
        count++;
    }
}
BZ_VALIDATED_SPELL_PROC(AbilityAnimateDead, animate_dead_validate, animate_dead_execute)
/* Death Coil names the wrong side or kind of a click's target, or a full friendly undead (#1259), to its player, the
 * call's entity, which the shared validated-spell macro's validator cannot reach (#1211, spell-target-refusals.md). */
BZ_ABILITY_PROC(CAbilityDeathCoil) {
    if (msg != A_VALIDATE && msg != A_EXECUTE) return CAbilitySimpleSpell(ent, msg, call);
    spellTarget_t const st = call && call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (msg == A_EXECUTE) return death_coil_execute(ent, st, call ? call->item : NULL), true;
    if (death_coil_validate(ent, st, call ? call->item : NULL)) return true;
    if (call && S_SpellIsAliveTarget(st.entity) && st.entity != ent && S_SpellIsFriend(ent, st.entity) != G_UnitIsUndead(st.entity))
        G_ShowCommandErrorKey(call->entity, "Deathcoiltarget", NULL);
    else if (call && S_SpellIsAliveTarget(st.entity) && st.entity != ent && G_UnitIsUndead(st.entity) && S_SpellIsFriend(ent, st.entity))
        G_ShowCommandErrorKey(call->entity, "UnitHPmaxed", NULL);
    return false;
}
/* Name=Death Pact
 * Ubertip="Sacrifices a friendly undead unit to restore the Death Knight's life and mana."
 */
static bool death_pact_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float mana_value = S_SpellData(spell->code, level, 1);
    float life_value = S_SpellData(spell->code, level, 2);
    bool mana_as_value = S_SpellData(spell->code, level, 3) != 0.0f;
    bool leave_target_alive = S_SpellData(spell->code, level, 5) != 0.0f;
    bool full_mana = caster->mana.value >= caster->mana.max_value;
    bool full_health = caster->health.value >= caster->health.max_value;

    if (!S_SpellIsAliveTarget(st.entity) || st.entity == caster || !G_UnitIsUndead(st.entity) ||
        !S_SpellIsFriend(caster, st.entity) || G_UnitIsHero(st.entity)) return false;

    /* Warcraft's DataC value-mode has a deliberately odd target requirement:
     * a nonzero mana conversion may only target an Undead unit that currently
     * has mana. Preserve it so custom Death Pact-derived abilities match the
     * authored field contract rather than treating DataC as presentation-only. */
    if (mana_as_value && mana_value != 0.0f && st.entity->mana.value <= 0.0f) return false;

    /* Mirror the stock activation/resource gate. DataC/DataD change how the
     * conversion executes below, but the authored DataA/DataB fields still
     * decide which caster resources make the cast useful. */
    if (leave_target_alive) {
        if (mana_value != 0.0f && full_mana) {
            if (life_value != 0.0f) return !full_health;
            return false;
        }
        return mana_value != 0.0f || life_value != 0.0f;
    }
    if (life_value != 0.0f) {
        if (mana_value != 0.0f) return !(full_mana && full_health);
        return !full_health;
    }
    return mana_value != 0.0f && !full_mana;
}

static void death_pact_lose_life(edict_t *unit, float amount) {
    if (!unit || amount <= 0.0f || M_IsDead(unit)) return;
    G_SetHealth(unit, MAX(0.0f, unit->health.value - amount));
    /* Warsmash's negative-heal/value path goes through setLife(), which kills
     * a unit that reaches zero without attributing ordinary combat damage. */
    if (M_IsDead(unit) && !(unit->svflags & SVF_DEADMONSTER)) {
        if (unit->die) unit->die(unit, NULL);
        else unit_die(unit, NULL);
    }
}

static void death_pact_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float target_life = st.entity->health.value;
    float mana_value = S_SpellData(spell->code, level, 1);
    float life_value = S_SpellData(spell->code, level, 2);
    bool mana_as_value = S_SpellData(spell->code, level, 3) != 0.0f;
    bool life_as_value = S_SpellData(spell->code, level, 4) != 0.0f;
    bool leave_target_alive = S_SpellData(spell->code, level, 5) != 0.0f;
    float target_life_loss = 0.0f;

    if (life_value != 0.0f) {
        if (life_as_value) {
            target_life_loss += life_value;
            death_pact_lose_life(caster, life_value);
        } else {
            S_SpellHeal(caster, life_value * target_life);
        }
    }
    if (mana_value != 0.0f) {
        if (mana_as_value) {
            target_life_loss += mana_value;
            caster->mana.value = MAX(0.0f, caster->mana.value - mana_value);
        } else {
            caster->mana.value = MIN(caster->mana.max_value, caster->mana.value + mana_value * target_life);
        }
    }
    /* AUdp's CasterArt is the receive-health presentation. Play it after the
     * Death Knight's life/mana restoration, as Dark Ritual does for its caster. */
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);

    /* A non-leave-target-alive Death Pact is a sacrifice even when a fixed
     * DataC/DataD drain happens to reduce the victim to zero first. Mark the
     * corpse policy before applying that life loss so the death callback
     * cannot briefly create a raisable/decaying corpse. */
    if (!leave_target_alive) {
        st.entity->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
    }
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, st.entity, NULL, true);
    death_pact_lose_life(st.entity, target_life_loss);
    if (leave_target_alive || (st.entity->svflags & SVF_DEADMONSTER)) return;

    /* Death Pact is a sacrifice, not damage. It therefore bypasses damage
     * immunity/invulnerability and consumes the victim without leaving a corpse
     * for Resurrection, Animate Dead, Raise Dead, Cannibalize, etc. */
    if (st.entity->die) st.entity->die(st.entity, caster);
    else unit_die(st.entity, caster);
}
BZ_ABILITY_PROC(CAbilityDeathPact) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (msg == A_COMMAND) {
        edict_t *clent = call && call->entity ? call->entity : NULL;
        edict_t *caster = clent && clent->client ? G_GetMainSelectedUnit(clent->client) : ent;
        if (caster && caster->health.value >= caster->health.max_value) {
            G_ShowCommandErrorKey(clent, "HPmaxed", NULL);
            return true;
        }
    }
    switch (msg) {
    case A_VALIDATE: return death_pact_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: death_pact_execute(ent, target, call ? call->item : NULL); return true;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
/* Name=Metamorphosis
 * Ubertip="Transforms the Demon Hunter into a powerful demon."
 */
#define ID_BEAR_FORM_ABILITY MAKEFOURCC('A','b','r','f')
#define ID_BEAR_FORM_NIGHT_ELF MAKEFOURCC('e','d','o','c')
#define ID_BEAR_FORM_BEAR MAKEFOURCC('e','d','c','m')
#define ID_DESTROYER_FORM MAKEFOURCC('A','a','v','e')
static void bear_form_morph_end(edict_t *unit) { unit_stand(unit); }
static umove_t bear_form_morph = { "morph", NULL, bear_form_morph_end, CAbilityMetamorphosis };
static umove_t bear_form_morph_alternate = { "morph alternate", NULL, bear_form_morph_end, CAbilityMetamorphosis };

static bool metamorphosis_ability(uint32_t code) {
    return G_AbilityCode(code) == MAKEFOURCC('A','E','m','e');
}

/* Destroyer Form is an irreversible, purchased upgrade of the existing unit.
 * The spell's DataA and UnitID describe the source/destination: unlike
 * Metamorphosis it must never enqueue a morph_end reversion thinker. */
static bool destroyer_form_cost(edict_t *caster, uint32_t code, uint32_t *target,
                                int32_t *gold, int32_t *lumber, int32_t *food) {
    AbilityData_t const *ability;
    UnitBalance_t const *source, *destination;
    gameClient_t *owner;
    uint32_t form;
    if (!caster || !caster->unit_state ||
        !(ability = G_AbilityData(code)) || !ability->id ||
        caster->class_id != ability->level[0].data[0].id ||
        !(form = ability->level[0].unitID) ||
        !(source = caster->data.UnitBalance) ||
        !(destination = G_UnitBalance(form)) ||
        !(owner = G_GetPlayerClientByNumber(caster->s.player)) ||
        owner->ps.number != caster->s.player ||
        !G_UnitAbilityResearchAvailable(caster, code)) return false;
    *target = form;
    *gold = MAX(0, destination->goldCost - source->goldCost);
    *lumber = MAX(0, destination->lumberCost - source->lumberCost);
    *food = MAX(0, destination->foodUsed - source->foodUsed);
    return owner->ps.stats[PLAYERSTATE_RESOURCE_GOLD] >= (uint32_t)*gold &&
           owner->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] >= (uint32_t)*lumber &&
           G_PlayerHasFoodFor(owner, *food);
}

/* The stock Obsidian Statue Morph sequence spawns Crumble2 and hands the
 * statue geoset over to the Destroyer at 24.3s/24.333s of its 23.333-25.333s
 * sequence. Keep the model grounded through that handoff, then rise. This is a
 * normalized sequence time so custom model frame rates remain supported. */
#define DESTROYER_MORPH_GROUND_PROGRESS 0.4835f // of the Morph clip; where the Destroyer leaves its base

static void destroyer_morph_end(edict_t *unit) { unit_stand(unit); }

static umove_t destroyer_form_morph = { "morph", NULL, destroyer_morph_end, CAbilityMetamorphosis };

/* The Statue and Destroyer resolve to one model. Its Morph clip has no tag, so the type's `alternate` is lifted to
 * select it and is back at once for whatever clip comes next, the clip staying. Fix (#3323): the tag came back and the
 * height rose with the clip's frames, from its handoff on, so a move at the end of the form's hold (1.1 s) took a
 * statue on its base along the ground for good. 1.29.2's Destroyer rose on over about 1 s, the row's Altitude Adjustment
 * Duration (DataC), as it flew off (input-destroyer-rise.j). The clip starts at the order; its first frame came a tick
 * late, after which the move cut it ahead of its handoff. */
static void destroyer_form_play_morph(edict_t *unit, uint32_t code) {
    float const height = unit->data.UnitData ? G_UnitFlyHeight(unit->data.UnitData) : 0.0f;
    animation_t const *morph;
    G_AddUnitAnimationProperties(unit, "alternate", false);
    unit_setmove(unit, &destroyer_form_morph);
    morph = unit->animation;
    G_AddUnitAnimationProperties(unit, "alternate", true);
    if (!morph) {
        unit->unitinfo.FlyHeight = height;
        unit_stand(unit);
        return;
    }
    unit->animation = morph;
    unit->s.frame = morph->interval[0];
    S_BeginRise(unit, height, (uint32_t)((morph->interval[1] - morph->interval[0]) * DESTROYER_MORPH_GROUND_PROGRESS),
                S_SpellData(code, 1, 3));
}

static bool destroyer_form_execute(edict_t *caster, uint32_t code) {
    uint32_t target;
    int32_t gold, lumber, food;
    gameClient_t *owner;
    if (!destroyer_form_cost(caster, code, &target, &gold, &lumber, &food)) return false;
    owner = G_GetPlayerClientByNumber(caster->s.player);
    if (!G_TransformUnitType(caster, target)) return false;
    owner->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= (uint32_t)gold;
    owner->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= (uint32_t)lumber;
    caster->mana.value = 0.0f;
    destroyer_form_play_morph(caster, code);
    G_RefreshResourceBar(G_GetPlayerEntityByNumber(caster->s.player));
    return true;
}

/* Resolve normal (DataA1) and bear (UnitID1) forms from Abrf or a custom w3a copy (#2824). */
static void bear_form_types(edict_t const *unit, uint32_t code, uint32_t *normal_out, uint32_t *bear_out) {
    uint32_t const level = MAX(1u, S_SpellLevel(unit, code));
    uint32_t normal = S_SpellDataId(code, level, 1);
    uint32_t bear = S_SpellUnitId(code, level);
    if (code == ID_BEAR_FORM_ABILITY) {
        if (!normal) normal = ID_BEAR_FORM_NIGHT_ELF;
        if (!bear) bear = ID_BEAR_FORM_BEAR;
    }
    if (normal_out) *normal_out = normal;
    if (bear_out) *bear_out = bear;
}

/* The Druid of the Claw takes its other form at the end of the morph and stands in it. */
static void bear_form_turn(edict_t *unit, uint32_t code) {
    uint32_t normal = 0, bear = 0;
    bear_form_types(unit, code, &normal, &bear);
    if (!normal || !bear) return;
    if (G_TransformUnitType(unit, unit->class_id != bear ? bear : normal))
        unit_stand(unit);
}

static void metamorphosis_take(edict_t *caster, abilityitem_t const *spell, bool held);

static void AbilityMetamorphosis_Execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t const base = G_AbilityCode(spell->code);
    (void)st;
    if (base == ID_DESTROYER_FORM) {
        destroyer_form_execute(caster, spell->code);
        return;
    }
    if (base == ID_BEAR_FORM_ABILITY) {
        /* Both forms share one model with Morph (into the bear) and Morph Alternate (out of it). The Druid keeps its
         * type through the morph's hold (Dur 1.45 s, #1670); A_MORPH_END turns it, or now for a row without a Dur. */
        uint32_t bear = 0;
        bear_form_types(caster, spell->code, NULL, &bear);
        bool const entering = caster->class_id != bear;
        if (!S_SpellMorphMs(caster, spell->code)) bear_form_turn(caster, spell->code);
        unit_setmove(caster, entering ? &bear_form_morph : &bear_form_morph_alternate);
        return;
    }
    /* A Hero keeps its type through the morph's hold; A_MORPH_END takes the form, or now for a row without a Dur. */
    if (!S_SpellMorphMs(caster, spell->code)) metamorphosis_take(caster, spell, false);
}

/* #2193. ENDCAST sees the alternate form but no buff. Its trigger may also remove or kill the Hero. */
void S_ApplyChemicalRageBuff(edict_t *caster, uint32_t code, uint32_t rank) {
    if (!caster->inuse || G_IsDeferredFree(caster) || M_IsDead(caster) || caster->class_id != S_SpellUnitId(code, rank))
        return;
    cstring_t buff = S_SpellBuffId(code, rank);
    if (!buff || strlen(buff) < 4) buff = "BNcr";
    (void)S_SpellApplyTimedStatus(caster, buff, rank, S_SpellDuration(code, rank, true));
    G_InvalidateUnitCommands(caster); /* the button goes dark (#3315) */
}

/* The Hero takes its form at the end of the morph's hold (#1830): type, buff, bonus life and the way-back thinker. */
static void metamorphosis_take(edict_t *caster, abilityitem_t const *spell, bool held) {
    uint32_t level = S_SpellLevel(caster, spell->code), form = S_SpellUnitId(spell->code, level), original = caster->class_id;
    float duration = S_SpellDuration(spell->code, level, true);
    float const bonus_health = metamorphosis_ability(spell->code) ? S_SpellData(spell->code, level, 5) : 0.0f;
    if (!form || duration <= 0.0f) return;
    /* The thinker turns the form back, so it is taken before the morph: with the edict table full (issue #493) the
     * caster used to morph and then crash writing through G_Spawn's NULL; now it does not morph at all. */
    edict_t *thinker = G_Spawn();
    if (!thinker) {
        fprintf(stderr, "WC3 Metamorphosis: no edict for %.4s on %u\n", (cstring_t)&spell->code, caster->s.number);
        return;
    }
    if (!G_TransformUnitType(caster, form)) { G_FreeEdict(thinker); return; }
    if (metamorphosis_ability(spell->code)) {
        cstring_t buff = S_SpellBuffId(spell->code, level);
        if (!buff || strlen(buff) < 4) buff = "BEme";
        if (!S_SpellApplyTimedStatus(caster, buff, level, duration)) {
            /* A timer status is part of the visible morph lifecycle. Avoid
             * transforming or spending mana when its status slot is full. */
            G_TransformUnitType(caster, original);
            G_FreeEdict(thinker);
            return;
        }
        /* Fix (#3321): the Hero brings the skills it learned (G_HeroMorphTake). The stock demon forms were given Mana
         * Burn, Immolation and Evasion besides, learned or not, and the Demon Hunter kept them after the form. */
        S_AuraProviderOwnershipChanged(caster);
        /* Edmm reuses the Demon Hunter model; its alternate geosets and
         * attack/walk sequences are selected by the Required Animation Name. */
        G_AddUnitAnimationProperties(caster, "alternate", true);
    }
    if (G_AbilityCode(spell->code) == MAKEFOURCC('A','N','c','r')) {
        /* The three authored Nalm/Nal2/Nal3 forms already encode the
         * movement and weapon-rate bonuses.  Do not multiply them again by
         * DataE/DataF.  Alternate model sequences belong to this form. */
        if (!held) S_ApplyChemicalRageBuff(caster, spell->code, level);
        G_AddUnitAnimationProperties(caster, "alternate", false);
        unit_setmove(caster, &chemical_rage_enter_move);
    }
    if (bonus_health > 0.0f) G_ApplyTemporaryMaxHealthBonus(caster, bonus_health);
    /* The actual rawcode: the way back fires its EFFECT for it, as GetSpellAbilityId reads it (#1830). */
    thinker->owner = caster; thinker->resources = original; thinker->class_id = spell->code;
    if (bonus_health > 0.0f) thinker->velocity = bonus_health;
    G_AddChannel(thinker);
    G_GetChannel(thinker)->owner_spawn_time = caster->spawn_time;
    /* #2193. HeroDur starts at the end of the hold, before the next timer can poll the form. */
    thinker->spawn_time = S_CastTime() + (uint32_t)(duration * 1000.0f);
    thinker->think = morph_end;
}

BZ_ABILITY_PROC(CAbilityMetamorphosis) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    uint32_t const base = code ? G_AbilityCode(code) : 0;
    if (msg == A_VALIDATE && base == ID_DESTROYER_FORM) {
        uint32_t target;
        int32_t gold, lumber, food;
        return CAbilitySimpleSpell(ent, msg, call) &&
            destroyer_form_cost(ent, code, &target, &gold, &lumber, &food);
    }
    /* Fix (#3313): one click turns every selected Druid of the subgroup, by the order that leaves its form. The shared
     * cast's click turned the lead alone, and from the bear it issued `bearform`. Fix (#3323): Destroyer Form's click
     * too: 1.29.2 turned both of two selected statues (input-destroyer-rise.j). */
    if (msg == A_COMMAND && (base == ID_BEAR_FORM_ABILITY || base == ID_DESTROYER_FORM))
        return ent && call->entity && call->entity->client && S_FormCommand(call->entity, ent, code);
    /* A bear has its tag from birth (#3221): the model has no clip for the `alternateex` its type asks for. */
    if ((msg == A_TOGGLE_ON || msg == A_UNIT_INIT) && base == ID_BEAR_FORM_ABILITY) {
        uint32_t bear = 0;
        bear_form_types(ent, code, NULL, &bear);
        bool const turned = ent && bear && ent->class_id == bear;
        if (turned && msg == A_UNIT_INIT) G_AddUnitAnimationProperties(ent, "alternate", true);
        return turned;
    }
    if (msg == A_SPELL_RUNNING) return base == MAKEFOURCC('A','N','c','r') && chemical_rage_running(ent, code);
    if (msg == A_VALIDATE && base == MAKEFOURCC('A','N','c','r'))
        return !chemical_rage_running(ent, code) && CAbilitySimpleSpell(ent, msg, call);
    if (msg == A_VALIDATE && code && metamorphosis_ability(code)) {
        uint32_t level = S_SpellLevel(ent, code);
        cstring_t buff = S_SpellBuffId(code, level);
        wc3_status_apply_check_t check;
        if (!buff || strlen(buff) < 4) buff = "BEme";
        check = unit_status_checkapplication(ent, &(status_application_t){ .buff = buff, .level = level });
        return CAbilitySimpleSpell(ent, msg, call) &&
               (check == WC3_STATUS_APPLY_REUSE || check == WC3_STATUS_APPLY_FREE_SLOT);
    }
    if (msg == A_MORPH_END && base == ID_BEAR_FORM_ABILITY)
        return bear_form_turn(ent, code), true;
    if (msg == A_MORPH_END && code && base != ID_DESTROYER_FORM)
        return metamorphosis_take(ent, call->item, true), true;
    if (msg == A_EXECUTE) {
        if (!call || !call->item) return false;
        AbilityMetamorphosis_Execute(ent, call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE), call->item);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
/* Name=Sleep
 * Ubertip="Puts a target enemy unit to sleep."
 */
static void sleep_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    float const duration = S_SpellResistantDuration(spell->code, level, st.entity);
    float const grace = MIN(duration, S_SpellData(spell->code, level, 1));
    target_status_execute(caster, st, spell);
    if (st.entity && unit_hasstatusstate(st.entity, WC3_STATUS_STATE_SLEEPING)) S_AttackDropTarget(st.entity);
    /* Retail Sleep (AUsl) grants an initial DataA (2s) invulnerability grace period so the victim is not immediately
     * woken by in-flight attacks. Fix (#2156): the grace is the BuffID's second buff, BUsp ("SleepPause"), as 1.29.2
     * showed it for DataA (sleep-spell.j); the engine named it BUst, which no BuffID gives, so scripts read no BUsp. */
    if (st.entity && !M_IsDead(st.entity) && grace > 0.0f) {
        cstring_t const token = S_SpellBuffToken(S_SpellBuffId(spell->code, level), 1);
        char buff[5] = { 0 };
        heroabilitystatus_t *status;
        if (!token) {
            fprintf(stderr, "Sleep '%.4s': no second BuffID for its %.2f s grace; none applied\n", (cstring_t)&spell->code, grace);
            return;
        }
        memcpy(buff, token, 4);
        if ((status = S_SpellApplyTimedStatus(st.entity, buff, level, grace)))
            status->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
    }
}

/* Keep the guard asleep through the damage callback. Only BUsl expiry resumes the return. */
BZ_ABILITY_PROC(CAbilitySleep) {
    if (msg == A_EXECUTE) {
        if (!call || !call->target || !call->item) return false;
        sleep_execute(ent, *call->target, call->item);
        return true;
    }
    if (msg == A_STATUS_REMOVE && call->status.reason == STATUS_REMOVE_EXPIRE &&
        call->status.slot->code == MAKEFOURCC('B','U','s','l')) {
        G_BotWakeGuard(ent);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Neutral direct-damage bolt; unlike Fire Bolt it has no authored stun. Fix (#3165): the damage is DataC ("Nfd3", 500).
 * Ours dealt DataA, the graphic's delay of 0.25 s, which is no damage at all, and drew no bolt. 1.29.2's keeps its full
 * brightness for DataB ("Nfd2", 1 s; input-lightning-spells.j). Its list names no side, and 1.29.2 takes a unit of one's
 * own and the caster itself (order-names.j, #3261); ours refused both. */
BZ_ABILITY_PROC(CAbilityFingerOfDeath) {
    if (msg == A_VALIDATE)
        return call && call->target && call->target->entity && S_SpellIsAliveTarget(call->target->entity);
    if (msg == A_EXECUTE && call && call->item && call->target && call->target->entity) {
        uint32_t level = S_SpellLevel(ent, call->item->code);
        G_SpawnAbilityLightning(&(abilityLightningParams_t){
            .ability_id = call->item->code, .source = ent, .target = call->target->entity,
            .duration_ms = G_LightningMs(S_SpellData(call->item->code, level, 2)),
        });
        S_SpellDamage(call->target->entity, ent, S_SpellData(call->item->code, level, 3));
        G_SpawnAbilityEffectTarget(call->item->code, WC3_EFFECT_TARGET, 0, call->target->entity, NULL, true);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Name=Inferno
 * Ubertip="Calls down an infernal that damages nearby enemy units."
 */
BZ_SIMPLE_SPELL_PROC(AbilityDreadLordInferno) {
    S_InfernoLand(caster, spell->code, S_SpellLevel(caster, spell->code), &st.point);
}
/* Name=Forked Lightning
 * Ubertip="Strikes multiple enemy units with lightning."
 */
#define MAX_FORKED_LIGHTNING_TARGETS 256 // units; bounds temporary closest-target sorting storage for one cast
BZ_SIMPLE_SPELL_PROC(AbilityForkedLightning) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    uint32_t const max_hits = MIN(MAX_FORKED_LIGHTNING_TARGETS,
        (uint32_t)MAX(1.0f, S_SpellData(spell->code, level, 2)));
    float const range = S_SpellRange(spell->code, level);
    float const authored_dist = S_SpellData(spell->code, level, 3);
    float const cone_length = authored_dist > range ? authored_dist : range;
    float const start_radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    float const authored_end = S_SpellData(spell->code, level, 4);
    float const end_radius = authored_end > 0.0f ? authored_end : start_radius;
    if (!caster || !st.entity || cone_length <= 0.0f) return;
    vec2_t const aim = Vector2_sub(&st.entity->s.origin2, &caster->s.origin2);
    float const aim_length = Vector2_len(&aim);
    if (aim_length <= 0.0f) return;
    vec2_t const direction = Vector2_scale(&aim, 1.0f / aim_length);
    edict_t *targets[MAX_FORKED_LIGHTNING_TARGETS];
    float distances[MAX_FORKED_LIGHTNING_TARGETS];
    uint32_t count = 0;

    /* Retail Forked Lightning always strikes the primary selected target, then
     * fills remaining forks from the closest eligible units in the cone. */
    if (S_SpellIsAliveTarget(st.entity) && !S_SharesSpells(caster, st.entity) &&
        S_SpellAllowsTarget(spell->code, caster, st.entity)) {
        targets[count] = st.entity;
        distances[count] = 0.0f;
        count++;
    }

    FILTER_EDICTS(target, target != st.entity && S_SpellAreaReaches(target) &&
                  S_SpellIsEnemy(caster, target) &&
                  S_SpellAllowsTarget(spell->code, caster, target)) {
        vec2_t const offset = Vector2_sub(&target->s.origin2, &caster->s.origin2);
        float const along = Vector2_dot(&offset, &direction);
        float const across = fabsf(offset.x * direction.y - offset.y * direction.x);
        float const distance = Vector2_len(&offset);
        float const cone_w = start_radius + (end_radius - start_radius) *
            MIN(1.0f, MAX(0.0f, along / cone_length));
        if (target == caster || along < 0.0f || distance > cone_length ||
            along > cone_length || across > cone_w) continue;

        /* Keep the closest eligible units in the cone after the primary target. */
        uint32_t insert = count;
        while (insert > 1 && distances[insert - 1] > distance) {
            if (insert < max_hits && insert < MAX_FORKED_LIGHTNING_TARGETS) {
                distances[insert] = distances[insert - 1];
                targets[insert] = targets[insert - 1];
            }
            insert--;
        }
        if (insert < max_hits && insert < MAX_FORKED_LIGHTNING_TARGETS) {
            distances[insert] = distance;
            targets[insert] = target;
            if (count < max_hits && count < MAX_FORKED_LIGHTNING_TARGETS) count++;
        }
    }

    FOR_LOOP(i, count) {
        edict_t *target = targets[i];
        G_SpawnAbilityLightning(&(abilityLightningParams_t){
            .ability_id = spell->code, .index = 0,
            .source = caster, .target = target, /* 1.29.2 cuts it off at Dur (0.7 s), before it has faded (#3165) */
            .duration_ms = G_LightningMs(S_SpellDuration(spell->code, level, false)), .fade_ms = LIGHTNING_FADE_MS,
        });
        S_SpellDamage(target, caster, MAX(1.0f, S_SpellData(spell->code, level, 1)));
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, target, NULL, true);
    }
}
/* Name=Earthquake
 * Ubertip="Causes the earth to shake, damaging enemy buildings and slowing enemy units."
 */
BZ_SIMPLE_SPELL_PROC(AbilityEarthquake) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *thinker = S_SpellChannelThinker(caster, spell->code); thinker->s.origin2 = st.point;
    thinker->spawn_time = G_Time() + (uint32_t)(S_SpellDuration(spell->code, level, false) * 1000.0f);
    thinker->freetime = G_Time() + (uint32_t)(MAX(0.0f, S_SpellData(spell->code, level, 1)) * 1000.0f);
    thinker->think = earthquake_think;
    S_SpellBeginAreaPresentation(thinker, spell->code, level, &st.point);
    earthquake_think(thinker);
}
/* Name=Far Sight
 * Ubertip="Reveals a specified area of the map."
 */
BZ_SIMPLE_SPELL_PROC(AbilityFarSight) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *thinker = G_Spawn();
    /* G_Spawn is NULL with the edict table full (issue #493); this wrote through it. */
    if (!thinker) {
        fprintf(stderr, "WC3 Far Sight: no edict for %.4s; nothing is revealed\n", (cstring_t)&spell->code);
        return;
    }
    thinker->class_id = spell->code;
    thinker->s.player = caster->s.player;
    thinker->s.origin2 = st.point;
    thinker->collision = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    thinker->spawn_time = G_Time() + (uint32_t)(S_SpellDuration(spell->code, level, false) * 1000.0f);
    thinker->think = far_sight_think;
    S_SpellBeginAreaPresentation(thinker, spell->code, level, &st.point);
    far_sight_think(thinker);
}
/* Resurrection operates on nearby ordinary corpses; Heroes retain their separate altar revival lifecycle. */
static bool resurrection_target(edict_t *caster, edict_t *target, abilityitem_t const *spell) {
    float radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, S_SpellLevel(caster, spell->code));
    return G_UnitIsRaisableCorpse(target) && !G_UnitIsHero(target) &&
        !G_UnitIsStructure(target) && S_SpellAllowsSide(spell->code, caster, target) &&
        Vector2_distance(&target->s.origin2, &caster->s.origin2) <= radius;
}

/* Reject empty casts before the shared pipeline commits mana and cooldown. */
static bool resurrection_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    FILTER_EDICTS(target, resurrection_target(caster, target, spell)) return true;
    return false;
}

/* Reuse each corpse's edict and retire its death animation/timer before restoring ordinary unit activity. */
static void resurrection_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t rank = S_SpellLevel(caster, spell->code), count = 0;
    uint32_t limit = (uint32_t)S_SpellData(spell->code, rank, 1);
    bool raised_invulnerable = S_SpellData(spell->code, rank, 2) != 0.0f;
    (void)st;
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    while (count < limit) {
        edict_t *selected = NULL;
        FILTER_EDICTS(target, resurrection_target(caster, target, spell))
            if (corpse_preferred(target, selected, caster, true)) selected = target;
        if (!selected) break;
        G_ReviveCorpse(selected, 1.0f);
        if (raised_invulnerable) G_SetUnitFlag(selected, UNIT_FLAG_INVULNERABLE, true);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, selected, NULL, true);
        G_PublishSummonEvents(caster, selected); /* 1.29.2 fires SUMMON for each revived unit at EFFECT (#1379) */
        count++;
    }
}

BZ_VALIDATED_SPELL_PROC(AbilityResurrection, resurrection_validate, resurrection_execute)

/* How many corpses Resurrection or Animate Dead (`spell`) can raise for `caster` now, by the spell's own choice of
 * corpse: what the computer's and the creep's cast rule counts (s_ai_cast.c). 0 for any other spell. */
uint32_t S_CorpseSpellTargets(edict_t *caster, abilityitem_t const *spell) {
    bool (*target)(edict_t *, edict_t *, abilityitem_t const *) = spell->ability->proc == CAbilityResurrection ?
        resurrection_target : spell->ability->proc == CAbilityAnimateDead ? animate_dead_target : NULL;
    uint32_t count = 0;
    FILTER_EDICTS(unit, target && target(caster, unit, spell)) count++;
    return count;
}
/* Name=Breath of Fire
 * Ubertip="Breathes a cone of fire at enemy units, dealing <ANcf,DataA1> initial damage."
 */
BZ_SIMPLE_SPELL_PROC(AbilityBreathOfFire) {
    S_BrewmasterBreathOfFire(caster, &st.point, spell->code);
}
/* Name=Howl of Terror
 * Ubertip="Reduces the attack damage of nearby enemy units."
 */
BZ_SIMPLE_SPELL_PROC(AbilityHowlOfTerror) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    cstring_t buff = S_SpellBuffId(spell->code, level);
#if BZ_COMPAT_WORKAROUNDS
    /* TFT 1.07 omits ANht.BuffID; the stock debuff is BNht. */
    if ((!buff || strlen(buff) < 4) && G_AbilityCode(spell->code) == MAKEFOURCC('A','N','h','t'))
        buff = "BNht";
#endif
    FILTER_EDICTS(target, target != caster && S_SpellIsAliveTarget(target) && !S_SharesSpells(caster, target) &&
                  S_SpellAllowsAreaTarget(spell->code, caster, target) &&
                  Vector2_distance(&target->s.origin2, &caster->s.origin2) <= radius && S_UnitWeaponsOn(target)) {
        /* BNht owns the persistent HowlTarget model, not ANht's one-shot
         * caster burst. Let the status remove its effect on dispel, death,
         * replacement or expiry, and reuse it on refresh/recast. */
        if (buff && strlen(buff) >= 4)
            S_SpellApplyTimedTargetStatus(target, spell->code, level, buff,
                                          S_SpellResistantDuration(spell->code, level, target));
        /* Fix (#3178): it stood there; 1.29.2's goes for the caster, with its friends, and no damage event is raised
         * (buff-events.j). */
        S_SpellHoldAnswer(target, caster);
    }
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
}
/* Name=Drunken Haze
 * Ubertip="Slows enemy units and gives them a chance to miss on attacks."
 */
BZ_SIMPLE_SPELL_PROC(AbilityDrunkenHaze) {
    S_BrewmasterDrunkenHaze(caster, st.entity, spell->code);
}
/* Doom is permanent until the victim dies. A_STATUS_TICK advances an authored
 * one-second damage clock even when status->timestamp == 0; this keeps damage,
 * spell locking, targeting and art owned by the victim's serialized status.
 * DataA = damage per second, DataC = summon timed life, DataD = creep level cap. */
#define DOOM_TICK_MS 1000u

static cstring_t doom_first_buff(uint32_t code, uint32_t rank) {
    cstring_t id = S_SpellBuffId(code, rank);
    return id && strlen(id) >= 4 ? S_SpellBuffToken(id, 0) : "BNdo";
}

/* Fix (#3065): Doom asked for an enemy whatever its list says. The stock list names no side, and 1.29.2 dooms an own
 * and a Neutral Passive Footman (spell-order-targets.j). */
static bool doom_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *target = st.entity;
    UnitBalance_t const *balance;
    uint32_t rank;
    float max_creep;
    cstring_t buff;
    if (!caster || !spell || !target || target == caster ||
        !S_SpellIsAliveTarget(target) || !S_SpellAllowsTarget(spell->code, caster, target) ||
        S_UnitIsResistant(target) || G_UnitIsStructure(target) ||
        G_UnitIsMechanical(target) || target->summon_ability ||
        (target->aiflags & AI_ILLUSION)) return false;
    rank = S_SpellLevel(caster, spell->code);
    max_creep = S_SpellData(spell->code, rank, 4);
    balance = target->data.UnitBalance;
    if (target->s.player == PLAYER_NEUTRAL_AGGRESSIVE && max_creep > 0.0f &&
        (!balance || balance->level > max_creep)) return false;
    buff = doom_first_buff(spell->code, rank);
    if (buff) {
        wc3_status_apply_check_t const check = unit_status_checkapplication(target, &(status_application_t){
            .buff = buff, .level = rank
        });
        return check != WC3_STATUS_APPLY_INVALID && check != WC3_STATUS_APPLY_FULL;
    }
    return false;
}

static void doom_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t rank = S_SpellLevel(caster, spell->code);
    heroabilitystatus_t *slot;
    cstring_t buff = doom_first_buff(spell->code, rank);
    if (!doom_validate(caster, st, spell)) return;
    slot = unit_applystatus(st.entity, &(status_application_t){
        .buff = buff, .level = rank, .source_ability = spell->code,
        .source = caster, .rank = rank,
        /* data stores owner player for caster-loss fallback; spell code is
         * already in source_ability and level in rank. */
        .data = caster->s.player,
        .state_mask = WC3_STATUS_STATE_SILENCED,
        .buff_flags = WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL |
                      WC3_STATUS_BUFF_UNDISPELLABLE | WC3_STATUS_BUFF_TARGET_ART
    });
    if (!slot) return;
    /* Fix (#1816): the first tick falls as Doom lands. 1.29.2's Pit Lord dealt its first 40 at 0.77 s, then one a
     * second; one interval later, the engine was 40 short in every window. */
    slot->next_tick = G_Time();
    unit_status_invalidate_update_mask(st.entity);
    S_SpellCancelChannel(st.entity);
}

static void doom_tick(edict_t *victim, heroabilitystatus_t *slot) {
    edict_t *caster;
    uint32_t code, rank;
    float damage;
    if (!victim || !slot || !slot->level) return;
    code = slot->source_ability;
    rank = slot->rank;
    caster = S_SpellStatusSource(slot);
    damage = S_SpellData(code, rank, 1);
    while (unit_status_take_due_tick(slot, DOOM_TICK_MS, G_Time())) {
        if (damage > 0.0f) {
            /* Doom is a Level 6 Ultimate piercing Spell Immunity, and persists
             * if its original caster has died or been removed. */
            if (caster) S_SpellTickDamage(victim, caster, damage, TICK_ULTIMATE);
            else T_Damage(victim, victim, damage);
        }
        if (M_IsDead(victim) || !slot->level) break;
    }
}

static void doom_death(edict_t *victim, heroabilitystatus_t *slot) {
    edict_t *caster = S_SpellStatusSource(slot), *summon = NULL;
    uint32_t const code = slot->source_ability;
    uint32_t const rank = slot->rank;
    uint32_t const player = slot->data;
    uint32_t const summon_id = S_SpellUnitId(code, rank);
    float const duration = MAX(0.0f, S_SpellData(code, rank, 3));
    cstring_t const buffs = S_SpellBuffId(code, rank);
    cstring_t const death_buff = buffs ? S_SpellBuffToken(buffs, 1) : NULL;
    vec2_t const point = victim->s.origin2;
    /* Invalidate before invoking spawn events or any other callbacks.
     * Consumed victims leave no raisable corpse once Doom spawns its guard. */
    victim->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
    unit_removestatus_deferred(victim, slot, STATUS_REMOVE_DEATH);
    if (death_buff && strlen(death_buff) >= 4)
        G_SpawnAbilityEffectAtPoint(FS_SLKKey(death_buff), WC3_EFFECT_EFFECT, 0, &point, true);
    if (!summon_id) return;
    if (caster) summon = S_SummonAbilityAt(caster, code, summon_id, &point, duration);
    else if (player < MAX_PLAYERS) {
        /* A summoned Doom Guard retains its owner's player even when the
         * caster edict was freed and its slot reused. */
        summon = SP_SpawnAtLocation(summon_id, player, &point);
        if (summon) {
            summon->summon_ability = code;
            G_ActivateUnitFood(summon);
            if (summon->stand) summon->stand(summon);
            if (duration > 0.0f) S_SpellApplyTimedLife(summon, 1, duration);
        }
    }
}

/* Name=Doom
 * Ubertip="Curses a target enemy unit, preventing it from casting spells and damaging it over time."
 */
BZ_ABILITY_PROC(CAbilityDoom) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        doom_tick(ent, call->status.slot);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        doom_death(ent, call->status.slot);
        return true;
    }
    if (msg == A_VALIDATE || msg == A_EXECUTE) {
        spellTarget_t st = call && call->target ? *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
        if (msg == A_VALIDATE) return doom_validate(ent, st, call ? call->item : NULL);
        if (call && call->item) doom_execute(ent, st, call->item);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
BZ_SIMPLE_SPELL_PROC(AbilitySpiritOfVengeance) { S_SummonAbilityUnits(caster, spell->code, NULL); }

/* Spirit of Vengeance (Avng) raises a temporary invulnerable spirit from a
 * corpse. The Avatar of Vengeance (AEsv) summon enables this spell's autocast
 * on creation, while the same ability remains manually targetable. */
static uint32_t vengeance_spirit_count(edict_t *caster, uint32_t code) {
    uint32_t count = 0;
    if (!caster) return 0;
    FILTER_EDICTS(spirit, spirit->inuse && !M_IsDead(spirit) && spirit->owner == caster &&
                  spirit->summon_ability && G_AbilityCode(spirit->summon_ability) == G_AbilityCode(code))
        count++;
    return count;
}

static bool vengeance_corpse_valid(edict_t *caster, edict_t *corpse, abilityitem_t const *spell) {
    float range;
    uint32_t level, limit;
    if (!caster || !corpse || !spell || !G_UnitIsRaisableCorpse(corpse) ||
        G_UnitIsHero(corpse) || G_UnitIsStructure(corpse) ||
        !S_SpellAllowsCorpseTarget(spell->code, caster, corpse)) return false;
    level = S_SpellLevel(caster, spell->code);
    limit = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 5)); /* DataE */
    if (limit && vengeance_spirit_count(caster, spell->code) >= limit) return false;
    range = S_SpellRange(spell->code, level);
    return range <= 0.0f || Vector2_distance(&corpse->s.origin2, &caster->s.origin2) <= range;
}

static bool vengeance_validate(edict_t *caster, spellTarget_t target, abilityitem_t const *spell) {
    return target.type == SPELL_TARGET_UNIT &&
        vengeance_corpse_valid(caster, target.entity, spell);
}

static void vengeance_execute(edict_t *caster, spellTarget_t target, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *corpse = target.entity;
    uint32_t spirit_id = S_SpellDataId(spell->code, level, 3); /* DataC */
    edict_t *spirit;
    vec2_t position;
    if (!vengeance_corpse_valid(caster, corpse, spell) || !spirit_id) return;
    position = corpse->s.origin2;
    spirit = S_SummonAbilityAt(caster, spell->code, spirit_id, &position,
                               S_SpellDuration(spell->code, level, false));
    if (!spirit) return;
    if (S_SpellData(spell->code, level, 6) != 0.0f) /* DataF: invulnerable */
        G_SetUnitFlag(spirit, UNIT_FLAG_INVULNERABLE, true);
    /* The corpse is the source of the summon, not the summoned unit. */
    G_FreeEdict(corpse);
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, spirit, NULL, true);
}

static bool vengeance_autocast_acquire(edict_t *caster, uint32_t code) {
    abilityitem_t spell = S_AbilityItem(code);
    edict_t *nearest = NULL;
    float best = FLT_MAX;
    if (!caster || !spell.ability) return false;
    {
        uint32_t const level = S_SpellLevel(caster, code);
        uint32_t const limit = (uint32_t)MAX(0.0f, S_SpellData(code, level, 5));
        if (limit && vengeance_spirit_count(caster, code) >= limit) return false;
    }
    FILTER_EDICTS(corpse, G_UnitIsRaisableCorpse(corpse) && !G_UnitIsHero(corpse) &&
                  !G_UnitIsStructure(corpse)) {
        float distance;
        if (!S_SpellAllowsCorpseTarget(code, caster, corpse)) continue;
        distance = Vector2_distance(&corpse->s.origin2, &caster->s.origin2);
        if (distance <= S_SpellRange(code, S_SpellLevel(caster, code)) && distance < best) {
            nearest = corpse;
            best = distance;
        }
    }
    return nearest && S_CastUnitTargetSpell(caster, code, nearest);
}

BZ_ABILITY_PROC(CAbilityVengeance) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : MAKEFOURCC('A','v','n','g');
    switch (msg) {
    case A_VALIDATE: return vengeance_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: vengeance_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return vengeance_autocast_acquire(ent, code);
    default: return CAbilityModalSpell(ent, msg, call);
    }
}
static void voodoo_clear_allies(edict_t *caster) {
    if (!caster) return;
    FILTER_EDICTS(unit, unit->inuse && unit->unit_state) {
        heroabilitystatus_t *status = unit_findstatus(unit, MAKEFOURCC('B','O','v','d'));
        if (status && S_SpellStatusSource(status) == caster)
            unit_removestatus(unit, status, STATUS_REMOVE_EXPIRE);
    }
}

void voodoo_think(edict_t *ent) {
    edict_t *caster = S_SpellChannelOwner(ent);
    uint32_t const now = G_Time();
    uint32_t const level = ent->variation ? ent->variation : 1;
    abilityitem_t const item = S_AbilityItem(ent->class_id);
    cstring_t const buff = spell_buff(&item, level);
    if (!S_SpellChannelActive(ent) || now >= ent->spawn_time) {
        cstring_t const self = S_SpellBuffToken(buff, 1);
        heroabilitystatus_t *status = caster && self ? unit_findstatus(caster, FS_SLKKey(self)) : NULL;
        if (status && status->timestamp == ent->spawn_time)
            unit_removestatus(caster, status, STATUS_REMOVE_EXPIRE);
        if (now < ent->spawn_time) voodoo_clear_allies(caster);
        S_SpellEndAreaPresentation(ent);
        S_SpellEndChannel(ent);
        return;
    }
    /* The final refresh is one frame before the channel ends. */
    float const remaining = MAX(VOODOO_TAIL_MS + FRAMETIME, ent->spawn_time - now) / 1000.0f;
    if (!buff) return;
    FILTER_EDICTS(target, target->inuse && target->unit_state) {
        bool const eligible = target != caster && S_SpellIsAliveTarget(target) &&
                              S_SpellAllowsSide(ent->class_id, caster, target) && !G_UnitIsStructure(target) &&
                              Vector2_distance(&target->s.origin2, &caster->s.origin2) <= ent->collision;
        heroabilitystatus_t *existing = unit_findstatus(target, MAKEFOURCC('B','O','v','d'));
        if (eligible) {
            heroabilitystatus_t *status = S_SpellApplyTimedStatus(target, buff, level, remaining);
            if (status) {
                status->source = caster;
                status->source_spawn_time = caster->spawn_time;
                status->buff_flags |= WC3_STATUS_BUFF_UNDISPELLABLE;
                if (status->code == MAKEFOURCC('B','O','v','d'))
                    status->state_mask |= WC3_STATUS_STATE_INVULNERABLE;
            }
        } else if (existing && S_SpellStatusSource(existing) == caster) {
            unit_removestatus(target, existing, STATUS_REMOVE_EXPIRE);
        }
    }
}

BZ_SIMPLE_SPELL_PROC(AbilityVoodoo) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    float const duration = S_SpellDuration(spell->code, level, false);
    float const area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    edict_t *thinker;
    if (!spell_buff(spell, level) || duration <= 0.0f) return;
    thinker = S_SpellChannelThinker(caster, spell->code);
    if (!thinker) return;
    thinker->variation = level;
    thinker->collision = area;
    thinker->spawn_time = G_Time() + (uint32_t)(duration * 1000.0f);
    S_SpellApplyTimedStatus(caster, S_SpellBuffToken(spell_buff(spell, level), 1), level, duration);
    S_SpellBeginAreaPresentation(thinker, spell->code, level, &caster->s.origin2);
    thinker->think = voodoo_think;
    voodoo_think(thinker);
}
BZ_ABILITY_PROC(CAbilityFlamingArrows) {
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_TOGGLE_ON:
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_ORDER: return S_SpellToggleOrder(ent, call, true);
    case A_ISSUED_TARGET_ORDER: return S_SpellArrowOrder(ent, call, S_SearingArrowsIssueOrder);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
