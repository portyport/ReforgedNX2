#include "s_skills.h"

/* Night Elf Warden (Maiev) hero abilities: Blink, Fan of Knives, Shadow Strike. */

#define ID_BLINK        MAKEFOURCC('A', 'E', 'b', 'l')

/* ---- Blink (AEbl): instant teleport to a target point within range -------- */

static bool blink_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float minrange = S_SpellData(spell->code, level, 2);
    float dist = Vector2_distance(&caster->s.origin2, &st.point);

    /* Retail Blink accepts target points beyond maxrange and clamps the
     * teleport destination along the direction vector to maxrange. */
    if (minrange > 0 && dist < minrange) return false;
    return true;
}

static void blink_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    float const maxrange = S_SpellData(spell->code, level, 1);
    vec2_t requested = st.point;
    float const dist = Vector2_distance(&caster->s.origin2, &st.point);
    if (maxrange > 0.0f && dist > maxrange) {
        vec2_t const dir = Vector2_sub(&st.point, &caster->s.origin2);
        requested = Vector2_mad(&caster->s.origin2, maxrange / dist, &dir);
    }
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, caster, NULL, true);
    vec2_t dest = requested;
    CM_ClosestPathablePointForRadiusFlags(&requested, caster->collision, M_UnitStaticPathingFlags(caster), &dest);
    S_SpellCommitRelocation(caster, &dest);
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_AREA_EFFECT, 0, caster, NULL, true);
}

/* ---- Registration -------------------------------------------------------- */

BZ_VALIDATED_SPELL_PROC(AbilityBlink, blink_validate, blink_execute)

/* ---- Fan of Knives (AEfk): capped enhanced-physical area damage ------- */

/* Fan of Knives is a magical *ability* with enhanced-physical *damage*.
 * It uses the Spells attack/defense multiplier (including Hero defense), but
 * neither numeric armor nor the magical spell-damage/Anti-Magic Shell path.
 * It cannot hit Ethereal targets and remains blocked by spell immunity. */
static bool fan_of_knives_can_damage(edict_t *target) {
    return !S_UnitSpellImmune(target) &&
           !unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL) &&
           !unit_hasstatusstate(target, WC3_STATUS_STATE_INVULNERABLE) &&
           !G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE);
}

static void fan_of_knives_damage(edict_t *target, edict_t *caster, float damage) {
    if (damage <= 0.0f || !fan_of_knives_can_damage(target)) return;
    uint32_t const defense = target->unit_state ? target->unit_state->defense_type : 0;
    float const dealt = damage * G_AttackTypeDamageMultiplier(ATK_SPELLS, defense);
    if (dealt > 0.0f) T_Damage(target, caster, dealt);
}

/* The radial art has no target. Each selected victim gets an independent
 * flight so a dead or replaced unit cannot take the cast-time hit (#1814). */
static void fan_of_knives_hit(edict_t *knife) {
    edict_t *caster = S_SpellProjectileOwner(knife), *target = S_SpellProjectileTarget(knife);
    if (caster && target && S_SpellIsAliveTarget(target))
        fan_of_knives_damage(target, caster, S_SpellData(knife->class_id, knife->resources, 1));
    G_FreeEdict(knife);
}
static umove_t fan_of_knives_move = { "stand", NULL, fan_of_knives_hit };

/* The original models both carry Birth - 1/2/3 and Death. The numbered
 * Birth variants are selected by learned rank here (clamped to the three
 * shipped variants), pending a retail selection trace. No gameplay timing is
 * derived from their 1600 model-time-unit sequences. A custom model with
 * only a plain Birth clip continues to work through the generic effect path. */
static void fan_of_knives_set_visual_rank(edict_t *effect, uint32_t rank) {
    char clip[24];
    animation_t const *anim;
    if (!effect || !effect->inuse || !effect->s.model) return;
    snprintf(clip, sizeof(clip), "Birth - %u", (unsigned)MIN(MAX(rank, 1u), 3u));
    anim = G_GetAnimation(effect->s.model, clip);
    if (anim && G_AnimationHasPrimary(anim, "birth")) {
        effect->animation = anim;
        effect->s.frame = anim->interval[0];
    }
}

