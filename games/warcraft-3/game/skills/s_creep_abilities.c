#include "s_skills.h"
#include "s_item_ratings.h"
#include "units/income.h"

#define ID_MIND_ROT MAKEFOURCC('A','N','m','r')
#define ID_LIQUID_FIRE MAKEFOURCC('A','l','i','q')
#define BUFF_LIQUID_FIRE MAKEFOURCC('B','l','i','q')
#define ID_DEATH_DAMAGE_AOE MAKEFOURCC('A','d','d','a')
#define ID_FEEDBACK MAKEFOURCC('A','f','b','k')
#define ID_FEEDBACK_TOWER MAKEFOURCC('A','f','b','t')
#define ID_HARDENED_SKIN MAKEFOURCC('A','s','s','k')
#define ID_HARDENED_SKIN_NAGA MAKEFOURCC('A','n','s','k')
#define ID_MANA_REGEN_AURA MAKEFOURCC('A','a','r','m')
#define ID_BURNING_OIL MAKEFOURCC('A','b','o','f')
#define ID_BURNING_OIL_RESEARCH MAKEFOURCC('R','o','b','f')
#define BURNING_OIL_TICK_MS 1000u /* milliseconds; ground fire reacquisition and Burning Oil damage cadence */
#define BURNING_OIL_GROUND_EFFECT_COUNT 12u /* patches per impact; matches retail's scattered ground fire presentation */
#define BURNING_OIL_GROUND_EFFECT_ATTEMPTS 192u /* placement tries per impact; bounds deterministic non-overlap sampling */
#define LIQUID_FIRE_TICK_MS 1000
#define WAR_CLUB_HIT_RANGE 800.0f // world units to tree center; 1.29.2 took 800 and skipped 801 (#2345)

static uint32_t burning_oil_random(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static float burning_oil_random_unit(uint32_t *seed) {
    return (float)(burning_oil_random(seed) >> 8) * (1.0f / 16777216.0f);
}

static void burning_oil_spawn_ground_effects(edict_t *fire, uint32_t effect_code,
                                             vec2_t const *center, float radius) {
    vec2_t placed[BURNING_OIL_GROUND_EFFECT_COUNT];
    uint32_t seed, placed_count = 0, attempts = 0;
    float const min_spacing = MAX(12.0f, radius * 0.35f);
    if (!fire || !center || radius <= 0.0f) return;
    seed = fire->spawn_time ^ (fire->s.number * 2654435761u) ^ 0xB04F1A5Du;
    if (!seed) seed = 1;
    while (placed_count < BURNING_OIL_GROUND_EFFECT_COUNT &&
           attempts++ < BURNING_OIL_GROUND_EFFECT_ATTEMPTS) {
        float const angle = burning_oil_random_unit(&seed) * (2.0f * (float)M_PI);
        float const distance = sqrtf(burning_oil_random_unit(&seed)) * radius;
        vec2_t point = { center->x + cosf(angle) * distance,
                         center->y + sinf(angle) * distance };
        bool separated = true;
        FOR_LOOP(i, placed_count) {
            if (Vector2_distance(&placed[i], &point) < min_spacing) {
                separated = false;
                break;
            }
        }
        if (!separated) continue;
        if (!G_SpawnOwnedAbilityEffectAtPoint(fire, effect_code, WC3_EFFECT_EFFECT, 0, &point))
            continue;
        placed[placed_count++] = point;
    }
}

static abilityAliasRef_t burning_oil_ability(edict_t const *attacker) {
    abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)attacker, ID_BURNING_OIL);
    if (!ref.alias || !G_UnitAbilityResearchAvailable(attacker, ref.alias))
        return (abilityAliasRef_t){ 0, 0 };
    return ref;
}

bool S_BurningOilEnabled(edict_t const *attacker) {
    /* Fix (#2824): previously hardcoded ocat and literal Abof/Robf, disabling Burning Oil on
     * custom w3u Demolishers and custom w3a aliases. Research availability now governs both. */
    return burning_oil_ability(attacker).alias != 0;
}

cstring_t S_BurningOilMissileArt(edict_t const *attacker) {
    abilityAliasRef_t const ref = burning_oil_ability(attacker);
    return ref.alias ? G_AbilityEffectArt(ref.alias, WC3_EFFECT_MISSILE, 0) : NULL;
}

static void burning_oil_ground_think(edict_t *fire) {
    edict_t *source;
    uint32_t const level = fire ? MAX(1u, fire->resources) : 1;
    uint32_t const code = fire && fire->class_id ? fire->class_id : ID_BURNING_OIL;
    if (!fire || !fire->inuse || G_Time() >= fire->freetime) {
        if (fire && fire->inuse) {
            G_DestroyOwnedEffects(fire);
            G_FreeEdict(fire);
        }
        return;
    }
    source = S_SpellChannelOwner(fire);
    if (!source) {
        G_DestroyOwnedEffects(fire);
        G_FreeEdict(fire);
        return;
    }
    if (G_Time() < (uint32_t)MAX(0.0f, fire->wait)) return;
    fire->wait = (float)(G_Time() + BURNING_OIL_TICK_MS);
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && target != source &&
                  G_UnitTargetType(target) == TARG_GROUND &&
                  S_SpellAllowsAreaTarget(code, source, target) &&
                  Vector2_distance(&target->s.origin2, &fire->s.origin2) <=
                      fire->collision + MAX(0.0f, target->collision)) {
        cstring_t buff = S_SpellBuffId(code, level);
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(
            target, code, level, buff && strlen(buff) >= 4 ? buff : "Bbof",
            S_SpellDuration(code, level, false));
        if (status) {
            status->source = source;
            status->source_spawn_time = source->spawn_time;
            status->next_tick = G_Time() + BURNING_OIL_TICK_MS;
        }
    }
}

