/*
 * s_attack.c — Attack ability and projectile system.
 *
 * Implements the CAbilityAttack ability used by all combat units.  Handles both
 * melee and ranged (missile) attack styles, each with a damage phase and a
 * cooldown phase driven by the umove_t state machine.
 *
 * Ranged attacks spawn a projectile entity via fire_rocket().  The projectile
 * is a regular server entity with MOVETYPE_FLYMISSILE; each frame g_phys.c
 * advances it toward its target until it hits, at which point T_Damage() is
 * called and the entity is freed.
 *
 * T_Damage() is also the central damage resolution function: it reduces
 * health, triggers counter-attacks, and calls the die() callback when a unit
 * is killed.
 */
#include "s_skills.h"
#include "s_disease_cloud.h"
#include "s_item_procs.h"
#include "s_move_crowd.h"
#include "s_hit_clock.h"
#include "s_ai_stance.h"
#include "s_attack_bonus.h"
#include "attack_lost.h"
#include "../core/g_footprint.h"
#include "../g_tournament.h"
#include "../ai/bot_defend.h"
#include "../ai/bot_hit.h"
#include "../ai/bot_spawn_guard.h"
#include "../ai/bot_threat.h"
#include "../core/g_event_order.h"
#include "../units/creep_camp.h"
#include "../units/death_timing.h"
#include "../units/moving_building.h"
#include "../units/script_order.h"

void attack_walk(edict_t *ent);
void attack_melee(edict_t *ent);
void attack_melee_cooldown(edict_t *ent);
void attack_ranged(edict_t *ent);
void attack_ranged_cooldown(edict_t *ent);
void order_attack(edict_t *self, edict_t *target);
/* Who chose an attack's target, for order_attack_internal: a player's or script's order, or the unit itself by
 * acquisition or by answering a hit. Only the unit's own choices fire EVENT_UNIT_ACQUIRED_TARGET (#1216). */
typedef enum { ATTACK_ORDERED, ATTACK_ACQUIRED, ATTACK_RETALIATION } attackOrigin_t;
static void order_attack_internal(edict_t *self, edict_t *target, attackOrigin_t origin);

static void ai_melee_cooldown(edict_t *ent);
static void ai_ranged_cooldown(edict_t *ent);
static bool attack_target_out_of_range(edict_t *ent);
static bool attack_target_out_of_base_range(edict_t *ent);
static bool attack_target_out_of_swing_range(edict_t *ent);
static bool attack_target_too_close(edict_t *ent);
static bool attack_is_cooling_down(edict_t const *ent);
static bool attack_cooldown_elapsed(edict_t *ent);
static bool attack_swing_again(edict_t *ent, void (*start)(edict_t *));
static float attack_speed_divisor(edict_t *self);
static void attack_set_backswing_deadline(edict_t *ent);
static float attack_backswing_remaining(edict_t const *ent);
static bool attack_holds_backswing(edict_t const *ent);
static bool attack_winding_up(edict_t const *ent);
static void attack_melee_end(edict_t *ent);
static void attack_ranged_end(edict_t *ent);
static umove_t attack_move_melee_cooldown;
static umove_t attack_move_ranged_cooldown;

#define ID_MEAT_WAGON MAKEFOURCC('u','m','t','w')
#define ID_MEAT_WAGON_IMPACT MAKEFOURCC('u','m','t','i')
#define ID_PLAGUE_TOSS MAKEFOURCC('A','p','t','s')
#define LIGHTNING_ATTACK_ABILITY MAKEFOURCC('A','l','i','t')
#define NEGATIVE_ARMOR_CAP 20.0f // armor points; 1.29.2 counted -30 armor as -20 (#1669); caps the damage bonus
#define ATTACK_POST_HIT_MIN_MS 20u // ms after a nonzero damage point before another swing (1.29.2 td-wave.j)
#define ID_ORB_OF_VENOM MAKEFOURCC('o','v','e','n')
#define ID_POISON_ORB_ABILITY MAKEFOURCC('A','p','o','2')
#define ID_ORB_OF_SLOW MAKEFOURCC('o','s','l','o')
#define ID_ORB_SLOW_ABILITY MAKEFOURCC('A','I','s','b')
#define ATTACK_HELD_HIT_BACK 300.0f // world units; 299-300 in tsc5.j/tsc9.j, 300 in flee-distance.j; how far a held or unarmed unit's hit attack-moves it (S_AttackHitBack)

/* Any carried orb whose AbilityData DataE1 == 2 (Enabled Attack Index = 2,
 * retail Iob5 on AIfb/AIcb/AIll/AIob/AIpb/AIzb/AIsb/AIdf) or legacy oven/oslo
 * grants a melee-only carrier a ranged air attack derived from Attack 1. */
static uint32_t carried_air_orb_ability(edict_t const *unit, uint32_t *item_id_out) {
    if (!unit || !G_InventoryCanUseItems((edict_t *)unit)) return 0;
    FOR_LOOP(i, FIRST_BAG) {
        edict_t *item = G_InventoryItem((edict_t *)unit, i);
        cstring_t abilities;
        if (!item) continue;
        abilities = G_ItemAbilityList(item);
        if (abilities) {
            PARSE_LIST(abilities, name, parse_segment) {
                uint32_t const code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
                if (code && (int)S_SpellData(code, 1, 5) == 2) {
                    if (item_id_out) *item_id_out = item->class_id;
                    return code;
                }
            }
        }
        if (item->class_id == ID_ORB_OF_VENOM) {
            if (item_id_out) *item_id_out = item->class_id;
            return ID_POISON_ORB_ABILITY;
        }
        if (item->class_id == ID_ORB_OF_SLOW) {
            if (item_id_out) *item_id_out = item->class_id;
            return ID_ORB_SLOW_ABILITY;
        }
    }
    return 0;
}

static bool authored_attack_can_hit_air(edict_t const *unit) {
    if (!unit || !unit->unit_state) return false;
    return (S_UnitAttackSlotEnabled(unit, 0) &&
            (unit->unit_state->attack1.targetsAllowed & WC3_TARGET_FLAG_AIR)) ||
           (S_UnitAttackSlotEnabled(unit, 1) &&
            (unit->unit_state->attack2.targetsAllowed & WC3_TARGET_FLAG_AIR));
}

static unitAttack_t const *orb_air_attack(edict_t const *unit) {
    static unitAttack_t profile;
    uint32_t item_id = 0, orb_code;
    cstring_t missile_art;

    if (!unit || !unit->unit_state || authored_attack_can_hit_air(unit) ||
        unit->unit_state->attack1.type == ATK_NONE) return NULL;
    orb_code = carried_air_orb_ability(unit, &item_id);
    if (!orb_code) return NULL;
    profile = unit->unit_state->attack1;
    profile.weapon = WPN_MISSILE;
    profile.targetsAllowed = WC3_TARGET_FLAG_AIR;
    missile_art = G_AbilityEffectArt(orb_code, WC3_EFFECT_MISSILE, 0);
    if (!missile_art || !*missile_art) {
        missile_art = item_id == ID_ORB_OF_VENOM
            ? "Abilities\\Spells\\Items\\OrbVenom\\OrbVenomMissile.mdl"
            : "Abilities\\Weapons\\ZigguratFrostMissile\\ZigguratFrostMissile.mdx";
    }
    profile.projectile.model = G_RegisterModel(missile_art);
    profile.projectile.arc = 0.0f;
    if (profile.projectile.speed <= 0.0f) profile.projectile.speed = 900.0f;
    return &profile;
}

/* Alit draws a bolt for an attack, and its target art: a weapon's with a missile as it fires and instead of the missile
 * (throw_missile), any other's as it hits. It changes neither the attack roll nor the damage. The bolt lasts DataB
 * ("Lit2", 0.25 s). False when the attacker has no Alit.
 * Fix (#3165), measured with tools/parity/probes/input-lightning-ground.j: ours drew it from feet to feet when the hit
 * landed, after the missile had flown. */
static bool attack_lightning_effect(edict_t *attacker, edict_t *target, abilityAliasRef_t const *bolt) {
    gLightning_t *lightning;
    uint32_t effect;
    if (!bolt->level) return false;
    effect = G_AbilityLightningId(bolt->alias, 0);
#if BZ_COMPAT_WORKAROUNDS
    /* Stock RoC/TFT neutral attack-passive rows do not author a LightningEffect
     * list. Use the stock primary lightning ribbon for those rows. */
    if (!effect) effect = MAKEFOURCC('C','L','P','B');
#endif
    if (!effect) return false;
    lightning = G_LightningAdd(&(lightningAddParams_t){
        .effect_id = effect, .source = &attacker->s.origin, .target = &target->s.origin, .color = COLOR32_WHITE,
        .duration_ms = G_LightningMs(S_SpellData(bolt->alias, bolt->level, 2)), .fade_ms = LIGHTNING_FADE_MS,
    });
    if (lightning) lightning->launch = true;
    G_LightningAttach(lightning, attacker, target);
    G_SpawnAbilityEffectTarget(bolt->alias, WC3_EFFECT_TARGET, 0, target, NULL, true);
    return true;
}

static void artillery_spawn_meat_wagon_impact(edict_t *attacker, vec2_t const *impact) {
    UnitProfile_t const *profile;
    edict_t *effect;
    animation_t const *death;
    if (!attacker || attacker->class_id != ID_MEAT_WAGON) return;
    profile = attacker->data.UnitProfile ? attacker->data.UnitProfile : G_UnitProfile(attacker->class_id);
    if (!profile || !profile->attack[0].art || !*profile->attack[0].art) return;
    effect = G_SpawnModelEffect(profile->attack[0].art, impact, NULL, NULL, true);
    if (!effect) return;
    effect->summon_ability = ID_MEAT_WAGON_IMPACT;
    death = G_GetAnimation(effect->s.model, "Death");
    if (death && death->interval[1] > death->interval[0]) {
        effect->animation = death;
        effect->s.frame = death->interval[0];
    }
}

/* Fix (#3024): the shot left only the ward's model, which infected nobody. 1.29.2 leaves the Plague Ward itself, with
 * no SUMMON event (tools/parity/probes/disease-cloud-carrier.j, lane 31). Any wagon with Apts does, custom ones too
 * (#2824). */
static void artillery_leave_plague_ward(edict_t *attacker, vec2_t const *impact) {
    abilityAliasRef_t const ref = S_ResolveAbilityAlias(attacker, ID_PLAGUE_TOSS);
    if (ref.alias && G_IsUnitAbilityAvailable(attacker, ref.alias) && G_UnitAbilityResearchAvailable(attacker, ref.alias))
        S_PlagueWardAt(attacker, ref, impact);
}

typedef struct {
    edict_t *target;
    vec2_t const *fixed_target;
    vec3_t start;
    vec3_t dir;
    uint32_t speed;
    uint32_t model;
    uint32_t damage;
    uint32_t attack_type;
    uint32_t arrow_ability;
    uint32_t arrow_level;
    unitAttack_t const *attack;
    uint32_t area_targets;
    /* Aline's researched follow-through is snapshotted only for normal
     * attacks. Explicit Attack Ground must never inherit it. */
    bool impaling_line;
    bool tree_attack_allowed;
    bool allow_destroyer_orb;
}  rocketDesc_t;

/* The weapsOn mask a unit has now: its type's row, replaced by a researched renw, War Club's Attack 2 or an Ancient's
 * form. Combat (S_UnitAttackSlotEnabled) and the info panel's damage blocks both read it, so they cannot disagree;
 * the panel read the type's static row, so a Flying Machine showed one attack after Flying Machine Bombs. */
uint32_t S_UnitWeaponsOn(edict_t const *attacker) {
    uint32_t enabled;
    /* A unit whose Aatk a script removed has no weapon at all (tools/parity/probes/remove-attack.j): it neither
     * acquires, retaliates nor attacks on order. */
    if (!attacker || !attacker->unit_state || G_ActorSkillRemoved(attacker, BZ_AATK)) return 0;
    enabled = attacker->data.UnitWeapons ? attacker->data.UnitWeapons->attacksEnabled : 0;
    /* A researched renw upgrade (Flying Machine Bombs, Corrosive Breath) replaces the type's weapsOn for this unit;
     * only the static row was read, so the research changed nothing. */
    if (attacker->unit_state->weaps_on & WC3_WEAPS_ON_SET)
        enabled = attacker->unit_state->weaps_on & 3u;
    /* War Club is a per-unit switch, never a mutation of UnitWeapons. The
     * alternate weapon is authored as Attack 2 even when the stock unit enables
     * only Attack 1 in its normal form. */
    if (attacker->unit_state->war_club_attacks_remaining &&
        attacker->unit_state->attack2.type != ATK_NONE)
        enabled = 2u;
    /* Stable Ancient forms use their authored AbilityData masks. */
    if (S_AncientHasRootAbility(attacker)) enabled = S_AncientAttackMask(attacker);
    /* Fix (#2939): a slot without damage dice is no weapon (unit_attack_type): 1.29.2's Footman with ua1d 0 read Aatk
     * 0 and acquisition range 0 and took an attack order as an attack-move (empty-unit-fields.j). It attacked here. */
    return enabled & ((attacker->unit_state->attack1.type != ATK_NONE ? 1u : 0u) |
                      (attacker->unit_state->attack2.type != ATK_NONE ? 2u : 0u));
}

/* Whether 1.29.2 gives the unit Attack: any slot with damage dice, also one weapsOn (uaen) leaves off. */
bool S_UnitHasWeapon(edict_t const *ent) {
    return ent->unit_state && (ent->unit_state->attack1.type != ATK_NONE || ent->unit_state->attack2.type != ATK_NONE);
}

/* Whether combat may use an attack slot now: the unit's weapsOn, less Cloud, an Ancient's Root/Unroot transition,
 * which must not retain an attack order from the previous form, and a Cargo Hold (Orc Burrow) that carries nobody.
 * Fix (#1719): Abun gated only acquisition (can_attack), so a Footman a script gave it hit back, struck on Hold
 * Position and under an attack order, and never fled; 1.29.2's had no weapon at all (abun-disarm.j). */
bool S_UnitAttackSlotEnabled(edict_t const *attacker, uint32_t slot) {
    if (!attacker || !attacker->unit_state || slot >= 2 || !S_CargoAttacksEnabled(attacker)) return false;
    if (G_UnitStatusLevel(attacker, MAKEFOURCC('B','c','l','f'))) return false;
    if (S_AncientHasRootAbility(attacker) && S_AncientIsMorphing(attacker)) return false;
    return S_UnitWeaponsOn(attacker) & (1u << slot);
}

/* Whether spell immunity stops a weapon of this attack type. Misc.MagicImmunesResistDamage (stock 1) makes attack
 * type Magic magical damage, which does nothing to a spell-immune unit, lasting or timed (1.29.2's damage method, as
 * G_ScriptDamageAmount reads it); at 0 a weapon's DAMAGE_TYPE_NORMAL passes immunity whatever the attack type. Checked
 * per weapon slot: before this fix Priests and Sorceresses hurt Dryads and Spell Breakers and picked them as targets. */
static bool attack_type_immune(uint32_t atk, edict_t const *target) {
    return atk == ATK_MAGIC && (!game.constants.combatConstantsLoaded || game.constants.magicImmuneResist) &&
           S_UnitSpellImmune(target);
}

/* Attack 1/2 remain the authored runtime copies. Select the compatible slot
 * from the target whenever attack behavior reads a profile. */
static unitAttack_t const *attack_profile(edict_t const *attacker, edict_t const *target) {
    uint32_t flag = target ? G_TargetFlagForType(G_UnitTargetType(target)) : 0;
    uint32_t retaliation = S_AncientIsRooted(attacker) ? S_AncientRetaliationAttackMask(attacker) : 0;
    /* Target eligibility and active weapon selection must agree for Ethereal
     * victims, including dual-weapon units and rooted Ancient retaliation. */
    if (attacker && target && flag && unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL)) {
        if (attacker->unit_state->attack1.type == ATK_MAGIC && (attacker->unit_state->attack1.targetsAllowed & flag) &&
            (S_UnitAttackSlotEnabled(attacker, 0) || (retaliation & 1u))) return &attacker->unit_state->attack1;
        if (attacker->unit_state->attack2.type == ATK_MAGIC && (attacker->unit_state->attack2.targetsAllowed & flag) &&
            (S_UnitAttackSlotEnabled(attacker, 1) || (retaliation & 2u))) return &attacker->unit_state->attack2;
        return &attacker->unit_state->attack1; /* Callers reject unqualified targets. */
    }
    /* A Magic slot is no weapon against a spell-immune target: the other slot is used when it qualifies. */
    if (attacker && flag && attacker->unit_state->attack1.type != ATK_NONE && S_UnitAttackSlotEnabled(attacker, 0) &&
        (attacker->unit_state->attack1.targetsAllowed & flag) &&
        !attack_type_immune(attacker->unit_state->attack1.type, target)) return &attacker->unit_state->attack1;
    if (attacker && flag && attacker->unit_state->attack2.type != ATK_NONE && S_UnitAttackSlotEnabled(attacker, 1) &&
        (attacker->unit_state->attack2.targetsAllowed & flag) &&
        !attack_type_immune(attacker->unit_state->attack2.type, target)) return &attacker->unit_state->attack2;
    if (attacker && flag == WC3_TARGET_FLAG_AIR && S_UnitAttackSlotEnabled(attacker, 0)) {
        unitAttack_t const *orb = orb_air_attack(attacker);
        if (orb) return orb;
    }
    /* Rooted Ancients may retaliate with their weapon profile even when Root's
     * authored mask disables player-issued attacks; explicit orders are still
     * validated by S_AttackCanTarget before this profile is selected. */
    if (attacker && flag && retaliation && attacker->unit_state->attack1.type != ATK_NONE && (retaliation & 1u) &&
        (attacker->unit_state->attack1.targetsAllowed & flag) &&
        !attack_type_immune(attacker->unit_state->attack1.type, target)) return &attacker->unit_state->attack1;
    if (attacker && flag && retaliation && attacker->unit_state->attack2.type != ATK_NONE && (retaliation & 2u) &&
        (attacker->unit_state->attack2.targetsAllowed & flag) &&
        !attack_type_immune(attacker->unit_state->attack2.type, target)) return &attacker->unit_state->attack2;
    return attacker ? &attacker->unit_state->attack1 : NULL;
}

bool S_AttackProfileIsMelee(unitAttack_t const *attack) {
    if (!attack || attack->type == ATK_NONE) return false;
    /* A short-range instant weapon is a melee hit; stock ranged instant attacks
     * such as Riflemen are distinguished by their authored weapon range. */
    return attack->weapon == WPN_NORMAL ||
           (attack->weapon == WPN_INSTANT && attack->range <= 128.0f);
}
#define ACTIVE_ATTACK(ent) attack_profile((ent), (ent)->goalentity)

static UnitWeapon_t const *attack_weapon_row(edict_t const *ent, unitAttack_t const *atk) {
    return atk == &ent->unit_state->attack2 ? &ent->data.UnitWeapons->attack2 : &ent->data.UnitWeapons->attack1;
}

/* A weapon whose type a map emptied. 1.29.2's swung, raised EVENT_UNIT_ATTACKED and never hit, from a Footman, a
 * Rifleman and an Archer alike (empty-weapon-fields.j, #2939); it hit here. A row without the cell still hits. */
static bool attack_weapon_dud(edict_t const *ent, unitAttack_t const *atk) {
    return atk->weapon == WPN_NONE && ent->data.UnitWeapons && attack_weapon_row(ent, atk)->weaponType;
}

/* How far a line weapon (aline, mline) carries its damage on behind the unit it hit: the row's spillDistN plus the
 * owner's researched rasd, "Attack Spill Distance". The effect was not read at all: the Gryphon Rider's and the
 * Glaive Thrower's rows are 0 and Storm Hammers (Rhhb) and Impaling Bolt (Repb) are the whole 200, so neither ever
 * went through its target. Read from the owner's technology at launch, as rmnx is, so trained, captured and loaded
 * units need no state of their own. */
static float attack_spill_distance(edict_t const *ent, unitAttack_t const *atk) {
    if (!ent->data.UnitWeapons || (atk->weapon != WPN_ALINE && atk->weapon != WPN_MLINE)) return 0.0f;
    return MAX(0.0f, attack_weapon_row(ent, atk)->spillDistance + G_UnitUpgradeEffectBonus(ent, ID_UPGRADE_EFFECT_SPILL_DISTANCE));
}

/* A line weapon's follow-through, snapshotted on its projectile at launch: research finishing, a morph or a new
 * owner cannot change a shot in flight. */
static void rocket_line_spill(artillery_t *splash, edict_t const *ent, unitAttack_t const *atk) {
    splash->spill_distance = attack_spill_distance(ent, atk);
    splash->spill_radius = MAX(0.0f, attack_weapon_row(ent, atk)->spillRadius);
    splash->damage_loss = MIN(1.0f, MAX(0.0f, atk->damageLoss));
    splash->line_origin = ent->s.origin2;
}

/* A non-homing splash shot leads a walker once, at release. Stopping Wintermaul's scout in flight
 * left the same bystanders in the blast in 1.29.2. Solve |offset + velocity * t| = speed * t for
 * the first positive intercept. A target that cannot be intercepted is aimed at where it stands. */
static vec2_t splash_intercept(edict_t *unit, vec3_t start, float speed) {
    vec2_t const pos = unit->s.origin2;
    if (!unit->movement || unit->movement->nav_state != MOVE_NAV_MOVING ||
        G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || !S_UnitCanTranslate(unit)) return pos;
    float const pace = S_UnitMoveSpeed(unit), angle = unit->movement->heading;
    vec2_t const velocity = { pace * cosf(angle), pace * sinf(angle) };
    vec2_t const offset = { pos.x - start.x, pos.y - start.y };
    float const dot = Vector2_dot(&offset, &velocity), dist2 = Vector2_lengthsq(&offset);
    float const disc = dot * dot + (speed * speed - pace * pace) * dist2;
    if (disc < 0) return pos;
    float const closing = sqrtf(disc) - dot;
    return closing > 0 ? Vector2_mad(&pos, dist2 / closing, &velocity) : pos;
}

#define MISSILE_AT_ONCE 1000.0f // world units per ms; crosses any map in its launch step, for a weapon of missile speed 0 (#2939)
#define SPLASH_STEP_MS 5 // ms; non-homing splash lands on the first flight step past its aim in 1.29.2

/* At speed 1800, ranges 396 through 404 centred on 405, then 405 through 407 on 414. */
static vec2_t splash_aim(edict_t *unit, vec3_t start, float speed) {
    vec2_t const aim = splash_intercept(unit, start, speed), from = { start.x, start.y };
    vec2_t const dir = Vector2_sub(&aim, &from);
    float const dist = Vector2_len(&dir), step = speed * SPLASH_STEP_MS / 1000.0f;
    if (dist <= 0 || step <= 0) return aim;
    float const travel = (floorf(dist / step) + 1) * step;
    return Vector2_mad(&from, travel / dist, &dir);
}

/* Save the selected weapon's rings once. A subsequent morph or upgrade cannot change a shot in flight. */
static void rocket_splash(edict_t *rocket, edict_t *ent, rocketDesc_t const *desc, bool fixed_splash) {
    unitAttack_t const *atk = desc->attack;
    artillery_t *splash = G_AddArtillery(rocket);
    splash->attack_type = atk->type;
    splash->area_targets = desc->area_targets;
    splash->targets_allowed = atk->targetsAllowed;
    splash->tree_attack_allowed = desc->tree_attack_allowed;
    splash->fixed_splash = fixed_splash;
    if (desc->impaling_line) rocket_line_spill(splash, ent, atk);
    if (atk->weapon == WPN_MLINE) return;
    splash->area_full = atk->areaFull;
    splash->area_medium = atk->areaMedium;
    splash->area_small = atk->areaSmall;
    splash->factor_medium = atk->factorMedium;
    splash->factor_small = atk->factorSmall;
}

/* Spawn a projectile entity aimed at desc->target.
 * The entity is given MOVETYPE_FLYMISSILE so that SV_Physics_Toss() in
 * g_phys.c will move it each frame until it reaches the target. */
void fire_rocket(edict_t *ent, rocketDesc_t const *desc) {
    edict_t *rocket;
    vec2_t aim;

    if (!ent || !desc || (!desc->target && !desc->fixed_target)) return;
    if (desc->attack && !desc->fixed_target && S_OrbBlocksWeapon(ent, desc->attack->weapon)) return;
    rocket = G_Spawn();
    if (!rocket) return;
    /* Orb of Fire replaces the weapon rings. Afak supplies its own homing splash only on paid shots. */
    bool const msplash = desc->attack && desc->attack->weapon == WPN_MSPLASH && !S_FireOrb(ent).level &&
        !(desc->allow_destroyer_orb && S_ResolveAbilityAlias(ent, MAKEFOURCC('A','f','a','k')).level);
    UnitProfile_t const *profile = ent->data.UnitProfile;
    bool const fixed_splash = msplash && desc->target && profile && profile->id &&
        !profile->attack[desc->attack == &ent->unit_state->attack2].homing;
    aim = desc->fixed_target ? *desc->fixed_target : desc->target->s.origin2;
    if (fixed_splash) aim = splash_aim(desc->target, desc->start, desc->speed);
    rocket->s.origin = desc->start;
    rocket->facing = atan2f(aim.y - desc->start.y, aim.x - desc->start.x);
    rocket->s.model = desc->model;
    rocket->s.scale = G_UnitProjectileScale(ent);
    rocket->s.player = ent->s.player;
    G_InheritUnitTeamColor(rocket, ent);
    rocket->velocity = desc->speed / 1000.f;
    rocket->damage = desc->damage;
    G_InitMissile(rocket);
    rocket->missile->attack_type = desc->attack_type;
    rocket->missile->owner_spawn_time = ent->spawn_time;
    rocket->missile->arrow_ability = desc->arrow_ability;
    rocket->missile->arrow_level = desc->arrow_level;
    rocket->goalentity = desc->target;
    if (desc->fixed_target || fixed_splash) {
        rocket->aiflags |= AI_PROJECTILE_FIXED_TARGET;
        channel_t *cast = G_AddChannel(rocket);
        cast->origin = aim;
        cast->target_spawn_time = desc->target ? desc->target->spawn_time : 0;
    } else if (G_GetLocustMember(ent))
        G_AddChannel(rocket)->target_spawn_time = desc->target->spawn_time;
    if (desc->attack && (desc->fixed_target || desc->impaling_line || msplash))
        rocket_splash(rocket, ent, desc, fixed_splash);
    /* Afak supplies its own splash rings even when the unit's weapon is a
     * plain missile. The generic Missile Splash route then applies attack
     * damage once to the primary and falloff to the other valid targets. */
    if (desc->allow_destroyer_orb && desc->target && !desc->fixed_target) {
        uint32_t code = 0, level = 0;
        int bonus = 0;
        if (S_DestroyerOrbCommitAttack(ent, desc->target, &code, &level, &bonus)) {
            artillery_t *splash = G_GetArtillery(rocket);
            cstring_t art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
            cstring_t speed_text = S_SpellString(code, "Missilespeed", 0);
            float speed = speed_text ? (float)atof(speed_text) : 0.0f;
            if (!splash) splash = G_AddArtillery(rocket);
            if (splash) {
                splash->attack_type = desc->attack_type;
                splash->targets_allowed = desc->attack->targetsAllowed;
                splash->area_targets = desc->area_targets;
                splash->area_full = MAX(0.0f, S_SpellData(code, level, 4));
                splash->area_medium = MAX(0.0f, S_SpellData(code, level, 5));
                splash->area_small = MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_AREA, level));
                splash->factor_medium = MAX(0.0f, S_SpellData(code, level, 2));
                splash->factor_small = MAX(0.0f, S_SpellData(code, level, 3));
            }
            rocket->damage = (uint32_t)MAX(0, (int)rocket->damage + bonus);
            if (art && *art) rocket->s.model = G_RegisterModel(art);
            if (isfinite(speed) && speed > 0.0f) rocket->velocity = speed / 1000.0f;
        }
    }
    /* Burning Oil is a unit upgrade, so make its projectile choice at the
     * final attack-projectile construction point. This keeps the authored
     * missile/model and speed stable after all other launch modifiers. */
    if (S_BurningOilEnabled(ent)) {
        cstring_t const art = S_BurningOilMissileArt(ent);
        cstring_t const speed_text = FindConfigValue("Abof", "Missilespeed");
        float const speed = speed_text ? (float)atof(speed_text) : 0.0f;
        if (art && *art) rocket->s.model = G_RegisterModel(art);
        if (isfinite(speed) && speed > 0.0f) rocket->velocity = speed / 1000.0f;
    }
    /* Fix (#2939): a weapon whose missile speed is 0 hits at its damage point, however far (empty-weapon-fields.j). Its
     * missile never moved here. A speed of 1 does crawl in 1.29.2 too. */
    if (rocket->velocity <= 0.0f) rocket->velocity = MISSILE_AT_ONCE;
    rocket->owner = ent;
    rocket->movetype = MOVETYPE_FLYMISSILE;
    G_StartProjectilePresentation(rocket);
    /* Fixed-target artillery/aline/Attack Ground shots used to skip the launch step and wait up to a full
     * frame depending on edict slot order; 1.29.2 starts every attack missile's flight at release (#2816). */
    G_LaunchMissile(rocket); /* may hit and free it: the launch frame's step (#1538) */
