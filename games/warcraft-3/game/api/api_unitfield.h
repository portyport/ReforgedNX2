#ifndef api_unitfield_h
#define api_unitfield_h

#include "g_local.h"
#include "skills/s_skills.h"
#include "jass/jass.h"
#include "script/unit_state_death.h"
#include "units/ability_off.h"
#include "units/upgrade_progress.h"

/* Per-unit stat natives: the 1.29 setters (BlzSetUnitMaxHP, BlzSetUnitArmor, BlzSetUnitBaseDamage, ...) and the
 * Reforged unit field natives (BlzGet/SetUnit*Field, BlzGet/SetUnitWeapon*Field) that Reforged-era maps use to
 * restat spawned units. Both write the unit's live state: health/mana, unit_state attacks and armor, and the
 * per-unit balance copy in edict_t.runtime. Field handles carry the field rawcode in engine byte order
 * (Convert*Field swaps it). See docs/games/warcraft-3/reforged-maps.md for the supported fields. */

/* A unit field the natives below cannot apply yet; said once per field rawcode so a spawn loop does not flood. */
static bool JassUnitFieldUnsupported(cstring_t native, uint32_t field) {
    static uint32_t seen[64], count;
    FOR_LOOP(i, count) if (seen[i] == field) return false;
    if (count < sizeof(seen) / sizeof(*seen)) seen[count++] = field;
    fprintf(stderr, "WC3: %s field %.4s is not supported; ignoring\n", native, (char const *)&field);
    return false;
}

static edict_t *JassCheckUnit(jass_t *j, int arg) {
    edict_t *unit = jass_checkhandle(j, arg, "unit");
    return unit && unit->unit_state && (unit->s.flags & EF_UNIT) ? unit : NULL;
}

/* Weapon slots are 0-based (attack 1, attack 2) in the Reforged weapon fields. */
static unitAttack_t *JassUnitAttack(edict_t *unit, int32_t index) {
    if (!unit || index < 0 || index > 1) return NULL;
    return index ? &unit->unit_state->attack2 : &unit->unit_state->attack1;
}

/* A map saved by a Reforged World Editor (w3i format 28 and later) was written for the Blz natives as Reforged
 * answers them, where 1.29.2 answers some differently; such a map keeps Reforged's answer. */
static bool JassReforgedMap(void) { return level.mapinfo && level.mapinfo->fileFormat >= MAP_WIDE_INFO_FORMAT; }

/* The slot a 1.29 weapon native's index names (BlzGet/SetUnitBaseDamage, DiceNumber, DiceSides, AttackCooldown).
 * 1.29.2 counts from 1: a Footman's attack is index 1, index 0 reads 0 and sets nothing
 * (tools/parity/probes/blz-weapon-index.j). They counted from 0 here (#1683). Reforged counts from 0, and Footmen
 * Frenzy passes 0. */
static int32_t JassWeaponSlot(int32_t index) { return JassReforgedMap() ? index : index - 1; }

/* Keep the absolute current value within the new cap. The bonus still carries the maximum through Hero recompute. */
static void JassSetUnitMaxStat(edict_t *unit, edictStat_t *stat, float *bonus, float value) {
    float const current = MAX(0.0f, MIN(stat->value, value));
    *bonus += value - stat->max_value;
    stat->max_value = value;
    if (stat == &unit->health) {
        if (value <= 0.0f && !M_IsDead(unit) && unit->die) G_JassUnitStateDeath(unit);
        else G_SetHealth(unit, current);
    } else {
        stat->value = current;
    }
}

static void JassSetUnitTint(edict_t *unit, uint32_t channel, int32_t value) {
    if (!G_UnitHasFlag(unit, UNIT_FLAG_VERTEX_COLOR_SET)) unit->vertex_color = COLOR32_WHITE;
    ((uint8_t *)&unit->vertex_color)[channel] = (uint8_t)BZ_CLAMP_U8(value);
    G_SetUnitFlag(unit, UNIT_FLAG_VERTEX_COLOR_SET, true);
    G_SetUnitFlag(unit, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET, true);
    G_InvalidateUnitPortrait(unit);
}