void S_BurningOilImpact(edict_t *attacker, vec2_t const *impact) {
    abilityAliasRef_t const ref = burning_oil_ability(attacker);
    edict_t *fire;
    uint32_t effect_code;
    float duration, radius;
    if (!impact || !ref.alias) return;
    duration = S_SpellDuration(ref.alias, ref.level, false);
    radius = S_SpellNumber(ref.alias, ABILITY_NUMBER_AREA, ref.level);
    if (duration <= 0.0f || radius <= 0.0f) return;
    fire = G_Spawn();
    if (!fire) return;
    fire->owner = attacker;
    G_AddChannel(fire)->owner_spawn_time = attacker->spawn_time;
    fire->class_id = ref.alias;
    fire->resources = ref.level;
    fire->s.origin2 = *impact;
    fire->s.origin.x = impact->x;
    fire->s.origin.y = impact->y;
    fire->collision = radius;
    fire->freetime = G_Time() + (uint32_t)(duration * 1000.0f);
    fire->wait = (float)G_Time();
    fire->think = burning_oil_ground_think;
    effect_code = G_AbilityEffectCode(ref.alias, ref.level);
    if (!effect_code) effect_code = ref.alias;
    /* Retail scatters multiple non-overlapping fire patches across the area.
     * Keep them owned by the gameplay area so expiry retires them together. */
    burning_oil_spawn_ground_effects(fire, effect_code, impact, radius);
    /* Artillery resolves at the end of an entity frame; apply the first fire
     * sample now so units already standing in the blast cannot be skipped. */
    burning_oil_ground_think(fire);
}

static void burning_oil_status_tick(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *source = S_SpellStatusSource(slot);
    uint32_t const code = slot && slot->source_ability ? slot->source_ability : ID_BURNING_OIL;
    float damage;
    if (!target || !slot || !source) { if (target && slot) unit_expirestatus(target, slot); return; }
    damage = MAX(0.0f, S_SpellData(code, slot->rank, 1));
    while (unit_status_take_due_tick(slot, BURNING_OIL_TICK_MS, G_Time())) {
        if (damage > 0.0f) S_SpellTickDamage(target, source, damage, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}


static bool unit_has_proc_ability(edict_t const *ent, abilityProc_t proc, bool require_research) {
    char name[5] = {0};
    if (!ent) return false;
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t alias;
            abilityitem_t item;
            if (strlen(token) != 4 || !G_ActorHasSkill((edict_t *)ent, token)) continue;
            alias = FS_SLKKey(token);
            item = S_AbilityItem(alias);
            if (item.ability && item.ability->proc == proc &&
                (!require_research || G_UnitAbilityResearchAvailable(ent, alias)))
                return true;
        }
    }
    FOR_LOOP(i, (ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0)) {
        uint32_t alias = ent->unit_state->overrides.added[i];
        abilityitem_t item;
        if (!alias) continue;
        memcpy(name, &alias, 4); item = S_AbilityItem(alias);
        if (G_ActorHasSkill((edict_t *)ent, name) && item.ability && item.ability->proc == proc &&
            (!require_research || G_UnitAbilityResearchAvailable(ent, alias)))
            return true;
    }
    FOR_LOOP(i, ent->unit_state ? MAX_HERO_ABILITIES : 0) {
        uint32_t alias = ent->unit_state->ranks[i].code;
        abilityitem_t item;
        if (!alias || !ent->unit_state->ranks[i].level) continue;
        item = S_AbilityItem(alias);
        if (item.ability && item.ability->proc == proc &&
            (!require_research || G_UnitAbilityResearchAvailable(ent, alias)))
            return true;
    }
    { uint32_t contained[32];
      uint32_t const n = S_SpellBookCollectContained(ent, contained, sizeof(contained) / sizeof(contained[0]));
      FOR_LOOP(i, n) {
          abilityitem_t const item = S_AbilityItem(contained[i]);
          if (item.ability && item.ability->proc == proc &&
              (!require_research || G_UnitAbilityResearchAvailable(ent, contained[i])))
              return true;
      }
    }
    return false;
}

/* An attack passive the attacker has, at its level, once its research is done; 0 without either. Fix (#3186): Liquid
 * Fire (Requires=Rolf) worked from the start. */
static uint32_t creep_on_hit_level(edict_t *attacker, uint32_t code) {
    uint32_t const level = G_UnitAbilityLevel(attacker, code);
    return level && G_UnitAbilityResearchAvailable(attacker, code) ? level : 0;
}