//    rocket->clipmask = MASK_SHOT;
//    rocket->solid = SOLID_BBOX;
//    rocket->s.effects |= EF_ROCKET;
//    VectorClear (rocket->mins);
//    VectorClear (rocket->maxs);
//    rocket->s.modelindex = gi.modelindex ("models/objects/rocket/tris.md2");
//    rocket->owner = self;
//    rocket->touch = rocket_touch;
//    rocket->nextthink = level.time + 8000/speed;
//    rocket->think = G_FreeEdict;
//    rocket->dmg = damage;
//    rocket->radius_dmg = radius_damage;
//    rocket->dmg_radius = damage_radius;
//    rocket->s.sound = gi.soundindex ("weapons/rockfly.wav");
//    rocket->classname = "rocket";
//
//    if (self->client)
//        check_dodge (self, rocket->s.origin, dir, speed);
//
//    gi.linkentity (rocket);
}

static float attack_roll_dice(unitAttack_t const *atk) {
    float damageBase = atk->damageBase;
    FOR_LOOP(i, atk->numberOfDice) {
        /* Warsmash treats a malformed zero-sided die as contributing +1
         * instead of taking modulo zero. Normal Warcraft data has S > 0. */
        damageBase += atk->sidesPerDie
                    ? (float)(G_Rand() % atk->sidesPerDie + 1)
                    : 1.0f;
    }
    return damageBase;
}

static float attack_launch_damage(edict_t *unit) {
    unitAttack_t const *atk = ACTIVE_ATTACK(unit);
    float const bonus = S_AttackBonus(unit, S_AttackAverage(atk)) + atk->temporaryDamageBonus;
    return MAX(0.0f, attack_roll_dice(atk) + bonus);
}

/* Launch-origin transform: translates to entity->origin and rotates by entity->angle (the shooter's facing;
 * BuildingAngle 270 deg for stationary towers). Retail 1.29.2 does NOT scale (launchX, launchY, launchZ) by
 * modelScale or SetUnitScale (#2763: scaled 2.0x and 0.5x towers/archers had identical launch offsets and
 * launchZ heights; previously Matrix4_scale multiplied launch offsets by entity->scale). */
void M_GetEntityMatrix(entityState_t const *entity, mat4_t *matrix) {
    Matrix4_identity(matrix);
    Matrix4_translate(matrix, &entity->origin);
    Matrix4_rotate(matrix, &(vec3_t){0, 0, entity->angle * 180 / M_PI}, ROTATE_XYZ);
}

static uint32_t attack_order_mask(edict_t const *ent) {
    return (S_UnitAttackSlotEnabled(ent, 0) ? 1u : 0) | (S_UnitAttackSlotEnabled(ent, 1) ? 2u : 0);
}

/* Counterattacks use the same slots as orders, except that Root keeps a
 * rooted Ancient's weapons for retaliation while hiding its Attack order. */
static uint32_t attack_retaliation_mask(edict_t const *ent) {
    return S_AncientHasRootAbility(ent) ? S_AncientRetaliationAttackMask(ent) : attack_order_mask(ent);
}

static bool attack_mask_has_weapon(edict_t const *ent, uint32_t mask) {
    return ((mask & 1u) && ent->unit_state->attack1.type != ATK_NONE) || ((mask & 2u) && ent->unit_state->attack2.type != ATK_NONE) ||
           ((mask & 1u) && orb_air_attack(ent) != NULL);
}

static bool can_attack(edict_t const *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_LavaSpawnIsSplitting(ent) || S_UnitIsFreezingBreathFrozen(ent) || unit_hasstatusstate(ent, WC3_STATUS_STATE_ETHEREAL) ||
        S_UnitIsCycloned(ent) || S_UnitIsDisarmed(ent) || G_BuildingIsUnsummoning(ent) || G_GetConstruction(ent)) return false;
    if (!S_HumanCanAttack(ent) || !S_CargoAttacksEnabled(ent)) return false;
    if (!attack_mask_has_weapon(ent, attack_retaliation_mask(ent))) return false;
    return !ent->currentmove || ent->currentmove->proc != CAbilityAttack;
}

/* Weapon target masks are authoritative for ordinary unit targets as well as
 * destructables.  UnitData.targetType supplies the target category while
 * UnitWeapons.targs1/ua1g supplies the attacker's allowed categories. */
static bool attack_can_target_mask(edict_t const *attacker, edict_t const *target, uint32_t mask,
                                   bool ignore_ethereal_target) {
    uint32_t flag;
    if (!attacker || (attacker->svflags & SVF_DEADMONSTER) || S_UnitPolymorphed(attacker) || S_LavaSpawnIsSplitting(attacker) ||
        S_UnitIsFreezingBreathFrozen(attacker) || G_BuildingIsUnsummoning(attacker) || G_GetConstruction(attacker) ||
        !target || !target->inuse || attacker == target ||
        !attack_mask_has_weapon(attacker, mask) || S_UnitIsCycloned(target) ||
        (S_ImpaleIsAirborne(target) && !S_ImpaleAirborneVulnerable(target)) ||
        unit_hasstatusstate(attacker, WC3_STATUS_STATE_ETHEREAL) ||
        (!ignore_ethereal_target && unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL) &&
         !(((mask & 1u) && attacker->unit_state->attack1.type == ATK_MAGIC &&
             (attacker->unit_state->attack1.targetsAllowed & G_TargetFlagForType(G_UnitTargetType(target)))) ||
           ((mask & 2u) && attacker->unit_state->attack2.type == ATK_MAGIC &&
             (attacker->unit_state->attack2.targetsAllowed & G_TargetFlagForType(G_UnitTargetType(target))))))) return false;
    if (S_UnitIsHiddenFromPlayer(target, attacker->s.player)) return false;
    if (G_GetDestructable(target)) return G_DestructableCanBeAttackedBy(attacker, target);
    if (G_IsItem(target) ? !G_ItemIsAttackable(target) : M_IsDead((edict_t *)target)) return false;
    flag = G_TargetFlagForType(G_UnitTargetType(target));
    /* A slot whose Magic attack the target's spell immunity stops does not make the target legal. */
    return flag && (((mask & 1u) && attacker->unit_state->attack1.type != ATK_NONE && (attacker->unit_state->attack1.targetsAllowed & flag) &&
                     !attack_type_immune(attacker->unit_state->attack1.type, target)) ||
                    ((mask & 2u) && attacker->unit_state->attack2.type != ATK_NONE && (attacker->unit_state->attack2.targetsAllowed & flag) &&
                     !attack_type_immune(attacker->unit_state->attack2.type, target)) ||
                    (flag == WC3_TARGET_FLAG_AIR && (mask & 1u) &&
                     orb_air_attack(attacker) != NULL));
}

bool S_AttackCanTarget(edict_t const *attacker, edict_t const *target) {
    return attack_can_target_mask(attacker, target, attacker ? attack_order_mask(attacker) : 0, false);
}

/* The two orders that attack: "attack" until the target falls, and a script's "attackonce" (851985) until the first blow
 * (attack_once_done). At a point both are an attack-move. */
bool S_OrderIdAttacks(uint32_t order) { return order && (order == G_OrderId("attack") || order == G_OrderId("attackonce")); }
bool S_OrderAttacks(cstring_t order) { return !strcmp(order, "attack") || !strcmp(order, "attackonce"); }

/* Banish alone can turn an explicit physical attack into an attack-move (#1758).
 * A compatible magic slot keeps a unit order. Acquisition and retaliation still require a real hit.
 * So does a tree no enabled weapon lists, or one inside the minimum range (1.29.2, attack-tree-order.j, #3008), and
 * an item the unit cannot hit for any reason, a dead or invulnerable one too (item-attack.j, #3025).
 * Fix (#3083): so does a unit, a building (attack-misfit.j, farm-near.j) or a crate (ground-near.j) inside the minimum
 * range: 1.29.2's Mortar Team walks on to its place and never shoots it. Ours took the target, stepped back and fired. */
bool S_AttackOrderUsesPoint(edict_t const *attacker, edict_t const *target) {
    if (G_IsItem(target)) return !S_AttackCanTarget(attacker, target) || S_AttackTooClose(attacker, target);
    if (G_GetDestructable(target))
        return G_DestructableIsAttackable(target) && (S_AttackTooClose(attacker, target) ||
            (target->targtype == TARG_TREE && !S_AttackCanTarget(attacker, target)));
    if (!S_UnitWeaponsOn(attacker) || !S_CargoAttacksEnabled(attacker)) return true;
    if (S_AttackTooClose(attacker, target)) return !S_AttackClickActive();
    return G_UnitStatusLevel(target, MAKEFOURCC('B','H','b','n')) && !S_AttackCanTarget(attacker, target) &&
        attack_can_target_mask(attacker, target, attack_order_mask(attacker), true);
}

/* Unlike an explicit Attack order, a counterattack never targets the
 * attacker's own units (e.g. after Charm changes the damage source owner). */
static bool attack_can_retaliate(edict_t const *attacker, edict_t const *target) {
    /* #3083: nor one inside the minimum range: 1.29.2's Mortar Team runs from the Footman that hits it there.
     * Fix (#2139): nor an invulnerable one, by a script or under Divine Shield: 1.29.2's units run from it too
     * (hit-by-invulnerable.j). Ours went for it and struck it for nothing. */
    return attacker && target && attacker->s.player != target->s.player && !S_AttackTooClose(attacker, target) &&
        !S_UnitInvulnerable(target) && attack_can_target_mask(attacker, target, attack_retaliation_mask(attacker), false);
}

/* Keep attack-move anchored to its authored point across waypoint ring recycling.
 * Wrapping the 1024-slot ring used to overwrite the shared waypoint in place and
 * pull waiting or combat-resuming units to whichever order reused that slot. */
static edict_t *attackmove_ensure_waypoint(edict_t *ent) {
    edict_t *wp = ent->orders->attackmove_waypoint;
    if (!wp) return NULL;
    if (wp->inuse && move_goal_generation(wp) == ent->orders->attackmove_generation) return wp;
    wp = Waypoint_addShared(&ent->orders->attackmove_origin);
    if (!wp) return NULL;
    ent->orders->attackmove_waypoint = wp;
    ent->orders->attackmove_generation = move_goal_generation(wp);
    return wp;
}

/* Between kills a 1.29.2 tower kept its 0.2 s shot cadence. Going back through the 0.5 s
 * idle scan and drawing another reaction delay lost over half the shots on a packed lane.
 * Let stand hand off queued orders first, and keep the weapon deadline on the new target. */
static void attack_tower_continue(edict_t *self) {
    if (!self || (self->svflags & SVF_DEADMONSTER) || !G_UnitIsWorldActive(self) || G_IsDeferredFree(self) || G_UnitHasFlag(self, UNIT_FLAG_PAUSED) ||
        unit_hasstatusstate(self, WC3_STATUS_STATE_STUNNED) || !self->currentmove ||
        self->currentmove->think != ai_stand || G_GetCurrentOrderId(self) ||
        G_UnitIsWorker(self) || !unit_has_attack(self) || G_BuildingUpgradeActive(self) || G_GetConstruction(self) ||
        S_UnitAbilityEvent(self, A_NO_ACQUIRE) || S_UnitAbilityEvent(self, A_NO_SELF_ACQUIRE)) return;
    edict_t *next = G_FindNearestEnemy(self, G_AcquisitionRange(self));
    if (!next) return;
    S_UnitAbilityEvent(self, A_AUTO_COMBAT_START);
    order_attack(self, next);
}

/* Delayed damage can outlive its attack order; only that order may complete or resume its parent behavior. */
static void attack_finish_after_combat(edict_t *attacker, edict_t const *target, cstring_t reason) {
    if (!attacker || M_IsDead(attacker) || !attacker->currentmove ||
        attacker->currentmove->proc != CAbilityAttack || attacker->goalentity != target) return;
    G_BotTraceAssaultUnit(attacker, "assault_attack_ended",
        "reason=%s target=%u target_inuse=%d target_alive=%d target_type=%c%c%c%c target_spawn_matches=%d distance=%.1f retained_attackmove=%d patrol=%d follow=%d",
        reason ? reason : "unspecified", target ? target->s.number : UINT32_MAX,
        target && target->inuse, target && target->inuse && !M_IsDead((edict_t *)target),
        target ? (char)(target->class_id & 255) : '-',
        target ? (char)((target->class_id >> 8) & 255) : '-',
        target ? (char)((target->class_id >> 16) & 255) : '-',
        target ? (char)((target->class_id >> 24) & 255) : '-',
        target && attacker->unit_state->attack_target_spawn_time == target->spawn_time,
        target ? Vector2_distance(&attacker->s.origin2, &target->s.origin2) : 0.0f,
        attacker->orders->attackmove_waypoint != NULL,
        attacker->orders->patrol_a != NULL, attacker->orders->follow_target != NULL);
    if (reason && !strcmp(reason, "chase_unreachable") && attacker->orders &&
        (attacker->orders->attackmove_waypoint || attacker->orders->patrol_a ||
         attacker->orders->follow_target) && target) {
        attacker->orders->failed_chase_target = (edict_t *)target;
        attacker->orders->failed_chase_target_spawn = target->spawn_time;
        attacker->orders->failed_chase_retry_at = level.time + 1500u;
    }
    if (attacker->orders) attacker->orders->chase_unreachable_since = 0;
    unit_leavecombat(attacker);
    attacker->goalentity = NULL;
    attacker->unit_state->attack_target_spawn_time = 0;
    attacker->orders->explicit_allied_attack = false;
    if (G_BuildingIsUnsummoning(attacker)) {
        attacker->currentmove = NULL;
        attacker->animation = NULL;
        attacker->wait = 0;
        return;
    }
    if (attacker->orders->patrol_a) {
        order_patrol_resume(attacker);
    } else if (attacker->orders->attackmove_waypoint) {
        edict_t *wp = attackmove_ensure_waypoint(attacker);
        if (wp) order_attackmove(attacker, wp);
        else if (attacker->stand) attacker->stand(attacker);
    } else if (attacker->orders->follow_target) {
        order_follow_resume(attacker);
    } else if (G_CreepGuardCombatEnd(attacker)) {
        return;
    } else if ((!reason || strcmp(reason, "script_interrupt")) && S_UnitAbilityEvent(attacker, A_AUTO_COMBAT_END)) {
        return;
    } else if (attacker->stand) {
        /* Retail 1.29.2 towers continue on their cooldown cadence not only after a kill, but also when
         * an auto-acquired target leaves max range or enters minRange (#2816). Script interrupts stay idle. */
        bool const tower = (attacker->aiflags & AI_IMMOBILE) && G_UnitIsStructure(attacker) &&
            !attacker->orders->attack_ordered && (!reason || strcmp(reason, "script_interrupt"));
        attacker->stand(attacker);
        if (tower) attack_tower_continue(attacker);
    }
}

static bool attack_is_computers(edict_t const *unit) {
    gameClient_t const *client = G_GetPlayerClientByNumber(unit->s.player);
    /* MAP_CONTROL_COMPUTER */
    return client && client->ps.number == unit->s.player && client->jass.controller == 1;
}

/* A computer's direct Attack finishes with 851974 after its backswing (#1737). Let the immediate order be current
 * in its callbacks, and keep a replacement order they issue. The home path publishes its own point-order sequence. */
static bool attack_computer_order_ended(edict_t *attacker, edict_t const *target) {
    if (!target || !target->inuse || !((target->s.flags & EF_UNIT) || G_IsItem(target)) || !M_IsDead(target) ||
        attacker->unit_state->attack_target_spawn_time != target->spawn_time ||
        !attacker->orders->attack_ordered || G_GetIssuedOrderTarget(attacker) != target ||
        G_GetCurrentOrderId(attacker) != G_OrderId("attack")) return false;
    return attack_is_computers(attacker) && !G_BotGuardRemoved(attacker);
}

static bool attack_complete_computer_order(edict_t *attacker, edict_t const *target) {
    if (!attack_computer_order_ended(attacker, target)) return true;
    uint32_t const serial = attacker->serial;
    G_PublishIssuedImmediateOrder(attacker, ORDER_ID_NAMELESS, attacker->s.player, "");
    G_RunEventsNow();
    if (!attacker->inuse || attacker->serial != serial || M_IsDead(attacker) || G_IsDeferredFree(attacker) ||
        attacker->goalentity != target || G_GetCurrentOrderId(attacker) != ORDER_ID_NAMELESS) return false;
    G_EndCurrentOrder(attacker);
    G_BotGuardBack(attacker);
    return true;
}

/* KillUnit outside backswing (#1737). Queue every chaser before dispatch, since even the first listener can
 * issue an order and drain the remaining events. Keep the death events behind all the completions. */
void S_AttackScriptDeath(edict_t *target, uint32_t death) {
    uint32_t const from = level.events.write;
    FILTER_EDICTS(unit, unit->inuse && unit->goalentity == target && unit->currentmove &&
                  unit->currentmove->proc == CAbilityAttack && !M_IsDead(unit) && !G_IsDeferredFree(unit)) {
        if (!attack_holds_backswing(unit) && !S_AttackWalksOn(unit, target) && attack_computer_order_ended(unit, target))
            G_PublishIssuedImmediateOrder(unit, ORDER_ID_NAMELESS, unit->s.player, "");
    }
    G_RaiseQueuedEvents(death, from);
}

void S_AttackCompletionRan(edict_t *unit) {
    if (!unit->currentmove || unit->currentmove->proc != CAbilityAttack || !unit->orders->attack_ordered ||
        !unit->goalentity || unit->goalentity->spawn_time != unit->unit_state->attack_target_spawn_time ||
        !M_IsDead(unit->goalentity) || attack_holds_backswing(unit) || M_IsDead(unit) || G_IsDeferredFree(unit) ||
        G_GetCurrentOrderId(unit) != ORDER_ID_NAMELESS) return;
    G_EndCurrentOrder(unit);
    G_BotGuardBack(unit);
    attack_finish_after_combat(unit, unit->goalentity, "target_killed");
}

static bool attack_stop_if_target_invalid(edict_t *attacker) {
    edict_t const *target = attacker ? attacker->goalentity : NULL;
    bool allied = attacker && target && attacker->s.player < MAX_PLAYERS &&
        target->s.player < MAX_PLAYERS && attacker->s.player != target->s.player &&
        G_PlayerTreatsPlayerAsAlly(attacker->s.player, target->s.player) &&
        !attacker->orders->explicit_allied_attack;
    /* Existing attack orders are combat orders, unlike the explicit Attack
     * command which may deliberately target an allied unit.  Alliance changes
     * must therefore end an automatic/cinematic attack before its next hit. */
    if ((S_AttackCanTarget(attacker, target) || attack_can_retaliate(attacker, target)) && !allied &&
        attacker->unit_state->attack_target_spawn_time == target->spawn_time) {
        return false;
    }
    /* Fix (#1006): a target dead or gone during the backswing of a hit leaves the attack order to the backswing's end,
     * as in 1.29.2 (fightkill, fightkill2: the order stayed `attack` 0.5 s after the hit, even with the target
     * removed). It ended at once, so units moved on, acquired and walked home 0.5 s early. */
    if (attacker && attack_holds_backswing(attacker)) return true;
    if (attacker && target && M_IsDead((edict_t *)target) && S_AttackWalkOn(attacker, target)) return true;
    if (attacker && attack_complete_computer_order(attacker, target))
        attack_finish_after_combat(attacker, target, "target_invalid");
    return true;
}

/* Sleep ends every attack on its victim when it lands, ordered or acquired (#1384): 1.29.2's Footmen attacking a
 * Footman the Dreadlord slept stopped and never came back (build/retail/sleep3.j). An Attack ordered later still
 * carries on and wakes the sleeper; only the attacks under way when the Sleep lands are dropped. */
void S_AttackDropTarget(edict_t *target) {
    FILTER_EDICTS(attacker, attacker->inuse && attacker->goalentity == target)
        attack_finish_after_combat(attacker, target, "target_slept");
}

/* Stock fallback for attack-type × defense-type values. Production games load
 * the active table from MiscGame/war3mapMisc into game.constants; these values
 * keep unit-level tests and early bootstrap callers deterministic. */
static float const g_default_damage_table[8][8] = {
    /* BZ_HARDCODED_DATA_FALLBACK: WC3 1.29 / Warsmash defaults. */
    /* small  medium large  fort   normal hero   divine none  */
    { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f }, /* none   */
    { 1.00f, 1.50f, 1.00f, 0.70f, 1.00f, 1.00f, 0.05f, 1.00f }, /* normal */
    { 2.00f, 0.75f, 1.00f, 0.35f, 1.00f, 0.50f, 0.05f, 1.50f }, /* pierce */
    { 1.00f, 0.50f, 1.00f, 1.50f, 1.00f, 0.50f, 0.05f, 1.50f }, /* siege  */
    { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 0.70f, 0.05f, 1.00f }, /* spells */
    { 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f, 1.00f }, /* chaos  */
    { 1.25f, 0.75f, 2.00f, 0.35f, 1.00f, 0.50f, 0.05f, 1.00f }, /* magic  */
    { 1.00f, 1.00f, 1.00f, 0.50f, 1.00f, 1.00f, 0.05f, 1.00f }, /* hero   */
};

/* Stock Misc.EtherealDamageBonus by attackType_t (MiscGame 1.29.2: Magic and Spells 1.66, the rest 0). G_InitConstants
 * starts from it and the map's Misc data overrides; unit tests without loaded constants read it directly. */
float const g_stock_ethereal_bonus[8] = { 0, 0, 0, 0, 1.66f, 0, 1.66f, 0 }; /* BZ_HARDCODED_DATA_FALLBACK */

/* common.j's ATTACK_TYPE_* as attackType_t: its NORMAL is the spells type, MELEE the weapon one; 7 has no name. */
static attackType_t const script_attack_types[SCRIPT_ATTACK_TYPES] = {
    ATK_SPELLS, ATK_NORMAL, ATK_PIERCE, ATK_SIEGE, ATK_MAGIC, ATK_CHAOS, ATK_HERO, ATK_NONE
};

static uint32_t jass_attack_type_from_atk(uint32_t atk) {
    FOR_LOOP(i, SCRIPT_ATTACK_TYPES)
        if ((uint32_t)script_attack_types[i] == atk) return i;
    return 0;
}

/* common.j DAMAGE_TYPE_* values as 1.29.2's damage method (0x6677c0) classifies them, each type one bit (1 << type). */
#define SCRIPT_DAMAGE_NORMAL 4            // DAMAGE_TYPE_NORMAL; the only damage type numeric armor reduces
#define SCRIPT_DAMAGE_MAGICAL 0x33ee700u  // bit mask; FIRE..LIGHTNING, DIVINE..SONIC, FORCE..DEFENSIVE, SPIRIT_LINK,
                                          // SHADOW_STRIKE: what spell immunity blocks
#define SCRIPT_DAMAGE_PHYSICAL 0xc11830u  // bit mask; NORMAL, ENHANCED, POISON, DISEASE, ACID, DEMOLITION,
                                          // SLOW_POISON: what ethereal blocks
#define SCRIPT_DAMAGE_NONMAGICAL 0x4400030u // bit mask; NORMAL, ENHANCED, DEMOLITION, UNIVERSAL: the only types
                                            // immunity lets through when Misc.MagicImmunesResistDamage is 0

/* Shared attack-type/defense-type multiplier, independently of numeric armor.
 * Enhanced-physical spells use ATK_SPELLS but deliberately skip armor. */
float G_AttackTypeDamageMultiplier(uint32_t atk, uint32_t def) {
    if (atk >= 8) atk = ATK_NONE;
    if (def >= 8) def = 7;
    return game.constants.combatConstantsLoaded
        ? game.constants.damageBonus[atk][def]
        : g_default_damage_table[atk][def];
}

/* The tooltip may use retail/localized prose only while the actual map's
 * multipliers agree with the same stock table used for fallback combat. */
bool G_AttackTypeDamageMultiplierIsDefault(uint32_t atk, uint32_t def) {
    if (atk >= 8 || def >= 8) return false;
    return fabsf(G_AttackTypeDamageMultiplier(atk, def) - g_default_damage_table[atk][def]) < 0.0001f;
}

/* Apply the Warsmash/WC3 damage formula: active attack×defense multiplier,
 * then numeric armor. Positive armor is 1/(1+K*A); negative armor uses the
 * fixed Warcraft penalty curve. Result remains minimum 1 for the
 * existing Open Work Work physical-attack contract. */
static float attack_damage_type(edict_t *attacker, edict_t *target, float base, uint32_t atk);
float G_AttackDamage(edict_t *attacker, edict_t *target, float base) {
    return attack_damage_type(attacker, target, base,
                              attacker && attacker->unit_state && target ? attack_profile(attacker, target)->type : 0);
}

float G_AttackDamageWithType(edict_t *attacker, edict_t *target, float base, uint32_t type) {
    return attack_damage_type(attacker, target, base, type);
}

/* Hits and the armor tooltip (hud_infopanel.c) share this factor. With DefenseArmor=0.10
 * 1.29.2 took 71.43 at +4 but still 121.925 at -4. The penalty uses the stock curve
 * truncated to five decimals, measured at every whole point from 0 through -20. */
float S_ArmorDamageFactor(float armor) {
    float const k = game.constants.combatConstantsLoaded ? game.constants.defenseArmor : 0.06f;
    if (armor >= 0.0f) return 1.0f / (1.0f + armor * k);
    /* Fix (#1669): negative armor counts in whole points toward zero and stops at NEGATIVE_ARMOR_CAP, as in 1.29.2
     * (combat-damage-table.j: -2.5 took 2 - 0.94^2, -30 as -20); the raw value took 2% more at -2.5, 13% at -30. */
    double const points = MIN(truncf(-armor), NEGATIVE_ARMOR_CAP);
    return (float)(floor((2.0 - pow(0.94, points)) * 100000.0) / 100000.0);
}

static float attack_armor_factor(edict_t const *target) { return S_ArmorDamageFactor(G_UnitArmorValue(target)); }

