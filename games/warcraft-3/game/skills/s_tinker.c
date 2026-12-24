#include "s_skills.h"

/* Goblin Tinker: the ANeg ability's DataC..F author the chains below.
 * The paired rawcodes in those fields are SLK strings, not scalar ids; keep
 * the stock pairs together here and use the concrete variants' authored
 * numeric data for every spell, stat and attack effect. */
#define TINKER_ENGINEERING MAKEFOURCC('A','N','e','g')
#define TINKER_NORMAL MAKEFOURCC('N','t','i','n')
#define TINKER_ROBOT MAKEFOURCC('N','r','o','b')
#define TINKER_ROBO_FORM MAKEFOURCC('A','N','r','g')
#define TINKER_DEMOLISH MAKEFOURCC('A','N','d','e')
#define TINKER_ROCKET_PULSES_LIMIT 8u // pulses; bounds one Cluster Rockets cast's delayed damage scheduler
#define TINKER_ROCKET_MODELS_PER_PULSE 24u // missiles; presentation-only cap per pulse to bound entity allocation

static uint32_t const tinker_variants[4][4] = {
    { MAKEFOURCC('A','N','s','y'), MAKEFOURCC('A','N','c','s'), MAKEFOURCC('A','N','r','g'), MAKEFOURCC('A','N','d','e') },
    { MAKEFOURCC('A','N','s','1'), MAKEFOURCC('A','N','c','1'), MAKEFOURCC('A','N','g','1'), MAKEFOURCC('A','N','d','1') },
    { MAKEFOURCC('A','N','s','2'), MAKEFOURCC('A','N','c','2'), MAKEFOURCC('A','N','g','2'), MAKEFOURCC('A','N','d','2') },
    { MAKEFOURCC('A','N','s','3'), MAKEFOURCC('A','N','c','3'), MAKEFOURCC('A','N','g','3'), MAKEFOURCC('A','N','d','3') }
};

uint32_t S_TinkerEngineeringRank(edict_t const *unit) {
    uint32_t rank;
    if (!unit || !unit->unit_state) return 0;
    /* Unlearned hero skills can occur in the candidate ability list. Only
     * learned hero ranks activate Engineering's numerical modifiers. */
    rank = 0;
    FOR_LOOP(i, MAX_HERO_ABILITIES) {
        heroability_t const *ability = &unit->unit_state->ranks[i];
        if (ability->level && G_AbilityCode(ability->code) == TINKER_ENGINEERING)
            rank = MAX(rank, ability->level);
    }
    return MIN(rank, 3u);
}

uint32_t S_TinkerVariant(edict_t const *unit, uint32_t code) {
    uint32_t const resolved = S_EngineeringResolve(unit, code);
    uint32_t const base = G_AbilityCode(code);
    uint32_t const rank = S_TinkerEngineeringRank(unit);
    if (resolved != code) return resolved;
    /* Directly-authored variant rawcodes (e.g. a custom-map ANc2) remain
     * authoritative rather than being silently replaced by the hero rank.
     * Keep the stock chain fallback only when ANeg carries no authored DataC..F
     * text (minimal synthetic SLK test fixtures). */
    if (code != base || !rank || S_EngineeringHasAuthoredPairs(unit)) return code;
    FOR_LOOP(i, 4) {
        if (base == tinker_variants[0][i]) {
            uint32_t const variant = tinker_variants[rank][i];
            return G_AbilityData(variant)->id ? variant : code;
        }
    }
    return code;
}

float S_TinkerEngineeringMoveBonus(edict_t const *unit) {
    return S_EngineeringMoveBonus(unit);
}

float S_TinkerEngineeringDamageBonus(edict_t const *unit) {
    return S_EngineeringDamageBonus(unit);
}

/* Resolve Robo-Goblin (ANrg, ANg1..3, or custom w3a copy) normal/robot unit IDs
 * from DataA1/UnitID1, falling back to stock Ntin/Nrob when minimal SLK test rows
 * omit those cells (#2824). */