void S_CreepAttackOnHit(edict_t *attacker, edict_t *target) {
    uint32_t level;
    if (!attacker || !target || !S_SpellIsEnemy(attacker, target) || M_IsDead(target)) return;
    if ((level = creep_on_hit_level(attacker, ID_MIND_ROT)))
        target->mana.value = MAX(0.0f, target->mana.value - S_SpellData(ID_MIND_ROT, level, 1));
    if ((level = creep_on_hit_level(attacker, ID_LIQUID_FIRE)) && G_UnitIsStructure(target)) {
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(
            target, ID_LIQUID_FIRE, level, "Bliq", S_SpellDuration(ID_LIQUID_FIRE, level, false));
        if (status) {
            status->source = attacker;
            status->source_spawn_time = attacker->spawn_time;
            status->next_tick = G_Time() + LIQUID_FIRE_TICK_MS;
        }
    }
    /* Corrosive Breath does nothing at the hit: its research opens the Chimaera's siege attack (Recb, effect1=renw).
     * Fix (#3186): ours put Bcor and its green cloud on what it hit. 1.29.2 never does, researched or not, and deals no
     * damage over time (corrosive-done.j). */
}

static void liquid_fire_tick(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *source = S_SpellStatusSource(slot);
    float damage;

    if (!target || !slot || !source) {
        if (target && slot) unit_expirestatus(target, slot);
        return;
    }
    damage = MAX(0.0f, S_SpellData(ID_LIQUID_FIRE, slot->rank, 1));
    while (unit_status_take_due_tick(slot, LIQUID_FIRE_TICK_MS, G_Time())) {
        if (damage > 0.0f) S_SpellTickDamage(target, source, damage, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

float S_CreepAttackSpeedReduction(edict_t const *unit) {
    uint32_t level = unit ? G_UnitStatusLevel(unit, BUFF_LIQUID_FIRE) : 0;
    return level ? S_SpellData(ID_LIQUID_FIRE, level, 3) : 0.0f;
}

/* Death Damage AOE is physical damage: authored target classes/alliance apply,
 * while spell immunity/invisibility do not suppress an explosion. */
static bool death_damage_aoe_allows(uint32_t code, uint32_t ability_level, edict_t *source, edict_t *target) {
    abilityLevel_t const *row;
    cstring_t targets;
    bool structure;

    if (!source || !S_SpellIsAliveTarget(target) || target == source || S_UnitIsCycloned(target)) return false;
    row = G_AbilityLevel(code, ability_level);
    targets = row ? row->targs : NULL;
    if (!targets || !*targets) return S_SpellIsEnemy(source, target);

    uint32_t const mask = S_SpellTargetMask(targets);
    if (mask & BZ_TARG_BIT(TARG_NONE)) return false;

    structure = target->targtype == TARG_STRUCTURE || G_UnitIsBuilding(target->class_id);
    if ((mask & (BZ_TARG_BIT(TARG_AIR) | BZ_TARG_BIT(TARG_GROUND) | BZ_TARG_BIT(TARG_STRUCTURE))) &&
        !((mask & BZ_TARG_BIT(TARG_AIR)) && target->targtype == TARG_AIR) &&
        !((mask & BZ_TARG_BIT(TARG_GROUND)) && target->targtype == TARG_GROUND) &&
        !((mask & BZ_TARG_BIT(TARG_STRUCTURE)) && structure)) return false;
    if ((mask & BZ_TARG_BIT(TARG_ORGANIC)) && target->targtype == TARG_MECHANICAL) return false;
    if ((mask & BZ_TARG_BIT(TARG_MECHANICAL)) && target->targtype != TARG_MECHANICAL) return false;

    return S_ListAllowsSide(mask, source, target);
}

/* AIdm was the old tree/wall helper; retail Amnx/Adda now uses its own
 * Targets Allowed list for destructibles. Destructibles have no player
 * alliance, so only their authored target class participates here. */
static bool death_damage_aoe_allows_destructable(uint32_t code, uint32_t ability_level, edict_t const *target) {
    abilityLevel_t const *row;
    cstring_t targets;

    if (!target || !G_IsDestructable(target) || G_GetDestructable(target)->dead || G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE)) return false;
    row = G_AbilityLevel(code, ability_level);
    targets = row ? row->targs : NULL;
    if (!targets || !*targets) return false;
    uint32_t const mask = S_SpellTargetMask(targets);
    switch (target->targtype) {
    case TARG_TREE:       return (mask & BZ_TARG_BIT(TARG_TREE)) != 0;
    case TARG_WALL:       return (mask & BZ_TARG_BIT(TARG_WALL)) != 0;
    case TARG_DEBRIS:     return (mask & BZ_TARG_BIT(TARG_DEBRIS)) != 0;
    case TARG_BRIDGE:     return (mask & BZ_TARG_BIT(TARG_BRIDGE)) != 0;
    case TARG_DECORATION: return (mask & BZ_TARG_BIT(TARG_DECORATION)) != 0;
    default:              return false;
    }
}

static void death_damage_aoe_apply(edict_t *source, uint32_t code, uint32_t level, vec2_t const *origin) {
    float full_r = S_SpellData(code, level, 1), full_d = S_SpellData(code, level, 2);
    float part_r = S_SpellData(code, level, 3), part_d = S_SpellData(code, level, 4);
    if (!source || !origin || (full_d <= 0.0f && part_d <= 0.0f)) return;
    if (part_r < full_r) part_r = full_r;
    FILTER_EDICTS(target, death_damage_aoe_allows(code, level, source, target)) {
        float dist = Vector2_distance(&target->s.origin2, origin);
        float damage;
        if (dist > part_r) continue;
        damage = dist <= full_r ? full_d : part_d;
        if (damage > 0.0f) T_Damage(target, source, damage);
    }
    FILTER_EDICTS(target, death_damage_aoe_allows_destructable(code, level, target)) {
        float dist = Vector2_distance(&target->s.origin2, origin);
        float damage;
        if (dist > part_r) continue;
        damage = dist <= full_r ? full_d : part_d;
        if (damage > 0.0f) G_DestructableApplyDamage(target, source, damage);
    }
}

/* Delayed Amnx/Adda damage snapshots only the death position. Victims are
 * enumerated when Duration expires, preserving retail's fast-unit escape. */
void death_damage_aoe_think(edict_t *thinker) {
    edict_t *source;
    uint32_t code, level;

    if (!thinker || !thinker->inuse) return;
    if (G_Time() < thinker->freetime) return;
    source = S_SpellChannelOwner(thinker);
    if (!source) source = thinker;
    code = thinker->class_id;
    level = MAX(1u, (uint32_t)thinker->wait);
    death_damage_aoe_apply(source, code, level, &thinker->s.origin2);
    G_FreeEdict(thinker);
}

static void death_damage_aoe(edict_t *ent, uint32_t code) {
    uint32_t level;
    float delay;
    edict_t *thinker;

    if (!ent || !code) return;
    level = MAX(1u, G_UnitAbilityLevel(ent, code));
    delay = S_SpellDuration(code, level, false);
    if (delay <= 0.0f) {
        death_damage_aoe_apply(ent, code, level, &ent->s.origin2);
        return;
    }

    thinker = G_Spawn();
    if (!thinker) {
        /* HACK: edict exhaustion leaves no timer entity; resolve damage now rather than lose the death effect. */
        fprintf(stderr, "WC3 death AOE: no thinker for ability %c%c%c%c on unit %u; resolving immediately\n",
                (char)(code & 255), (char)((code >> 8) & 255), (char)((code >> 16) & 255), (char)(code >> 24), ent->s.number);
        death_damage_aoe_apply(ent, code, level, &ent->s.origin2);
        return;
    }
    thinker->owner = ent;
    G_AddChannel(thinker);
    G_GetChannel(thinker)->owner_spawn_time = ent->spawn_time;
    thinker->class_id = code;
    thinker->wait = (float)level;
    thinker->s.origin2 = ent->s.origin2;
    thinker->s.player = ent->s.player;
    thinker->freetime = G_Time() + (uint32_t)(delay * 1000.0f);
    thinker->think = death_damage_aoe_think;
}

BZ_ABILITY_PROC(CAbilityDeathDamageAoe) {
    if (msg == A_DEATH) { death_damage_aoe(ent, call && call->item ? call->item->code : ID_DEATH_DAMAGE_AOE); return true; }
    return CAbilityPassive(ent, msg, call);
}
BZ_ABILITY_PROC(CAbilityMindRot) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityLiquidFire) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        liquid_fire_tick(ent, call->status.slot);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        unit_expirestatus(ent, call->status.slot);
        return true;
    }
    return CAbilityPassive(ent, msg, call);
}
BZ_ABILITY_PROC(CAbilityCorrosiveBreath) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityLightningAttack) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityBash) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityFeedback) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityCleavingAttack) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityPulverize) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySpiked) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityHardenedSkin) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityAuraRegenMana) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityResistantSkin) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityCreepAura) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityReincarnation) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityItemReincarnation) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityTrueSight) {
    if (msg == A_UNIT_INIT && call->item->code == MAKEFOURCC('A','t','r','u')) S_DetectorBirth(ent);
    return CAbilityPassive(ent, msg, call);
}
/* Destroyer Absorb Mana: target-owned mana moves to the caster only when
 * the homing missile reaches a still-eligible friendly unit. */