/* Integer unit fields; get/set share one switch so each field names its storage once. */
static bool JassUnitIntegerField(edict_t *unit, uint32_t field, int32_t *value, bool set) {
    unitState_t *state = unit->unit_state;
    int32_t *slot = NULL;
    switch (field) {
        case MAKEFOURCC('u','b','b','a'): slot = &G_RestatUnit(unit)->bounty[0].base; break;
        case MAKEFOURCC('u','b','d','i'): slot = &G_RestatUnit(unit)->bounty[0].dice; break;
        case MAKEFOURCC('u','b','s','i'): slot = &G_RestatUnit(unit)->bounty[0].sides; break;
        case MAKEFOURCC('u','l','b','a'): slot = &G_RestatUnit(unit)->bounty[1].base; break;
        case MAKEFOURCC('u','l','b','d'): slot = &G_RestatUnit(unit)->bounty[1].dice; break;
        case MAKEFOURCC('u','l','b','s'): slot = &G_RestatUnit(unit)->bounty[1].sides; break;
        case MAKEFOURCC('u','d','t','y'): slot = (int32_t *)&state->defense_type; break;
        case MAKEFOURCC('u','l','e','v'):
            if (!G_UnitIsHero(unit)) { slot = &G_RestatUnit(unit)->level; break; }
            if (set) G_HeroApplyLevel(unit, (uint32_t)MAX(1, *value));
            else *value = (int32_t)state->hero.level;
            return true;
        case MAKEFOURCC('u','s','t','c'):
        case MAKEFOURCC('u','a','g','c'):
        case MAKEFOURCC('u','i','n','c'): {
            uint32_t *attr = field == MAKEFOURCC('u','s','t','c') ? &state->hero.str
                           : field == MAKEFOURCC('u','a','g','c') ? &state->hero.agi : &state->hero.intel;
            if (!G_UnitIsHero(unit)) return false;
            if (!set) { *value = (int32_t)*attr; return true; }
            *attr = (uint32_t)MAX(0, *value);
            G_RecomputeHeroStats(unit);
            return true;
        }
        case MAKEFOURCC('u','s','t','m'): /* without what items and buffs add ... */
        case MAKEFOURCC('u','a','g','m'):
        case MAKEFOURCC('u','i','n','m'):
        case MAKEFOURCC('u','s','t','b'): /* ... and with it */
        case MAKEFOURCC('u','a','g','b'):
        case MAKEFOURCC('u','i','n','b'): {
            char id[4];
            memcpy(id, &field, 4);
            uint32_t const which = id[1] == 's' ? 0 : id[1] == 'a' ? 1 : 2;
            int32_t const whole[3] = { (int32_t)state->hero.str, (int32_t)state->hero.agi, (int32_t)state->hero.intel };
            int32_t const bonus[3] = { state->hero.bonus_str, state->hero.bonus_agi, state->hero.bonus_intel };
            int32_t const added = id[3] == 'm' ? bonus[which] : 0;
            if (!G_UnitIsHero(unit)) return false;
            if (!set) *value = whole[which] - added;
            else G_HeroSetBaseAttribute(unit, which, *value - bonus[which] + added, true);
            return true;
        }
        case MAKEFOURCC('u','c','l','r'):
        case MAKEFOURCC('u','c','l','g'):
        case MAKEFOURCC('u','c','l','b'):
        case MAKEFOURCC('u','c','a','l'): {
            uint32_t const channel = field == MAKEFOURCC('u','c','l','r') ? 0 : field == MAKEFOURCC('u','c','l','g') ? 1
                                   : field == MAKEFOURCC('u','c','l','b') ? 2 : 3;
            color32_t const tint = G_UnitHasFlag(unit, UNIT_FLAG_VERTEX_COLOR_SET) ? unit->vertex_color : COLOR32_WHITE;
            if (set) JassSetUnitTint(unit, channel, *value);
            else *value = ((uint8_t const *)&tint)[channel];
            return true;
        }
        default:
            return false;
    }
    if (set) *slot = *value;
    else *value = *slot;
    return true;
}