static bool tinker_robo_info(edict_t const *unit, uint32_t hint, uint32_t *code_out,
                             uint32_t *normal_out, uint32_t *robot_out) {
    uint32_t code = hint, level = 1, normal = 0, robot = 0;
    if (!unit) return false;
    if (!code) {
        abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)unit, TINKER_ROBO_FORM);
        code = ref.alias ? S_TinkerVariant(unit, ref.alias) : S_TinkerVariant(unit, TINKER_ROBO_FORM);
        level = ref.level ? ref.level : 1u;
    } else {
        code = S_TinkerVariant(unit, code);
        level = MAX(1u, S_SpellLevel(unit, code));
    }
    if (code && G_AbilityData(code)->id) {
        normal = S_SpellDataId(code, level, 1);
        robot = S_SpellUnitId(code, level);
    }
    if (!normal || !robot) {
        if (!code || G_AbilityCode(code) == TINKER_ROBO_FORM) {
            if (!normal) normal = TINKER_NORMAL;
            if (!robot) robot = TINKER_ROBOT;
        } else return false;
    }
    if (code_out) *code_out = code ? code : TINKER_ROBO_FORM;
    if (normal_out) *normal_out = normal;
    if (robot_out) *robot_out = robot;
    return true;
}

static bool tinker_is_robot(edict_t const *unit, uint32_t hint, uint32_t *code_out) {
    uint32_t code = 0, robot = 0;
    if (!tinker_robo_info(unit, hint, &code, NULL, &robot) || unit->class_id != robot) return false;
    if (code_out) *code_out = code;
    return true;
}

static float tinker_form_stat(edict_t const *unit, uint32_t data) {
    uint32_t code = 0;
    if (!tinker_is_robot(unit, 0, &code)) return 0.0f;
    return G_AbilityData(code)->id ? S_SpellData(code, MAX(1u, S_SpellLevel(unit, code)), data) : 0.0f;
}

float S_TinkerRoboArmor(edict_t const *unit) {
    return unit && !M_IsDead(unit) ? tinker_form_stat(unit, 6) : 0.0f;
}

int32_t S_TinkerRoboStrBonus(edict_t const *unit) {
    return unit && !M_IsDead(unit) ? (int32_t)tinker_form_stat(unit, 5) : 0;
}

/* #2194: a killed Robo-Goblin keeps its robot form for the corpse, without the form's armor or Strength. The death
 * callback already sees these changes. Keep any script adjustment to the total armor made during the form. */
void S_TinkerOnDeath(edict_t *unit) {
    if (!tinker_is_robot(unit, 0, NULL) || !G_UnitIsHero(unit)) return;
    float const armor = unit->unit_state->armor_value - tinker_form_stat(unit, 6);
    doodadHero_t *hero = &unit->unit_state->hero;
    hero->str = MAX(0, (int64_t)hero->str - (int32_t)tinker_form_stat(unit, 5));
    G_RecomputeHeroStats(unit);
    unit->unit_state->armor_value = armor;
}

/* Revival changes the original handle back to the normal form before its life and mana are restored. No cast occurs. */
void S_TinkerBeforeRevive(edict_t *unit) {
    uint32_t normal = 0, robot = 0;
    if (!tinker_robo_info(unit, 0, NULL, &normal, &robot) || unit->class_id != robot) return;
    if (!G_TransformUnitType(unit, normal)) {
        fprintf(stderr, "WC3 Robo-Goblin: could not restore Tinker form on revival for unit %u\n", unit->s.number);
    }
}

/* A repeated explicit order for the form the Tinker already has is refused. The command card chooses direction
 * from the current form, so casts from it do not need this explicit-order check. */
bool S_TinkerCanOrder(edict_t const *unit, uint32_t code, cstring_t order) {
    uint32_t normal = 0, robot = 0;
    int const direction = S_ToggleOrderState(code, order);
    if (!tinker_robo_info(unit, code, NULL, &normal, &robot)) return false;
    return (unit->class_id == normal && direction == 1) ||
        (unit->class_id == robot && direction == 0);
}

float S_TinkerDemolishMultiplier(edict_t const *attacker, edict_t const *target) {
    abilityAliasRef_t ref;
    uint32_t code;
    if (!attacker || !target || !tinker_is_robot(attacker, 0, NULL) ||
        !G_UnitIsStructure(target) || S_SpellIsFriend((edict_t *)attacker, (edict_t *)target)) return 1.0f;
    ref = S_ResolveAbilityAlias((edict_t *)attacker, TINKER_DEMOLISH);
    code = ref.alias ? S_TinkerVariant(attacker, ref.alias) : S_TinkerVariant(attacker, TINKER_DEMOLISH);
    if (!G_UnitAbilityLevel(attacker, code) && !G_UnitAbilityLevel(attacker, TINKER_DEMOLISH)) return 1.0f;
    return MAX(1.0f, S_SpellData(code, 1, 2));
}

/* Ranks live in hero.ranks and survive save/load and morphing unchanged. Rebuilding
 * Hero stats via S_EngineeringOnChanged keeps Robo-Goblin's STR/armor and all custom
 * ANeg bonuses synced across Engineering Upgrade ranks and level-ups. */