static bool absorb_mana_validate(edict_t *caster, edict_t *target, uint32_t code) {
    return caster && target && target != caster && S_SpellIsAliveTarget(target) &&
        S_SpellIsFriend(caster, target) && S_SpellAllowsTarget(code, caster, target) &&
        caster->mana.max_value > caster->mana.value && target->mana.value > 0.0f;
}

static void absorb_mana_transfer(edict_t *caster, edict_t *target, uint32_t code) {
    uint32_t level;
    float capacity, quantity;
    if (!absorb_mana_validate(caster, target, code)) return;
    level = S_SpellLevel(caster, code);
    capacity = MAX(0.0f, caster->mana.max_value - caster->mana.value);
    quantity = S_SpellData(code, level, 2);
    if (quantity <= 0.0f) return;
    quantity = MIN(quantity, MIN(target->mana.value, capacity));
    target->mana.value -= quantity;
    caster->mana.value += quantity;
    G_InvalidateUnitInfoPanel(target);
    G_InvalidateUnitInfoPanel(caster);
}

static void absorb_mana_missile_hit(edict_t *missile) {
    edict_t *caster = S_SpellProjectileOwner(missile);
    edict_t *target = S_SpellProjectileTarget(missile);
    if (caster && !M_IsDead(caster) && target)
        absorb_mana_transfer(caster, target, missile->class_id);
    /* The authored Death sequence contains the impact sound event. Retain
     * the projectile as presentation only after the transfer has resolved. */
    if (!G_StartProjectileDeathPresentation(missile)) G_FreeEdict(missile);
}