/* Misc.EtherealDamageBonus for one attack type: what an ethereal target's damage is multiplied by. */
static float attack_ethereal_bonus(uint32_t atk) {
    if (atk >= 8) atk = ATK_NONE;
    return game.constants.combatConstantsLoaded ? game.constants.etherealDamageBonus[atk] : g_stock_ethereal_bonus[atk];
}

/* attack_damage_type without its question for spell immunity. */
static float attack_damage_open(edict_t *attacker, edict_t *target, float base, uint32_t atk) {
    if (!attacker || !target || base <= 0.0f) return base;
    /* The receiver's shares (Elune's Grace, Defend, the shields), also when Defend returns its own Piercing arrow
     * (#1939). Fix (#3084): only Elune's Grace was here, so splash and bounces passed Defend by. */
    base = S_DamageTaken(target, atk, base);
    uint32_t def = target->unit_state ? target->unit_state->defense_type : 0;
    float dmg = base * S_TinkerDemolishMultiplier(attacker, target) * G_AttackTypeDamageMultiplier(atk, def);
    /* Ethereal receivers reject physical attack damage, and multiply magic attacks by Misc.EtherealDamageBonus. */
    if (unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL)) {
        if (atk != ATK_MAGIC && atk != ATK_SPELLS) return 0;
        dmg *= attack_ethereal_bonus(atk);
    }
    /* Fix (#1663): the result keeps its fraction, as 1.29.2's did (12 against 2 armor lands 10.7); it was cut to a
     * whole number. */
    return MAX(MIN(base, 1.0f), dmg * attack_armor_factor(target));
}

static float attack_damage_type(edict_t *attacker, edict_t *target, float base, uint32_t atk) {
    /* A hit that resolves anyway (splash, a missile launched before the immunity) is magical damage: it deals 0. */
    bool const immune = attacker && target && base > 0.0f && attack_type_immune(atk, target);
    return immune ? 0.0f : attack_damage_open(attacker, target, base, atk);
}

/* The class G_ScriptDamageAmount picks by a script's attack and damage type. */
typedef enum { SCRIPT_HIT_NEITHER, SCRIPT_HIT_MAGIC, SCRIPT_HIT_PHYSICAL } scriptHitClass_t;

static scriptHitClass_t script_hit_class(scriptDamage_t const *dmg) {
    attackType_t const atk = script_attack_types[dmg->atk % SCRIPT_ATTACK_TYPES];
    uint32_t const mask = dmg->dtype < 32 ? 1u << dmg->dtype : 0;
    bool const resist = !game.constants.combatConstantsLoaded || game.constants.magicImmuneResist;
    if (resist ? atk == ATK_MAGIC || (mask & SCRIPT_DAMAGE_MAGICAL) : !(mask & SCRIPT_DAMAGE_NONMAGICAL))
        return SCRIPT_HIT_MAGIC;
    return resist && ((atk != ATK_NONE && atk != ATK_SPELLS && atk != ATK_MAGIC) || (mask & SCRIPT_DAMAGE_PHYSICAL))
        ? SCRIPT_HIT_PHYSICAL : SCRIPT_HIT_NEITHER;
}

/* Whether the hit passes the unit by: magic a spell-immune one, physical damage an ethereal one. */
static bool script_hit_immune(edict_t *target, scriptHitClass_t kind) {
    return kind == SCRIPT_HIT_MAGIC ? S_UnitSpellImmune(target)
                                    : kind == SCRIPT_HIT_PHYSICAL && unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL);
}

/* What a script's damage (UnitDamageTarget, UnitDamagePoint) takes from a unit, as 1.29.2's unit damage method
 * (CUnit vtable +0x120, 0x6677c0) works it out. With Misc.MagicImmunesResistDamage the types pick a class: magical
 * (ATTACK_TYPE_MAGIC or a magical damage type) does nothing to a spell-immune unit, physical (a weapon attack type
 * or a physical damage type) nothing to an ethereal one; UNKNOWN and UNIVERSAL with ATTACK_TYPE_NORMAL are neither.
 * Armor reduces DAMAGE_TYPE_NORMAL only. Every hit takes the DamageBonus cell of its attack and defense type, and an
 * ethereal target the attack type's EtherealDamageBonus unless an ally dealt it and Misc.EtherealDamageBonusAlly is
 * 0. A hit that gets through never falls below min(amount, 1). */
float G_ScriptDamageAmount(edict_t *target, scriptDamage_t const *dmg) {
    attackType_t const atk = script_attack_types[dmg->atk % SCRIPT_ATTACK_TYPES];
    scriptHitClass_t const kind = script_hit_class(dmg);
    bool const magic = kind == SCRIPT_HIT_MAGIC, ethereal = unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL);
    float amount = MAX(dmg->amount, 0.0f), least = MIN(amount, 1.0f);
    /* TODO: destructables and items have damage methods of their own, not read yet; they take the amount as is. */
    if (!target->unit_state) return amount;
    if (script_hit_immune(target, kind)) return 0.0f;
    /* Fix (#2953): ATTACK_TYPE_NORMAL alone carries a negative amount and heals by it: 1.29.2 gave a Footman (armor 2)
     * 4.5 for -5 (zero-damage.j). It did nothing here. What a shield or an ethereal target makes of one is unmeasured. */
    if (dmg->amount < 0.0f && atk == ATK_SPELLS)
        return dmg->amount * (dmg->dtype == SCRIPT_DAMAGE_NORMAL ? attack_armor_factor(target) : 1.0f) *
               G_AttackTypeDamageMultiplier(atk, target->unit_state->defense_type);
    /* Fix (#1723): Anti-magic Shell, Hardened Skin and Defend take their share of a script's damage, as of a weapon's
     * or a spell's; none of them reached this path. 1.29.2 (unit-damage-abilities.j): the shell's 300 took three
     * 100-point magic hits whole and the fourth hit for 200 (Magic against Large), so it absorbs the amount before
     * the attack type; Hardened Skin took 12 off a 20-point attack and floored a 10-point one at 3, both before 4
     * armor (6.5, 2.4); Defend halved a 100-point pierce attack (44.6 against 89.3). */
    if (magic && (amount = S_AntiMagicShellAbsorb(target, amount)) <= 0.0f) return 0.0f;
    /* Fix (#2186): the 1-point floor does not lift what Hardened Skin left: 1.29.2 (hardened-skin-floor.j) dealt 0.5
     * of a 12.5-point attack to a Mountain Giant with 12 off; ours lifted it to 1. */
    /* Fix (#3084): it reduces an attack's DAMAGE_TYPE_NORMAL only (grace-stack.j); every type lost the 12. */
    if (dmg->attack && dmg->dtype == SCRIPT_DAMAGE_NORMAL) amount = S_HardenedSkinHit(target, dmg->source, amount);
    /* Fix (#3084): Elune's Grace, Defend and the shields reduce any damage of their attack types, not attacks only, and
     * before the floor: 1.29.2 left 0.65 of a 1-point and 0.98 of a 1.5-point Piercing hit on an Archer. */
    amount = S_DamageTaken(target, atk, amount), least = MIN(least, amount);
    /* TODO: retail reads the defense type as "normal" and skips armor for a unit in one flag state (0x2000000 set
     * without 0x80; seemingly a building under construction); which engine state that is has not been traced. */
    if (dmg->dtype == SCRIPT_DAMAGE_NORMAL) amount *= attack_armor_factor(target);
    amount *= G_AttackTypeDamageMultiplier(atk, target->unit_state->defense_type);
    /* Fix (#1761): an ethereal bonus of 0 leaves nothing, and the 1-point floor does not lift it. 1.29.2
     * (combat-ethereal.j) took 0.000 from a Banished enemy for every weapon attack type with DAMAGE_TYPE_MAGIC or FIRE,
     * which pass the ethereal gate, and 100 from a Banished own unit, which takes no bonus; ours floored them to 1. */
    if (ethereal && !(dmg->source && !game.constants.etherealBonusAlly &&
                      G_PlayerTreatsPlayerAsAlly(target->s.player, dmg->source->s.player)) &&
        (amount *= attack_ethereal_bonus(atk)) <= 0.0f)
        return 0.0f;
    return MAX(amount, least);
}

/* Damage sources that trigger a computer's items. Only the primary weapon hit applies attack effects. A buff's damage
 * over time alerts nobody: HIT_TICK calls for no help either, HIT_TICK_ANSWERED is answered as any hit. */
typedef enum {
    HIT_OTHER,
    HIT_TICK,
    HIT_TICK_ANSWERED,
    HIT_PRIMARY,
    HIT_AREA,
    HIT_SCRIPT_TARGET
} damageHit_t;

static void script_damage_unit(edict_t *target, scriptDamage_t const *dmg, uint32_t weapon, damageHit_t hit);
static void script_heal_unit(edict_t *target, scriptDamage_t const *dmg);

/* Who UnitDamagePoint hits: 1.29.2 (0x4aeea0 -> 0x6eb640) enumerates with the target mask its "_" default names,
 * 0xfdd1f00e: ground, air and structure units that are alive and vulnerable, of every owner, the source included
 * (self, player, allies, neutral, enemies). Wards, items and destructables are not in it. A unit counts when its
 * collision circle reaches the radius, as for weapon splash. */
static void damage_point_hit(scriptDamage_t const *dmg, vec2_t const *at, float radius) {
    uint32_t const kinds = WC3_TARGET_FLAG_GROUND | WC3_TARGET_FLAG_AIR | WC3_TARGET_FLAG_STRUCTURE;
    FILTER_EDICTS(other, other->inuse && other->unit_state && !M_IsDead(other) && !S_UnitInvulnerable(other) &&
                  (G_TargetFlagForType(G_UnitTargetType(other)) & kinds) &&
                  Vector2_distance(&other->s.origin2, at) - MAX(0.0f, other->collision) <= radius) {
        if (dmg->amount > 0.0f) script_damage_unit(other, dmg, 0, HIT_OTHER);
        else if (dmg->amount < 0.0f) script_heal_unit(other, dmg);
    }
}

/* A delay above 0 waits as 1.29.2's delayed area damage (0x6ec000) does: the targets are the ones at the point
 * when the delay ends. */
void G_ScriptDamagePoint(scriptDamagePoint_t const *hit) {
    edict_t *ent;
    damagePoint_t *job;
    if (hit->delay <= 0.0f) {
        damage_point_hit(&hit->dmg, &hit->at, hit->radius);
        return;
    }
    /* G_Spawn is NULL with the edict table full (issue #493); G_AddDamagePoint wrote through it. */
    if (!(ent = G_Spawn())) {
        fprintf(stderr, "WC3 UnitDamagePoint: no edict for the %.1f second delay; the hit is dropped\n", hit->delay);
        return;
    }
    job = G_AddDamagePoint(ent);
    *job = (damagePoint_t){ .component = job->component, .fire_ms = level.time + (uint32_t)(hit->delay * 1000.0f),
        .source_spawn_time = hit->dmg.source ? hit->dmg.source->spawn_time : 0, .atk = hit->dmg.atk,
        .dtype = hit->dmg.dtype, .radius = hit->radius, .amount = hit->dmg.amount };
    ent->owner = hit->dmg.source;
    ent->s.origin2 = hit->at;
    ent->svflags |= SVF_NOCLIENT;
    ent->think = damage_point_think;
}

/* The source is the damage's source only while it is the same unit; a reused slot deals it without one. */
void damage_point_think(edict_t *ent) {
    damagePoint_t const *job = G_GetDamagePoint(ent);
    edict_t *src = ent->owner;
    assert(job); /* the thinker is created with its record */
    if (level.time < job->fire_ms) return;
    if (src && (!src->inuse || src->spawn_time != job->source_spawn_time)) src = NULL;
    scriptDamage_t const dmg = { .source = src, .amount = job->amount, .atk = job->atk, .dtype = job->dtype };
    damage_point_hit(&dmg, &ent->s.origin2, job->radius);
    G_FreeEdict(ent);
}

/* Apply damage to target from attacker.
 * If the hit is lethal, the target's die() callback is invoked and the
 * attacker returns to its stand (idle) state.  Otherwise, if the target is
 * able to attack back it issues an automatic counter-attack order. */
static bool t_damage_dispatch_hook(jassDamageEvent_t *ev, edict_t **attacker, float *damage, bool pre) {
    ev->source = *attacker;
    ev->damage = *damage;
    float const result = G_DispatchDamageEvent(ev, pre, false);
    if (!ev->target->inuse || M_IsDead(ev->target)) return false;
    if (*attacker && !(*attacker)->inuse) *attacker = NULL;
    *damage = MAX(0.0f, result);
    return *damage > 0.0f;
}

/* Only a survivor reacts to the hit. A killing blow goes straight to die(), otherwise Awan could
 * start a flee Move that death tears down. AI reactions use the life just before the damage. */
static void attack_survived_hit(edict_t *target, edict_t *attacker, float damage) {
    float const life_before_hit = target->health.value;
    abilityCall_t call = MAKE(abilityCall_t, .entity = attacker);
    G_AddHealth(target, -damage);
    target->hurt_time = level.time;
    G_ConstructionDamaged(target, damage);
    G_CreepGuardDamaged(target);
    S_UnitAbilityEventWithCall(target, A_DAMAGED, &call);
    S_TryUnitAIHitCast(target, attacker, life_before_hit);
    G_BotTeleportHit(target, attacker, life_before_hit);
}

/* The order 1.29.2 gives a hit unit that does not retaliate: to the point ATTACK_HELD_HIT_BACK straight away from its
 * attacker, "attack" (a held unit, attack_answer_hit; one that cannot fight back, S_AttackFleeHit) or a worker's
 * "move". An attacker on the unit's own spot leaves no direction: the point is where it stands (not measured). True
 * when the order is taken. */
bool S_AttackHitBack(edict_t *target, edict_t const *attacker, cstring_t order) {
    vec2_t const away = Vector2_sub(&target->s.origin2, &attacker->s.origin2);
    float const len = Vector2_len(&away);
    vec2_t const point = len > 0.0f ? Vector2_mad(&target->s.origin2, ATTACK_HELD_HIT_BACK / len, &away)
                                    : target->s.origin2;
    return unit_issueorder(target, order, &point);
}

/* A unit that can fight back answers a hit: retaliation, or an issued "attack" while an instant cast holds it. TURN is
 * a creep walking home that turns on the hit; HELD is the hold as it stood before the hit's own reactions. */
static void attack_answer_hit(edict_t *target, edict_t *attacker, bool turn, bool held) {
    if (S_UnitAbilityEvent(target, A_NO_RETALIATE)) return;
    /* Fix (#1521): a unit an instant cast holds answers its first hit with an attack-move to the point 300 behind it,
     * away from its attacker: 1.29.2's Demon Hunter fired the ISSUED point event with no target unit and read
     * GetUnitCurrentOrder = attack (imr3.j, tsc5.j); attackers east, north, west 400 and north 900 gave points 300
     * west, south, east and south (tsc9.j). It took on the enemy beside it on the way. Retaliation issues nothing. An
     * attacker on the unit's own spot leaves no direction: it attack-moves where it stands (not measured). */
    if (held && target->orders->acquire_held) {
        S_AttackHitBack(target, attacker, "attack");
        return;
    }
    S_UnitAbilityEvent(target, A_AUTO_COMBAT_START);
    order_attack_internal(target, attacker, ATTACK_RETALIATION);
    if (target->goalentity == attacker && target->currentmove && target->currentmove->proc == CAbilityAttack) {
        if (turn) G_CreepGuardExplicitOrder(target);
        G_CreepGuardAutoCombat(target);
    }
}

/* A damage trigger can replace an early order. Never issue it again after the callback. HIT_QUIET is a buff's tick. */
typedef enum { HIT_PENDING, HIT_DEFENDED, HIT_FLED, HIT_QUIET } hitResponse_t;
static void attack_hit_reacts(jassDamageEvent_t const *hit, edict_t *attacker, hitResponse_t response);
static bool attack_hit_same_unit(edict_t const *unit, uint32_t serial);

/* Whether the unit walks to an ordered job or works at one. 1.29.2 answered no hit then: not on the way to a building
 * site, a repair, a tree, a mine, home with its load, a transport, an item or a unit to follow, nor chopping, repairing
 * or building (hit-on-errand.j, #2982). Only a plain Move counted here, so a worker hit once gave up its building. A
 * patrol and an attack-move answer, and so does a unit that stands beside the one it follows. The walk back after a
 * fight of its own (s_stop.c) is no job. */
static bool attack_at_job(edict_t const *unit) {
    static abilityProc_t const work[] = {
        CAbilityHarvest, CAbilityWispHarvest, CAbilityGoldMine, CAbilityAcolyteHarvest, CAbilityRepair,
        CAbilityRepairGeneric, CAbilityBuild, CAbilityUnsummon, CAbilityBattlestations, CAbilityAttackGround,
    };
    umove_t const *move = unit->currentmove;
    if (!move || move->proc == CAbilityAttack || move->proc == CAbilityPatrol) return false;
    if (move->proc == CAbilityMove) return unit_is_walking(unit) && unit->orders->guard_state != GUARD_RETURNING;
    FOR_LOOP(i, sizeof(work) / sizeof(*work)) if (move->proc == work[i]) return true;
    return move->travel;
}

static bool attack_idle_on_hit(edict_t const *unit) {
    return !attack_at_job(unit) && unit->orders->creep_guard_phase != CREEP_GUARD_RETURNING;
}

static bool attack_flee_on_hit(edict_t *unit, edict_t *source) {
    return S_SpellIsEnemy(unit, source) && (S_WorkerYields(unit, source) || !attack_can_retaliate(unit, source)) &&
        (!unit->currentmove || unit->currentmove->proc != CAbilityAttack) && S_AttackFleeHit(unit, source);
}

/* A hit cannot touch the unit: out of the world, invulnerable, cycloned or dead. */
static bool damage_target_closed(edict_t *target) {
    return !G_UnitIsWorldActive(target) || S_UnitInvulnerable(target) || S_UnitIsCycloned(target) || M_IsDead(target);
}

/* Legion TD's Crabs used to survive at 0.40 life. Check the same unit threshold before the flee response
 * and again after the damage event, where a script can change the outcome. */
static bool damage_is_lethal(edict_t const *target, float damage) {
    return damage > 0.0f && target->health.value - damage < UNIT_MIN_LIFE;
}

/* 1 for a player number without a client: a test's bare unit, a neutral of a map without one. */
static float G_PlayerDamageHandicap(uint32_t player) {
    return player < game.max_clients && game.clients ? 1.0f + game.clients[player].jass.handicap_damage : 1.0f;
}

static bool T_DamageInternal(edict_t *target, edict_t *attacker, float damage, damageHit_t hit,
                             bool is_attack, uint32_t arrow_code, uint32_t arrow_level,
                             uint32_t attack_type, uint32_t damage_type, uint32_t weapon_type) {
    bool const primary_attack = hit == HIT_PRIMARY;
    bool instant_kill;
    jassDamageEvent_t dmg_ev = {
        .target = target, .source = attacker, .damage = damage, .is_attack = is_attack,
        .attack_type = attack_type, .damage_type = damage_type, .weapon_type = weapon_type,
    };

    /* Fix (#2959): 1.29.2 alerts for every hit from an enemy, a script's, a spell's and a splash as a weapon's, also at
     * an invulnerable unit, but not for a buff's ticks (alert-sources.j, alert-spells.j, alert-ticks.j). */
    bool const tick = hit == HIT_TICK || hit == HIT_TICK_ANSWERED;
    if (attacker && !tick && target->unit_state && G_UnitIsWorldActive(target) && !M_IsDead(target))
        G_WC3_AttackAlert(target, attacker);
    if (damage_target_closed(target)) return false;
    /* whosyourdaddy: an attack on the player's unit does nothing (1.29.2, issue #623). */
    if (is_attack && G_PlayerChatCheat(target->s.player, CHAT_CHEAT_GOD)) return false;
    /* Instant-kill follows the same combat path for units and attackable destructables; the old
     * SVF_MONSTER target gate accidentally excluded gates, trees, and crates from the cheat. */
    instant_kill = attacker && (attacker->svflags & SVF_MONSTER) &&
                   ((target->svflags & SVF_MONSTER) ||
                    (G_IsDestructable(target) && G_DestructableCanBeAttackedBy(attacker, target))) &&
                   (G_PlayerInstantKill(attacker->s.player) ||
                    (is_attack && G_PlayerChatCheat(attacker->s.player, CHAT_CHEAT_GOD)));
    /* An illusion's damage dealt factor scales all it deals (primary hit, splash, bonuses included) rather than
     * adding to the percent auras; stock 0 deals nothing, so no on-hit effect follows either. */
    if (attacker && !instant_kill)
        damage *= MAX(0.0f, 1.0f + unit_status_modifier_total(attacker, WC3_STATUS_MOD_DAMAGE_DEALT_PERCENT)) *
                  G_PlayerDamageHandicap(attacker->s.player);
    if (damage <= 0.0f) {
        /* #1788: the zero factor suppressed the image's hit notification too.
         * Report the landed attack without running any positive-damage effects. */
        if (primary_attack && attacker && (attacker->aiflags & AI_ILLUSION) &&
            dmg_ev.damage > 0.0f && !G_IsDestructable(target)) {
            dmg_ev.damage = 0.0f;
            (void)G_DispatchDamageEvent(&dmg_ev, false, false);
        }
        return false;
    }
    if (!G_IsDestructable(target) && !t_damage_dispatch_hook(&dmg_ev, &attacker, &damage, true))
        return !target->inuse || M_IsDead(target);
    damage = S_ManaShieldDamage(target, damage);
    if (instant_kill) damage = MAX(damage, target->health.value);
    if (damage <= 0.0f) return false;
    if (G_IsDestructable(target)) {
        if (G_DestructableApplyDamage(target, attacker, damage)) {
            attack_finish_after_combat(attacker, target, "destructable_destroyed");
        }
        return true;
    }
    damage = S_SpiritLinkRedirect(target, attacker, damage);
    if (damage <= 0.0f) return false;
    /* The damage taken factor (Berserk) keeps the fraction; it was rounded up to a whole point (#1663). A hit never
     * falls below min(amount, 1), as G_ScriptDamageAmount. */
    damage = MAX(MIN(damage, 1.0f), damage *
        (1.0f + unit_status_modifier_total(target, WC3_STATUS_MOD_DAMAGE_TAKEN_PERCENT)));
    /* The primary hit is now accepted (including full Mana Shield/Spirit
     * Link mitigation). Only now may Incinerate spend mana or mark the victim.
     * Its independent spell bonus can be lethal before physical damage. */
    if (primary_attack && attacker) {
        S_IncinerateOnHit(attacker, target);
        if (!target->inuse || M_IsDead(target)) return true;
    }
    /* Primary attack only: shields, Spirit Link, damage immunities and overkill
     * have already been resolved. Award before death can free this edict. */
    if (primary_attack && attacker)
        S_PillageOnAttackDamage(attacker, target, MIN(target->health.value, damage));
    /* The damage event already reads the life the potion gave (#580, #1652). */
    if (hit != HIT_OTHER && !tick) {
        G_BotUnitHit(target, attacker);
        /* #1651: drinking Invulnerability blocks this hit too. The damage event still fires with zero. */
        if (S_UnitInvulnerable(target)) damage = 0.0f;
    }
    /* #1783 and #2188. The Farm's defenders issue AImove and an unarmed victim or a worker flees before
     * the damage callback. Dispatch the orders together, then recheck both units after triggers. */
    hitResponse_t response = hit == HIT_TICK ? HIT_QUIET : HIT_PENDING;
    if (primary_attack && attacker && !damage_is_lethal(target, damage)) {
        uint32_t const from = level.events.write, victim = target->serial, source = attacker->serial;
        if (G_UnitIsStructure(target)) {
            G_BotAllyHit(target, attacker);
            response = HIT_DEFENDED;
        } else if (damage > 0 && (!S_UnitWeaponsOn(target) || S_WorkerYields(target, attacker)) &&
                   attack_idle_on_hit(target) && attack_flee_on_hit(target, attacker)) {
            response = HIT_FLED;
        }
        if (level.events.write != from) {
            G_RunEventsNow();
            if (!attack_hit_same_unit(target, victim) || M_IsDead(target)) return false;
            if (!attack_hit_same_unit(attacker, source)) attacker = NULL;
        }
    }
    /* GetEventDamage / BlzSetEventDamage / BlzGetEventIsAttack / BlzGetEventDamageTarget / *Type. */
    if (!t_damage_dispatch_hook(&dmg_ev, &attacker, &damage, false))
        return !target->inuse || M_IsDead(target);
    /* Only real post-mitigation unit damage should refresh the owning Hero shortcut's transient attack warning. */
    G_AlertHeroShortcutDamage(target);
    G_TournamentHit(target, attacker, damage);
    /* #2198: 1.29.2 still reports Sleep to the script that dealt the damage. Let the next status
     * update wake the survivor instead of stripping BUsl inside UnitDamageTarget. */
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *sleep = target->unit_state->statuses + i;
        if (!sleep->level || sleep->code != MAKEFOURCC('B','U','s','l')) continue;
        if (!sleep->timestamp) unit_status_invalidate_update_mask(target);
        if (!sleep->timestamp || sleep->timestamp > G_Time() + FRAMETIME)
            sleep->timestamp = G_Time() + FRAMETIME;
    }
    unit_updatestatuses(target);
    /* A real, positive, post-shield/Spirit-Link Black Arrow hit marks the
     * victim before lethal damage dispatches A_STATUS_DEATH. Projectile
     * misses and secondary/spell damage cannot apply the marker. */
    if (primary_attack && arrow_code && arrow_level)
        S_BlackArrowMarkHit(attacker, target, arrow_code, arrow_level);
    else if (primary_attack && attacker && !arrow_code)
        S_BlackArrowOrbOnHit(attacker, target);
    attack_hit_reacts(&dmg_ev, attacker, response);
    return true;
}

/* What follows a hit's damage event: combat state, the call for help, death or the survivor's answer. */
static void attack_hit_reacts(jassDamageEvent_t const *hit, edict_t *attacker, hitResponse_t response) {
    edict_t *target = hit->target;
    float const damage = hit->damage;
    unit_entercombat(attacker, target);
    unit_entercombat(target, attacker);
    G_BotTownHit(target, attacker); /* a lethal hit threatens the town too (#2908) */

    /* Notify the camp while the victim is still alive: killing blows must
     * alert surviving allies too. This is a single non-recursive fan-out.
     * Fix (#2959): a buff's tick calls nobody: in 1.29.2 a Footman that Soul Burn, a Parasite, Slow Poison or Entangling
     * Roots went on hurting went for the source again, its friend stayed (tick-reaction.j). The friend came here. */
    if (response != HIT_QUIET) {
        G_CreepGuardCallForHelp(target, attacker, damage_is_lethal(target, damage));
        G_UnitCallForHelp(target, attacker);
    }
    if (damage_is_lethal(target, damage)) {
        G_SetHealth(target, 0);
        unit_leavecombat(target);
        G_DenyEvent(target, attacker); /* Deny Indicator: a kill by the unit's own side (hud_deny_text.c) */
        target->die(target, attacker);
        /* The killer stands out its backswing first; attack_stop_if_target_invalid ends the order after it (#1006). */
        if (!attacker || !attack_holds_backswing(attacker))
            attack_finish_after_combat(attacker, target, "target_killed");
        return;
    }
    /* Read before the hit's own reactions: a hold that a cast answering this hit sets (an AI's Mana Shield, through
     * S_TryUnitAIHitCast in attack_survived_hit) is for the next hit, not this one (#1521). Read after it, the AI's
     * own hit cast turned this hit into an issued "attack" (wc3_ai_cast_forms.mana_shield_checks_life_before_the_hit). */
    bool const held = target->orders && target->orders->acquire_held;
    attack_survived_hit(target, attacker, damage);
    G_BotHomeHit(target, attacker); /* a computer's unit walking home answers the hit (#1006) */
    if (response != HIT_DEFENDED) G_BotAllyHit(target, attacker);
    if (hit->is_attack) G_BotFleeHit(target, attacker, target->health.value + damage); /* steps back (#868, #1372) */
    /* A creep walking home inside its leash answers the hit (G_CreepGuardReturnHit); it used to skip retaliation
     * until it was home. Leaving the return phase lets G_CreepGuardAutoCombat restart the leash timers. */
    bool const turn = G_CreepGuardReturnHit(target, attacker);
    if (response == HIT_FLED) return;
    bool const idle = turn || attack_idle_on_hit(target);
    /* Fix (#1580): a unit with no weapon that can reach its attacker, not already fighting, runs from it
     * (S_AttackFleeHit); it stood and took the hits. Not from a tick: 1.29.2's Footman stood under Envenomed Spears and
     * Phoenix Fire (tick-reaction.j). */
    if (idle && response != HIT_QUIET && attack_flee_on_hit(target, attacker)) return;
    if (can_attack(target) && idle && S_SpellIsEnemy(target, attacker) && !S_WorkerYields(target, attacker)) {
        attack_answer_hit(target, attacker, turn, held);
    } else if (target->pain) {
        target->pain(target);
    }
}