/* Fan of Knives throws a *visual* circle of knives whether enemies are
 * nearby or not. The stock MissileArt is one animated knife/ribbon model;
 * placing a single copy at the caster produced a stationary, one-sided fan.
 * Spawn fixed-point, non-damaging projectiles on evenly spaced bearings.
 * Their radial destinations are NOT the selected gameplay victims. */
static uint32_t fan_of_knives_visual_count(uint32_t rank) {
    /* Provisional visual density pending a controlled level 1/2/3 retail
     * comparison.  Do not use DataB's gameplay target cap: empty casts still
     * throw knives. Bounded to the three authored Birth variants. */
    return 4u + 4u * MIN(MAX(rank, 1u), 3u); /* 8 / 12 / 16 */
}

static void fan_of_knives_spawn_knife(edict_t *caster, cstring_t art,
                                      vec2_t const *origin, float angle,
                                      float travel, uint32_t rank,
                                      uint32_t knife_index) {
    vec2_t const direction = { cosf(angle), sinf(angle) };
    vec2_t const destination = Vector2_mad(origin, travel, &direction);
    edict_t *effect = G_SpawnModelEffect(art, origin, NULL, NULL, true);
    channel_t *cast;

    if (!effect) return;
    cast = G_AddChannel(effect);
    /* This fixed destination is purely presentation. Its impact handler is
     * the temporary effect's ordinary G_FreeEdict endfunc, never combat. */
    cast->origin = destination;
    cast->owner_spawn_time = caster->spawn_time;
    effect->owner = caster;
    effect->s.player = caster->s.player;
    effect->s.scale = G_UnitProjectileScale(caster);
    G_InheritUnitTeamColor(effect, caster);
    effect->facing = angle;
    effect->s.origin.z = caster->s.origin.z + 24.0f;
    effect->movetype = MOVETYPE_FLYMISSILE;
    effect->aiflags |= AI_PROJECTILE_FIXED_TARGET;
    /* Stagger flight speeds slightly so the trails occupy the whole radius,
     * rather than a single geometrically perfect ring.  Both 1600-ms Birth
     * animations and the radial flight end independently without gameplay
     * damage or waiting for a target. */
    effect->velocity = (travel / 1050.0f) *
                       (0.85f + 0.15f * (float)(knife_index % 3u));
    G_StartProjectilePresentation(effect);
    fan_of_knives_set_visual_rank(effect, rank);
}

static void fan_of_knives_play_visuals(edict_t *caster, uint32_t code,
                                       uint32_t rank, float radius) {
    vec2_t const origin = caster->s.origin2;
    cstring_t const caster_art = G_AbilityEffectArt(code, WC3_EFFECT_CASTER, 0);
    cstring_t const knife_art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
    uint32_t const knife_count = fan_of_knives_visual_count(rank);
    float const distance = radius > 0.0f ? radius : 400.0f;
    edict_t *effect;

    if (caster_art && *caster_art) {
        effect = G_SpawnModelEffect(caster_art, &origin, NULL, NULL, true);
        fan_of_knives_set_visual_rank(effect, rank);
    }
    /* A map using the same CasterArt and MissileArt is intentionally shown
     * just once; do not multiply a custom caster-only model into 16 objects. */
    if (knife_art && *knife_art && (!caster_art || strcasecmp(knife_art, caster_art))) {
        for (uint32_t i = 0; i < knife_count; i++) {
            float const angle = caster->facing + (2.0f * (float)M_PI * (float)i) /
                                                     (float)knife_count;
            fan_of_knives_spawn_knife(caster, knife_art, &origin, angle,
                                      distance, rank, i);
        }
    }
    /* The inspected Hit1/2/3 WAVs do not prove per-target or per-knife sound
     * playback. The authored one-shot ability sound is played exactly once. */
    G_PlayAbilityEffectSound(code, &origin);
}

typedef struct {
    edict_t *unit;
    float dist_sq;
} fokCandidate_t;

static int fok_candidate_compare(void const *a, void const *b) {
    fokCandidate_t const *left = a, *right = b;
    if (left->dist_sq < right->dist_sq) return -1;
    if (left->dist_sq > right->dist_sq) return 1;
    return (left->unit > right->unit) - (left->unit < right->unit);
}