static umove_t absorb_mana_missile_move = { "stand", NULL, absorb_mana_missile_hit, CAbilityAbsorb };

BZ_ABILITY_PROC(CAbilityAbsorb) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    edict_t *target;
    /* spell_approach_range uses the same union slot as target and deliberately
     * invokes the proc with no caster. Do not interpret that float as a pointer. */
    if (msg == A_SPELL_APPROACH_RANGE) return true;
    target = call && call->target && call->target->type == SPELL_TARGET_UNIT ?
        call->target->entity : NULL;
    switch (msg) {
    case A_VALIDATE: return absorb_mana_validate(ent, target, code);
    case A_EXECUTE: {
        cstring_t value;
        float speed;
        edict_t *missile;
        if (!absorb_mana_validate(ent, target, code)) return false;
        value = S_SpellString(code, "Missilespeed", 0);
        speed = value ? (float)atof(value) : 1500.0f;
        missile = S_SpawnUnitTargetSpellMissile(ent, code, target,
                         speed > 0.0f ? speed : 1500.0f, &absorb_mana_missile_move);
        if (!missile) {
            absorb_mana_transfer(ent, target, code);
            G_PlayAbilityEffectSound(code, &ent->s.origin2);
        }
        /* With authored missile art, the MDX Birth event owns AbsorbMana.wav;
         * a second game-side sound would duplicate it. */
        return true;
    }
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}
BZ_ABILITY_PROC(CAbilityChaos) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySpiderAttack) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityMagicImmunity) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityEngineeringUpgrade) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityDemolish) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityFactory) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityRevenge) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityGhost) {
    switch (msg) {
    case A_UNIT_INIT:
    case A_ENABLE:
    case A_LEVEL_CHANGED:
        if (ent) ent->runtime.flags |= UNIT_BALANCE_GHOST_INVISIBLE;
        return true;
    case A_DISABLE:
    case A_UNIT_REMOVE:
        if (ent) ent->runtime.flags &= ~UNIT_BALANCE_GHOST_INVISIBLE;
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}

/* Ghost (Visible) keeps its distinct Warcraft ability class.  Its exact
 * asymmetric collision/building-blocking policy remains intentionally
 * separate until that retail behavior is pinned down. */
/* Ghost (Visible), on the wards and any unit a map gives it: other units walk through its holder, and with Does Not
 * Block Buildings (DataB) a building can be placed over it, as measured in 1.29.2 (invisibility.md). Immune to Morph
 * Effects (DataA) changed nothing measurable: Polymorph and Hex took its holder. It did nothing before. */
BZ_ABILITY_PROC(CAbilityGhostVisible) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_UNIT_INIT:
    case A_ENABLE:
    case A_LEVEL_CHANGED:
        if (!ent) return true;
        ent->runtime.flags |= UNIT_BALANCE_GHOST_VISIBLE;
        if (code && S_SpellData(code, S_SpellLevel(ent, code), 2) != 0.0f)
            ent->runtime.flags |= UNIT_BALANCE_NO_BUILD_BLOCK;
        else
            ent->runtime.flags &= ~UNIT_BALANCE_NO_BUILD_BLOCK;
        return true;
    case A_DISABLE:
    case A_UNIT_REMOVE:
        if (ent) ent->runtime.flags &= ~(UNIT_BALANCE_GHOST_VISIBLE | UNIT_BALANCE_NO_BUILD_BLOCK);
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}
BZ_ABILITY_PROC(CAbilityEthereal) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityScout) {
    if (msg == A_EXECUTE) {
        spellTarget_t const target = call && call->target ? *call->target :
            MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
        /* The cast's own row: a map's copy of Scout summoned the stock Owl (found by the sweep of #3110). */
        S_SummonAbilityUnits(ent, call && call->item ? call->item->code : MAKEFOURCC('A', 'E', 's', 't'), &target);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
BZ_ABILITY_PROC(CAbilityBallsOfFire) {
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        burning_oil_status_tick(ent, call->status.slot);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        unit_expirestatus(ent, call->status.slot);
        return true;
    }
    return CAbilityPassive(ent, msg, call);
}
/* Pillage (Asal): the passive handler itself never polls; actual primary-hit
 * damage calls here from T_DamageInternal after mitigation and Spirit Link.
 * DataA=Sal1 salvage ratio; DataB=Sal2 accumulated HP per award step.
 * A separate ledger on each building keeps attackers/players independent and
 * survives save/load through the component pool. */
#define ID_PILLAGE MAKEFOURCC('A','s','a','l')

static bool pillage_allows_target(edict_t *attacker, edict_t *target, uint32_t alias, uint32_t rank) {
    abilityLevel_t const *row = G_AbilityLevel(alias, rank);
    cstring_t mask = row ? row->targs : NULL;
    uint32_t const bits = mask ? S_SpellTargetMask(mask) : 0;
    if (bits & BZ_TARG_BIT(TARG_NONE)) return false;
    /* A list that names no side means enemies here. */
    return S_SpellIsEnemy(attacker, target) ? S_ListAllowsSide(bits, attacker, target)
                                            : (bits & S_TargetSides(attacker, target)) != 0;
}

/* Convert double-precision fractional entitlements into integral transactions.
 * Payout is bounded so malicious custom data cannot overflow the player state. */
static void pillage_credit(player_t *player, uint32_t resource, double *remainder, double gained) {
    int32_t whole;
    if (!isfinite(gained) || gained <= 0.0) return;
    *remainder += gained;
    if (!isfinite(*remainder)) { *remainder = 0.0; return; }
    if (*remainder < 1.0) return;
    /* G_CreditTaxedGain adds a signed player stat. Do not overflow the
     * resource counter when a map authors extreme building costs/ratios. */
    whole = (int32_t)MIN(floor(*remainder + 1e-9),
                         (double)MAX(0, INT32_MAX - MAX(0, player->stats[resource])));
    if (whole <= 0) return;
    *remainder -= whole;
    /* #2139: not mined gold (upkeep-gains.j), and 1.29.2 shows no "+N" for it (input-gain-text.j). Ours did both. */
    G_CreditTaxedGain(player, resource, whole);
}

void S_PillageOnAttackDamage(edict_t *attacker, edict_t *target, float health_removed) {
    abilityAliasRef_t ability;
    gameClient_t *client;
    pillage_t *ledger;
    UnitBalance_t const *building;
    double step, ratio, completed, hp;
    uint32_t owner;

    if (!attacker || !target || health_removed <= 0.0f || !target->inuse ||
        !G_UnitIsStructure(target) || G_GetConstruction(target) || !target->data.UnitBalance ||
        target->health.max_value <= 0.0f || M_IsDead(target) ||
        G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE)) return;
    owner = attacker->s.player;
    if (owner >= MAX_PLAYERS || !(client = G_GetPlayerClientByNumber(owner)) ||
        client->ps.number != owner) return;
    ability = S_ResolveAbilityAlias(attacker, ID_PILLAGE);
    if (!ability.alias || !ability.level || !G_IsUnitAbilityAvailable(attacker, ability.alias) ||
        !G_UnitAbilityResearchAvailable(attacker, ability.alias) ||
        !pillage_allows_target(attacker, target, ability.alias, ability.level)) return;
    building = target->data.UnitBalance;
    if (building->goldCost <= 0 && building->lumberCost <= 0) return;
    ratio = (double)S_SpellData(ability.alias, ability.level, 1);
    step = (double)S_SpellData(ability.alias, ability.level, 2);
    if (!isfinite(ratio) || ratio <= 0.0 || !isfinite(step) || step <= 0.0) return;
    if (!(ledger = G_AddPillage(target))) return;

    /* DataB is a damage threshold, not a per-hit multiplier. Retain sub-step
     * HP independently for each recipient, even when another unit repairs or
     * a non-Pillage source damages the same building. */
    hp = ledger->damage_remainder[owner] + health_removed;
    completed = floor(hp / step + 1e-9);
    if (completed < 1.0) { ledger->damage_remainder[owner] = hp; return; }
    ledger->damage_remainder[owner] = hp - completed * step;
    hp = completed * step / (double)target->health.max_value;
    if (building->goldCost > 0)
        pillage_credit(&client->ps, PLAYERSTATE_RESOURCE_GOLD, &ledger->gold_remainder[owner], building->goldCost * ratio * hp);
    if (building->lumberCost > 0)
        pillage_credit(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, &ledger->lumber_remainder[owner], building->lumberCost * ratio * hp);
}