static bool T_DamageWithDefaultTypes(edict_t *target, edict_t *attacker, float damage, damageHit_t hit,
                                     bool is_attack, uint32_t arrow_code, uint32_t arrow_level) {
    bool const primary_attack = hit == HIT_PRIMARY;
    uint32_t const atk = (primary_attack || is_attack) && attacker && attacker->unit_state && target
        ? jass_attack_type_from_atk(attack_profile(attacker, target)->type) : 0u;
    uint32_t const dtype = (primary_attack || is_attack) ? 4u /* DAMAGE_TYPE_NORMAL */ : 14u /* DAMAGE_TYPE_MAGIC */;
    return T_DamageInternal(target, attacker, damage, hit, is_attack,
                            arrow_code, arrow_level, atk, dtype, 0u);
}

/* Fix (#1763): a hit Defend deflects lands for nothing. 1.29.2 fires the damage event with 0 from the attacker and
 * the victim answers it as any hit (tools/parity/probes/defend-deflect.j: 64 of 122 arrows on Footmen with Defend
 * read 0, and a Footman that had only deflected walked up to its Archer and struck it). T_DamageInternal ends at no
 * damage, so a deflected hit fired nothing and left the victim standing. */
void T_DamageDeflected(edict_t *target, edict_t *attacker) {
    uint32_t const atk = attacker && attacker->unit_state ? attack_profile(attacker, target)->type : ATK_NONE;
    jassDamageEvent_t ev = { .target = target, .source = attacker, .is_attack = true, .damage_type = 4u /* NORMAL */,
        .attack_type = atk != ATK_NONE ? jass_attack_type_from_atk(atk) : 0u };
    gameEvent_t *pub;
    if (damage_target_closed(target)) return;
    G_DispatchDamageEvent(&ev, false, true); /* the player-unit event; BlzSetEventDamage has no pending hit to change */
    if (!target->inuse || M_IsDead(target)) return;
    if (attacker && !attacker->inuse) attacker = NULL;
    if ((pub = G_PublishEventWithValue(target, EVENT_UNIT_DAMAGED, attacker, 0))) pub->is_attack = true;
    ev.damage = 0.0f; /* Deflection has no pending damage, even if a listener wrote a value. */
    attack_hit_reacts(&ev, attacker, HIT_PENDING);
}

/* #1652: UnitDamageTarget used to lose its source in T_DamageTyped. Both attack flags trigger healing
 * on an already wounded victim. Keep the script's damage types and leave point damage and bonus hits alone. */
void S_ScriptDamageTarget(edict_t *target, scriptDamage_t const *dmg, uint32_t weapon) {
    if (target->unit_state) script_damage_unit(target, dmg, weapon, HIT_SCRIPT_TARGET);
    else if (dmg->amount > 0.0f)
        T_DamageInternal(target, dmg->source, dmg->amount, HIT_SCRIPT_TARGET, dmg->attack, 0, 0, dmg->atk, dmg->dtype, weapon);
}

/* Fix (#2953): a script's hit for nothing is a hit in 1.29.2 (zero-damage.j). It alerts the owner, raises the damage
 * event with 0 whatever the trigger writes, and the unit and its friends answer the source; so do a negative amount and
 * any amount at an invulnerable unit. Ours answered false and did nothing. A dead unit and one the damage class passes
 * by get nothing at all. The Sleep spell lasts on, which only lost life ends. */
static void script_damage_unit(edict_t *target, scriptDamage_t const *dmg, uint32_t weapon, damageHit_t hit) {
    edict_t *source = dmg->source;
    uint32_t const victim = target->serial, from = source ? source->serial : 0;
    if (!G_UnitIsWorldActive(target) || M_IsDead(target) || script_hit_immune(target, script_hit_class(dmg))) return;
    S_AIStanceHit(target, script_attack_types[dmg->atk % SCRIPT_ATTACK_TYPES]); /* its order's triggers run */
    if (!attack_hit_same_unit(target, victim) || M_IsDead(target)) return;
    if (source && !attack_hit_same_unit(source, from)) source = NULL;
    float const amount = damage_target_closed(target) ? 0.0f : G_ScriptDamageAmount(target, dmg);
    if (amount > 0.0f) {
        T_DamageInternal(target, source, amount, hit, dmg->attack, 0, 0, dmg->atk, dmg->dtype, weapon);
        return;
    }
    jassDamageEvent_t ev = { .target = target, .source = source, .damage = amount, .is_attack = dmg->attack,
        .attack_type = dmg->atk, .damage_type = dmg->dtype, .weapon_type = weapon };
    if (source) G_WC3_AttackAlert(target, source);
    G_DispatchDamageEvent(&ev, false, false);
    if (!attack_hit_same_unit(target, victim) || M_IsDead(target)) return;
    if (source && !attack_hit_same_unit(source, from)) source = NULL;
    ev.damage = amount;
    attack_hit_reacts(&ev, source, HIT_PENDING);
}

/* Fix (#2953): a negative UnitDamagePoint gives the whole amount, whatever its types, without a damage event, and the
 * units there and their friends still go for the source; 0 does nothing at all (1.29.2, zero-damage.j). */
static void script_heal_unit(edict_t *target, scriptDamage_t const *dmg) {
    jassDamageEvent_t const ev = { .target = target, .source = dmg->source, .damage = dmg->amount };
    attack_hit_reacts(&ev, dmg->source, HIT_PENDING);
}

/* The answer to a spell's hit for nothing, whose event S_SpellHoldTouch raised before. */
void S_SpellHitAnswer(edict_t *target, edict_t *caster) {
    jassDamageEvent_t const ev = { .target = target, .source = caster, .damage_type = 14u /* DAMAGE_TYPE_MAGIC */ };
    attack_hit_reacts(&ev, caster, HIT_PENDING);
}

void T_DamageTyped(edict_t *target, edict_t *attacker, float damage, bool is_attack,
                   uint32_t attack_type, uint32_t damage_type, uint32_t weapon_type) {
    T_DamageInternal(target, attacker, damage, HIT_OTHER, is_attack, 0, 0,
                     attack_type, damage_type, weapon_type);
}

void T_DamageEx(edict_t *target, edict_t *attacker, float damage, bool is_attack) {
    T_DamageWithDefaultTypes(target, attacker, damage, HIT_OTHER, is_attack, 0, 0);
}

void T_Damage(edict_t *target, edict_t *attacker, float damage) {
    T_DamageWithDefaultTypes(target, attacker, damage, HIT_OTHER, false, 0, 0);
}

void T_DamageTick(edict_t *target, edict_t *source, float damage, bool answered) {
    T_DamageWithDefaultTypes(target, source, damage, answered ? HIT_TICK_ANSWERED : HIT_TICK, false, 0, 0);
}

/* #1652: splash and cleave trigger the victim's potion without granting primary attack effects or changing
 * the damage event's existing script-visible types. */
static void attack_area_damage(edict_t *target, edict_t *attacker, float damage) {
    T_DamageWithDefaultTypes(target, attacker, damage, HIT_AREA, false, 0, 0);
}

/* Secondary hits carry the primary weapon's type, not a different weapon selected for the victim.
 * Previously only the primary hit rejected physical damage against Ethereal. A Magic weapon's secondary hit
 * (Storm Hammers passing through, splash, bounce) does nothing to a spell-immune victim either. */
bool S_AttackHitAllowed(edict_t const *attacker, edict_t const *primary, edict_t const *target) {
    uint32_t const atk = attacker && attacker->unit_state ? attack_profile(attacker, primary)->type : ATK_NONE;
    return !unit_hasstatusstate(attacker, WC3_STATUS_STATE_ETHEREAL) && !attack_type_immune(atk, target) &&
           (!unit_hasstatusstate(target, WC3_STATUS_STATE_ETHEREAL) || atk == ATK_MAGIC);
}

static abilityAliasRef_t item_bash_ability(edict_t *attacker) {
    abilityAliasRef_t result = {0};
    uint32_t const base = MAKEFOURCC('A','H','b','h');
    if (!attacker || !G_InventoryCanUseItems(attacker)) return result;
    FOR_LOOP(slot, G_EffectSlots(attacker)) {
        edict_t *item = G_InventoryItem(attacker, slot);
        cstring_t abilities = item ? G_ItemAbilityList(item) : NULL;
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t const alias = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            if (alias && G_AbilityCode(alias) == base) {
                result.alias = alias;
                result.level = 1;
                return result;
            }
        }
    }
    return result;
}

/* The high-ground miss. Units\MiscData.txt's ChanceToMiss ("missile chance to miss if target is moving or on high
 * ground", 0.25 in 1.29.2) is the data; the rest is retail's established behavior: only the high-ground half is
 * active, the ground is the terrain's cliff level, melee weapons never roll, and a flying unit on either side counts
 * as level ground. Both places are read when the hit resolves, a missile's on its arrival. */
static bool attack_high_ground_miss(edict_t const *attacker, edict_t const *target, unitAttack_t const *atk) {
    vec2_t const *from = &attacker->s.origin2, *to = &target->s.origin2;
    /* Fix (#1728): an instant weapon never misses uphill. 1.29.2 (combat-attacks-2.j) landed 124 of 124 Rifleman shots
     * up a cliff and 82 of 116 Archer arrows; every ranged weapon rolled here and Riflemen missed 22%. */
    if (game.constants.missChance <= 0.0f || !atk || atk->type == ATK_NONE || atk->weapon == WPN_INSTANT ||
        S_AttackProfileIsMelee(atk))
        return false;
    if (G_UnitTargetType(attacker) == TARG_AIR || G_UnitTargetType(target) == TARG_AIR) return false;
    if (CM_GetCliffLevelAtPoint(to->x, to->y) <= CM_GetCliffLevelAtPoint(from->x, from->y)) return false;
    return (float)(G_Rand() % 10000) / 10000.0f < game.constants.missChance;
}

/* The misses on the attacker's side of a hit, after the target's Evasion and Drunken Haze: Curse, then the high
 * ground, each a roll of its own. */
static bool attack_misses(edict_t const *attacker, edict_t const *target, unitAttack_t const *atk) {
    float const curse = S_CurseMissChance(attacker);
    if (curse > 0.0f && (float)(G_Rand() % 100) < curse * 100.0f) return true;
    return attack_high_ground_miss(attacker, target, atk);
}

/* Every miss of a hit, the target's (Evasion, Drunken Haze) before the attacker's (Curse, high ground), with retail's
 * floating "miss" over the attacker (hud/hud_miss_text.c). Answers the share of the damage the attack keeps: all of
 * it when it lands, none when a single-target weapon misses, and Misc.MissDamageReduction when an area weapon misses,
 * whose attack lands anyway (Blizzard's combat guide: splash units that miss through Curse, Evasion or Drunken Haze
 * deal 1/2 damage). `area` is the splash resolver's, which rolls once for the aimed unit and its rings; a direct hit
 * asks the weapon. Before, Evasion, Drunken Haze and Curse cancelled an area weapon's hit outright, and only the high
 * ground kept the factor, on the aimed unit alone. */
static float attack_hit_share(edict_t *attacker, edict_t *target, bool area) {
    unitAttack_t const *atk = attacker->unit_state ? attack_profile(attacker, target) : NULL;
    if (!S_EvasionRoll(target) && !S_BrewmasterHazeMiss(attacker) && !attack_misses(attacker, target, atk))
        return 1.0f;
    G_AttackMissEvent(attacker);
    area = area || (atk && (atk->weapon == WPN_ARTILLERY || atk->weapon == WPN_ALINE || atk->weapon == WPN_MSPLASH));
    return area ? game.constants.missFactor : 0.0f;
}

/* A missile can reach a corpse after another hit has killed its target. Such a hit must not produce a second Dark
 * Minion. */
static bool attack_hit_valid(edict_t *attacker, edict_t *target) {
    return attacker && target && !M_IsDead(target) && S_AttackHitAllowed(attacker, target, target);
}

static bool attack_hit_same_unit(edict_t const *unit, uint32_t serial) {
    return unit->inuse && unit->serial == serial && !G_IsDeferredFree(unit);
}

/* Cleaving Attack uses the pre-Skin melee damage with the primary's critical multiplier (#2266). */
static void attack_hit_cleave(edict_t *attacker, edict_t *target, float amount, uint32_t attack_type) {
    uint32_t const cleave_code = G_UnitAbilityLevel(attacker, MAKEFOURCC('A','N','c','a')) ?
        MAKEFOURCC('A','N','c','a') : MAKEFOURCC('A','C','c','e');
    uint32_t const cleave_level = G_UnitAbilityLevel(attacker, cleave_code);
    if (!cleave_level || S_UnitPolymorphed(attacker) ||
        !S_AttackProfileIsMelee(attack_profile(attacker, target))) return;
    float const radius = S_SpellNumber(cleave_code, ABILITY_NUMBER_AREA, cleave_level);
    float const fraction = S_SpellData(cleave_code, cleave_level, 1);
    char name[5];
    cstring_t attachment;
    uint32_t const base = G_AbilityCode(cleave_code);
    memcpy(name, &cleave_code, 4); name[4] = '\0';
    attachment = FindConfigValue(name, "Specialattach");
    if ((!attachment || !*attachment) && base != cleave_code) {
        memcpy(name, &base, 4); name[4] = '\0';
        attachment = FindConfigValue(name, "Specialattach");
    }
    /* Stock ANca/ACce use chest; custom rows can override this socket. */
    if (!attachment || !*attachment) attachment = "chest";
    /* Fix (#1729): the area is a circle of Area centred Area ahead of the attacker toward the target, and it reaches
     * a unit whose collision circle touches it. 1.29.2 (cleave-shape.j, cleave-offset.j, cleave-creep.j: Pit Lords
     * 120 and 80 from their target with Area 200, an Overlord with Area 150, 229 Footmen on grids) fits this with no
     * exception; the centre moves with the attacker, not the target. Ours took centres within Area of the target. */
    vec2_t ahead = Vector2_sub(&target->s.origin2, &attacker->s.origin2);
    /* An attacker standing on its target has no direction to it; its facing stands in (not measured). */
    if (Vector2_len(&ahead) > 0.001f)
        Vector2_normalize(&ahead);
    else
        ahead = MAKE(vec2_t, .x = cosf(attacker->facing), .y = sinf(attacker->facing));
    vec2_t const centre = Vector2_mad(&attacker->s.origin2, radius, &ahead);
    float const cleave_damage = MAX(1.0f, amount * fraction);
    uint32_t const attacker_serial = attacker->serial, target_serial = target->serial;
    FILTER_EDICTS(other, other != target && other != attacker && S_SpellIsAliveTarget(other) &&
                  S_AttackHitAllowed(attacker, target, other) &&
                  S_SpellAllowsAreaTarget(cleave_code, attacker, other) &&
                  Vector2_distance(&other->s.origin2, &centre) - MAX(0.0f, other->collision) <= radius) {
        /* Cleave uses the primary weapon's damage table, without applying the recipient's numeric armor (#1842). */
        uint32_t const defense_type = other->unit_state ? other->unit_state->defense_type : 0;
        G_SpawnAbilityEffectTarget(cleave_code, WC3_EFFECT_SPECIAL, 0, other, attachment, true);
        attack_area_damage(other, attacker, cleave_damage * G_AttackTypeDamageMultiplier(attack_type, defense_type));
        if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial)) break;
    }
}

/* Thorns and Carapace return spell damage based on the percent-adjusted melee roll, before flat on-hit bonuses,
 * Hardened Skin, crit, the attack type or armor. 1.29.2 ignored those stages, but included Claws and Roar (#2266). */
static void attack_hit_reflect(edict_t *attacker, edict_t *target, float roll, float damage) {
    if (M_IsDead(attacker) || !S_SpellIsEnemy(target, attacker) ||
        !S_AttackProfileIsMelee(attack_profile(attacker, target))) return;
    uint32_t const attacker_serial = attacker->serial, target_serial = target->serial;
    float const thorns = S_ThornsMeleeDamageReturn(target, roll);
    float const carapace = S_SpikedCarapaceDamageReturn(target, roll);
    float const barricades = S_SpikedBarricadesDamageReturn(target, damage);
    if (thorns > 0.0f) S_SpellReturnDamage(attacker, target, thorns);
    if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial) ||
        M_IsDead(attacker)) return;
    if (carapace > 0.0f) S_SpellReturnDamage(attacker, target, carapace);
    if (barricades > 0.0f && attack_hit_same_unit(attacker, attacker_serial) &&
        attack_hit_same_unit(target, target_serial) && !M_IsDead(attacker))
        S_SpellReturnDamage(attacker, target, barricades);
}

/* These weapons also exclude Poison and Feedback from the primary hit, even with no bystanders. */
bool S_AttackHasArea(weaponType_t weapon) {
    return weapon == WPN_MSPLASH || weapon == WPN_MBOUNCE || weapon == WPN_MLINE ||
           weapon == WPN_ARTILLERY || weapon == WPN_ALINE;
}

/* The first direct Corruption hit already benefits from -5 armor. An effect's zero-damage
 * trigger can remove either participant before the weapon event. */
static bool attack_before_damage(edict_t *attacker, edict_t *target, abilityAliasRef_t frost) {
    weaponType_t const weapon = attack_profile(attacker, target)->weapon;
    if (weapon == WPN_MISSILE && frost.alias && !S_FrostBreathHit(attacker, target, frost)) return false;
    if (S_AttackHasArea(weapon)) return weapon != WPN_MSPLASH || S_OrbOnHit(attacker, target);
    return S_SlowPoisonOnHit(attacker, target) && S_OrbOnHit(attacker, target) && S_PoisonOnHit(attacker, target);
}

/* A Frost Wyrm's Freezing Breath on an enemy building that its hit took life from. */
static void attack_freeze_building(edict_t *attacker, edict_t *target) {
    static uint32_t const ability = MAKEFOURCC('A','f','r','z'), research = MAKEFOURCC('R','u','f','b');
    uint32_t const level = G_UnitAbilityLevel(attacker, ability);
    gameClient_t *owner = G_GetPlayerClientByNumber(attacker->s.player);
    /* Afrz exists before TFT research; only researched Rufb grants its building-hit effect. */
    if (!level || !G_UnitIsStructure(target) || !S_SpellIsEnemy(attacker, target) || !owner ||
        G_GetPlayerTechResearchedLevel(owner, research) <= 0) return;
    cstring_t buff = S_SpellBuffId(ability, level);
    float const duration = S_SpellDuration(ability, level, false);
    if (!buff || strlen(buff) < 4) buff = "Bfrz";
    if (duration > 0.0f) S_SpellApplyTimedTargetStatus(target, ability, level, buff, duration);
}

/* The hit after its misses were rolled: the splash resolver comes here for the aimed unit, whose roll it made.
 * Fix (#2217): 1.29.2 builds the hit from the raw roll: S_AttackBonus and the flat bonuses added, then
 * critical strike, Hardened Skin, and last the attack type and armor (flat-bonus-armor.j, armor 10 = x0.625: Searing
 * Arrows 3 dealt 0.625 x (roll + 30), Trueshot 2 with it 0.625 x (1.2 roll + 30) as near as its share of the roll
 * reads, a Wind Walk backstab 0.625 x (roll + 100), Black Arrow 3 and Cold Arrows 3 0.625 x (roll + 20 / 15)).
 * Every caller used to mitigate the roll first and add the bonuses after armor. */
static void attack_hit_lands(edict_t *attacker, edict_t *target, attackHit_t const *hit) {
    float const initial_health = target->health.value;
    bool const non_struct_enemy = !G_UnitIsStructure(target) && !S_SpellIsFriend(attacker, target);
    uint32_t const attacker_serial = attacker->serial, target_serial = target->serial;
    /* Asked before the stance: Magic Defense makes a unit immune to the blow after the one that puts it up. A Sorceress
     * still took 5.58 from a creep's Knight in 1.29.2 (stance-on-hit.j, #3234). */
    bool const immune = target->unit_state && attack_type_immune(hit->atk, target);
    float damage = hit->raw;
    if (target->unit_state) S_AIStanceHit(target, hit->atk); /* its order's triggers run */
    if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial) ||
        (target->unit_state && M_IsDead(target))) return;
    S_HumanBreakInvisibility(attacker);
    S_PermanentInvisibilityReveal(attacker);
    /* Swarm missiles and melee bites keep a combined fractional multiplier; every other hit got its bonus at launch. */
    if (G_GetLocustMember(attacker))
        damage *= 1.0f + S_TrueshotAttackBonus(attacker) + S_CommandAuraAttackBonus(attacker)
                + S_WarDrumsAttackBonus(attacker) + S_RoarDamageBonus(attacker)
                + unit_status_modifier_total(attacker, WC3_STATUS_MOD_ATTACK_DAMAGE_PERCENT)
                - S_SoulBurnDamageReduction(attacker);
    float const reflected_roll = damage * hit->share;
    /* An item takes the roll whole and answers no on-hit effect (1.29.2, item-attack.j, #3025). */
    if (G_IsItem(target)) {
        G_PlayCombatImpactSound(attacker, target);
        G_DamageItem(target, reflected_roll);
        return;
    }
    weaponType_t const weapon = attack_profile(attacker, target)->weapon;
    abilityAliasRef_t breath = { 0 };
    damage = S_BlackArrowDamageForShot(hit->arrow_code, hit->arrow_level, damage);
    /* Only one arrow modifier owns an empowered attack. A Black Arrow
     * snapshot must not pick up a new Searing/Frost autocast mid-flight. An arrow ordered at a unit of one's own
     * carries its bonus too (#3098, order-names.j: 15 for a Footman's 5); ours kept it off. */
    if (!hit->arrow_code) {
        bool const takes = !S_SpellIsFriend(attacker, target) || S_ArrowArmed(attacker);
        float const after_searing = !S_UnitIsSilenced(attacker) && takes ? S_SearingArrowDamage(attacker, damage) : damage;
        damage = after_searing + S_ColdArrowsBonus(attacker, target, &breath);
    }
    if (!S_UnitInvulnerable(target) && !attack_before_damage(attacker, target, breath)) return;
    /* The bonus an ability adds to this attack (Wind Walk's backstab). */
    if (non_struct_enemy)
        damage += (float)S_UnitStatusAbilityEvent(attacker, A_ATTACK_DAMAGE_BONUS, NULL);
    float const cleave_roll = damage * hit->share;
    float const critical = non_struct_enemy && target->targtype != TARG_WARD
        ? S_CriticalStrikeMultiplier(attacker, damage) : 1.0f;
    /* Fixed rolls (#2538): 99 doubled loses 12 once (186). Reducing first doubled the loss too (174). */
    damage = S_HardenedSkinHit(target, attacker, damage * critical);
    /* A 40-point hit with Vampirism (+12) deals 32.5 at armor 10, not 37 (#2263). */
    damage += unit_status_modifier_total(attacker, WC3_STATUS_MOD_ATTACK_DAMAGE_FLAT);
    damage = immune ? 0.0f : attack_damage_open(attacker, target, damage, hit->atk) * hit->share;
    float const mana = target->mana.value;
    damage = S_HumanAttackDamage(attacker, target, damage);
    if (damage <= 0.0f) return;
    /* Defend deflects a Piercing hit as it lands, once more after the missile's own roll (#1763). */
    if (S_DefendDeflectsHit(attacker, target, hit->atk, damage)) return;
    /* Feedback burns mana before Defend, but only a landed normal or instant hit announces it.
     * A blocked hit already has Defend's own zero event. */
    if (target->mana.value < mana && (weapon == WPN_NORMAL || weapon == WPN_INSTANT) &&
        !S_DisableEvent(target, attacker)) return;
    if (non_struct_enemy && !(attacker->aiflags & AI_ILLUSION) && !S_UnitPolymorphed(attacker)) {
        abilityAliasRef_t bash = S_ResolveAbilityAlias(attacker, MAKEFOURCC('A', 'H', 'b', 'h'));
        if (!bash.alias) bash = item_bash_ability(attacker);
        if (bash.alias && bash.level && (float)(G_Rand() % 100) < S_SpellData(bash.alias, bash.level, 1)) {
            /* Fix (#1711): the bonus is spell damage of its own, dealt just before the attack's. 1.29.2 (bash-types.j)
             * fired a 25.000 event first on a Footman at armor 0 and 10 and on a Medium Rifleman, 17.500 on a Paladin
             * (Spells against Hero) and none on a spell-immune Dryad. It was added to the attack: one bigger event
             * that took the attack's armor and attack type. Which magical damage type it carries is not known. */
            scriptDamage_t const bonus = { .source = attacker, .amount = S_SpellData(bash.alias, bash.level, 3),
                                           .atk = 0 /* ATTACK_TYPE_NORMAL */, .dtype = 14 /* DAMAGE_TYPE_MAGIC */ };
            T_DamageTyped(target, attacker, G_ScriptDamageAmount(target, &bonus), false, bonus.atk, bonus.dtype, 0);
            if (!target->inuse || M_IsDead(target) || !attacker->inuse) return;
            S_SpellApplyStun(target, S_SpellResistantDuration(bash.alias, bash.level, target));
        }
    }
    S_UnitStatusAbilityEvent(attacker, A_ATTACK_LANDED, non_struct_enemy ? &MAKE(abilityCall_t, .entity = target) : NULL);
    damage = S_PossessionDamageTaken(target, damage);
    if (damage <= 0.0f) return;
    G_PlayCombatImpactSound(attacker, target);
    /* No procs or Lava Spawn replication on invulnerable/fully shielded hits. */
    if (!T_DamageInternal(target, attacker, damage, HIT_PRIMARY, true, hit->arrow_code, hit->arrow_level,
                          jass_attack_type_from_atk(hit->atk), SCRIPT_DAMAGE_NORMAL, 0)) return;
    if (weapon == WPN_NORMAL || weapon == WPN_INSTANT) {
        abilityAliasRef_t const bolt = S_ResolveAbilityAlias(attacker, LIGHTNING_ATTACK_ABILITY);
        attack_lightning_effect(attacker, target, &bolt);
    }
    if (non_struct_enemy && attacker->inuse && !M_IsDead(attacker)) S_LavaSpawnAttackHit(attacker);
    if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial)) return;
    if (weapon != WPN_MISSILE && breath.alias && !M_IsDead(target) && !S_FrostBreathHit(attacker, target, breath)) return;
    /* A swarm member has already flown on by impact. Credit only life lost to this hit, capped at lethal. */
    locustMember_t *member = G_GetLocustMember(attacker);
    if (member) member->damage_credit += MAX(0.0f, initial_health - MAX(0.0f, target->health.value));
    if (target->inuse && target->health.value < initial_health) attack_freeze_building(attacker, target);
    S_CreepAttackOnHit(attacker, target);
    S_PulverizeAttack(attacker, target);
    S_HumanAttackSplash(attacker, target, damage);
    if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial)) return;
    attack_hit_cleave(attacker, target, cleave_roll * critical, hit->atk);
    if (!attack_hit_same_unit(attacker, attacker_serial) || !attack_hit_same_unit(target, target_serial)) return;
    S_MoonGlaiveAttack(attacker, target, damage);
    S_OrbProc(attacker, target);
    {
        unitAttack_t const *profile = attack_profile(attacker, target);
        float const dealt_hp = MAX(0.0f, initial_health - target->health.value);
        if (S_AttackProfileIsMelee(profile)) {
            if (non_struct_enemy && !G_UnitIsMechanical(target) && target->targtype != TARG_WARD)
                G_AddHealth(attacker, dealt_hp * S_VampiricLifeSteal(attacker));
            S_UnitStatusAbilityEvent(target, A_MELEE_ATTACKED, &MAKE(abilityCall_t, .entity = attacker));
        }
        /* A held life steal (Mask of Death) works for ranged attacks too and heals by the damage the hit really did. */
        G_AddHealth(attacker, dealt_hp * S_ItemLifeSteal(attacker, target));
    }
    if (attack_hit_same_unit(attacker, attacker_serial) && attack_hit_same_unit(target, target_serial))
        attack_hit_reflect(attacker, target, reflected_roll, damage);
    if (attack_hit_same_unit(attacker, attacker_serial) && attack_hit_same_unit(target, target_serial))
        S_ItemProcsOnHit(attacker, target, critical > 1.0f);
}