void S_TinkerOnEngineeringLearned(edict_t *unit, uint32_t previous_rank) {
    (void)previous_rank;
    S_EngineeringOnChanged(unit);
}

static void tinker_robo_morph_finished(edict_t *unit) {
    if (!unit) return;
    G_AddUnitAnimationProperties(unit, "alternate", tinker_is_robot(unit, 0, NULL));
    unit_stand(unit);
}
static umove_t tinker_robo_morph = {
    "morph", NULL, tinker_robo_morph_finished, CAbilityRoboGoblin
};
static umove_t tinker_normal_morph = {
    "morph alternate", NULL, tinker_robo_morph_finished, CAbilityRoboGoblin
};

static bool tinker_robo_toggle(edict_t *ent, uint32_t hint) {
    uint32_t code = 0, normal = 0, robot = 0, target;
    bool entering;
    if (!tinker_robo_info(ent, hint, &code, &normal, &robot)) return false;
    if (ent->class_id != normal && ent->class_id != robot) return false;
    target = ent->class_id == normal ? robot : normal;
    entering = target == robot;
    if (!G_TransformUnitType(ent, target)) return false;
    G_HeroApplyLevel(ent, ent->unit_state->hero.level);
    ent->goalentity = NULL;
    if (ent->orders) ent->orders->resource_goal = NULL;
    move_reset_progress(ent);
    /* The forward Morph clip is untagged; reverse Morph Alternate uses
     * the alternate tag. Keep the selected transition clip when switching
     * to the destination form's normal idle property. */
    G_AddUnitAnimationProperties(ent, "alternate", !entering);
    unit_setmove(ent, entering ? &tinker_robo_morph : &tinker_normal_morph);
    { animation_t const *animation = ent->animation;
      G_AddUnitAnimationProperties(ent, "alternate", entering);
      if (animation) {
          ent->animation = animation;
          ent->s.frame = animation->interval[0];
      } else tinker_robo_morph_finished(ent);
    }
    G_PlayAbilityEffectSound(code, &ent->s.origin2);
    return true;
}