BZ_ABILITY_PROC(CAbilitySalvage) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityTreeOfLife) {
    uint32_t const ability = MAKEFOURCC('A','t','o','l');
    switch (msg) {
    case A_UNIT_INIT:
    case A_ENABLE:
        /* Type transforms re-run A_UNIT_INIT on the retained edict. Rebuild
         * the three authored attachments so their animation properties match
         * the new Tree tier. */
        G_DestroyStatusEffectTarget(ability, ent);
        G_SpawnStatusEffectTarget(ability, ent, "origin");
        return true;
    case A_DISABLE:
    case A_DEATH:
    case A_UNIT_REMOVE:
        G_DestroyStatusEffectTarget(ability, ent);
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}
/* War Club is a per-unit alternate weapon, not a temporary modification of
 * shared unit data. The stock club lasts for fifteen committed swings. */
#define WAR_CLUB_STRIKES 15u // committed attacks; stock War Club expires after fifteen Attack 2 hits

bool S_WarClubActive(edict_t const *unit) {
    return unit && unit->unit_state && unit->unit_state->war_club_attacks_remaining > 0;
}

void S_WarClubClear(edict_t *unit) {
    if (!unit || !unit->unit_state || !S_WarClubActive(unit)) return;
    unit->unit_state->war_club_ability = 0;
    unit->unit_state->war_club_attacks_remaining = 0;
    unit->s.image = unit->unit_state->war_club_previous_image;
    unit->unit_state->war_club_previous_image = 0;
    G_AddUnitAnimationProperties(unit, "upgrade", false);
    G_InvalidateUnitInfoPanel(unit);
}

void S_WarClubEquip(edict_t *unit, uint32_t ability) {
    if (!unit || !unit->unit_state || !ability || M_IsDead(unit) ||
        unit->unit_state->attack2.type == ATK_NONE) return;
    unit->unit_state->war_club_ability = ability;
    unit->unit_state->war_club_attacks_remaining = WAR_CLUB_STRIKES;
    unit->unit_state->war_club_previous_image = unit->s.image;
    G_AddUnitAnimationProperties(unit, "upgrade", true);
    G_InvalidateUnitInfoPanel(unit);
}

void S_WarClubConsumeAttack(edict_t *unit) {
    if (!S_WarClubActive(unit)) return;
    /* Keep the final hit's attack profile until it has resolved, then
     * retire the presentation and return to Attack 1 for the next swing. */
    if (unit->unit_state->war_club_attacks_remaining == 1) S_WarClubClear(unit);
    else unit->unit_state->war_club_attacks_remaining--;
}

static bool war_club_tree(edict_t const *tree) {
    destructable_t *state;
    if (!tree || !tree->inuse || !G_IsDestructable(tree) || tree->targtype != TARG_TREE ||
        G_UnitHasFlag(tree, UNIT_FLAG_INVULNERABLE) || (tree->s.renderfx & RF_HIDDEN))
        return false;
    state = G_GetDestructable((edict_t *)tree);
    return state && !state->dead && tree->health.value > 0.0f;
}

/* A hit made both armed and disarmed computer Giants issue grabtree in the damage tick, even without an AI
 * script. The old 500 cutoff missed distant trees and let the Giant pick nearby ones through fog (#2345). */
static bool war_club_hit(edict_t *unit, edict_t *attacker, uint32_t code) {
    if (!unit->unit_state || !attacker || !G_UnitAbilityLevel(unit, code) || S_WarClubActive(unit) ||
        (unit->aiflags & AI_ILLUSION) || G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || S_SpellPendingCode(unit) ||
        G_GetCurrentOrderId(unit) || !S_SpellIsEnemy(unit, attacker)) return false;
    gameClient_t const *client = G_GetPlayerClientByNumber(unit->s.player);
    if (!client || client->jass.controller != 1) return false; /* MAP_CONTROL_COMPUTER */
    float reach = WAR_CLUB_HIT_RANGE;
    edict_t *nearest = NULL;
    FILTER_EDICTS(tree, tree->targtype == TARG_TREE && war_club_tree(tree)) {
        float const distance = Vector2_distance(&unit->s.origin2, &tree->s.origin2);
        if (distance > reach || !G_FowPointIsVisible(unit->s.player, &tree->s.origin2)) continue;
        nearest = tree;
        reach = distance;
    }
    return nearest && unit_issuetargetorder(unit, "grabtree", nearest);
}

/* No magic/area damage is applied to the tree. Destructable death owns
 * navigation, triggers, loot and the regular tree-fall presentation. */
BZ_ABILITY_PROC(CAbilityGrabTree) {
    uint32_t code = call && call->item ? call->item->code : 0;
    bool const has_target = msg == A_VALIDATE || msg == A_EXECUTE;
    edict_t *tree = has_target && call && call->target && call->target->type == SPELL_TARGET_UNIT ?
                    call->target->entity : NULL;
    if (msg == A_DAMAGED) return war_club_hit(ent, call->entity, code);
    if (msg == A_SPELL_TARGET_MODE) {
        if (call) ((abilityCall_t *)call)->spell_entity_target_mode = true;
        return true;
    }
    if (msg == A_SPELL_APPROACH_RANGE) return true;
    if (msg == A_ISSUED_TARGET_ORDER) {
        if (!call || !call->order ||
            (strcmp(call->order, "smart") && strcmp(call->order, "grabtree")))
            return ABILITY_ORDER_UNHANDLED;
        if (!war_club_tree(call->entity))
            return strcmp(call->order, "smart") ? ABILITY_ORDER_REJECTED : ABILITY_ORDER_UNHANDLED;
        if (!code || !ent || !G_UnitAbilityLevel(ent, code) || S_WarClubActive(ent))
            return strcmp(call->order, "smart") ? ABILITY_ORDER_REJECTED : ABILITY_ORDER_UNHANDLED;
        return S_IssueUnitTargetSpell(ent, code, call->entity) ?
               ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
    }
    if (msg == A_VALIDATE) {
        return ent && !M_IsDead(ent) && !S_WarClubActive(ent) &&
               ent->unit_state && ent->unit_state->attack2.type != ATK_NONE &&
               war_club_tree(tree);
    }
    if (msg == A_EXECUTE) {
        if (!code || !ent || !tree || S_WarClubActive(ent) ||
            ent->unit_state->attack2.type == ATK_NONE || !war_club_tree(tree)) return false;
        if (!G_KillDestructable(tree, ent)) return false;
        S_WarClubEquip(ent, code);
        if (S_WarClubActive(ent)) {
            if (tree->s.image) ent->s.image = tree->s.image;
        }
        return S_WarClubActive(ent);
    }
    if (msg == A_DISABLE || msg == A_DEATH || msg == A_UNIT_REMOVE) {
        if (ent && S_WarClubActive(ent)) {
            /* A different derived ability must not clear its peer's club. */
            if (msg != A_DISABLE || ent->unit_state->war_club_ability == code)
                S_WarClubClear(ent);
        }
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}
BZ_ABILITY_PROC(CAbilityDetector) {
    if (msg == A_UNIT_INIT && call->item->code == MAKEFOURCC('A','d','t','1')) S_DetectorBirth(ent);
    return CAbilityPassive(ent, msg, call);
}
BZ_ABILITY_PROC(CAbilityMagicSentry) {
    if (msg == A_UNIT_INIT) S_DetectorBirth(ent);
    switch (msg) {
    case A_UNIT_INIT:
    case A_ENABLE:
        S_UpdateMagicSentryPresentation(ent);
        return true;
    case A_DISABLE:
    case A_DEATH:
    case A_UNIT_REMOVE:
        S_RemoveMagicSentryPresentation(ent);
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}
BZ_ABILITY_PROC(CAbilityDrunkenBrawler) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySellItem) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilitySellUnit) { return CAbilityPassive(ent, msg, call); }

bool S_UnitIsResistant(edict_t const *unit) {
    if (G_UnitIsHero(unit)) return true;
    /* Fix (#2824): previously gated Rers research only on literal emtg/Arsk, letting custom w3u
     * Mountain Giants bypass Rers. Check each owned Resistant Skin ability's research gate. */
    return unit_has_proc_ability(unit, CAbilityResistantSkin, true);
}

BZ_ABILITY_PROC(CAbilitySlowAura) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityCommandAura) { return CAbilityPassive(ent, msg, call); }
BZ_ABILITY_PROC(CAbilityWarDrums) { return CAbilityPassive(ent, msg, call); }