void S_ResolveAttackHitTyped(edict_t *attacker, edict_t *target, attackHit_t hit) {
    if (!attack_hit_valid(attacker, target)) return;
    weaponType_t const weapon = attack_profile(attacker, target)->weapon;
    if ((weapon == WPN_NORMAL || weapon == WPN_INSTANT) && S_OrbBlocksWeapon(attacker, weapon)) return;
    hit.share = attack_hit_share(attacker, target, false);
    if (hit.share > 0.0f) attack_hit_lands(attacker, target, &hit);
}

/* A hit of a weapon that always rolls `damage`. */
void S_ResolveAttackHitWithArrow(edict_t *attacker, edict_t *target, float damage,
                                 uint32_t arrow_code, uint32_t arrow_level) {
    if (!attacker || !attacker->unit_state || !target) return;
    uint32_t const atk = attack_profile(attacker, target)->type;
    S_ResolveAttackHitTyped(attacker, target, MAKE(attackHit_t, .raw = damage + S_AttackBonus(attacker, damage),
        .atk = atk, .arrow_code = arrow_code, .arrow_level = arrow_level));
}

void S_ResolveAttackHit(edict_t *attacker, edict_t *target, float damage) {
    S_ResolveAttackHitWithArrow(attacker, target, damage, 0, 0);
}

/* Swarm steering and on-hit effects must use the same weapon slot as the damage roll. */
unitAttack_t const *S_AttackWeapon(edict_t const *attacker, edict_t const *target) {
    return attack_profile(attacker, target);
}

/* The swarm owns steering, so it has no monster attack move or goalentity to supply the weapon. */
uint32_t S_LocustAttackPoint(edict_t *locust, unitAttack_t const *atk) {
    return (uint32_t)ceilf(MAX(0.0f, atk->damagePoint / attack_speed_divisor(locust)) * 1000.0f);
}

/* #2093: uloc fires a normal homing missile, even at its short reach. Custom melee summons hit directly. */
void S_LocustAttackFire(edict_t *locust, edict_t *target, unitAttack_t const *atk) {
    if (!S_SpellIsEnemy(locust, target) ||
        G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE) ||
        unit_hasstatusstate(target, WC3_STATUS_STATE_INVULNERABLE)) return;
    int const damage = (int)(attack_roll_dice(atk) + atk->temporaryDamageBonus);
    if (atk->weapon != WPN_MISSILE) {
        S_ResolveAttackHitTyped(locust, target, MAKE(attackHit_t, .raw = damage, .atk = atk->type));
        return;
    }
    mat4_t matrix;
    M_GetEntityMatrix(&locust->s, &matrix);
    fire_rocket(locust, &(rocketDesc_t){
        .start = Matrix4_multiply_vector3(&matrix, &atk->origin), .target = target,
        .speed = atk->projectile.speed, .model = atk->projectile.model,
        .damage = damage, .attack_type = atk->type, .attack = atk });
}

/* Who a splash reaches. `mask` is the weapon's splash list (UnitWeapons splashTargsN): unit types in the common.j
 * bits and sides in WC3_SPLASH_FLAG_*. A list naming no side reaches every side, the attacker's own included;
 * destructables have no side. The list was read as a number before, so every stock row fell back to the weapon's
 * own targs and a homing splash was enemies-only whatever its list said.
 * TODO: the attacker never takes its own splash, with or without `notself` in its list (the Cannon Tower's has it).
 * Whether retail lets a list without it hurt the attacker is not established. */
bool S_AttackAreaAllows(edict_t *attacker, edict_t *target, uint32_t mask) {
    uint32_t sides;

    if (!attacker || !target || !target->inuse || target == attacker || M_IsDead(target)) return false;
    if (!(mask & G_TargetFlagForType(G_UnitTargetType(target)))) return false;
    if (!(mask & WC3_SPLASH_FLAG_SIDES) || G_IsDestructable(target)) return true;
    sides = S_TargetSides(attacker, target);
    return ((mask & WC3_SPLASH_FLAG_ENEMY) && (sides & BZ_TARG_BIT(TARG_ENEMIES))) ||
           ((mask & WC3_SPLASH_FLAG_FRIEND) && (sides & BZ_TARG_BIT(TARG_FRIEND))) ||
           ((mask & WC3_SPLASH_FLAG_ALLIES) && (sides & BZ_TARG_BIT(TARG_ALLIES))) ||
           ((mask & WC3_SPLASH_FLAG_PLAYER) && (sides & BZ_TARG_BIT(TARG_PLAYERUNITS))) ||
           ((mask & WC3_SPLASH_FLAG_NEUTRAL) && (sides & BZ_TARG_BIT(TARG_NEUTRAL)));
}

/* #2169: a separate hit after the shell, including beyond its splash. The stock
 * small radius (250) takes precedence inside the medium radius (275). */
static void fragmentation_shards(edict_t *attacker, vec2_t const *impact, uint32_t attack_type) {
    uint32_t const code = MAKEFOURCC('A','f','s','h');
    uint32_t const rank = G_UnitAbilityLevel(attacker, code);
    if (!rank || !G_UnitAbilityResearchAvailable(attacker, code)) return;
    float const full = S_SpellNumber(code, ABILITY_NUMBER_AREA, rank);
    float const medium = S_SpellData(code, rank, 1);
    float const small = S_SpellData(code, rank, 2);
    FILTER_EDICTS(unit, unit->inuse && unit->unit_state && unit != attacker) {
        uint32_t const defense = unit->unit_state->defense_type;
        if (defense != 1 && defense != 7) continue; /* Medium and Unarmored */
        float const distance = Vector2_distance(&unit->s.origin2, impact) - MAX(0.0f, unit->collision);
        if (distance > MAX(full, MAX(medium, small)) || !S_SpellAllowsAreaTarget(code, attacker, unit)) continue;
        uint32_t const field = distance <= full ? 3 : distance <= small ? 5 : 4;
        float const damage = attack_damage_type(attacker, unit, S_SpellData(code, rank, field), attack_type);
        if (damage > 0) attack_area_damage(unit, attacker, damage);
    }
}

/* Use the walker's position when the shot crossed its aim, not the end of its 100 ms move.
 * A teleport is not a walk through the blast. */
static float splash_distance(edict_t *unit, vec2_t const *impact, bool fixed_splash, float part) {
    vec2_t pos = unit->s.origin2;
    if (part < 1 && unit->movement && unit->movement->nav_state == MOVE_NAV_MOVING &&
        !G_UnitHasFlag(unit, UNIT_FLAG_PAUSED)) {
        float const step = Vector2_distance(&unit->old_origin, &pos);
        float const speed = MAX(game.constants.maxUnitSpeed, unit->data.UnitBalance->maxSpeed);
        if (step <= speed * FRAMETIME / 1000.0f) pos = Vector2_lerp(&unit->old_origin, &pos, part);
    }
    /* A zero-collision scout at six from the centre was still inside the five-unit ring. */
    return MAX(0.0f, Vector2_distance(&pos, impact) - MAX(fixed_splash ? 1.0f : 0.0f, unit->collision));
}

/* A line weapon (Impaling Bolt, Storm Hammers) has a separate band extending *behind* the original unit
 * target, along the projectile's captured launch direction. Do not apply
 * splash and penetration twice to the same victim. */
static void resolve_spill_band(edict_t *attacker, edict_t *primary, vec2_t const *impact, float dealt,
                               struct artillery_s const *profile, uint32_t mask, bool missile_splash) {
    float const dx = impact->x - profile->line_origin.x;
    float const dy = impact->y - profile->line_origin.y;
    float const length = sqrtf(dx * dx + dy * dy);
    if (length <= 0.001f) return;
    float const nx = dx / length, ny = dy / length;
    float const splash = MAX(profile->area_full, MAX(profile->area_medium, profile->area_small));
    float last = 0.0f;
    uint32_t last_number = 0;
    /* The victims take the damage in the order the projectile reaches them, each damageLoss less than
     * the one before: every one took the full damage before. One pass per victim finds the next one
     * along the line, so a death in between cannot leave a stale list.
     * TODO: not measured against retail: that the band starts at the target's centre, that the loss
     * compounds per victim (as the same column does per Moon Glaive bounce) and that a victim the damage
     * does nothing to (spell immune against Magic) costs the projectile nothing. */
    while (attacker->inuse) {
        edict_t *next = NULL;
        float best = 0.0f, damage;
        FILTER_EDICTS(other, S_AttackAreaAllows(attacker, other, mask) &&
                      other != primary && !G_IsDestructable(other)) {
            float const ox = other->s.origin2.x - impact->x;
            float const oy = other->s.origin2.y - impact->y;
            float const along = ox * nx + oy * ny;
            float const lateral = fabsf(ox * ny - oy * nx);
            float const collision = MAX(0.0f, other->collision);
            if (along <= 0.0f || along > profile->spill_distance + collision ||
                lateral > profile->spill_radius + collision ||
                Vector2_distance(&other->s.origin2, impact) - collision <= splash) continue;
            if (along < last || (along == last && other->s.number <= last_number)) continue;
            if (next && (along > best || (along == best && other->s.number > next->s.number))) continue;
            next = other;
            best = along;
        }
        if (!next || dealt * (1.0f - profile->damage_loss) < 1.0f) break;
        last = best;
        last_number = next->s.number;
        damage = attack_damage_type(attacker, next, dealt * (1.0f - profile->damage_loss), profile->attack_type);
        if (damage <= 0.0f) continue;
        dealt *= 1.0f - profile->damage_loss;
        uint32_t const serial = next->serial;
        bool const armed = !missile_splash && G_ArmArtilleryBlast(next);
        T_Damage(next, attacker, damage);
        if (armed) G_DisarmArtilleryBlast(next, serial);
    }
}

/* Both fixed and homing shots use the authored rings. Only the primary receives attack-hit listeners. */
static void resolve_splash_point_hit(edict_t *attacker, edict_t *primary, vec2_t const *impact, int raw_damage,
                                     struct artillery_s const *profile, bool missile_splash,
                                     uint32_t arrow_code, uint32_t arrow_level, float part) {
    float max_radius, share = 1.0f;
    bool primary_hit = false;
    uint32_t mask, aimed;
    attackHit_t hit;

    if (!attacker || !impact || raw_damage <= 0 || !profile) return;
    mask = profile->area_targets;
    /* TODO: what retail does with rings and no splash list is not established (only the Hydra's row and profiles
     * built in code have none), so such a weapon keeps the rule from before the lists were read: its own targets,
     * and enemies only around a homing missile. */
    if (!mask) mask = profile->targets_allowed | (missile_splash ? WC3_SPLASH_FLAG_ENEMY : 0);
    /* The unit the attack was aimed at was a legal target of the weapon itself (a Mortar Team's targs1 has ward and
     * item, its splash list has neither), whatever its side. */
    aimed = (mask & ~(uint32_t)WC3_SPLASH_FLAG_SIDES) | profile->targets_allowed;
    if (!missile_splash) {
        artillery_spawn_meat_wagon_impact(attacker, impact);
        artillery_leave_plague_ward(attacker, impact);
        S_BurningOilImpact(attacker, impact);
    }
    max_radius = MAX(profile->area_full, MAX(profile->area_medium, profile->area_small));
    if (max_radius < 0.0f) return;
    /* The attack's one miss roll, against the unit it was aimed at, wherever that unit now stands: a miss (Evasion,
     * Drunken Haze, Curse, high ground) still lands, and the aimed unit, everyone in the rings and a line's band
     * behind it all take the same share. Before, only the aimed unit's own hit rolled, so Evasion cancelled it, the
     * high ground halved it, and the rings took everything either way.
     * Attack Ground (no aimed unit) never rolls: 1.29.2's Mortar Teams shelling a point up a cliff landed 240 of 240
     * whole (attack-damage.md, Missed area attacks). */
    if (primary && primary != attacker && attack_hit_valid(attacker, primary))
        share = attack_hit_share(attacker, primary, true);
    if (share <= 0.0f) return;
    hit = MAKE(attackHit_t, .share = share, .atk = profile->attack_type, .arrow_code = arrow_code, .arrow_level = arrow_level);

    /* Fixed-point blasts (artillery, aline, Attack Ground, non-homing splash) interpolate moving victims
     * to the impact fraction; homing splash resolves around the target's end-of-tick position (#2816). */
    float const impact_part = (!missile_splash || profile->fixed_splash) ? part : 1.0f;
    FILTER_EDICTS(other, S_AttackAreaAllows(attacker, other, other == primary ? aimed : mask)) {
        float const distance = splash_distance(other, impact, profile->fixed_splash, impact_part);
        float factor, damage;

        if (distance <= profile->area_full) factor = 1.0f;
        else if (distance <= profile->area_medium) factor = profile->factor_medium;
        else if (distance <= profile->area_small) factor = profile->factor_small;
        else continue;
        if (factor <= 0.0f) continue;
        damage = MAX(1.0f, (float)raw_damage * factor);
        uint32_t const serial = other->serial;
        bool const armed = !missile_splash && G_ArmArtilleryBlast(other); /* the kill leaves no corpse (#2764) */
        if (other == primary) {
            primary_hit = true;
            if (attack_hit_valid(attacker, other)) hit.raw = damage, attack_hit_lands(attacker, other, &hit);
        } else {
            damage = attack_damage_type(attacker, other, damage, profile->attack_type) * share;
            attack_area_damage(other, attacker, damage);
        }
        if (armed) G_DisarmArtilleryBlast(other, serial);
    }
    if (!missile_splash && attacker->inuse) fragmentation_shards(attacker, impact, profile->attack_type);
    if (missile_splash && !primary_hit && primary && primary->inuse && primary != attacker &&
        attack_hit_valid(attacker, primary)) {
        /* In 1.29.2 a scout moved clear of a non-homing blast still took its outer-ring share. */
        hit.raw = profile->fixed_splash ? raw_damage * profile->factor_small : (float)raw_damage;
        if (hit.raw <= 0) return;
        attack_hit_lands(attacker, primary, &hit);
    }
    /* A direct, researched tree attack is legal even if the weapon's splash
     * target mask omits TREE. Follow-through never damages trees. */
    if (!primary_hit && primary && G_DestructableIsAttackable(primary) &&
        primary->targtype == TARG_TREE && profile->tree_attack_allowed && attack_hit_valid(attacker, primary)) {
        hit.raw = (float)raw_damage;
        attack_hit_lands(attacker, primary, &hit);
    }
    if (profile->spill_distance > 0.0f && profile->spill_radius > 0.0f && primary && !G_IsDestructable(primary))
        resolve_spill_band(attacker, primary, impact, (float)raw_damage * share, profile, mask, missile_splash);
}

void S_ResolveArtilleryPointHit(edict_t *attacker, edict_t *primary, vec2_t const *impact, int raw_damage,
                                struct artillery_s const *profile) {
    resolve_splash_point_hit(attacker, primary, impact, raw_damage, profile, false, 0, 0, 1);
}

void S_ResolveMissileSplashHit(edict_t *attacker, edict_t *primary, vec2_t const *impact, int raw_damage,
                               struct artillery_s const *profile) {
    resolve_splash_point_hit(attacker, primary, impact, raw_damage, profile, true, 0, 0, 1);
}

/* The flight mode and the splash policy both belong to the launched shot, even across a saved game. */
void S_ResolveSplashProjectile(edict_t *shot, edict_t *primary, vec2_t const *impact, float part) {
    artillery_t const *profile = G_GetArtillery(shot);
    bool const missile = !(shot->aiflags & AI_PROJECTILE_FIXED_TARGET) || (profile && profile->fixed_splash);
    uint32_t const code = shot->missile->arrow_ability, rank = shot->missile->arrow_level;
    resolve_splash_point_hit(shot->owner, primary, impact, shot->damage, profile, missile, code, rank, part);
}

void S_ResolveArtilleryHit(edict_t *attacker, edict_t *target, int raw_damage) {
    vec2_t impact;
    unitAttack_t const *atk;
    struct artillery_s profile = { 0 };
    if (!target) return;
    atk = attack_profile(attacker, target);
    if (!atk) return;
    profile.attack_type = atk->type;
    profile.targets_allowed = atk->targetsAllowed;
    profile.area_full = atk->areaFull; profile.area_medium = atk->areaMedium; profile.area_small = atk->areaSmall;
    profile.factor_medium = atk->factorMedium; profile.factor_small = atk->factorSmall;
    if (attacker->data.UnitWeapons)
        profile.area_targets = atk == &attacker->unit_state->attack2 ? attacker->data.UnitWeapons->attack2.areaTargets
                                                       : attacker->data.UnitWeapons->attack1.areaTargets;
    impact = target->s.origin2;
    S_ResolveArtilleryPointHit(attacker, target, &impact, raw_damage, &profile);
}

static bool attack_animation_can_finish(edict_t const *ent) {
    return ent && ent->animation && ent->animation->interval[1] > ent->animation->interval[0];
}

static void attack_set_backswing_deadline(edict_t *ent) {
    S_AttackRateChanged(ent); /* the running cooldown first: attack_rate stands for both */
    float const rate = ent->unit_state->attack_rate = attack_speed_divisor(ent);
    uint32_t duration = (uint32_t)ceilf(MAX(0.0f, ACTIVE_ATTACK(ent)->backswingPoint / rate) * 1000.0f);
    ent->unit_state->attack_backswing_end_time = G_Time() + duration;
}

static float attack_backswing_remaining(edict_t const *ent) {
    int32_t remaining = ent ? (int32_t)(ent->unit_state->attack_backswing_end_time - G_Time()) : 0;
    return remaining > 0 ? remaining / 1000.0f : 0.0f;
}

/* Fix (#1149): between two swings the attacker stands through its backswing, then chases a target beyond its weapon's
 * range at once, during the cooldown, and stops within that range, as in 1.29.2
 * (tools/parity/probes/attack-cooldown-chase.j): a Rock Golem whose Peasant was put 200 beyond its edge at the hit
 * walked 0.3 to 0.35 s after it and stopped 95 away, a ranged troll at 494 of its 500. Here the cooldown and the
 * chase counted RngBuff as range, so the Golem stood out its 1.35 s cooldown and a fleeing Peasant got away. */
static bool attack_holds_backswing(edict_t const *ent) { return attack_backswing_remaining(ent) > 0.0f; }

/* Whether a script's "attackonce" has dealt its blow. A blow before the order (react_end) is another order's, and one
 * whose windup broke off never set the backswing. */
static bool attack_once_dealt(edict_t const *ent) {
    uint32_t const hit = ent->unit_state->attack_hit_time, end = ent->unit_state->attack_backswing_end_time;
    return G_GetCurrentOrderId(ent) == G_OrderId("attackonce") && G_GetIssuedOrderTarget(ent) == ent->goalentity &&
        (int32_t)(hit - ent->orders->react_end) >= 0 && (int32_t)(end - hit) >= 0;
}

/* Fix (#3070): "attackonce" was refused. 1.29.2 deals one blow and ends the order with its backswing: 1.01 s after a
 * Footman's swing began, 0.88 s after a Rifleman's, 1.01 s after an Archer's, whose arrow had yet to land
 * (attack-once-times.j). The unit then stands, and takes on an enemy by itself as any idle one. */
static bool attack_once_done(edict_t *ent) {
    if (!attack_once_dealt(ent)) return false;
    if (attack_holds_backswing(ent)) return true;
    G_ClearActiveUnitOrder(ent);
    attack_finish_after_combat(ent, ent->goalentity, "attack_once");
    return true;
}

/* Does an attacker whose hit is dealt stay on a target that left its reach? A mobile one for its backswing, then it
 * chases. Fix (#2900): one that cannot move until its weapon is ready, where it let go at the backswing's end and its
 * head swung back early: 1.29.2's Serpent Ward (cooldown 1.5) and Guard Tower (0.9) dropped the attack 1.6 and 1.0 s
 * after its order (tools/parity/probes/no-move-units.j). A tower with another enemy in reach turns to that one at once,
 * which keeps its measured cadence (#2816). */
static bool attack_keeps_lost_target(edict_t *ent) {
    if (attack_holds_backswing(ent)) return true;
    if (!(ent->aiflags & AI_IMMOBILE) || !attack_is_cooling_down(ent)) return false;
    return !G_UnitIsStructure(ent) || ent->orders->attack_ordered || !G_FindNearestEnemy(ent, G_AcquisitionRange(ent));
}

static void damage_target(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) return;
    S_AttackDamagePoint(ent, ent->goalentity); /* the victim's friends' autocast (Frost Armor, #1631) */
    if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER) || !ent->goalentity) return;
    umove_t const *move = ent->currentmove;
    edict_t *target = ent->goalentity;
    attack_set_backswing_deadline(ent);
    uint32_t arrow_code = 0, arrow_level = 0;
    S_ArrowCastLaunch(ent);
    if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER) || !target->inuse || M_IsDead(target)) return;
    S_BlackArrowPrepareAttack(ent, target, &arrow_code, &arrow_level);
    if (!attack_weapon_dud(ent, ACTIVE_ATTACK(ent)))
        S_ResolveAttackHitTyped(ent, target, MAKE(attackHit_t, .raw = attack_launch_damage(ent),
            .atk = ACTIVE_ATTACK(ent)->type, .arrow_code = arrow_code, .arrow_level = arrow_level));
    if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER)) return;
    /* Count committed weapon swings, not issued orders or approach frames.
     * Damage (including the final Siege strike) has been resolved before the
     * club expires and changes the effective profile. */
    S_WarClubConsumeAttack(ent);
    /* Normal units enter recovery from the attack animation's end callback.
     * Some building models (notably Orc Burrows in the current asset path) do
     * not resolve a usable attack sequence. Their damage-point timer still
     * fires the first hit, but M_MoveFrame() can never reach the move endfunc,
     * leaving the attack state parked at wait==0 forever. Treat the completed
     * hit as the end of the windup when there is no finite animation to drive
     * that transition. A lethal hit may already have resumed Follow or the next
     * queued order, so only the unchanged attack may enter this recovery. */
    if (ent->currentmove == move && ent->goalentity == target &&
        S_AttackCanTarget(ent, target) && !attack_animation_can_finish(ent))
        attack_melee_cooldown(ent);
}

static void throw_missile(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    S_AttackDamagePoint(ent, ent->goalentity); /* the victim's friends' autocast (Frost Armor, #1631) */
    if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER) || !ent->goalentity) return;
    edict_t *other = ent->goalentity;
    /* Roll at launch, but defer target armor/type mitigation until impact so
     * armor or defense changes while the projectile is in flight are honored. */
    int damage = (int)attack_launch_damage(ent);
    mat4_t matrix;
    unitAttack_t const *atk = ACTIVE_ATTACK(ent);
    M_GetEntityMatrix(&ent->s, &matrix);
    vec3_t origin = Matrix4_multiply_vector3(&matrix, &atk->origin);
    vec2_t impact = other->s.origin2;
    uint32_t arrow_code = 0, arrow_level = 0;
    cstring_t missile_art;
    float missile_speed = atk->projectile.speed;
    S_ArrowCastLaunch(ent);
    if (!ent->inuse || (ent->svflags & SVF_DEADMONSTER) || !other->inuse || M_IsDead(other)) return;
    S_BlackArrowPrepareAttack(ent, other, &arrow_code, &arrow_level);
    missile_art = arrow_code ? G_AbilityEffectArt(arrow_code, WC3_EFFECT_MISSILE, 0) :
                               S_SearingArrowsMissileArt(ent);
    if (arrow_code) {
        /* The authored Black Arrow ability overrides the normal ranged
         * projectile speed when configured, without mutating weapon data. */
        cstring_t const speed_text = S_SpellString(arrow_code, "Missilespeed", 0);
        float const configured = speed_text ? (float)atof(speed_text) : 0.0f;
        if (isfinite(configured) && configured > 0.0f) missile_speed = configured;
    }
    attack_set_backswing_deadline(ent);
    /* Lightning Attack's hit lands DataA ("Lit1", 0.25 s) after its bolt appears, however far the target is. The missile
     * that carries it has no model. An arrow ability's missile flies as it did: that pair is not measured. */
    abilityAliasRef_t const bolt = S_ResolveAbilityAlias(ent, LIGHTNING_ATTACK_ABILITY);
    bool const lightning = !missile_art && attack_lightning_effect(ent, other, &bolt);
    if (lightning) {
        vec3_t const at = G_UnitImpactPoint(other);
        float const delay = S_SpellData(bolt.alias, bolt.level, 1);
        missile_speed = delay > 0.0f ? Vector3_distance(&origin, &at) / delay : 0.0f; /* 0 hits at once */
    }
    fire_rocket(ent, &(rocketDesc_t) {
        .start = origin,
        .target = other,
        .fixed_target = (atk->weapon == WPN_ARTILLERY || atk->weapon == WPN_ALINE) ? &impact : NULL,
        .speed = missile_speed,
        .model = missile_art ? G_RegisterModel(missile_art) : lightning ? 0 : atk->projectile.model,
        .arrow_ability = arrow_code,
        .arrow_level = arrow_level,
        .allow_destroyer_orb = !arrow_code,
        .damage = damage,
        .attack_type = atk->type,
        .attack = atk,
        .impaling_line = attack_spill_distance(ent, atk) > 0.0f && !G_IsDestructable(other),
        .tree_attack_allowed = atk->weapon == WPN_ALINE &&
                               G_ImpalingBoltResearchLevel(ent) > 0 && G_IsDestructable(other),
        .area_targets = ent->data.UnitWeapons ? (atk == &ent->unit_state->attack2 ? ent->data.UnitWeapons->attack2.areaTargets : ent->data.UnitWeapons->attack1.areaTargets) : 0,
    });
    S_RevealShot(ent, other);
    S_WarClubConsumeAttack(ent);
    /* Fix: the shot used to enter the "stand ready" recovery at release for every model, which cut the attack sequence
     * where the projectile left: the Firelord's lava ball (Attack 1.167 s, dmgpt1 0.5), a Forest Troll's spear
     * (Attack - 1 1.5 s, dmgpt1 0.3). 1.29.2 plays the sequence to its end (tools/parity/probes/attack-animation-tail.j:
     * the Troll's raise and crouch run 0.6 to 1.2 s past its backswing). The tail stays in the attack move, where
     * ai_ranged starts the next shot when cooldown allows (attack_swing_again), so a sequence longer than
     * the cooldown still does not stretch the cadence; the sequence's end enters recovery (attack_ranged_cooldown).
     * A model without a finite attack sequence enters it here, as damage_target does. */
    if (S_AttackCanTarget(ent, ent->goalentity) && !attack_animation_can_finish(ent))
        attack_ranged_cooldown(ent);