static bool JassUnitRealField(edict_t *unit, uint32_t field, float *value, bool set) {
    unitState_t *state = unit->unit_state;
    float *slot = NULL;
    switch (field) {
        case MAKEFOURCC('u','h','p','c'):
            if (set) G_JassSetUnitLife(unit, *value);
            else *value = unit->health.value;
            return true;
        case MAKEFOURCC('u','m','p','c'):
            if (set) unit->mana.value = MAX(0.0f, MIN(unit->mana.max_value, *value));
            else *value = unit->mana.value;
            return true;
        case MAKEFOURCC('u','h','p','r'): {
            /* Natural regeneration is the authored rate plus the per-unit bonus g_phys.c adds to it. */
            float const authored = unit->data.UnitBalance ? unit->data.UnitBalance->healthRegen : 0.0f;
            if (set) state->health_regen_bonus = *value - authored;
            else *value = authored + state->health_regen_bonus;
            return true;
        }
        case MAKEFOURCC('u','m','p','r'): {
            /* Mirror uhpr: expose and adjust per-unit mana regeneration via mana_regen_bonus (#2791). */
            float const authored = unit->data.UnitBalance ? unit->data.UnitBalance->manaRegen : 0.0f;
            if (set) state->mana_regen_bonus = *value - authored;
            else *value = authored + state->mana_regen_bonus;
            return true;
        }
        case MAKEFOURCC('u','w','a','l'):
            if (set) state->walk_clip_speed = MAX(0.0f, *value);
            else *value = G_UnitWalkClipSpeed(unit);
            return true;
        case MAKEFOURCC('u','s','c','a'): slot = &unit->s.scale; break;
        case MAKEFOURCC('u','s','i','r'): slot = &unit->runtime.sight_radius.day; break;
        case MAKEFOURCC('u','m','v','r'): slot = &unit->unitinfo.TurnSpeed; break;
        case MAKEFOURCC('u','a','c','q'): slot = &unit->runtime.acquisition_range; break;
        case MAKEFOURCC('u','s','t','p'): slot = &G_RestatUnit(unit)->attribute_gain[0]; break;
        case MAKEFOURCC('u','a','g','p'): slot = &G_RestatUnit(unit)->attribute_gain[1]; break;
        case MAKEFOURCC('u','i','n','p'): slot = &G_RestatUnit(unit)->attribute_gain[2]; break;
        case MAKEFOURCC('u','s','s','c'):
            if (set) unit->s.radius = *value * SEL_SCALE / 2;
            else *value = unit->s.radius * 2 / SEL_SCALE;
            return true;
        case MAKEFOURCC('u','f','y','h'):
            if (set) unit->unitinfo.FlyHeight = *value, M_CheckGround(unit), gi.LinkEntity(unit);
            else *value = S_UnitFlyHeight(unit);
            return true;
        case MAKEFOURCC('u','m','v','c'):
            if (set) unit->unitinfo.MoveSpeed = S_UnitSetMoveSpeed(unit, *value);
            else *value = S_UnitMoveSpeed(unit);
            return true;
        case MAKEFOURCC('u','d','f','c'):
            if (set) state->armor_value += *value - G_UnitArmorValue(unit);
            else *value = G_UnitArmorValue(unit);
            return true;
        default:
            return false;
    }
    if (set) *slot = *value;
    else *value = *slot;
    if (set && field == MAKEFOURCC('u','s','c','a') && (unit->s.flags & EF_FOW_BLOCKER)) G_FowMarkBlockersDirty();
    return true;
}

/* BZ_COMPAT_GUESS: Reforged reads the attack range field one weapon slot up (index 1 is attack 1); maps such as
 * Footmen Frenzy pass 1 for range and 0 for every other weapon field of the same single attack. */
static unitAttack_t *JassUnitWeaponField(edict_t *unit, uint32_t field, int32_t index) {
    return JassUnitAttack(unit, field == MAKEFOURCC('u','a','1','r') ? index - 1 : index);
}