BZ_ABILITY_PROC(CAbilityRoboGoblin) {
    uint32_t const hint = call && call->item ? call->item->code : 0;
    uint32_t normal = 0, robot = 0;
    switch (msg) {
    /* Fix (#2023): the way back is a cast like the way out, through the row's "unrobogoblin" (s_skills.c): 1.29.2's
     * Robo-Goblin took it from a script with CHANNEL, CAST and EFFECT, paid Cost1 (25) and turned at the end of the
     * Dur hold (hero-morphs.j). Here it turned back free and at once from the button and refused the script's order. */
    case A_TOGGLE_ON: return tinker_is_robot(ent, hint, NULL);
    case A_VALIDATE:
        return tinker_robo_info(ent, hint, NULL, &normal, &robot) &&
            (ent->class_id == normal || ent->class_id == robot) &&
            G_UnitUI(ent->class_id == normal ? robot : normal)->modelFile != NULL;
    /* Fix (#1830): the cast's form comes at the end of its hold, Dur 1.5 s after the effect, as 1.29.2's did
     * (hero-morphs.j: armor and life at 2.5 s for an order at 1 s); the engine turned the Tinker at the effect. */
    case A_EXECUTE:
        return S_SpellMorphMs(ent, hint ? hint : TINKER_ROBO_FORM) || tinker_robo_toggle(ent, hint);
    case A_MORPH_END:
        return tinker_robo_toggle(ent, hint);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Cluster Rockets' DataC is *visual missiles*, not damage multiplicity.
 * DataA damage is applied every DataB seconds, bounded by DataD's shared
 * interval budget. DataF is the total damage-pulse lifetime (four pulses
 * in stock TFT 1.29). Presentation rockets have no damage callbacks. */
static uint32_t tinker_random(uint32_t *seed) {
    uint32_t x = *seed ? *seed : 0x9e3779b9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return *seed = x;
}

static void tinker_rocket_impact(edict_t *rocket) {
    vec2_t const point = rocket->s.origin2;
    G_SpawnAbilityEffectAtPoint(rocket->class_id, WC3_EFFECT_SPECIAL, 0, &point, true);
    if (!G_StartProjectileDeathPresentation(rocket)) G_FreeEdict(rocket);
}
static umove_t tinker_rocket_move = { "birth", NULL, tinker_rocket_impact };

static void tinker_spawn_rocket(edict_t *pulse, edict_t *caster, uint32_t code) {
    cstring_t art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
    if (!art || !*art) art = G_AbilityEffectArt(G_AbilityCode(code), WC3_EFFECT_MISSILE, 0);
    cstring_t speed_text = S_SpellString(code, "Missilespeed", 0);
    if (!speed_text || !*speed_text) speed_text = S_SpellString(G_AbilityCode(code), "Missilespeed", 0);
    float const speed = speed_text ? (float)atof(speed_text) : 0.0f;
    float const radius = MAX(0.0f, pulse->collision);
    float const angle = (float)tinker_random(&pulse->variation) / (float)UINT32_MAX * 2.0f * (float)M_PI;
    float const distance = sqrtf((float)tinker_random(&pulse->variation) / (float)UINT32_MAX) * radius;
    vec2_t const destination = {
        pulse->s.origin2.x + cosf(angle) * distance,
        pulse->s.origin2.y + sinf(angle) * distance
    };
    edict_t *rocket;
    channel_t *flight;
    if (!art || !*art || speed <= 0.0f) return;
    rocket = S_SpellIdentityThinker(caster, code, NULL);
    if (!rocket) return;
    rocket->s.player = caster->s.player;
    rocket->s.model = G_RegisterModel(art);
    if (!rocket->s.model) { G_FreeEdict(rocket); return; }
    rocket->s.scale = G_UnitProjectileScale(caster);
    rocket->s.origin = caster->s.origin;
    rocket->s.origin2 = caster->s.origin2;
    rocket->facing = atan2f(destination.y - caster->s.origin2.y,
                             destination.x - caster->s.origin2.x);
    flight = G_GetChannel(rocket);
    flight->origin = destination;
    G_InheritUnitTeamColor(rocket, caster);
    rocket->velocity = speed / 1000.0f;
    rocket->movetype = MOVETYPE_FLYMISSILE;
    rocket->aiflags |= AI_PROJECTILE_FIXED_TARGET;
    rocket->currentmove = &tinker_rocket_move;
    G_StartProjectilePresentation(rocket);
}

static bool tinker_rocket_target(edict_t *caster, edict_t *target, uint32_t code, uint32_t level,
                                 vec2_t const *point, float radius) {
    return target && caster && S_SpellIsAliveTarget(target) &&
        S_SpellAllowsAreaTargetLevel(code, level, caster, target) &&
        Vector2_distance(&target->s.origin2, point) <= radius + MAX(0.0f, target->collision);
}

void tinker_rockets_think(edict_t *pulse) {
    edict_t *caster = S_SpellChannelOwner(pulse);
    uint32_t const now = G_Time();
    uint32_t count = 0;
    /* Fix (#1386): the waves are the caster's channel. 1.29.2 cut them all when the Tinker stopped, even before the
     * first; the engine let them land whatever the caster did. */
    if (!S_SpellChannelActive(pulse)) { S_SpellEndChannel(pulse); return; }
    while (pulse->resources && now >= pulse->freetime && count++ < TINKER_ROCKET_PULSES_LIMIT) {
        /* The thinker carries the channel's code (ANcs); the learned Engineering rank picks the data (ANc1..3). */
        uint32_t const code = S_TinkerVariant(caster, pulse->class_id);
        uint32_t const level = pulse->damage;
        float const amount = MAX(0.0f, S_SpellData(code, level, 1));
        float const max_damage = MAX(0.0f, S_SpellData(code, level, 4));
        float const building_factor = MAX(0.0f, S_SpellData(code, level, 5));
        float total = 0.0f;
        uint32_t const visual = (uint32_t)MAX(0.0f, S_SpellData(code, level, 3));
        uint32_t const pulses = (uint32_t)MAX(1.0f, S_SpellData(code, level, 6) /
                                                   MAX(0.001f, pulse->wait * 0.001f));
        /* One cast-wide missile count, spread across the independent damage pulses. */
        uint32_t const index = pulses > pulse->resources ? pulses - pulse->resources : 0;
        uint32_t const start = (visual * index) / pulses;
        uint32_t const end = (visual * (index + 1)) / pulses;
        for (uint32_t i = start; i < MIN(end, start + TINKER_ROCKET_MODELS_PER_PULSE); i++)
            tinker_spawn_rocket(pulse, caster, code);
        FILTER_EDICTS(target, tinker_rocket_target(caster, target, code, level, &pulse->s.origin2, pulse->collision))
            total += amount * (G_UnitIsStructure(target) ? building_factor : 1.0f);
        { float const scale = max_damage > 0.0f && total > max_damage ? max_damage / total : 1.0f;
          float budget = max_damage > 0.0f ? max_damage : FLT_MAX;
          FILTER_EDICTS(target, tinker_rocket_target(caster, target, code, level, &pulse->s.origin2, pulse->collision)) {
              /* Fix (#1991): every wave deals DataA itself, fractions included: 1.29.2 logged 11.25 / 18.75 / 27.50
               * on each unit and wave. The engine rounded each wave to whole points so the cast still summed right
               * (11, 12, 11, 11). */
              float const raw = amount * (G_UnitIsStructure(target) ? building_factor : 1.0f) * scale;
              if (raw > 0.0f && budget > 0.0f) {
                  float const hit = MIN(budget, raw);
                  S_SpellDamage(target, caster, hit);
                  budget -= hit;
              }
              /* Fix (#1832): one stun a volley, Dur from the first rocket that hits the unit; 1.29.2 let the later
               * rockets land on a stunned unit without renewing it. The engine restarted it with every rocket. */
              cstring_t buff = S_SpellBuffId(code, level);
              if (!buff || strlen(buff) < 4) buff = "BNcs";
              if (!M_IsDead(target) && !G_UnitIsStructure(target) && !unit_findstatus(target, FS_SLKKey(buff))) {
                  unit_applystatus(target, &(status_application_t){
                      .buff = buff, .level = level,
                      .duration = S_SpellResistantDuration(code, level, target),
                      .source_ability = code, .state_mask = WC3_STATUS_STATE_STUNNED
                  });
              }
          }
        }
        /* The channel outlasts the last wave by one interval and CLUSTER_WAVE_TAIL_MS (1.29.2, #1386). */
        pulse->freetime += (uint32_t)pulse->wait + (--pulse->resources ? 0 : CLUSTER_WAVE_TAIL_MS);
    }
    if (!pulse->resources && now >= pulse->freetime) S_SpellEndChannel(pulse);
}

static bool tinker_rockets_validate(edict_t *caster, spellTarget_t target, abilityitem_t const *item) {
    if (!caster || !item || target.type != SPELL_TARGET_POINT) return false;
    uint32_t const code = S_TinkerVariant(caster, item->code);
    uint32_t const level = S_SpellLevel(caster, item->code);
    /* At least one wave (DataF / DataB): the channel ends only through its waves' thinker. */
    return S_SpellData(code, level, 1) > 0.0f && S_SpellData(code, level, 2) > 0.0f &&
           S_SpellData(code, level, 6) >= S_SpellData(code, level, 2);
}

static void tinker_rockets_execute(edict_t *caster, spellTarget_t target, abilityitem_t const *item) {
    uint32_t const code = S_TinkerVariant(caster, item->code);
    uint32_t const rank = S_SpellLevel(caster, item->code);
    float const interval = S_SpellData(code, rank, 2);
    float const duration = S_SpellData(code, rank, 6);
    uint32_t const pulses = interval > 0.0f ? (uint32_t)floorf(duration / interval) : 0;
    edict_t *thinker;
    if (!pulses || interval <= 0.0f || duration <= 0.0f) return;
    thinker = S_SpellChannelThinker(caster, item->code);
    if (!thinker) return;
    thinker->s.origin2 = target.point;
    thinker->s.origin = (vec3_t){ target.point.x, target.point.y,
                                  CM_GetHeightAtPoint(target.point.x, target.point.y) };
    thinker->resources = MIN(pulses, 1024u);
    thinker->damage = rank;
    thinker->collision = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    thinker->wait = MAX(1.0f, interval * 1000.0f);
    /* Fix (#1386): the first wave lands CLUSTER_WAVE_FIRST_MS after EFFECT, wherever the point is (1.29.2); the
     * engine landed it one interval after EFFECT. */
    thinker->freetime = G_Time() + CLUSTER_WAVE_FIRST_MS;
    thinker->variation = (uint32_t)(caster->s.number * 2654435761u) ^ G_Time();
    thinker->svflags |= SVF_NOCLIENT;
    thinker->think = tinker_rockets_think;
    { uint32_t const effect = G_AbilityEffectCode(code, rank);
      if (effect)
          G_SpawnAbilityEffectAtPoint(effect, WC3_EFFECT_EFFECT, 0, &target.point, true); }
    G_PlayAbilityEffectSound(code, &caster->s.origin2);
}

BZ_VALIDATED_SPELL_PROC(AbilityClusterRockets, tinker_rockets_validate, tinker_rockets_execute)