//    gi.WriteByte (svc_temp_entity);
//    gi.WriteByte(TE_MISSILE);
//    gi.WritePosition(&origin);
//    gi.WriteShort(ent->unit_state->attack1.projectile.model);
//    gi.WriteShort(ent->unit_state->attack1.projectile.speed);
//    gi.WriteShort(Vector2_len(&dir) * 1000 / ent->unit_state->attack1.projectile.speed);
//    gi.WriteAngle(atan2(dir.y, dir.x));
//    gi.multicast(&ent->s.origin, MULTICAST_PHS);
}

/* A fast weapon can hit and become ready on the same server frame. Waiting for the next think
 * loses the part of cooldown already spent. The hit itself can kill, redirect or enter recovery. */
static void attack_run_windup(edict_t *ent, void (*hit)(edict_t *), void (*start)(edict_t *)) {
    umove_t const *move = ent->currentmove;
    edict_t const *target = ent->goalentity;
    if (ent->wait <= 0.0f) return;
    unit_runwait(ent, hit);
    if (ent->currentmove != move || ent->goalentity != target || ent->wait > 0.0f || attack_is_cooling_down(ent) ||
        attack_once_dealt(ent)) return;
    if (attack_stop_if_target_invalid(ent) || attack_target_out_of_base_range(ent) ||
        attack_target_too_close(ent) || G_TryUnitSwingAutocast(ent)) return;
    attack_swing_again(ent, start);
}

static void ai_melee(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    if (attack_once_done(ent)) return;
    /* Fix (#1149): a pending melee hit (wait > 0) lands while the target stays within range plus RngBuff1, as in
     * 1.29.2, where a target moved away after EVENT_UNIT_ATTACKED took the hit up to 380 with the stock buffer of 250
     * and not at 400, up to 240 with 100, up to 140 with 0 (centres apart, collisions 32 and 16, range 100). Here the
     * windup was cancelled at the base range, so a Rock Golem's first swing at a passing Peasant missed. The swing
     * still starts only within the base range, and the backswing after the hit keeps it. The minimum range does not
     * stop it either (ai_ranged). */
    if (ent->wait > 0.0f ? attack_target_out_of_swing_range(ent) :
        attack_target_out_of_base_range(ent) || attack_target_too_close(ent)) {
        if (ent->wait <= 0.0f && attack_keeps_lost_target(ent)) return; /* the hit is dealt: stand out the backswing */
        ent->wait = 0.0f;
        attack_walk(ent);
        return;
    }
    /* Fix: once the hit is dealt (wait spent), the rest of the swing animation is time between two swings, with the
     * cast turn of ai_melee_cooldown. A unit whose swing outlasts its weapon cooldown starts the next one from the
     * animation's end (attack_melee_cooldown) without that move, so a creep Blademaster had his turn only as the fight
     * started and never cast Wind Walk under a third mid-fight; 1.29.2's did 0.3 s after (#819). */
    if (ent->wait <= 0.0f && G_TryUnitSwingAutocast(ent)) return;
    if (attack_swing_again(ent, attack_melee)) return;
    unit_facegoal(ent);
    /* A timer can order a shot inside this frame. Spend only the part after the order. */
    if (S_InstantShotPending(ent) && (int32_t)(ent->unit_state->attack_hit_time - G_Time()) > 0) {
        ent->wait = (ent->unit_state->attack_hit_time - G_Time()) / 1000.0f;
        return;
    }
    attack_run_windup(ent, damage_target, attack_melee);
}

static void ai_ranged(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    if (attack_once_done(ent)) return;
    /* A pending ranged windup survives target movement up to range + RngBuff for mobile units and
     * immobile towers alike (Witch Doctor #2014; Cannon/Guard Tower and Mortar Team #2816).
     * Fix (#3083): and a target that is inside the minimum range by then. 1.29.2's Mortar Team fired in every scene of
     * min-windup.j, at one put or walked to 100 or 200 from it 0.01 to 0.9 s into the swing. Ours dropped the shot. */
    if (ent->wait > 0.0f ? attack_target_out_of_swing_range(ent) :
        attack_target_out_of_base_range(ent) || attack_target_too_close(ent)) {
        if (ent->wait <= 0.0f && attack_keeps_lost_target(ent)) return; /* the shot is gone: stand out the backswing */
        ent->wait = 0.0f;
        attack_walk(ent);
        return;
    }
    /* Once the shot is gone (wait spent) the rest of the sequence is time between two shots, as for a swing
     * (ai_melee): the autocast turn of ai_ranged_cooldown, and the next shot when cooldown has run out. */
    if (ent->wait <= 0.0f && (G_TryUnitSwingAutocast(ent) || attack_swing_again(ent, attack_ranged))) return;
    if (ent->wait > 0.0f && G_TryUnitWindupAutocast(ent)) return; /* Fix (#1247): the scan's turn comes in the windup too */
    unit_facegoal(ent);
    attack_run_windup(ent, throw_missile, attack_ranged);
}

static float attack_minimum_range(edict_t const *ent) {
    return ent && ent->data.UnitWeapons ? MAX(0.0f, ent->data.UnitWeapons->minimumAttackRange) : 0.0f;
}

/* Distance from the attacker's collision edge to the target's collision edge, or to a destructable's authored
 * pathing footprint. Fix: a building is reached at its collision circle (ucol), as in 1.29.2, where a Footman swung
 * at a Barracks (collision 144, an 8x8-cell core) from 260 between centres on its axis and its diagonal alike, at a
 * Town Hall (176, a 12x12 core) from 293, and a Rifleman fired at the Barracks from 576 both ways
 * (tools/parity/probes/melee-reach-building.j). The engine measured buildings to the footprint too, so on a diagonal
 * it swung from up to 50 farther than retail and on a Barracks' axis walked closer. A footprint corner can stand out
 * past the circle's reach (a Town Hall's at 271): an attacker whose pathing square is pressed against the footprint
 * is in reach, as retail's swung there. Fix: the circle is the building's authored ucol, read from its own rows; its
 * edict collision is half its pathing core (a Barracks' 128, a Town Hall's 192), which a Tauren reached a Barracks'
 * diagonal at 256 instead of retail's 284 by (t_structure_reach_ucol.c). */
static float attack_target_distance(edict_t const *ent, edict_t const *target, vec2_t const *at) {
    float const edge = MAX(0.0f, ent ? ent->collision : 0.0f);
    float footprint, circle, tcol;
    if (!ent || !target) return FLT_MAX;
    tcol = G_UnitIsStructure(target) ? G_UnitRowsCollision(target->data.UnitBalance, target->data.UnitData) : target->collision;
    circle = MAX(0.0f, Vector2_distance(&target->s.origin2, at) - edge - MAX(0.0f, tcol));
    edict_t const *base = G_UnitIsStructure(target) ? G_FootprintOf(target) : G_IsDestructable(target) ? target : NULL;
    if (base && base->pathtex && (footprint = CM_DistanceToPathingFootprint(base, at)) < FLT_MAX) {
        footprint = MAX(0.0f, footprint - edge);
        if (!G_UnitIsStructure(target)) return footprint;
        /* Even footprints extend one cell farther west and south. Measuring from the unit origin with
         * symmetric slack made it swing early on one corner and walk around the opposite one (#1940). */
        box2_t const box = G_FootprintBox(at, edge);
        vec2_t const center = Box2_center(&box);
        if (CM_SquareGapToPathingFootprint(base, &center) <= box.max.x - center.x)
            return MIN(footprint, circle);
    }
    return circle;
}

/* Fix (#3008): a tree's trunk does not count: 1.29.2's Mortar Team (250, collision 32) took one 276 from its middle as
 * too close and fired at one 284 away (attack-tree-group.j), where the footprint kept ours off up to 346. */
bool S_AttackTooClose(edict_t const *ent, edict_t const *target) {
    float const minimum = attack_minimum_range(ent);
    if (!ent || !target || minimum <= 0.0f) return false;
    if (target->targtype == TARG_TREE)
        return Vector2_distance(&target->s.origin2, &ent->s.origin2) - MAX(0.0f, ent->collision) < minimum;
    return attack_target_distance(ent, target, &ent->s.origin2) < minimum;
}

static bool attack_target_too_close(edict_t *ent) {
    return ent && S_AttackTooClose(ent, ent->goalentity);
}

/* RngBuff applies until the simulation-time deadline, even while another
 * ability owns the unit's think callback. */
static bool attack_is_cooling_down(edict_t const *ent) {
    return ent && ent->unit_state->attack_cooldown_end_time &&
        (int32_t)(ent->unit_state->attack_cooldown_end_time - G_Time()) > 0;
}

/* Recovery animation waits use seconds; derive them only when needed from simulation milliseconds. */
static float attack_cooldown_remaining(edict_t const *ent) {
    return attack_is_cooling_down(ent) ? (ent->unit_state->attack_cooldown_end_time - G_Time()) / 1000.0f : 0.0f;
}

static void attack_set_cooldown(edict_t *ent, float seconds) {
    uint32_t duration = (uint32_t)ceilf(MAX(0.0f, seconds) * 1000.0f);
    ent->unit_state->attack_cooldown_end_time = G_Time() + duration;
    ent->unit_state->attack_rate = attack_speed_divisor(ent); /* for S_AttackRateChanged */
}

/* Which reach an attack-range check uses: the weapon's range, that plus RngBuff while the weapon cools down (the
 * chase hysteresis), or that plus RngBuff always (a melee swing whose hit is still pending, #1149). */
typedef enum { ATTACK_REACH_BASE, ATTACK_REACH_COOLDOWN, ATTACK_REACH_SWING } attackReach_t;

#define ATTACK_REACH_MIN 32.0f // world units, one pathing cell; the least reach between collision edges 1.29.2 showed (attack-range-0.j)
static bool attack_pressed_on(edict_t const *ent, edict_t const *target, float gap, vec2_t const *at);

/* Centralize attack-range geometry so buffered cooldown range and true firing
 * range share the same footprint/minimum-range-independent distance contract. */
static bool attack_target_out_of_range_at(edict_t const *ent, edict_t const *target, attackReach_t reach, vec2_t const *at) {
    if (!ent || !target) return true;
    unitAttack_t const *attack = attack_profile(ent, target);
    /* An armed arrow is shot from its ability's Rng where that reaches further (#1445); the weapon's range bound it.
     * Fix (#2139): Ensnare's Melee Attack Range is the least a netted unit reaches, 128 where a Footman's is 90. Ours
     * took it for the reach of every one, so a netted Rifleman shot no further than that; 1.29.2's hits at 400 and a
     * Wind Rider at 400 (tools/parity/probes/net-range.j). */
    float range = MAX(MAX(attack->range, S_ArrowCastRange(ent)), S_EnsnareMeleeRange(ent));
    if (reach == ATTACK_REACH_SWING || (reach == ATTACK_REACH_COOLDOWN && attack_is_cooling_down(ent)))
        range += MAX(0.0f, attack->rangeBuffer);
    float const gap = attack_target_distance(ent, target, at);
    return gap > range && !(range < ATTACK_REACH_MIN * 2.0f && attack_pressed_on(ent, target, gap, at));
}

static bool attack_target_out_of_range_for_mode(edict_t const *ent, edict_t const *target, attackReach_t reach) {
    return !ent || attack_target_out_of_range_at(ent, target, reach, &ent->s.origin2);
}

/* Fix (#2939): however short its range, a weapon reaches a target 32 from its collision edge, and one whose square of
 * pathing cells its own touches. 1.29.2's Footman of range 0 to 30 hit another from 91 between centres (collision 31
 * each), a Rifleman (32) from 107 and 113, a Peasant from 80, a Footman a tower from 131 (attack-range-0.j). One of
 * range 0 walked round its target here and never hit. */
static bool attack_pressed_on(edict_t const *ent, edict_t const *target, float gap, vec2_t const *at) {
    if (gap <= ATTACK_REACH_MIN) return true;
    if (gap > ATTACK_REACH_MIN * 2.0f || (target->svflags & SVF_MONSTER) == 0 || G_UnitIsStructure(target)) return false;
    box2_t const own = G_FootprintBox(at, ent->collision), held = G_FootprintBox(&target->s.origin2, target->collision);
    return own.min.x <= held.max.x && held.min.x <= own.max.x && own.min.y <= held.max.y && held.min.y <= own.max.y;
}

float S_AttackReachGap(edict_t const *ent, edict_t const *target) {
    return attack_target_distance(ent, target, &ent->s.origin2) - attack_profile(ent, target)->range;
}

/* The unit cannot leave its place, as a tower or under a net, and the target is out of its reach from there. */
bool S_AttackHeldShort(edict_t const *ent, edict_t const *target) {
    return (G_UnitStandsFast(ent) || S_UnitIsBound(ent)) && attack_target_out_of_range_for_mode(ent, target, ATTACK_REACH_BASE);
}

/* Steering needs the same unbuffered range as the first swing, evaluated at the end of the open line. */
bool S_AttackCanReachFrom(edict_t const *ent, vec2_t const *at) {
    return !attack_target_out_of_range_at(ent, ent->goalentity, ATTACK_REACH_BASE, at);
}

static bool attack_target_out_of_range_for(edict_t const *ent, edict_t const *target) {
    return attack_target_out_of_range_for_mode(ent, target, ATTACK_REACH_COOLDOWN);
}

static bool attack_target_out_of_range(edict_t *ent) {
    return !ent || attack_target_out_of_range_for(ent, ent->goalentity);
}

static bool attack_target_out_of_base_range(edict_t *ent) {
    return !ent || attack_target_out_of_range_for_mode(ent, ent->goalentity, ATTACK_REACH_BASE);
}

static bool attack_target_out_of_swing_range(edict_t *ent) {
    return !ent || attack_target_out_of_range_for_mode(ent, ent->goalentity, ATTACK_REACH_SWING);
}

/* Movement-disabled attackers (ordinary towers/buildings) must not auto-acquire
 * something they can see but can never approach.  Mobile units still acquire
 * throughout uacq and chase normally; Hold Position keeps its separate
 * disable-chase lifecycle. */
bool S_AttackCanAutoAcquire(edict_t const *attacker, edict_t const *target) {
    /* Script-hidden units (ShowUnit(u, false)) do not auto-acquire in 1.29.2 (Legion TD #2738); explicit orders stay live. */
    if (S_UnitIsDisarmed(attacker) || G_UnitHasFlag(attacker, UNIT_FLAG_SCRIPT_HIDDEN) ||
        !S_AttackCanTarget(attacker, target)) return false;
    /* An instant cast's hold: the unit acquires nothing itself until its next ordinary order (#1521). */
    if (attacker->orders && attacker->orders->acquire_held) return false;
    /* Fix (#1384): nobody acquires a unit Sleep holds; 1.29.2's idle Dreadlord and Footman left a slept Footman alone
     * for the 13 s logged (build/retail/sleep.j). The engine acquired it once the 2 s grace ended and woke it. */
    if (unit_hasstatusstate(target, WC3_STATUS_STATE_SLEEPING)) return false;
    /* #3024: nobody turns on a Plague Ward, the one stock unit of priority 0; 1.29.2's Footman stood 130 beside one for
     * three seconds and left it alone (disease-cloud-carrier.j). TODO: only a ward is measured, so another type a map
     * gives priority 0 is still acquired. */
    if (target->targtype == TARG_WARD && target->data.UnitData && !target->data.UnitData->priority) return false;
    /* Immobile towers cannot chase, so auto-acquisition must require base range even while cooling down;
     * allowing RngBuff here re-acquired out-of-range targets only for ai_attack_walk to drop them (#2816).
     * Fix (#2139): nor can a unit under a net or in Purge's pause. 1.29.2's takes on the enemy beside it, and one it
     * does not reach once it is free (net-acquire.j); ours turned to the far one and marched on the spot. */
    if (S_AttackHeldShort(attacker, target)) return false;
    /* Fix (#3083): nobody picks a target inside its minimum range. 1.29.2's idle Mortar Team leaves the Footman beside
     * it alone and fires at the one 600 or 900 away, as it does on an attack-move and on patrol (attack-misfit.j,
     * dead-zone.j). Only towers looked: a mobile one took the near Footman and backed off from it. */
    return !S_AttackTooClose(attacker, target);
}

/* Is the attacker's current target beyond its weapon's reach (range buffer included)? Read by the creep guard
 * (g_ai.c), which lets a creep leave a target it cannot hit for one it can. */
bool S_AttackTargetOutOfRange(edict_t *ent) { return attack_target_out_of_range(ent); }

/* Fix (#1560): a swing starts once the attacker faces its target within 0.2 rad, on the update its turn (turnRate a
 * 0.03 s update) brings it there. 1.29.2's arrows fired on update 1 + ceil((angle - 0.2) / turnRate) for turnRate 0.3
 * to 1.0 and 30 to 180 degrees, and in the order call within 0.2 (tools/parity/probes/attack-turn-gate.j). No data key
 * holds it: a war3mapMisc.txt AttackHalfAngle=1.0 changed nothing while its ReactionDelay=0 took effect. The gate read
 * AttackHalfAngle (0.5), so a turning attacker swung one or two updates early. Towers and wards never turn. */
#define ATTACK_FACE_ANGLE 0.2f // radians; 1.29.2's facing gate for a swing, between 11.37 and 11.49 degrees and fitted on 92 orders

/* How far (radians) the attacker turns before it faces its target; 0 for one that never turns. */
static float attack_target_off(edict_t const *ent) {
    edict_t const *target = ent->goalentity;
    if (!target || !unit_canface(ent) || ent->unitinfo.TurnSpeed <= 0.0f) return 0.0f;
    vec2_t const dir = Vector2_sub(&target->s.origin2, &ent->s.origin2);
    return Vector2_len(&dir) <= 0.001f ? 0.0f : acosf(cosf(atan2f(dir.y, dir.x) - ent->facing));
}

static bool attack_faces_target(edict_t const *ent) { return attack_target_off(ent) <= ATTACK_FACE_ANGLE; }

static int32_t attack_since(uint32_t when) { return MAX(0, (int32_t)(G_Time() - when)); }

/* Turn toward the target for this tick (unit_facegoal) and say how long ago (ms) the swing or shot could start: on
 * the 30 ms movement update after the one that brought the attacker within ATTACK_FACE_ANGLE (unit_turn_lag), or at
 * the tick's end when that update falls in the next tick, never before its cooldown and backswing ran out; 0 when it
 * faced the target already, -1 while it does not yet. */
static int32_t attack_turn(edict_t *ent) {
    float const off = attack_target_off(ent);
    unitState_t const *st = ent->unit_state;
    unit_facefrom(ent, ent->orders->react_end);
    if (!attack_faces_target(ent)) return -1;
    return MIN(MAX(0, unit_turn_lag(ent, off, ATTACK_FACE_ANGLE, ent->orders->react_end)),
               MIN(attack_since(st->attack_cooldown_end_time), attack_since(st->attack_backswing_end_time)));
}

/* Fix (#1702): a standing attacker already facing its target repeats at its weapon deadline. Rounding
 * up to the next frame stretched a Footman's 1.350 s to 1.400 s and a Paladin's 1.587 s to 1.600 s.
 * Carry at most this frame into the next hit and deadline. Longer holds (turn, autocast) start when
 * released. The event and animation stay on this frame. A continuing swing can cut backswing (#2737). */
static int32_t attack_carry(edict_t const *ent) {
    unitState_t const *st = ent->unit_state;
    int32_t const late = attack_since(st->attack_cooldown_end_time);
    return st->attack_cooldown_end_time && late < FRAMETIME ? late : 0;
}

/* attack_turn for an attacker standing in reach between swings: one that faced its target before this frame's turn
 * carries attack_carry. */
static int32_t attack_turn_carry(edict_t *ent) {
    bool const faced = attack_faces_target(ent);
    int32_t const lag = attack_turn(ent);
    return lag || !faced ? lag : attack_carry(ent);
}

/* A swing or a shot that began `lag` ms ago (attack_turn): its damage point and its animation count from there.
 * They counted from the end of the tick, up to 100 ms after the update that ended the turn. */
static void attack_backdate(edict_t *ent, int32_t lag) {
    if (lag <= 0) return;
    if (ent->wait > 0.0f) ent->wait = MAX(ent->wait - lag / 1000.0f, FLT_MIN); /* still due: on the next think */
    if (ent->animation && ent->animation->interval[1] > ent->animation->interval[0])
        ent->s.frame = MIN(ent->s.frame + (uint32_t)(lag * ent->animation_speed), ent->animation->interval[1]);
}

/* Start the next swing or shot with `start` (attack_melee, attack_ranged) `lag` ms ago: its cooldown too. */
static void attack_swing(edict_t *ent, void (*start)(edict_t *), int32_t lag) {
    start(ent);
    /* A ranged instant hit counts from the attack event. Cooldown carry still controls the swing rate. */
    int32_t const hit_lag = S_InstantShotPending(ent) ?
        (level.timer_at ? (int32_t)(G_Time() - level.timer_at) : 0) : lag;
    if (lag > 0) ent->unit_state->attack_cooldown_end_time -= (uint32_t)lag;
    if (hit_lag > 0) ent->unit_state->attack_hit_time -= (uint32_t)hit_lag;
    attack_backdate(ent, lag);
}

/* Fix (#874): once a swing's hit is dealt (wait spent) and its weapon cooldown has run out, the next
 * swing starts, cutting the rest of the animation, as 1.29.2's does; it waited for the animation's end (the move's
 * endfunc), so a creep Blademaster whose 1.167 s Attack outlasted his 0.994 s cooldown swung every 1.2 s and missed
 * every sixth second of 1.29.2's hits. A shot's tail does the same with `start` attack_ranged. Says whether it took
 * the tick: it turns first when the target moved. */
static bool attack_swing_again(edict_t *ent, void (*start)(edict_t *)) {
    int32_t lag;
    /* In 1.29.2 backswing holds order end and chases, never the next swing against a continuing target (#2737). */
    if (ent->wait > 0.0f || attack_is_cooling_down(ent)) return false;
    if ((lag = attack_turn_carry(ent)) >= 0) attack_swing(ent, start, lag);
    return true;
}

/* Weapon cooldown advances independently of the owning think callback; recovery remains move-local. */
static bool attack_cooldown_elapsed(edict_t *ent) {
    ent->wait = unit_waittick(ent->wait); /* whole ticks of its value (#923) */
    return !attack_is_cooling_down(ent) && ent->wait <= 0.0f;
}

static void ai_melee_cooldown(edict_t *ent) {
    bool ready;
    int32_t lag;
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    if (attack_once_done(ent)) return;
    /* Between two swings the attacker has its autocast turn, unless it attacks on an order (G_TryUnitSwingAutocast);
     * it used to get none until the target died. */
    if (G_TryUnitSwingAutocast(ent)) return;
    ready = attack_cooldown_elapsed(ent);
    lag = attack_turn_carry(ent); /* follow the target between swings; the next one waits for the turn */
    if (!attack_target_out_of_base_range(ent) && !attack_target_too_close(ent)) {
        if (ready && lag >= 0) attack_swing(ent, attack_melee, lag);
        return;
    }
    if (attack_keeps_lost_target(ent)) return;
    /* A look after backswing marks arrival from a chase. Retail waits here for cooldown before
     * taking a fresh look (#1867). Recovery from the swing itself still starts the chase (#1149). */
    if (!ready && S_AttackProfileIsMelee(ACTIVE_ATTACK(ent)) &&
        ent->orders->follow_since > ent->unit_state->attack_backswing_end_time) return;
    attack_walk(ent);
}

static void ai_ranged_cooldown(edict_t *ent) {
    bool ready;
    int32_t lag;
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    if (attack_once_done(ent)) return;
    /* The same autocast turn between two shots as between two swings (ai_melee_cooldown). */
    if (G_TryUnitSwingAutocast(ent)) return;
    ready = attack_cooldown_elapsed(ent);
    lag = attack_turn_carry(ent); /* as ai_melee_cooldown: turn between shots, fire only when facing */
    if (attack_target_out_of_base_range(ent) || attack_target_too_close(ent)) {
        if (!attack_keeps_lost_target(ent)) attack_walk(ent);
    } else if (ready && lag >= 0)
        attack_swing(ent, attack_ranged, lag);
}

/* A chase stalled behind the crowd round its target (move_chase_blocked, M_ChaseCrowded) turns to the nearest enemy
 * whose way is open. Measured on Lost Temple (tools/parity/probes/crowd-melee.j, crowd-melee.md): 1.29.2's back ranks
 * spread along the front until 33 of 48 Footmen swung; Open Work Work's kept to the target they first took, walled
 * off behind their own fighters, and 22 swung. Only an automatic chase, one an attack-move, patrol or follow started
 * and keeps as its parent order; an Attack order stays on its target. */
/* A chase the unit began itself may change its target: acquired standing, on an attack-move, a patrol or a follow, or
 * answering a hit. An Attack order on a unit keeps it, and a camp's creep takes its next target by its own rule
 * (creep_guard_retarget: assailants first, never when lured). */
static bool attack_may_retarget(edict_t const *ent) {
    return !ent->orders->attack_ordered && !ent->orders->creep_guard_enabled;
}

static bool attack_retarget_in_crowd(edict_t *ent) {
    edict_t *alt;
    if (!attack_may_retarget(ent)) return false;
    if (!M_ChaseCrowded(ent, ent->goalentity) || !(alt = G_FindOpenEnemy(ent, G_AcquisitionRange(ent)))) return false;
    order_attack_internal(ent, alt, ATTACK_ACQUIRED);
    return true;
}

/* 1.29.2's blocks of Footmen (crowd-melee.md#the-front) stopped where they met: from 4 s on no Footman of either
 * side stood farther than 200 past the line, and the crowd spread along it, 1100 long. Open Work Work's chasers kept
 * the target they acquired at 500, walked round the enemy's flank or between its fighters to reach it, and the two
 * sides mixed into a clump 466 deep. A chase that may change its target (attack_may_retarget) and whose target is out
 * of reach takes, on its acquisition interval, an enemy clearly nearer (G_FindNearerEnemy) that stands within its
 * weapon's range and range buffer: the enemy it meets on the way, not one it would walk to instead of a fled target. */
static bool attack_retarget_nearer(edict_t *ent) {
    edict_t *alt;
    if (!attack_may_retarget(ent) || !G_ShouldAcquireThisFrame(ent)) return false;
    /* acquire-swap.j: a Water Elemental switches at 450 during cooldown. The range buffer kept it
     * chasing until it could fire again. The caller already checked base range. */
    if (ACTIVE_ATTACK(ent)->weapon != WPN_MISSILE && !S_AttackTargetOutOfRange(ent)) return false;
    alt = G_FindNearerEnemy(ent, Vector2_distance(&ent->s.origin2, &ent->goalentity->s.origin2));
    if (!alt || attack_target_out_of_range_for_mode(ent, alt, ATTACK_REACH_SWING)) return false;
    order_attack_internal(ent, alt, ATTACK_ACQUIRED);
    return true;
}