static bool JassUnitWeaponIntegerField(edict_t *unit, uint32_t field, int32_t index, int32_t *value, bool set) {
    unitAttack_t *attack = JassUnitWeaponField(unit, field, index);
    uint32_t *slot = NULL;
    if (!attack) return false;
    switch (field) {
        case MAKEFOURCC('u','a','1','b'):
            /* The whole base, the player's damage upgrades included: 1.29.2 reads an Archer's 15 as 18 after
             * Marksmanship. The research bonus was left out of the read and added on top of a write (#1804). */
            if (set) attack->damageBase = (uint32_t)MAX(0, *value);
            else *value = (int32_t)attack->damageBase;
            return true;
        case MAKEFOURCC('u','a','1','t'):
            /* The field's integer is the UnitWeapons attack type order, which attackType_t follows. */
            if (set && (*value < ATK_NONE || *value > ATK_HERO)) return false;
            if (set) attack->type = (attackType_t)*value;
            else *value = (int32_t)attack->type;
            return true;
        case MAKEFOURCC('u','a','1','d'): slot = &attack->numberOfDice; break;
        case MAKEFOURCC('u','a','1','s'): slot = &attack->sidesPerDie; break;
        case MAKEFOURCC('u','t','c','1'): slot = &attack->maxTargets; break;
        default:
            return false;
    }
    if (set) *slot = (uint32_t)MAX(0, *value);
    else *value = (int32_t)*slot;
    return true;
}

static bool JassUnitWeaponRealField(edict_t *unit, uint32_t field, int32_t index, float *value, bool set) {
    unitAttack_t *attack = JassUnitWeaponField(unit, field, index);
    float *slot = NULL;
    if (!attack) return false;
    switch (field) {
        case MAKEFOURCC('u','a','1','c'): slot = &attack->cooldown; break;
        case MAKEFOURCC('u','a','1','r'): slot = &attack->range; break;
        case MAKEFOURCC('u','d','p','1'): slot = &attack->damagePoint; break;
        case MAKEFOURCC('u','b','s','1'): slot = &attack->backswingPoint; break;
        case MAKEFOURCC('u','a','1','z'): slot = &attack->projectile.speed; break;
        case MAKEFOURCC('u','m','a','1'): slot = &attack->projectile.arc; break;
        case MAKEFOURCC('u','a','1','f'): slot = &attack->areaFull; break;
        case MAKEFOURCC('u','a','1','h'): slot = &attack->areaMedium; break;
        case MAKEFOURCC('u','a','1','q'): slot = &attack->areaSmall; break;
        case MAKEFOURCC('u','h','d','1'): slot = &attack->factorMedium; break;
        case MAKEFOURCC('u','q','d','1'): slot = &attack->factorSmall; break;
        case MAKEFOURCC('u','d','l','1'): slot = &attack->damageLoss; break;
        default:
            return false;
    }
    if (set) *slot = MAX(0.0f, *value);
    else *value = *slot;
    return true;
}

/* 1.29 stat natives. */
uint32_t BlzSetUnitMaxHP(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    if (unit) JassSetUnitMaxStat(unit, &unit->health, &unit->unit_state->permanent_health_bonus, jass_checkinteger(j, 2));
    return 0;
}
uint32_t BlzGetUnitMaxHP(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    return jass_pushinteger(j, unit ? (int32_t)unit->health.max_value : 0);
}
uint32_t BlzSetUnitMaxMana(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    if (unit) JassSetUnitMaxStat(unit, &unit->mana, &unit->unit_state->temporary_mana_bonus, jass_checkinteger(j, 2));
    return 0;
}
uint32_t BlzGetUnitMaxMana(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    return jass_pushinteger(j, unit ? (int32_t)unit->mana.max_value : 0);
}
/* The set armor is the unit's whole armor, what buffs, auras, abilities and items add included: the base moves by
 * the difference, so a bonus that ends later lowers the total again. Fix (#2187): this set the base and kept every
 * bonus on top (set 0 under Inner Fire read 5); 1.29.2 reads 0, and 5 after set 10 and Inner Fire ending
 * (tools/parity/probes/set-armor.j). */