BZ_SIMPLE_SPELL_PROC(AbilityFanOfKnives) {
    if (!caster) return;
    uint32_t const level = S_SpellLevel(caster, spell->code);
    float radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    float const per_target = MAX(0.0f, S_SpellData(spell->code, level, 1));
    float const maxtotal = S_SpellData(spell->code, level, 2);
    cstring_t speed_text = S_SpellString(spell->code, "Missilespeed", 0);
    float const speed = speed_text ? atof(speed_text) : 0.0f;
    float remaining = maxtotal;
    if (radius <= 0.0f) radius = 400.0f;
    /* An empty or zero-damage cast still has its normal spell presentation. */
    fan_of_knives_play_visuals(caster, spell->code, level, radius);
    if (per_target <= 0.0f) return;

    /* Maximum damage is a budget for full-strength victims, NOT an amount to
     * distribute over every unit inside the area. DataB <= 0 is uncapped.
     * Sort candidates by ascending distance so closest enemies are struck first. */
#define FOK_HITS(t) (S_SpellAreaReaches(t) && (t) != caster && S_SpellIsEnemy(caster, t) && \
                     S_SpellAllowsTarget(spell->code, caster, t) &&               \
                     fan_of_knives_can_damage(t) &&                              \
                     Vector2_distance(&(t)->s.origin2, &caster->s.origin2) <= radius)

    fokCandidate_t candidates[256];
    uint32_t count = 0;
    FILTER_EDICTS(target, FOK_HITS(target)) {
        if (count < 256) {
            float const dx = target->s.origin2.x - caster->s.origin2.x;
            float const dy = target->s.origin2.y - caster->s.origin2.y;
            candidates[count++] = (fokCandidate_t){ target, dx * dx + dy * dy };
        }
    }
    qsort(candidates, count, sizeof(*candidates), fok_candidate_compare);
    FOR_LOOP(i, count) {
        if (maxtotal > 0.0f && remaining < per_target) break;
        if (!candidates[i].unit->inuse || M_IsDead(candidates[i].unit)) continue;
        if (speed > 0) {
            edict_t *knife = S_SpellIdentityThinker(caster, spell->code, candidates[i].unit);
            if (!knife) break;
            knife->s.origin = caster->s.origin;
            /* Flight time follows map distance even for a flying victim. */
            edict_t *target = candidates[i].unit;
            knife->s.origin.z = target->s.origin.z + G_UnitImpactZ(target->class_id);
            knife->svflags |= SVF_NOCLIENT;
            knife->resources = level; /* the hit reads its damage, fraction and all */
            knife->spawn_time = G_Time(); /* No physics step on the cast frame, whatever the slot order. */
            knife->velocity = speed / 1000.0f;
            knife->movetype = MOVETYPE_FLYMISSILE;
            knife->currentmove = &fan_of_knives_move;
        } else {
            fan_of_knives_damage(candidates[i].unit, caster, per_target);
        }
        if (maxtotal > 0.0f) remaining -= per_target;
    }
#undef FOK_HITS
}

/* ---- Shadow Strike (AEsh/ACss): impact, timed poison and slow ------------ */

#define SHADOW_STRIKE_TICK_FALLBACK_MS 1000u // ms; fallback when minimal test row omits Cast

uint32_t S_ShadowStrikeTickMs(uint32_t code, uint32_t rank) {
    /* Retail AEsh/ACss store the poison tick interval in Cast (3.0s). */
    float const interval = S_SpellNumber(code, ABILITY_NUMBER_CAST, rank);
    return interval > 0.0f ? (uint32_t)MAX((float)FRAMETIME, interval * 1000.0f)
                           : SHADOW_STRIKE_TICK_FALLBACK_MS;
}

static void shadow_strike_emit_text(edict_t *victim, int dealt, bool initial) {
    char buf[24];
    if (dealt <= 0) return;
    snprintf(buf, sizeof(buf), initial ? "%d!" : "%d", dealt);
    G_CombatFloatingText(victim, "ShadowStrike", buf);
}