#define ATTACK_LOOK_MSEC 500 // ms; the pursuit point changes every 17 movement updates in pursuit.j (#1867)

/* Follow resumes with a fresh look at its own target after a combat detour. */
static void attack_look(edict_t *ent) {
    ent->orders->follow_goal = ent->goalentity->s.origin2;
    ent->orders->follow_since = level.time;
}

/* A melee chase follows a sampled position, as Follow does. Check the end of the last step before
 * refreshing it. Testing only the live position made a Footman chase through its second swing.
 * The damage point still tests the live target against the weapon's range buffer. */
static bool attack_reached_look(edict_t *ent) {
    edict_t const *target = ent->goalentity;
    unitOrders_t *o = ent->orders;
    if (!S_AttackProfileIsMelee(ACTIVE_ATTACK(ent)) || G_UnitIsStructure(target) || G_IsDestructable(target))
        return false;
    uint32_t const age = level.time - o->follow_since;
    if (age <= ATTACK_LOOK_MSEC && !o->holding_position && !attack_target_out_of_swing_range(ent)) {
        /* Translate the gap to the live target so the ordinary reach check keeps both collision radii. */
        vec2_t const gap = Vector2_sub(&ent->s.origin2, &o->follow_goal);
        vec2_t const at = Vector2_add(&target->s.origin2, &gap);
        if (S_AttackCanReachFrom(ent, &at) && S_UnitCanTranslate(ent)) return true;
    }
    if (age >= ATTACK_LOOK_MSEC) attack_look(ent);
    return false;
}

static void ai_attack_walk(edict_t *ent) {
    bool cooldown_ready = false;
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent)) return;
    if (attack_stop_if_target_invalid(ent)) {
        return;
    }
    cooldown_ready = attack_cooldown_elapsed(ent);
    /* Fix: a caster had its first cast turn at its first swing, so a Mountain King walked up to his target before
     * throwing the Storm Bolt he could have thrown from 600 away, and a player's Priest swung before she healed. On
     * the chase it now gets the combat turn of the swings, autocast first, at the same 300 ms cadence, while the
     * target is beyond its weapon's reach (issue #593): 1.29.2's Priest heals on the order's first tick. */
    if (attack_target_out_of_base_range(ent) && G_TryUnitCombatAutocast(ent)) return;
    if (attack_target_out_of_base_range(ent) && !attack_reached_look(ent)) {
        /* Hold Position and movement-disabled structures cannot chase an
         * out-of-range target.  Finish the attack behavior instead of leaving
         * an immobile tower stuck forever in attack_walk. */
        if (ent->orders->holding_position || G_UnitStandsFast(ent)) {
            attack_finish_after_combat(ent, ent->goalentity, "immobile_target_out_of_range");
            return;
        }
        /* Fix (#2139): a Footman that Purge caught on his way to an enemy he took on himself strikes the one that comes up
         * beside him meanwhile (net-acquire.j); ours waited for the end of the pause. */
        if (S_UnitIsBound(ent) && attack_retarget_nearer(ent)) return;
        if (S_WalkWaits(ent)) return;
        float const before = ent->facing;
        /* Fix (#629): a gate's field is seeded at the stand cell nearest its centre, which for a gate four cells deep
         * and a 3x3-cell mover lay inside the room the gate closes (NightElfX01's prison), so every Archer and
         * Rifleman outside read the gate as unreachable and stood for good; only walls took the path below, which
         * then walks to the reachable point nearest the target. Every destructable sits on its own blocked
         * footprint and takes it now; a unit across water still waits on its side. */
        if (ent->goalentity->targtype == TARG_WALL || G_IsDestructable(ent->goalentity)) {
            unit_changeangle(ent);
        } else {
            /* The stall count also feeds the detour round the crowd before the target (crowd-melee.md). */
            if (attack_retarget_nearer(ent) || (move_chase_blocked(ent) && attack_retarget_in_crowd(ent))) return;
            unit_changeangle_for_radius(ent, ent->collision);
        }
        /* A pending shared field is not a failed chase. For a confirmed
         * unreachable automatic child, retry for a bounded interval, then
         * return to the still-owned Patrol/Follow/Attack Move destination. */
        if (ent->movement && ent->movement->flow_unreachable &&
            ent->movement->flow_generation && ent->orders &&
            (ent->orders->patrol_a || ent->orders->attackmove_waypoint ||
             ent->orders->follow_target)) {
            if (!ent->orders->chase_unreachable_since)
                ent->orders->chase_unreachable_since = level.time ? level.time : 1;
            if ((uint32_t)(level.time - ent->orders->chase_unreachable_since) >= 1200u) {
                attack_finish_after_combat(ent, ent->goalentity, "chase_unreachable");
                return;
            }
        } else if (ent->orders) {
            ent->orders->chase_unreachable_since = 0;
        }
        if (ent->movement->flow_unreachable) return;
        S_MoveChaseStep(ent, before);
    } else if (attack_target_too_close(ent)) {
        /* Fix (#3083): a target inside the minimum range ends the attack. 1.29.2's Mortar Team whose target came up to
         * it stands with order 0, or goes on with its attack-move or patrol (dead-zone.j). Ours stepped back until it
         * could fire, for as long as the target followed. */
        attack_finish_after_combat(ent, ent->goalentity, "target_too_close");
    } else {
        /* In range: turn on the spot, and wait in the recovery move (a standing pose, where the turn continues)
         * until the weapon is ready and the unit faces its target. Before, only the cooldown was waited for. */
        int32_t const turn = attack_turn(ent), lag = MIN(turn, (int32_t)(level.time - ent->orders->react_end)); /* #1511 */
        if (!cooldown_ready || lag < 0) {
            ent->wait = MAX(ent->wait, attack_cooldown_remaining(ent));
            if (ACTIVE_ATTACK(ent)->weapon == WPN_MISSILE || ACTIVE_ATTACK(ent)->weapon == WPN_ARTILLERY ||
                ACTIVE_ATTACK(ent)->weapon == WPN_MSPLASH || ACTIVE_ATTACK(ent)->weapon == WPN_MBOUNCE ||
                ACTIVE_ATTACK(ent)->weapon == WPN_ALINE || ACTIVE_ATTACK(ent)->weapon == WPN_MLINE)
                unit_setmove(ent, &attack_move_ranged_cooldown);
            else {
                if (S_AttackProfileIsMelee(ACTIVE_ATTACK(ent))) attack_look(ent);
                unit_setmove(ent, &attack_move_melee_cooldown);
            }
            return;
        }
        /* mline was missing here: the Gryphon Rider's hammer was a melee swing that hit from 450 away at the damage
         * point, with no projectile. */
        if (ACTIVE_ATTACK(ent)->weapon == WPN_MISSILE || ACTIVE_ATTACK(ent)->weapon == WPN_ARTILLERY ||
            ACTIVE_ATTACK(ent)->weapon == WPN_MSPLASH || ACTIVE_ATTACK(ent)->weapon == WPN_MBOUNCE ||
            ACTIVE_ATTACK(ent)->weapon == WPN_ALINE || ACTIVE_ATTACK(ent)->weapon == WPN_MLINE)
            attack_swing(ent, attack_ranged, lag);
        else
            attack_swing(ent, attack_melee, lag);
    }
}

static umove_t attack_move_walk = { "walk", ai_attack_walk, NULL, CAbilityAttack, .travel = true };
static umove_t attack_move_melee_cooldown = { "stand ready", ai_melee_cooldown, NULL, CAbilityAttack };
static umove_t attack_move_melee = { "attack", ai_melee, attack_melee_end, CAbilityAttack };
static umove_t attack_move_ranged_cooldown = { "stand ready", ai_ranged_cooldown, NULL, CAbilityAttack };
static umove_t attack_move_ranged = { "attack range", ai_ranged, attack_ranged_end, CAbilityAttack };

/* A ranged instant attack shares the melee move, but its damage point is visible between ticks (#2420). */
bool S_InstantShotPending(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || ent->currentmove != &attack_move_melee || ent->wait <= 0 || !ent->goalentity || !ent->goalentity->inuse)
        return false;
    unitAttack_t const *atk = ACTIVE_ATTACK(ent);
    return atk->weapon == WPN_INSTANT && !S_AttackProfileIsMelee(atk) &&
        !G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) && !unit_hasstatusstate(ent, WC3_STATUS_STATE_STUNNED);
}

void S_ReleaseInstantShot(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent) || attack_stop_if_target_invalid(ent) ||
        attack_target_out_of_swing_range(ent)) return;
    ent->wait = 0;
    damage_target(ent);
}

void attack_walk(edict_t *self) {
    if (self->goalentity && S_AttackProfileIsMelee(ACTIVE_ATTACK(self))) attack_look(self);
    unit_setmove(self, &attack_move_walk);
}

/* Fix (#1589): a swing that has not reached its damage point is undone by the order, cooldown and all, as 1.29.2's
 * was: Footmen stopped at a swing and ordered again before its 0.5 s damage point swung on the next update, from
 * 0.5 s on they waited out the 1.35 s cooldown from the stopped swing; a Rifleman's edge was its 0.17 s damage
 * point (tools/parity/probes/attack-cooldown-order.j). The cooldown was set at the swing's start and kept. A Mortar Team's
 * shot at the ground is undone the same way, by an order at the ground or at a unit (attack-once-times.j, #3107). */
static void attack_undo_windup(edict_t *self) {
    if ((int32_t)(self->unit_state->attack_hit_time - (level.timer_at ? level.timer_at : level.time)) > 0)
        self->unit_state->attack_cooldown_end_time = self->unit_state->attack_hit_time = 0;
}

/* Set the attack target and start walking toward attack range. */
static void order_attack_internal(edict_t *self, edict_t *target, attackOrigin_t origin) {
    if (!self || (self->svflags & SVF_DEADMONSTER) || S_UnitIsCycloned(self) || S_GoldMineWorkerIsInside(self) ||
        !(origin == ATTACK_RETALIATION ? attack_can_retaliate(self, target) : S_AttackCanTarget(self, target))) {
        return;
    }
    /* Fix: an automatic attack (retaliation, acquisition, a camp's or a player's call for help, a computer's assault
     * order) leaves a channel alone. The first hit a channelling unit took made it swing at its attacker under the
     * live channel, or walk to it and lose the channel. A player's or a script's Attack cancels the channel first
     * (S_OrderAttack); stun, death and silence end it as before (spell_run_frame). */
    if (S_SpellIsChanneling(self)) return;
    /* Fix (#1335): an automatic attack also leaves a cast alone, from its turn to the end of its backswing. A caster
     * struck in its cast point answered the blow and lost its cast, effect and cooldown with it; one struck in its
     * backswing cut it short. 1.29.2's Paladin, struck all through Holy Light, held its whole 1.67 s castbsw. */
    if (origin != ATTACK_ORDERED && S_SpellIsCasting(self)) return;
    /* Fix (#2139): a unit that is held where it is does not answer an enemy that shoots it from out of its reach
     * (net-hit.j, net-acquire.j). Ours took it up and marched on the spot. */
    if (origin != ATTACK_ORDERED && S_UnitIsBound(self) && S_AttackHeldShort(self, target)) return;
    /* Beginning an attack is incompatible with Shadow Meld. This path is used
     * by explicit attacks, ordinary acquisition, and the automatic retaliation
     * issued by T_Damage(), so clear both invisibility and the explicit Hide
     * hold-fire state before installing the attack behavior. */
    S_ShadowMeldBreak(self);
    self->orders->explicit_allied_attack = false;
    /* Fix (#1216): nothing published ACQUIRED_TARGET. 1.29.2 fires it when the unit picks the target itself (standing,
     * attack-move, a camp's alert, a hit from 900 away), before the attack order; an Attack order never fires it. */
    if (origin != ATTACK_ORDERED) G_PublishEventWithSource(self, EVENT_UNIT_ACQUIRED_TARGET, target);
    unit_entercombat(self, target);
    /* A new target starts the chase's stall count afresh (move_chase_blocked): the closest it came to the last one
     * says nothing about this one. */
    if (self->goalentity != target && self->movement)
        self->movement->last_distance = -1.0f, self->movement->blocked_frames = 0;
    self->goalentity = target;
    self->orders->attack_ordered = origin == ATTACK_ORDERED;
    self->unit_state->attack_target_spawn_time = target->spawn_time;
    /* Birth and other non-attack moves can leave a long wait on the unit. Fix (#1558): the weapon cooldown is a
     * deadline of its own, which the walk waits for (ai_attack_walk), so the order clears the wait during it too. A
     * swing stopped before its hit left its damage-point wait (0.5 s for a Footman), which the order kept while the
     * cooldown ran: re-ordered 0.2 s before the cooldown's end, a Footman swung 0.5 s after the order, where 1.29.2's
     * swung at the cooldown's end (tools/parity/probes/attack-cooldown-order.j). */
    self->wait = 0.0f;
    attack_undo_windup(self);
    attack_walk(self);
}

void order_attack(edict_t *self, edict_t *target) { order_attack_internal(self, target, ATTACK_ACQUIRED); }

/* Fix (#1511): an Attack order on a unit, a player's or a script's, "attack" or "smart", waits a random part of
 * Units\MiscData.txt ReactionDelay (0.25 s, "max random reaction delay") in the stand pose before it walks, turns or
 * swings. 1.29.2's Footmen already facing their target swung 0.045 to 0.24 s after the order, spread evenly over 0 to
 * 8 movement updates, and a chase started as late; ours swung in the order call (attack-reaction-delay.md). An arrow's
 * one-shot order fired at 0.00 s and waits for nothing. The wait ends on a tick; the turn of that tick counts only
 * the updates after react_end (attack_turn), and ai_attack_walk keeps the swing itself from starting before it. */
static void ai_attack_react(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || level.time < ent->orders->react_end) return;
    bool const idle = !ent->orders->attack_ordered;
    if (idle && ent->unitinfo.TurnSpeed > 0 && !move_turn_count(ent->orders->react_end)) return;
    attack_walk(ent);
    if (idle) ent->movement->leg_started = ent->orders->react_end;
    ai_attack_walk(ent);
}

static umove_t attack_move_react = { "stand", ai_attack_react, NULL, CAbilityAttack };

/* A net ends the way to an enemy: 1.29.2's Footman told to attack one, or after one he took on himself, has no order
 * under it, strikes what comes up beside him and looks for an enemy again once he is free (net-acquire.j, #2139). Ours
 * kept its target and no eye for anybody else. A computer's unit gets its order again there (ensnare-order.j), and a
 * camp's creep takes its next target by its own rule (creep_guard_retarget). */
void S_AttackNetEnds(edict_t *unit) {
    if ((unit->currentmove != &attack_move_walk && unit->currentmove != &attack_move_react) || !unit->goalentity ||
        unit->orders->creep_guard_enabled || attack_is_computers(unit) || !S_AttackHeldShort(unit, unit->goalentity)) return;
    attack_finish_after_combat(unit, unit->goalentity, "netted");
}

/* idle-clock.j: an idle missile attacker already facing its victim starts on a movement update.
 * A turn, approach or cooldown still belongs to the unit thinker. */
static bool idle_shot_ready(edict_t *ent) {
    return ent->goalentity && ent->goalentity->inuse && ACTIVE_ATTACK(ent)->weapon == WPN_MISSILE &&
        !attack_is_cooling_down(ent) && attack_faces_target(ent) &&
        !attack_target_out_of_base_range(ent) && !attack_target_too_close(ent);
}

bool S_IdleShotDeadline(edict_t *ent, uint64_t *remaining) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || !ent->currentmove || ent->currentmove->proc != CAbilityAttack || ent->orders->attack_ordered) return false;
    uint32_t at;
    if (ent->currentmove == &attack_move_react) {
        at = S_NextMoveUpdate(ent->orders->react_end);
    } else {
        /* A tower with no windup can release its next missile at the cooldown deadline,
         * including after a kill. Starting a new windup at that deadline cost a full extra tick. */
        if (!(ent->aiflags & AI_IMMOBILE) || !G_UnitIsStructure(ent) ||
            (ent->currentmove != &attack_move_walk && ent->currentmove != &attack_move_ranged_cooldown &&
             !(ent->currentmove == &attack_move_ranged && ent->wait <= 0)) ||
            !ent->goalentity || !ent->goalentity->inuse || ACTIVE_ATTACK(ent)->damagePoint > 0) return false;
        at = ent->unit_state->attack_cooldown_end_time;
        if (!at) return false;
    }
    uint32_t const left = G_Time() - at;
    if (left >= FRAMETIME || ent->unit_state->attack_cooldown_end_time > at ||
        ent->unit_state->attack_backswing_end_time > at || G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) ||
        unit_hasstatusstate(ent, WC3_STATUS_STATE_STUNNED) || !idle_shot_ready(ent)) return false;
    *remaining = left * TIMER_TICKS_PER_MS;
    return true;
}

void S_StartIdleShot(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER) || S_UnitIsDisarmed(ent) || attack_stop_if_target_invalid(ent)) return;
    int32_t const lag = G_Time() - level.timer_at;
    attack_swing(ent, attack_ranged, lag);
    /* ai_ranged will debit one whole tick later this frame. Only lag has elapsed. */
    ent->wait += FRAMETIME / 1000.0f;
    G_RunEventsNow();
}

/* Retail drops the active chase or uncommitted swing. After the hit, the attack and its cooldown carry on. */
void S_AttackInterrupt(edict_t *attacker) {
    if (!attacker || M_IsDead(attacker)) return;
    umove_t const *move = attacker->currentmove;
    if ((move == &attack_move_melee || move == &attack_move_ranged) && attacker->wait > 0.0f) {
        attacker->wait = 0.0f;
        attacker->unit_state->attack_cooldown_end_time = attacker->unit_state->attack_hit_time = 0;
    } else if (move != &attack_move_walk && move != &attack_move_react) {
        return;
    }
    G_ClearActiveUnitOrder(attacker);
    attack_finish_after_combat(attacker, attacker->goalentity, "script_interrupt");
}

static void attack_react(edict_t *self, uint32_t from) {
    self->orders->react_end = from;
    if (game.constants.reactionDelay > 0.0f && !S_ArrowArmed(self)) {
        uint32_t const span = (uint32_t)(game.constants.reactionDelay * 1000.0f);
        self->orders->react_end += (uint32_t)G_Rand() % (span + 1);
    }
    if (self->orders->react_end > level.time) unit_setmove(self, &attack_move_react);
}

/* idle-clock.j: ReactionDelay holds both the first swing and the turn into a chase.
 * The scan owns this draw. Retargeting and attack-move children keep their existing timing. */
void S_AttackIdle(edict_t *self, edict_t *target) {
    order_attack(self, target);
    if (self->currentmove == &attack_move_walk && self->goalentity == target && !G_IsDestructable(target)) {
        attack_react(self, level.time);
        if (self->currentmove == &attack_move_walk && (idle_shot_ready(self) ||
            (self->unitinfo.TurnSpeed > 0 && attack_target_out_of_base_range(self))))
            unit_setmove(self, &attack_move_react);
    }
}

/* Player orders replace retained movement; automatic acquisition keeps it so combat can resume Follow/Patrol. */
bool S_OrderAttack(edict_t *self, edict_t *target) {
    if (!self || M_IsDead(self) || S_UnitIsCycloned(self) || S_GoldMineWorkerIsInside(self) ||
        !S_AttackCanTarget(self, target))
        return false;
    /* Fix (#3025): 1.29.2's Guard Tower refused a unit and an item 900 away; ours took both and fired at neither. So
     * does a unit under a net, roots or Purge's pause (net-new-orders.j, #2139), which marched on the spot here. */
    if (S_AttackHeldShort(self, target)) return false;
    if (!G_CutChannelForOrder(self)) return false; /* #3278 */
    S_SpellCancelChannel(self);
    self->orders->attackmove_waypoint = NULL;
    self->orders->patrol_a = self->orders->patrol_b = self->orders->patrol_target = NULL;
    self->orders->follow_target = NULL;
    self->orders->follow_target_spawn_time = 0;
    self->orders->patrol_resume_pending = false;
    self->orders->chase_unreachable_since = 0;
    self->orders->holding_position = false;
    order_attack_internal(self, target, ATTACK_ORDERED);
    self->orders->explicit_allied_attack = G_PlayerTreatsPlayerAsAlly(self->s.player, target->s.player);
    /* Fix (#1560): react_end is also where the turn toward the target starts (attack_turn), so an arrow's or a zero
     * draw's order sets it to the order's moment. It stayed at an older order's, and the order's tick turned the
     * attacker on its updates before a script timer gave the order. */
    self->orders->react_end = level.timer_at ? level.timer_at : level.time;
    if (self->goalentity == target && !G_IsDestructable(target)) attack_react(self, self->orders->react_end);
    return true;
}

/* Fix (#1437): a unit given an attack order in range, facing its target and ready swings inside the order call, as
 * 1.29.2's did (an arrow's CHANNEL at 0.00 s); the swing waited for the move's think on the next frame, 0.10 s later.
 * A unit that must turn, walk or cool down still starts on a later frame. The order issuer calls this once the order
 * is the unit's current one, which the swing's arrow cast records (S_ArrowCastSwing). */
void S_AttackSwingNow(edict_t *self) {
    if (self->currentmove == &attack_move_walk && attack_faces_target(self) && !attack_is_cooling_down(self) &&
        self->wait <= 0.0f && !attack_target_out_of_base_range(self) && !attack_target_too_close(self))
        ai_attack_walk(self);
}

/* An arrow's one-shot: a WC3_STATUS_BUFF_ONE_SHOT_ATTACK status of `ability` that its next launch or hit consumes,
 * and an Attack order on `target`; the status is taken back when the attack is refused. An arrow at a unit its
 * player cannot see is refused, though a plain Attack there is taken (tools/parity/probes/arrow-out-of-range.j,
 * #1436); the order walked to it. */
bool S_AttackArmOneShot(edict_t *attacker, edict_t *target, uint32_t ability) {
    uint32_t const level = G_UnitAbilityLevel(attacker, ability);
    if (S_UnitIsHiddenFromPlayer(target, attacker->s.player) || !G_FowPlayerCanHoverEntity(attacker->s.player, target))
        return false;
    heroabilitystatus_t *status = unit_applystatus(attacker, &(status_application_t){ .buff = GetClassName(ability), .level = level, .source_ability = ability, .rank = level, .buff_flags = WC3_STATUS_BUFF_ONE_SHOT_ATTACK });
    if (!status) return false;
    status->buff_flags |= WC3_STATUS_BUFF_ONE_SHOT_ATTACK;
    if (S_OrderAttack(attacker, target)) return true;
    unit_removestatus(attacker, status, STATUS_REMOVE_SCRIPT);
    return false;
}

/* A manually targeted attack modifier arms exactly one normal Attack order;
 * mana is charged later when its ranged weapon reaches the damage point.
 * Poison Arrows (AEpa) is the same arrow in 1.29.2's data (issue #494). Fix (#3098): a unit that strikes in melee takes
 * the order too (order-names.j: a Footman's blow with the arrow's damage on it); ours refused it. The Destroyer's orb
 * (Afak) is spent by a missile's launch and was not measured in melee, so it still asks for one. */
bool S_SearingArrowsIssueOrder(edict_t *attacker, edict_t *target, uint32_t ability) {
    uint32_t const base = G_AbilityCode(ability);
    if (!attacker || !target || !attacker->unit_state ||
        (base != MAKEFOURCC('A','H','f','a') && base != MAKEFOURCC('A','f','a','k') &&
         base != MAKEFOURCC('A','E','p','a')) ||
        !G_UnitAbilityLevel(attacker, ability) || !S_AttackCanTarget(attacker, target)) return false;
    weaponType_t const weapon = attacker->unit_state->attack1.weapon;
    if (base == MAKEFOURCC('A','f','a','k') && weapon != WPN_MISSILE && weapon != WPN_MSPLASH) return false;
    return S_AttackArmOneShot(attacker, target, ability);
}

static float attack_speed_divisor(edict_t *self) {
    float const agi_bonus = game.constants.combatConstantsLoaded
                          ? game.constants.agiAttackSpeedBonus
                          : 0.02f;
    float total_bonus = (float)self->unit_state->hero.agi * agi_bonus +
                      unit_status_modifier_total(self, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT)
                      - S_DefendAttackReduction(self) - S_CreepAttackSpeedReduction(self) - S_SlowAuraAttackReduction(self);
    total_bonus += S_EnduranceAttackBonus(self);
    /* Researched rats ("Attack Speed") was not read at all: Ghoul Frenzy (Rugf, 0.25) gave Ghouls its movement speed
     * and no attack rate. It is one more term of the same sum, asked from the owner's research at each swing. */
    total_bonus += G_UnitUpgradeEffectBonus(self, ID_UPGRADE_EFFECT_ATTACK_SPEED);
    /* Retail 1.29.2 clamps total attack-speed bonus to [-80%, +400%]. */
    total_bonus = MAX(-0.8f, MIN(4.0f, total_bonus));
    return 1.0f + total_bonus;
}

/* Keep the release and chase hold when the swing cannot repeat. A short animation used to
 * impose that hold on every attack, even against a stationary target still in reach. */
static float attack_recovery_wait(edict_t *self) {
    float const cool = attack_cooldown_remaining(self), back = attack_backswing_remaining(self);
    if (back > cool && (!S_AttackCanTarget(self, self->goalentity) ||
        attack_target_out_of_base_range(self) || attack_target_too_close(self))) return back;
    return cool;
}

void attack_melee_cooldown(edict_t *self) {
    if (!self || !self->inuse || (self->svflags & SVF_DEADMONSTER)) return;
    float divisor = attack_speed_divisor(self);
    /* A normal animated swing starts its cooldown at attack_melee(). The
     * animation end callback can run well after damage point, so retain that
     * deadline instead of restarting cooldown - damagePoint from here. The
     * fallback covers callers that enter recovery without an active swing
     * deadline (for example zero-length animation paths). */
    if (self->currentmove != &attack_move_melee) {
        attack_set_cooldown(self, (ACTIVE_ATTACK(self)->cooldown - ACTIVE_ATTACK(self)->damagePoint) / divisor);
        /* Direct calls without a preceding swing model the damage point at
         * recovery entry; normal attack moves set this at the committed hit. */
        attack_set_backswing_deadline(self);
    }
    unit_setmove(self, &attack_move_melee_cooldown);
    self->wait = attack_recovery_wait(self);
    /* If cooldown has elapsed, the next swing starts here, skipping ai_melee_cooldown.
     * Give autocasts their usual turn between hits. */
    if (self->wait <= 0.0f && !attack_once_dealt(self) && attack_faces_target(self) && !G_TryUnitSwingAutocast(self))
        attack_swing(self, attack_melee, attack_carry(self)); /* at the animation's end: the deadline is carried */
}

/* A swing starting is what JASS calls "attacked"; GetAttacker() reads the event source. 1.29.2 fires the
 * attacker's TARGET_IN_RANGE on the same tick at every swing, ordered or acquired (#1216). */
static void attack_publish_attacked(edict_t *self) {
    edict_t *target = self->goalentity;
    if (!target || !target->inuse || !(target->svflags & SVF_MONSTER)) return;
    G_PublishEventWithSource(self, EVENT_UNIT_TARGET_IN_RANGE, target);
    G_PublishEventWithSource(target, EVENT_PLAYER_UNIT_ATTACKED, self); /* before the unit's own (native-events.j) */
    G_PublishEventWithSource(target, EVENT_UNIT_ATTACKED, self);
}