uint32_t BlzSetUnitArmor(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    if (unit) unit->unit_state->armor_value += jass_checknumber(j, 2) - G_UnitArmorValue(unit);
    return 0;
}
/* The whole armor, buffs and auras included, as combat and the info panel count it: 1.29.2 read 7.0 for a Footman
 * of 2.0 under Inner Fire, and counts Frost Armor and Devotion Aura. Ours read the stored armor alone (#1665). */
uint32_t BlzGetUnitArmor(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    return jass_pushnumber(j, unit ? G_UnitArmorValue(unit) : 0.0f);
}
static uint32_t JassSetUnitWeaponInteger(jass_t *j, uint32_t field) {
    edict_t *unit = JassCheckUnit(j, 1);
    int32_t value = jass_checkinteger(j, 2);
    if (unit) JassUnitWeaponIntegerField(unit, field, JassWeaponSlot(jass_checkinteger(j, 3)), &value, true);
    return 0;
}
static uint32_t JassGetUnitWeaponInteger(jass_t *j, uint32_t field) {
    edict_t *unit = JassCheckUnit(j, 1);
    int32_t value = 0;
    if (unit) JassUnitWeaponIntegerField(unit, field, JassWeaponSlot(jass_checkinteger(j, 2)), &value, false);
    return jass_pushinteger(j, value);
}
uint32_t BlzSetUnitBaseDamage(jass_t *j) { return JassSetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','b')); }
uint32_t BlzGetUnitBaseDamage(jass_t *j) { return JassGetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','b')); }
uint32_t BlzSetUnitDiceNumber(jass_t *j) { return JassSetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','d')); }
uint32_t BlzGetUnitDiceNumber(jass_t *j) { return JassGetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','d')); }
uint32_t BlzSetUnitDiceSides(jass_t *j) { return JassSetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','s')); }
uint32_t BlzGetUnitDiceSides(jass_t *j) { return JassGetUnitWeaponInteger(j, MAKEFOURCC('u','a','1','s')); }
uint32_t BlzSetUnitAttackCooldown(jass_t *j) {
    edict_t *unit = JassCheckUnit(j, 1);
    unitAttack_t *attack = JassUnitAttack(unit, JassWeaponSlot(jass_checkinteger(j, 3)));
    if (attack) attack->cooldown = MAX(0.0f, jass_checknumber(j, 2));
    return 0;
}
uint32_t BlzGetUnitAttackCooldown(jass_t *j) {
    unitAttack_t *attack = JassUnitAttack(JassCheckUnit(j, 1), JassWeaponSlot(jass_checkinteger(j, 2)));
    return jass_pushnumber(j, attack ? attack->cooldown : 0.0f);
}
uint32_t BlzGetUnitCollisionSize(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, unit ? G_UnitCollision(unit->class_id) : 0.0f);
}
/* 1.29.2 answers the inverse of the unit's state: true for every vulnerable unit, false after
 * SetUnitInvulnerable(u, true) (hero-effect probes), and 1.29 scripts test "not BlzIsUnitInvulnerable(u)" for
 * invulnerable. Ours answered the state (#1658). Blizzard fixed the native later; a Reforged map keeps the fix. */
uint32_t BlzIsUnitInvulnerable(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, unit && G_UnitHasFlag(unit, UNIT_FLAG_INVULNERABLE) == JassReforgedMap());
}
uint32_t BlzSetUnitFacingEx(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) unit->s.angle = unit->facing = DEG2RAD(jass_checknumber(j, 2));
    return 0;
}

uint32_t UnitSetConstructionProgress(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) G_SetConstructionProgress(whichUnit, (float)jass_checkinteger(j, 2) / 100.0f);
    return 0;
}
uint32_t UnitSetUpgradeProgress(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    /* Retail clips an unsigned percentage, so a negative JASS integer also sets full progress. */
    uint32_t const percent = (uint32_t)jass_checkinteger(j, 2);
    if (G_SetBuildingUpgradeProgress(unit, percent)) G_RunEventsNow();
    return 0;
}

#endif