static void shadow_strike_tick(edict_t *victim, heroabilitystatus_t *slot) {
    edict_t *caster = S_SpellStatusSource(slot);
    uint32_t const code = slot->source_ability, rank = slot->rank;
    uint32_t interval_ms;
    if (!code || !rank) { unit_expirestatus(victim, slot); return; }
    interval_ms = S_ShadowStrikeTickMs(code, rank);
    while (unit_status_take_due_tick(slot, interval_ms, G_Time())) {
        float const damage = MAX(0.0f, S_SpellData(code, rank, 1));
        float const before = victim->health.value;
        /* The shared scheduler advances the deadline before recursive damage
         * or death notifications can redispatch this status. */
        if (damage > 0.0f && S_SpellTickDamage(victim, caster, damage, TICK_ANSWERED))
            shadow_strike_emit_text(victim, (int)(before - victim->health.value + 0.5f), false);
        if (M_IsDead(victim)) break;
    }
}

static bool shadow_strike_apply(edict_t *caster, edict_t *victim, uint32_t code) {
    uint32_t const rank = S_SpellLevel(caster, code);
    cstring_t buff = S_SpellBuffId(code, rank);
    heroabilitystatus_t *slot;
    wc3_status_modifier_t slow;
    if (!buff) buff = "BEsh"; /* stock Shadow Strike poison marker */
    slot = S_SpellApplyTimedTargetStatus(victim, code, rank, buff,
                                        S_SpellResistantDuration(code, rank, victim));
    if (!slot) return false;
    slot->source_ability = code;
    slot->data = code;
    slot->rank = rank;
    slot->source = caster;
    slot->source_spawn_time = caster->spawn_time;
    slot->next_tick = G_Time() + S_ShadowStrikeTickMs(code, rank);
    slot->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
    slow = MAKE(wc3_status_modifier_t,
        .type = WC3_STATUS_MOD_MOVE_SPEED_PERCENT,
        .policy = WC3_STATUS_MOD_ADD,
        .value = -MAX(0.0f, S_SpellData(code, rank, 2)));
    unit_status_setmodifier(slot, 0, &slow);
    return true;
}

/* DataE, what lands with the missile before the poison. */
static float shadow_strike_hit_damage(uint32_t code, uint32_t rank) { return MAX(1.0f, S_SpellData(code, rank, 5)); }

static void shadow_strike_projectile_hit(edict_t *missile) {
    edict_t *target = S_SpellProjectileTarget(missile);
    edict_t *caster = S_SpellProjectileOwner(missile);

    if (caster && S_SpellIsAliveTarget(target) &&
        S_SpellAllowsTarget(missile->class_id, caster, target) &&
        !S_TryBlockSpellShield(caster, missile->class_id, target) && S_SpellTouch(target, caster)) {
        float const before = target->health.value;
        if (S_SpellDamage(target, caster, shadow_strike_hit_damage(missile->class_id, missile->resources)))
            shadow_strike_emit_text(target, (int)(before - target->health.value + 0.5f), true);
        /* 1.29.2 raises a second zero once the poison lies, as for each unit of Acid Bomb and Drunken Haze. */
        if (!M_IsDead(target) && shadow_strike_apply(caster, target, missile->class_id)) S_DisableEvent(target, caster);
    }
    G_FreeEdict(missile);
}

static umove_t shadow_strike_projectile_move = {
    "stand", NULL, shadow_strike_projectile_hit, CAbilityShadowStrike
};

BZ_ABILITY_PROC(CAbilityShadowStrike) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        shadow_strike_tick(ent, call->status.slot);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        unit_expirestatus(ent, call->status.slot);
        return true;
    }
    if (msg == A_EXECUTE && call && call->item && call->target && call->target->entity) {
        cstring_t speed_text = S_SpellString(call->item->code, "Missilespeed", 0);
        float speed = speed_text ? (float)atof(speed_text) : 1200.0f;
        uint32_t level = S_SpellLevel(ent, call->item->code);
        edict_t *missile = S_SpawnUnitTargetSpellMissile(ent, call->item->code,
            call->target->entity, speed, &shadow_strike_projectile_move);

        if (missile)
            missile->resources = level;
        else {
            edict_t *target = call->target->entity;
            float const before = target->health.value;
            if (!S_SpellTouch(target, ent)) return true;
            if (S_SpellDamage(target, ent, shadow_strike_hit_damage(call->item->code, level)))
                shadow_strike_emit_text(target, (int)(before - target->health.value + 0.5f), true);
            if (!M_IsDead(target) && shadow_strike_apply(ent, target, call->item->code)) S_DisableEvent(target, ent);
        }
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