/* The weapon's cooldown runs from the start of the swing. Returns the damage point in ms after it. */
static uint32_t attack_start_cooldown(edict_t *self, unitAttack_t const *weapon) {
    float const divisor = attack_speed_divisor(self);
    uint32_t const hit_ms = (uint32_t)ceilf(MAX(0.0f, weapon->damagePoint / divisor) * 1000.0f);
    attack_set_cooldown(self, weapon->cooldown / divisor);
    /* At 0.1 s cooldown, 1.29.2 repeats 0.2/0.3/0.5 s windups every 0.22/0.32/0.52 s.
     * Apply the floor after speed scaling. Zero-point weapons keep their instant release. */
    if (hit_ms && self->unit_state->attack_cooldown_end_time - G_Time() < hit_ms + ATTACK_POST_HIT_MIN_MS)
        self->unit_state->attack_cooldown_end_time = G_Time() + hit_ms + ATTACK_POST_HIT_MIN_MS;
    return hit_ms;
}

static void attack_start_swing(edict_t *self, umove_t *move) {
    if (!self || !self->inuse || (self->svflags & SVF_DEADMONSTER)) return;
    float const dmgpt = ACTIVE_ATTACK(self)->damagePoint / attack_speed_divisor(self);
    S_PermanentInvisibilityReveal(self);
    uint32_t const hit_ms = attack_start_cooldown(self, ACTIVE_ATTACK(self));
    attack_publish_attacked(self);
    S_ArrowCastSwing(self);
    if (!self->inuse || (self->svflags & SVF_DEADMONSTER)) return;
    unit_setmove(self, move);
    /* #2309: a repeat shot can select the same sequence before it ends.
     * Its old frame would enter recovery before the new damage point. */
    if (attack_animation_can_finish(self))
        self->s.frame = self->animation->interval[0];
    self->wait = dmgpt;
    self->unit_state->attack_hit_time = G_Time() + hit_ms;
    /* A zero damage point is due now. Zero wait means already dealt to unit_runwait, so custom
     * towers used to start every swing but never release the repeat shots. As in attack_backdate,
     * keep the hit pending without moving its deadline or adding a millisecond to the tick. */
    self->wait = MAX(self->wait, FLT_MIN);
}

void attack_melee(edict_t *self) {
    attack_start_swing(self, &attack_move_melee);
}

void attack_ranged_cooldown(edict_t *self) {
    if (!self || !self->inuse || (self->svflags & SVF_DEADMONSTER)) return;
    float divisor = attack_speed_divisor(self);
    if (self->currentmove != &attack_move_ranged) {
        attack_set_cooldown(self, (ACTIVE_ATTACK(self)->cooldown - ACTIVE_ATTACK(self)->damagePoint) / divisor);
        /* #1702: the rest of the cooldown counts from the shot's release time, carried from its swing
         * (attack_turn_carry), not from the frame that released it, which is up to a frame later. */
        if (attack_since(self->unit_state->attack_hit_time) < FRAMETIME)
            self->unit_state->attack_cooldown_end_time -= (uint32_t)attack_since(self->unit_state->attack_hit_time);
        attack_set_backswing_deadline(self);
    }
    unit_setmove(self, &attack_move_ranged_cooldown);
    self->wait = attack_recovery_wait(self);
    if (self->wait <= 0.0f && !attack_once_dealt(self) && attack_faces_target(self)) /* else ai_ranged_cooldown turns first */
        attack_swing(self, attack_ranged, attack_carry(self));
}

void attack_ranged(edict_t *self) {
    attack_start_swing(self, &attack_move_ranged);
}

/* The attack animation ended (M_MoveFrame): `recover` stands ready, or starts the next swing when the weapon is ready.
 * Fix (#3288): this frame still runs that swing's think, which counts a whole frame off a windup that has just begun. The
 * hit came 0.1 s early, for a short windup on the swing's own frame and before the attacked event. Give that frame back,
 * as S_StartIdleShot does. A windup of no length stays due now. */
static void attack_end_animation(edict_t *ent, void (*recover)(edict_t *)) {
    recover(ent);
    if (ent->inuse && attack_winding_up(ent)) ent->wait += FRAMETIME / 1000.0f;
}
static void attack_melee_end(edict_t *ent) { attack_end_animation(ent, attack_melee_cooldown); }
static void attack_ranged_end(edict_t *ent) { attack_end_animation(ent, attack_ranged_cooldown); }

/* ---- Attack Ground --------------------------------------------------------
 * Warsmash exposes Attack Ground for ARTILLERY weapons. The order keeps the
 * clicked point authoritative, walks a mobile siege unit into its normal
 * min/max range band, and snapshots that same point into each projectile at
 * the damage point. */
static bool attack_ground_fires(edict_t const *ent) {
    return ent->unit_state->attack1.weapon == WPN_ARTILLERY || ent->unit_state->attack1.weapon == WPN_ALINE;
}

/* Fix (#3070): only artillery fires at the ground, but a script's order was refused for every other unit. 1.29.2's
 * Footman walks until the place is within his range and stays there under the order, without a blow (attack-once.j).
 * The button gives it to artillery alone (attack_ground_selectlocation). A tower without artillery is not measured. */
static bool attack_ground_valid(edict_t const *ent) {
    return ent && ent->inuse && !M_IsDead((edict_t *)ent) &&
           S_UnitAttackSlotEnabled(ent, 0) && ent->unit_state->attack1.type != ATK_NONE &&
           (attack_ground_fires(ent) || !(ent->aiflags & AI_IMMOBILE)) && !S_UnitIsCycloned(ent) &&
           S_HumanCanAttack(ent) && S_CargoAttacksEnabled(ent);
}

static float attack_ground_distance(edict_t const *ent) {
    return ent ? Vector2_distance(&ent->s.origin2, &G_GetChannel(ent)->origin) : FLT_MAX;
}

static bool attack_ground_out_of_range(edict_t const *ent) {
    return !ent || attack_ground_distance(ent) > ent->unit_state->attack1.range;
}

/* Fix (#3083): the minimum range of Attack Ground runs from the collision edge too: 1.29.2's Mortar Team (250, collision
 * 32) refuses a place 275 away and takes one at 290 (ground-near.j). It ran from the middle here. */
static bool attack_ground_too_close(edict_t const *ent, vec2_t const *point) {
    float const minimum = attack_minimum_range(ent);
    return minimum > 0.0f && Vector2_distance(&ent->s.origin2, point) - MAX(0.0f, ent->collision) < minimum;
}

static void attack_ground_walk(edict_t *ent);
static void attack_ground_ranged(edict_t *ent);
static umove_t attack_ground_move_cooldown;

static void attack_ground_stop(edict_t *ent) {
    if (!ent) return;
    ent->goalentity = NULL;
    if (ent->stand) ent->stand(ent);
    else ent->currentmove = NULL;
}

static void throw_artillery_ground(edict_t *ent) {
    if (S_UnitIsDisarmed(ent)) return;
    int damage;
    mat4_t matrix;
    vec3_t origin;
    vec2_t impact;

    if (!attack_ground_valid(ent)) { attack_ground_stop(ent); return; }
    impact = G_GetChannel(ent)->origin;
    damage = (int)attack_launch_damage(ent);
    M_GetEntityMatrix(&ent->s, &matrix);
    origin = Matrix4_multiply_vector3(&matrix, &ent->unit_state->attack1.origin);
    fire_rocket(ent, &(rocketDesc_t) {
        .start = origin,
        .fixed_target = &impact,
        .speed = ent->unit_state->attack1.projectile.speed,
        .model = ent->unit_state->attack1.projectile.model,
        .damage = damage,
        .attack = &ent->unit_state->attack1,
        .area_targets = ent->data.UnitWeapons ? ent->data.UnitWeapons->attack1.areaTargets : 0,
    });
    attack_set_backswing_deadline(ent);
    if (ent->currentmove && ent->currentmove->proc == CAbilityAttackGround &&
        !attack_animation_can_finish(ent))
        attack_ground_cooldown(ent);
}

static void ai_attack_ground_ranged(edict_t *ent) {
    if (S_UnitIsDisarmed(ent)) return;
    if (!attack_ground_valid(ent)) { attack_ground_stop(ent); return; }
    unit_facegoal(ent);
    unit_runwait(ent, throw_artillery_ground);
}

static void ai_attack_ground_cooldown(edict_t *ent) {
    if (S_UnitIsDisarmed(ent)) return;
    if (!attack_ground_valid(ent)) { attack_ground_stop(ent); return; }
    bool const ready = attack_cooldown_elapsed(ent);
    int32_t const lag = attack_turn_carry(ent); /* the turn first, as between two shots at a unit */
    if (attack_ground_out_of_range(ent) || attack_ground_too_close(ent, &G_GetChannel(ent)->origin)) attack_ground_walk(ent);
    else if (attack_ground_fires(ent) && ready && lag >= 0) attack_swing(ent, attack_ground_ranged, lag);
}

static void ai_attack_ground_walk(edict_t *ent) {
    int32_t lag;
    if (S_UnitIsDisarmed(ent)) return;
    if (!attack_ground_valid(ent)) { attack_ground_stop(ent); return; }
    if (attack_ground_out_of_range(ent)) {
        if (ent->aiflags & AI_IMMOBILE) { attack_ground_stop(ent); return; }
        if (S_WalkWaits(ent)) return;
        unit_changeangle(ent);
        unit_moveindirection(ent);
    } else if (attack_ground_too_close(ent, &G_GetChannel(ent)->origin)) {
        attack_ground_stop(ent); /* something moved the unit; the order itself is refused there (S_OrderAttackGround) */
    /* Fix (#3107): the weapon may still cool down from its last shot, at the ground or at a unit. 1.29.2's Mortar Team
     * lands the next one 3.50 s after it (attack-once-times.j), the Meat Wagon 4 s; ours fired at once. */
    } else if (attack_ground_fires(ent) && !attack_is_cooling_down(ent) && (lag = attack_turn(ent)) >= 0) {
        attack_swing(ent, attack_ground_ranged, lag);
    } else {
        /* The point is behind the unit: it turns in the standing recovery move, as for a unit target, and
         * ai_attack_ground_cooldown fires once it faces the point. Before, it fired backwards at once. */
        unit_setmove(ent, &attack_ground_move_cooldown);
        ent->wait = 0.0f;
    }
}

static umove_t attack_ground_move_walk = { "walk", ai_attack_ground_walk, NULL, CAbilityAttackGround, .travel = true };
static umove_t attack_ground_move_cooldown = { "stand ready", ai_attack_ground_cooldown, NULL, CAbilityAttackGround };
static void attack_ground_end(edict_t *ent) { attack_end_animation(ent, attack_ground_cooldown); }
static umove_t attack_ground_move_ranged = { "attack range", ai_attack_ground_ranged, attack_ground_end, CAbilityAttackGround };

/* Name what a fixed attacker's head points at to one viewer (#2900, turret-heads.md). 1.29.2 (0xb19010, 0xb1fdd0) aims
 * the model bone bone_turret from the attack's start to its end, between the shots too, and only for a unit without a
 * working Move: one that can move turns its body instead. A target the viewer does not see stays out, or the head would
 * give a hidden unit away. */
void S_CustomizeAttackAim(uint32_t player, edict_t const *ent, entityState_t *state) {
    umove_t const *move = ent->currentmove;
    state->look_at = 0;
    if (!(ent->aiflags & AI_IMMOBILE) || !move || (ent->svflags & SVF_DEADMONSTER)) return;
    if (move == &attack_ground_move_ranged || move == &attack_ground_move_cooldown) {
        state->look_at = LookAtPackPoint(&G_GetChannel(ent)->origin);
        return;
    }
    if (move != &attack_move_melee && move != &attack_move_ranged &&
        move != &attack_move_melee_cooldown && move != &attack_move_ranged_cooldown) return;
    edict_t const *target = ent->goalentity;
    if (target && target->inuse && G_FowPlayerCanSeeEntity(player, target)) state->look_at = target->s.number;
}

static void attack_ground_walk(edict_t *ent) {
    unit_setmove(ent, &attack_ground_move_walk);
}

/* A stun or a pause stops the swing (S_WorkStartsOver): the attack goes back to its approach, where a target in reach is
 * struck anew. The cooldown of a blow that was dealt runs on. */
void S_AttackStartsOver(edict_t *self) {
    self->wait = 0.0f;
    attack_undo_windup(self);
    if (self->currentmove->proc == CAbilityAttackGround) attack_ground_walk(self);
    else attack_walk(self);
}

/* Fix (#3107): the rest of the cooldown that the shot's start set. It was counted afresh from the end of the animation,
 * so a Mortar Team fired every 4.5 s at the ground and every 3.5 s at a unit. Without a shot before it
 * (attack_melee_cooldown has the same case) the damage point is taken to be now. */
void attack_ground_cooldown(edict_t *ent) {
    if (ent->currentmove != &attack_ground_move_ranged) {
        unitAttack_t const *weapon = &ent->unit_state->attack1;
        attack_set_cooldown(ent, (weapon->cooldown - weapon->damagePoint) / attack_speed_divisor(ent));
        attack_set_backswing_deadline(ent);
    }
    unit_setmove(ent, &attack_ground_move_cooldown);
    ent->wait = MAX(attack_cooldown_remaining(ent), attack_backswing_remaining(ent));
    if (ent->wait <= 0.0f) attack_swing(ent, attack_ground_ranged, attack_carry(ent));
}

static void attack_ground_ranged(edict_t *ent) {
    unitAttack_t const *weapon = &ent->unit_state->attack1;
    S_PermanentInvisibilityReveal(ent);
    ent->unit_state->attack_hit_time = G_Time() + attack_start_cooldown(ent, weapon);
    unit_setmove(ent, &attack_ground_move_ranged);
    ent->wait = MAX(weapon->damagePoint / attack_speed_divisor(ent), FLT_MIN); /* pending as in attack_start_swing */
}

/* Now, or a script timer's own moment inside the frame. */
static uint32_t attack_moment(void) { return level.timer_at ? level.timer_at : G_Time(); }

/* What is left until `when` lasts `part` times as long. Says how far it moved (ms). A time that has come stays. */
static int32_t attack_rescale(uint32_t *when, float part) {
    int32_t const left = (int32_t)(*when - attack_moment());
    if (left <= 0) return 0;
    int32_t const moved = (int32_t)lroundf(left * part) - left;
    *when += (uint32_t)moved;
    return moved;
}

/* Is the hit of a swing or a shot still to come? `wait` counts down to it. */
static bool attack_winding_up(edict_t const *ent) {
    umove_t const *move = ent->currentmove;
    return ent->wait > 0.0f &&
        (move == &attack_move_melee || move == &attack_move_ranged || move == &attack_ground_move_ranged);
}

/* Fix (#3280): the rest of a running cooldown lasts `part` times as long. A Burrow another Peon boards shoots that much
 * earlier in 1.29.2: with 1.256 s of 2.0 s left it shot after 0.837 s (running-cooldown.j). The cooldown was only read
 * when a shot began, so the first one after a change came at the old time. */
void S_AttackCooldownScaled(edict_t *ent, float part) {
    umove_t const *move = ent->currentmove;
    attack_rescale(&ent->unit_state->attack_cooldown_end_time, part);
    /* Standing ready or walking, the attack counts the old cooldown down in `wait` too and swings once both are over. */
    if (move && (move->proc == CAbilityAttack || move->proc == CAbilityAttackGround) && !attack_winding_up(ent))
        ent->wait = MIN(ent->wait, attack_cooldown_remaining(ent));
}

/* Fix (#3280): the same for every change of the attack speed, and then for the windup and the backswing as well. 1.29.2's
 * Mountain King whose agility went from 20 to 120 in the middle of a swing had the rest of it 1.4 / 3.4 times as long,
 * and Bloodlust and Gloves of Haste did the same (running-cooldown.j, running-backswing.j). Called where agility or a
 * buff changes, and once a frame for the rest (G_RunEntity). The rate is only worked out while one of the times runs. */
void S_AttackRateChanged(edict_t *ent) {
    unitState_t *st = ent->unit_state;
    uint32_t const now = attack_moment();
    if (!st || !st->attack_rate || ((int32_t)(st->attack_cooldown_end_time - now) <= 0 &&
                                    (int32_t)(st->attack_backswing_end_time - now) <= 0)) return;
    float const rate = attack_speed_divisor(ent), part = st->attack_rate / rate;
    if (rate == st->attack_rate) return;
    st->attack_rate = rate;
    if (attack_winding_up(ent)) {
        float const moved = attack_rescale(&st->attack_hit_time, part) / 1000.0f;
        ent->wait = MAX(FLT_MIN, ent->wait + moved);
    }
    attack_rescale(&st->attack_backswing_end_time, part);
    S_AttackCooldownScaled(ent, part);
}

bool S_OrderAttackGround(edict_t *unit, vec2_t const *point) {
    edict_t *waypoint;

    if (!unit || !point || S_UnitIsDisarmed(unit) || !attack_ground_valid(unit) || S_GoldMineWorkerIsInside(unit) ||
        S_UnitPolymorphed(unit) || attack_ground_too_close(unit, point) || !G_CutChannelForOrder(unit)) return false;
    waypoint = Waypoint_add(point);
    if (!waypoint) return false;
    unit->orders->attackmove_waypoint = NULL;
    unit->orders->patrol_a = unit->orders->patrol_b = unit->orders->patrol_target = NULL;
    unit->orders->follow_target = NULL;
    unit->orders->holding_position = false;
    if (unit->movement) unit->movement->group_speed = 0.0f;
    S_SpellCancelChannel(unit);
    attack_undo_windup(unit);
    unit->goalentity = waypoint;
    unit->unit_state->attack_target_spawn_time = 0;
    attack_ground_walk(unit);
    G_AddChannel(unit);
    G_GetChannel(unit)->origin = *point;
    return true;
}

bool attack_menu_selecttarget(edict_t *ent, edict_t *target) {
    bool const scenery = G_DestructableIsAttackable(target) || G_IsItem(target);
    bool aims = false;

    /* Explicit Attack may force-fire on friendly units and buildings.  Smart
     * right-click attack selection remains enemy-only. */
    if (!scenery && (!S_SpellIsAliveTarget(target) ||
        (!S_SpellIsEnemy(ent, target) && !S_SpellIsFriend(ent, target)))) {
        return false;
    }
    FOR_CONTROLLABLE_SELECTED_UNITS(ent->client, e)
        aims |= e != target && !(scenery && S_AttackOrderUsesPoint(e, target));
    /* 1.29.2 attack-moves to the click when the unit clicked is the only one ordered (#3004) and when none ordered can
     * attack the tree or the item clicked (#3008, #3025). */
    if (!aims) {
        ent->client->menu.ground_click = true;
        return false;
    }
    if (!scenery && S_AttackClickError(ent, target, true)) return false;
    if (!S_AttackClickUnits(ent, target)) return false;
    G_QueueAttackOrderSound(G_GetMainControllableUnit(ent->client));
    return true;
}

/* Attack-move: walk toward the goal, but each tick prefer engaging the
 * nearest enemy within acquisition range over continuing to walk. */
static void ai_attackmove_walk(edict_t *ent) {
    if (!ent || (ent->svflags & SVF_DEADMONSTER)) return;
    edict_t *wp = attackmove_ensure_waypoint(ent);
    if (!wp || G_HeldOrderIsOver(ent)) {
        ent->orders->attackmove_waypoint = NULL;
        ent->stand(ent);
        return;
    }
    if (ent->goalentity != wp) ent->goalentity = wp;
    /* As in ai_stand, autocast comes before the enemy scan; an attack-moving caster used to cast nothing. */
    if (G_TryUnitCombatAutocast(ent)) return;
    if (G_ShouldAcquireThisFrame(ent)) {
        edict_t *enemy = G_FindNearestEnemy(ent, G_AcquisitionRange(ent));
        if (enemy) {
            order_attack(ent, enemy);
            return;
        }
    }

    float distance = M_DistanceToGoal(ent);
    float move_distance = unit_movedistance(ent);

    if (S_WalkWaits(ent)) return;
    if (S_MovePointArrival(ent, move_distance)) {
        if (!G_UnitQueuedOrderCount(ent)) S_MoveCrowdMarkSettled(ent, &wp->s.origin2);
        ent->orders->attackmove_waypoint = NULL;
        ent->stand(ent);
    } else if (move_should_arrive(ent, move_distance)) {
        /* A shared attack-move waypoint may be across blocked terrain; move_should_arrive has already walked the last
         * segment with this mover's footprint, so snap onto the goal as a move does when the spot is free. Fix (#1600):
         * the snap also waited for a flow field reaching the goal, which a straight walk never requested, so the first
         * request answered 0 and the unit stood up to move_distance + MOVE_ARRIVE_TOLERANCE short (270 of a 300
         * attack-move); 1.29.2 ended an attack-move where a move to the same point ended
         * (tools/parity/probes/attackmove-end.j). */
        if (M_MoveIsValid(ent, &ent->goalentity->s.origin2)) {
            ent->s.origin2 = ent->goalentity->s.origin2;
            gi.LinkEntity(ent);
        }
        if (!G_UnitQueuedOrderCount(ent)) S_MoveCrowdMarkSettled(ent, &wp->s.origin2);
        ent->orders->attackmove_waypoint = NULL;
        ent->stand(ent);
    } else {
        if (S_MoveAttackMoveParkedHold(ent, distance, move_distance)) return;
        bool const crowd = S_MoveAttackMoveAtCrowd(ent, distance, move_distance);
        bool const blocked = S_MoveCountBlocked(ent, distance, move_distance, crowd);
        if (S_MoveYieldStand(ent)) {
            if (blocked && crowd) {
                if (G_UnitQueuedOrderCount(ent)) {
                    ent->orders->attackmove_waypoint = NULL;
                    ent->stand(ent);
                } else {
                    S_MoveAttackMovePark(ent, &wp->s.origin2);
                }
            }
            return;
        }
        if (blocked && crowd) {
            if (G_UnitQueuedOrderCount(ent)) {
                ent->orders->attackmove_waypoint = NULL;
                ent->stand(ent);
            } else {
                S_MoveAttackMovePark(ent, &wp->s.origin2);
            }
            return;
        }
        unit_changeangle(ent);
        if (ent->movement->flow_unreachable) return;
        if (!ent->movement->flow_direct && !ent->movement->path.valid && !ent->movement->flow_generation &&
            !ent->movement->route_resume_active) {
            if (!G_AnimationHasPrimary(ent->animation, "stand")) unit_setanimation(ent, "stand");
            return; /* resumable route field is still being built; do not walk on stale facing */
        }
        unit_moveindirection(ent);
        /* An unarmed Attack targets the enemy's position. End on contact as in disarm-orders.j
         * (#1625), before steering takes the walker round the body it cannot attack. So does an armed one at an
         * invulnerable unit (attack-once.j, #3070); it parked there with the order still running. And at any unit its
         * weapons cannot hit (#3083, attack-misfit.j): a Siege Engine circled the Footman on the place for good. */
        edict_t const *body = S_MoveTouchedOccupant(ent);
        if (body && (!S_UnitWeaponsOn(ent) || !S_CargoAttacksEnabled(ent) || S_AttackMisfitKey(ent, body))) {
            ent->orders->attackmove_waypoint = NULL;
            ent->stand(ent);
        }
    }
}

static umove_t attackmove_move_walk = { "walk", ai_attackmove_walk, NULL, CAbilityAttack, .travel = true };

bool S_AttackMoveWalking(edict_t const *unit) { return unit && unit->currentmove == &attackmove_move_walk; }

/* Begin (or resume, after a kill) attack-moving toward a waypoint. */
void order_attackmove(edict_t *self, edict_t *waypoint) {
    if (S_GoldMineWorkerIsInside(self) || !waypoint)
        return;
    bool const repeat = self->goalentity && self->orders->attackmove_waypoint &&
        Vector2_distance(&self->orders->attackmove_origin, &waypoint->s.origin2) == 0.0f;
    S_SpellCancelChannel(self);
    self->orders->attackmove_waypoint = waypoint;
    self->orders->attackmove_origin = waypoint->s.origin2;
    self->orders->attackmove_generation = move_goal_generation(waypoint);
    self->orders->patrol_a = NULL;
    self->orders->patrol_b = NULL;
    self->orders->patrol_target = NULL;
    self->orders->follow_target = NULL;
    self->orders->holding_position = false;
    self->goalentity = waypoint;
    self->unit_state->attack_target_spawn_time = 0;
    move_reset_progress(self);
    unit_setmove(self, &attackmove_move_walk);
    /* Reissuing the same point used to send a fighter walking through its enemy until the next
     * half-second scan. Reacquire now so a ready swing can finish between orders. A shorter
     * interval still cancels the windup (hero-point-repeat.j). */
    if (repeat) {
        edict_t *enemy = G_FindNearestEnemy(self, G_AcquisitionRange(self));
        if (enemy) order_attack(self, enemy);
    }
}

/* The Attack button's ground click: 1.29.2 attack-moves the group in formation, in the move's slots (#792,
 * docs/games/warcraft-3/formation-movement.md). Each unit used to attack-move to the point itself at its own speed. */
static bool attackmove_selectlocation(edict_t *clent, vec2_t const *location) {
    bool const any = S_MovePlayerGroupOrder(clent, location, "attack");

    if (any) {
        G_QueueAttackOrderSound(G_GetMainControllableUnit(clent->client));
        G_SendPointConfirmation(clent, location, true);
    }
    return any;
}

BZ_COMMAND_PROC(AbilityAttack) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_entity_selected = attack_menu_selecttarget;
    clent->client->menu.on_location_selected = attackmove_selectlocation;
    clent->client->menu.supports_order_queue = true;
}

static bool attack_ground_selectlocation(edict_t *clent, vec2_t const *location) {
    bool any = false, near = false;

    if (!clent || !clent->client || !location) return false;
    FOR_CONTROLLABLE_SELECTED_UNITS(clent->client, ent) {
        if (ent->unit_state->attack1.weapon != WPN_ARTILLERY && ent->unit_state->attack1.weapon != WPN_ALINE) continue;
        if (G_IssueUnitPointOrder(ent, "attackground", location,
                                  clent->client->menu.order_queued,
                                  clent->client->ps.number, 0.0f)) any = true;
        else near |= attack_ground_too_close(ent, location);
    }
    /* 1.29.2 says why and keeps the cursor, and sends those far enough without a word (input-misfit.j, s9 and s10). */
    if (!any && near) G_ShowCommandErrorKey(clent, "UnderRange", NULL);
    if (any) {
        S_SpellCursorSplat(clent, 0.0f);
        G_SendPointConfirmation(clent, location, true);
    }
    return any;
}

static float attack_ground_cursor_radius(gameClient_t *client) {
    float radius = 0.0f;
    if (!client) return 0.0f;
    FOR_CONTROLLABLE_SELECTED_UNITS(client, ent) {
        unitAttack_t const *attacks[] = { &ent->unit_state->attack1, &ent->unit_state->attack2 };
        FOR_LOOP(i, 2) {
            unitAttack_t const *attack = attacks[i];
            if (!S_UnitAttackSlotEnabled(ent, i) ||
                (attack->weapon != WPN_ARTILLERY && attack->weapon != WPN_ALINE)) continue;
            radius = MAX(radius, MAX(attack->areaFull, MAX(attack->areaMedium, attack->areaSmall)));
        }
    }
    /* Use the authored splash bands; do not invent a visual area for
     * custom artillery weapons with no area data. */
    return radius;
}

BZ_COMMAND_PROC(AbilityAttackGround) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_location_selected = attack_ground_selectlocation;
    clent->client->menu.supports_order_queue = true;
    S_SpellCursorSplat(clent, attack_ground_cursor_radius(clent->client));
}