float S_FeedbackDamage(edict_t *attacker, edict_t *target, float damage) {
    abilityAliasRef_t ref;
    uint32_t slot;
    if (!attacker || !target) return damage;
    ref = S_ResolveAbilityAlias(attacker, ID_FEEDBACK);
    if (!ref.alias) ref = S_ResolveAbilityAlias(attacker, ID_FEEDBACK_TOWER);
    if (!ref.alias || !G_UnitAbilityResearchAvailable(attacker, ref.alias) ||
        S_UnitSpellImmune(target) || target->mana.value <= 0.0f) return damage;
    /* A splash, bounce or line attack never burned the primary's mana in the firing range. */
    if (S_AttackHasArea(S_AttackWeapon(attacker, target)->weapon)) return damage;
    slot = G_UnitIsHero(target) ? 3 : 1;
    { float drained = MIN(target->mana.value, S_SpellData(ref.alias, ref.level, slot));
      target->mana.value -= drained;
      return damage + drained * S_SpellData(ref.alias, ref.level, slot + 1);
    }
}

float S_HardenedSkinDamage(edict_t *target, float damage) {
    abilityAliasRef_t ref;
    /* Fix (#2088): a paused unit loses Hardened Skin. 1.29.2 (paused-defences.j): a Footman's 12-13 took 18-19.5
     * off a paused Mountain Giant with it researched, 1.5-4.5 off the unpaused one; ours reduced both. */
    if (!target || damage <= 0.0f || G_UnitHasFlag(target, UNIT_FLAG_PAUSED)) return damage;
    /* Fix (#2824): resolve any Hardened Skin alias (Assk, Ansk, custom w3a) and always honor its
     * authored checkDep/Requires gate rather than gating only literal emtg (measured in 1.29.2). */
    ref = S_ResolveAbilityAlias(target, ID_HARDENED_SKIN);
    if (!ref.alias) ref = S_ResolveAbilityAlias(target, ID_HARDENED_SKIN_NAGA);
    if (!ref.alias || !G_UnitAbilityResearchAvailable(target, ref.alias)) return damage;
    if ((float)(G_Rand() % 100) >= S_SpellData(ref.alias, ref.level, 1)) return damage;
    /* Fix (#2186): the floor replaces only a hit the reduction eats whole. 1.29.2 (hardened-skin-floor.j, 12 off and
     * at least 3): 1 and 12 left 3, 12.5 left 0.5, 13 left 1, 14.9 left 2.9; ours floored with MAX (13 -> 3). */
    return damage > S_SpellData(ref.alias, ref.level, 3)
        ? damage - S_SpellData(ref.alias, ref.level, 3) : S_SpellData(ref.alias, ref.level, 2);
}

/* Fix (#3084): a hit by the unit's own player passes Hardened Skin by, an ally's does not (1.29.2, grace-stack.j); every
 * attack lost the 12. */
float S_HardenedSkinHit(edict_t *target, edict_t const *source, float damage) {
    if (source && source->s.player == target->s.player) return damage;
    return S_RatedSkin(target, source, S_HardenedSkinDamage(target, damage));
}
