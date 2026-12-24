#include "s_skills.h"
#include "s_item_ratings.h"

/* Passive item stat bonuses — apply on pickup, reverse on drop.
 * Follows WarSmash pattern: CAbilityItemAttackBonus.onAdd/onRemove,
 * CAbilityItemDefenseBonus.onAdd/onRemove, etc. */

static void apply_life(edict_t *unit, float amount) {
    G_ApplyTemporaryMaxHealthBonus(unit, amount);
}

static void apply_mana(edict_t *unit, float amount) {
    G_ApplyTemporaryMaxManaBonus(unit, amount);
}

/* Arel: DataA hit points per second (Ring of Regeneration). */
static void apply_life_regen(edict_t *unit, float amount) {
    G_InitUnitState(unit);
    unit->unit_state->health_regen_bonus += amount;
}

/* Attribute aliases share the authored Agility/Intelligence/Strength field order used by tomes. */
static void apply_stat(edict_t *unit, uint32_t code, float sign) {
    float str = sign * S_SpellData(code, 1, 3);
    float agi = sign * S_SpellData(code, 1, 1);
    float intel = sign * S_SpellData(code, 1, 2);
    if (!G_UnitIsHero(unit)) {
        return;
    }
    unit->unit_state->hero.bonus_str += (int32_t)str;
    unit->unit_state->hero.bonus_agi += (int32_t)agi;
    unit->unit_state->hero.bonus_intel += (int32_t)intel;
    unit->unit_state->hero.str = (uint32_t)MAX(0, (int32_t)unit->unit_state->hero.str + (int32_t)str);
    unit->unit_state->hero.agi = (uint32_t)MAX(0, (int32_t)unit->unit_state->hero.agi + (int32_t)agi);
    unit->unit_state->hero.intel = (uint32_t)MAX(0, (int32_t)unit->unit_state->hero.intel + (int32_t)intel);
    G_RecomputeHeroStats(unit);
}

/* Item bonus abilities also work on a unit directly: UnitAddAbility sends
 * A_ENABLE and UnitRemoveAbility A_DISABLE. */
static bool S_ItemBonusMessage(abilityMsg_t msg) {
    return msg == A_ITEM_ADD || msg == A_ITEM_REMOVE || msg == A_ENABLE || msg == A_DISABLE;
}

/* Inventory messages retain the authored alias, including distinct values on stacked items. */
#define BZ_ITEM_BONUS_PROC(NAME, APPLY) \
    BZ_ABILITY_PROC(C##NAME) { \
        if (!S_ItemBonusMessage(msg)) return CAbilityPassive(ent, msg, call); \
        if (!ent || !call || !call->item) return false; \
        float sign = msg == A_ITEM_ADD || msg == A_ENABLE ? 1.0f : -1.0f; \
        APPLY(ent, sign * S_SpellData(call->item->code, 1, 1)); \
        return true; \
    }

/* An orb in the unit's own ability list receives A_UNIT_INIT, never a pickup. Missing that grant
 * lost the bonus on every shot and took it away again when a trigger removed the ability. */
BZ_ABILITY_PROC(CAbilityAttackBonus) {
    if (msg != A_UNIT_INIT && !S_ItemBonusMessage(msg)) return CAbilityPassive(ent, msg, call);
    if (!ent || !call || !call->item) return false;
    float const amount = S_SpellData(call->item->code, 1, 1);
    G_ApplyTemporaryAttackDamageBonus(ent, msg == A_ITEM_REMOVE || msg == A_DISABLE ? -amount : amount);
    return true;
}

BZ_ITEM_BONUS_PROC(AbilityMaxLifeBonus, apply_life)
BZ_ITEM_BONUS_PROC(AbilityMaxManaBonus, apply_mana)
BZ_ITEM_BONUS_PROC(AbilityLifeRegenBonus, apply_life_regen)

/* Element TD gives AIde directly to the creep. Applying rank one on enable missed spawn and rank changes,
 * then subtracted armor the unit never received. Only items enter the pickup/drop ledger. */
BZ_ABILITY_PROC(CAbilityDefenseBonus) {
    if (msg != A_ARMOR_BONUS && msg != A_ITEM_ADD && msg != A_ITEM_REMOVE)
        return CAbilityPassive(ent, msg, call);
    if (!ent || !call || !call->item) return false;
    uint32_t const code = call->item->code;
    if (msg == A_ARMOR_BONUS) return (intptr_t)S_SpellData(code, S_SpellLevel(ent, code), 1);
    float const amount = S_SpellData(code, 1, 1);
    G_ApplyTemporaryArmorBonus(ent, msg == A_ITEM_ADD ? amount : -amount);
    return true;
}

/* Held bonuses that a resolver combines rather than a ledger adds: DataA of the actual alias becomes a passive
 * modifier on the holder, in the family of the implementation code so a map's custom Boots compete with stock
 * ones. AIas (Gloves of Haste) attack-speed fractions add up; AIms (Boots of Speed) flat movement and AIva (Mask of
 * Death) life steal take only the strongest held copy. AIrm (Sobi Mask) adds its fraction of the holder's normal
 * mana regeneration, and copies add up like Gloves. The entry leaves with the item or the removed ability. */
#define BZ_ITEM_PASSIVE_PROC(NAME, TYPE, POLICY) \
    BZ_ABILITY_PROC(C##NAME) { \
        if (!S_ItemBonusMessage(msg)) return CAbilityPassive(ent, msg, call); \
        if (!ent || !call || !call->item) return false; \
        unitPassiveModifier_t const entry = MAKE(unitPassiveModifier_t, .code = call->item->code, .mod = { \
            .type = TYPE, .family = G_AbilityCode(call->item->code), .policy = POLICY, \
            .value = S_SpellData(call->item->code, 1, 1), .owner = WC3_STATUS_MOD_OWNER_AUTHORED }); \
        return msg == A_ITEM_ADD || msg == A_ENABLE ? unit_addpassivemodifier(ent, &entry) \
                                                    : unit_removepassivemodifier(ent, &entry); \
    }

BZ_ITEM_PASSIVE_PROC(AbilityAttackSpeedBonus, WC3_STATUS_MOD_ATTACK_SPEED_PERCENT, WC3_STATUS_MOD_ADD)
BZ_ITEM_PASSIVE_PROC(AbilityMoveSpeedBonus, WC3_STATUS_MOD_MOVE_SPEED_FLAT, WC3_STATUS_MOD_STRONGEST_POSITIVE)
BZ_ITEM_PASSIVE_PROC(AbilityVampireBonus, WC3_STATUS_MOD_LIFE_STEAL_PERCENT, WC3_STATUS_MOD_STRONGEST_POSITIVE)
/* AIsi DataA is a sight distance; held copies add up like the other APbo bonus, Gloves of Haste. */
BZ_ITEM_PASSIVE_PROC(AbilitySightBonus, WC3_STATUS_MOD_SIGHT_RANGE_FLAT, WC3_STATUS_MOD_ADD)
BZ_ITEM_PASSIVE_PROC(AbilityItemRegenMana, WC3_STATUS_MOD_MANA_REGEN_PERCENT, WC3_STATUS_MOD_ADD)

/* AIva/AIpv targs leave buildings out: only a held passive or active status whose targs allow this target steals. */
float S_ItemLifeSteal(edict_t const *attacker, edict_t *target) {
    float best = 0.0f; /* the Lifesteal of 3.0's equipment adds up and comes on top of it */
    uint32_t const now = G_Time();
    unitState_t const *state = attacker ? attacker->unit_state : NULL;
    FOR_LOOP(i, state ? state->passive_count : 0) {
        unitPassiveModifier_t const *held = state->passive + i;
        if (held->mod.type == WC3_STATUS_MOD_LIFE_STEAL_PERCENT && held->mod.value > best &&
            S_SpellAllowsTarget(held->code, (edict_t *)attacker, target)) best = held->mod.value;
    }
    FOR_LOOP(i, state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *st = state->statuses + i;
        uint32_t const code = st->source_ability ? st->source_ability : st->data;
        if (!st->level || !st->modifier_count || (st->timestamp && st->timestamp <= now)) continue;
        FOR_LOOP(j, MIN(st->modifier_count, WC3_STATUS_MAX_MODIFIERS))
            if (st->modifiers[j].type == WC3_STATUS_MOD_LIFE_STEAL_PERCENT && st->modifiers[j].value > best &&
                (!code || S_SpellAllowsTarget(code, (edict_t *)attacker, target)))
                best = st->modifiers[j].value;
    }
    return best + S_RatedLifeSteal(attacker, target);
}

static bool unit_has_other_avul(edict_t const *unit, edict_t const *exclude_item) {
    if (!unit) return false;
    if (G_ActorHasSkill(unit, "Avul") || S_ResolveAbilityAlias((edict_t *)unit, MAKEFOURCC('A','v','u','l')).alias)
        return true;
    if (!G_InventoryCanUseItems((edict_t *)unit)) return false;
    FOR_LOOP(slot, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem((edict_t *)unit, slot);
        cstring_t abilities = item && item != exclude_item ? G_ItemAbilityList(item) : NULL;
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t const code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            if (code == MAKEFOURCC('A','v','u','l') || (code && G_AbilityCode(code) == MAKEFOURCC('A','v','u','l')))
                return true;
        }
    }
    return false;
}

/* Avul on carried items (e.g. Ring of J33Bus) or added/removed at runtime via UnitAddAbility/UnitRemoveAbility. */
BZ_ABILITY_PROC(CAbilityInvulnerable) {
    if (!S_ItemBonusMessage(msg)) return CAbilityPassive(ent, msg, call);
    if (!ent) return false;
    if (msg == A_ITEM_ADD || msg == A_ENABLE) {
        G_SetUnitFlag(ent, UNIT_FLAG_INVULNERABLE, true);
    } else {
        edict_t const *exclude = msg == A_ITEM_REMOVE && call ? call->source_item : NULL;
        G_SetUnitFlag(ent, UNIT_FLAG_INVULNERABLE, unit_has_other_avul(ent, exclude));
    }
    G_InvalidateUnitInfoPanel(ent);
    return true;
}

/* Read every attribute from the same alias on acquisition and removal. */
BZ_ABILITY_PROC(CAbilityAttributeBonus) {
    if (!S_ItemBonusMessage(msg)) return CAbilityPassive(ent, msg, call);
    if (!ent || !call || !call->item) return false;
    float sign = msg == A_ITEM_ADD || msg == A_ENABLE ? 1.0f : -1.0f;
    apply_stat(ent, call->item->code, sign);
    return true;
}

/* Item orb family (AIfb/AIlb/AIob/AIpb/AIcb/AIzb, retail parent AIDB).
 * Bonus damage rides CAbilityAttackBonus pickup handling via DataA; this owns
 * the on-hit BuffID state next to S_SlowPoisonOnHit. ROC omits BuffID, so the
 * three buffed orbs fall back to their TFT tokens. AIfb/AIlb/AIpb author no
 * buff in either version. Bfro and BIcb change movement and armor. */
#define ID_ORB_FIRE MAKEFOURCC('A', 'I', 'f', 'b')
#define ID_ORB_LIGHTNING_OLD MAKEFOURCC('A', 'I', 'l', 'b')
#define ID_ORB_FROST MAKEFOURCC('A', 'I', 'o', 'b')
#define ID_ORB_POISON MAKEFOURCC('A', 'I', 'p', 'b')
#define ID_ORB_CORRUPTION MAKEFOURCC('A', 'I', 'c', 'b')
#define ID_ORB_FREEZE MAKEFOURCC('A', 'I', 'z', 'b')
#define ID_ORB_LIGHTNING_TFT MAKEFOURCC('A', 'I', 'l', 'l')
#define ID_ORB_LIGHTNING_PROC MAKEFOURCC('A', 'I', 'p', 'g')
#define ID_ORB_SLOW MAKEFOURCC('A', 'I', 's', 'b')
#define ID_ORB_SLOW_PROC MAKEFOURCC('A', 'I', 'o', 's')

static uint32_t const orb_codes[] = {
    ID_ORB_FIRE, ID_ORB_LIGHTNING_OLD, ID_ORB_LIGHTNING_TFT, ID_ORB_FROST, ID_ORB_POISON, ID_ORB_CORRUPTION, ID_ORB_FREEZE,
};

/* Held AIsr bracers reduce spell damage by their authored percentage. Use the
 * strongest carried reduction once; duplicate item copies do not compound. */
float S_ItemSpellDamageReduction(edict_t const *unit) {
    float reduction = 0.0f;
    if (!unit) return 0.0f;
    { abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)unit, MAKEFOURCC('A','I','s','r'));
      if (ref.alias && ref.level) {
          float amount = S_SpellData(ref.alias, ref.level, 2);
          if (amount > 1.0f) amount *= 0.01f;
          reduction = MAX(reduction, MIN(1.0f, MAX(0.0f, amount)));
      }
    }
    if (!G_InventoryCanUseItems(unit)) return reduction;
    FOR_LOOP(slot, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem((edict_t *)unit, slot);
        cstring_t abilities = item ? G_ItemAbilityList(item) : NULL;
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t const code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            float amount;
            if (code != MAKEFOURCC('A','I','s','r')) continue;
            amount = S_SpellData(code, 1, 2); /* Runed Bracers author reduction as DataB. */
            if (amount > 1.0f) amount *= 0.01f;
            reduction = MAX(reduction, MIN(1.0f, MAX(0.0f, amount)));
        }
    }
    return reduction;
}

static cstring_t orb_buff(uint32_t code) {
    static struct { uint32_t code; cstring_t buff; } const fallback[] = {
        { ID_ORB_FROST, "Bfro" },
        { ID_ORB_CORRUPTION, "BIcb" },
        { ID_ORB_FREEZE, "Bfre" },
    };
    cstring_t buff = S_SpellBuffId(code, 1);
    if (buff && strlen(buff) >= 4) return buff;
    FOR_LOOP(i, sizeof(fallback) / sizeof(fallback[0]))
        if (fallback[i].code == G_AbilityCode(code)) return fallback[i].buff;
    return NULL;
}

static bool orb_apply(edict_t *attacker, edict_t *target, uint32_t orb) {
    cstring_t const buff = orb_buff(orb);
    if (!buff) return true;
    uint32_t const level = MAX(1, G_UnitAbilityLevel(attacker, orb));
    weaponType_t const weapon = S_AttackWeapon(attacker, target)->weapon;
    if ((weapon == WPN_MISSILE || weapon == WPN_MSPLASH) && !S_DisableEvent(target, attacker)) return false;
    heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, orb, level, buff, S_SpellHeroDuration(orb, level, target));
    /* A splash hit shows Corruption and fires its zero event, but does not reduce armor.
     * The direct hit owns the reduction for the lifetime of the status, including the first hit. */
    if (status && G_AbilityCode(orb) == ID_ORB_CORRUPTION && weapon != WPN_MSPLASH) {
        unit_status_setmodifier(status, 0, &MAKE(wc3_status_modifier_t,
            .type = WC3_STATUS_MOD_ARMOR_FLAT, .family = status->code, .policy = WC3_STATUS_MOD_ADD,
            .owner = WC3_STATUS_MOD_OWNER_AUTHORED, .value = -S_SpellData(orb, level, 2)));
    }
    return true;
}

static uint32_t item_ability_alias(edict_t const *unit, uint32_t ability) {
    if (!unit || !G_InventoryCanUseItems((edict_t *)unit)) return 0;
    FOR_LOOP(slot, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem((edict_t *)unit, slot);
        cstring_t abilities = item ? G_ItemAbilityList(item) : NULL;
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            if (code == ability || (code && G_AbilityCode(code) == ability)) return code;
        }
    }
    return 0;
}

abilityAliasRef_t S_FireOrb(edict_t *attacker) {
    abilityAliasRef_t fire = S_ResolveAbilityAlias(attacker, ID_ORB_FIRE);
    if (!fire.level) {
        fire.alias = item_ability_alias(attacker, ID_ORB_FIRE);
        if (fire.alias) fire.level = 1;
    }
    return fire;
}

/* 1.29.2 starts the swing and spends its cooldown, but these combinations never hit.
 * The benchmark grants the orb ability directly. A carried item can supply other abilities too. */
bool S_OrbBlocksWeapon(edict_t *attacker, weaponType_t weapon) {
    if (weapon == WPN_NORMAL || weapon == WPN_INSTANT)
        return S_ResolveAbilityAlias(attacker, ID_ORB_POISON).level != 0;
    if (weapon != WPN_MBOUNCE && weapon != WPN_MLINE) return false;
    return S_ResolveAbilityAlias(attacker, ID_ORB_POISON).level ||
           S_ResolveAbilityAlias(attacker, ID_ORB_FIRE).level ||
           S_ResolveAbilityAlias(attacker, ID_ORB_FROST).level ||
           S_ResolveAbilityAlias(attacker, ID_ORB_CORRUPTION).level;
}

/* The orb as the unit has it itself, by any row of that code (a banshee's Absc), or as it carries it. */
static uint32_t orb_alias(edict_t *attacker, uint32_t orb) {
    abilityAliasRef_t const own = S_ResolveAbilityAlias(attacker, orb);
    return own.level ? own.alias : item_ability_alias(attacker, orb);
}

/* Retail AIsb/AIll/AIdf proc chances: DataB (units), DataC (heroes), DataD (summons). */
static float orb_proc_chance(uint32_t orb, edict_t const *target) {
    if (G_UnitIsHero(target)) return S_SpellData(orb, 1, 3);
    if (target && target->owner) return S_SpellData(orb, 1, 4);
    return S_SpellData(orb, 1, 2);
}

/* The TFT Orb of Lightning stores its on-hit spell in UnitID1 (AIpg). DataB/C/D
 * are the unit/hero/summon proc chances on AIll; invoke the nested spell directly. */
static void orb_lightning_on_hit(edict_t *attacker, edict_t *target) {
    uint32_t proc_id;
    abilityitem_t purge;
    spellTarget_t spell_target;
    if (!attacker || !target ||
        !(G_UnitAbilityLevel(attacker, ID_ORB_LIGHTNING_TFT) || item_ability_alias(attacker, ID_ORB_LIGHTNING_TFT)) ||
        (float)(G_Rand() % 100) >= orb_proc_chance(ID_ORB_LIGHTNING_TFT, target)) return;
    proc_id = G_AbilityLevel(ID_ORB_LIGHTNING_TFT, 1)->unitID;
    purge = S_AbilityItem(proc_id ? proc_id : ID_ORB_LIGHTNING_PROC);
    if (!purge.ability || purge.ability->proc != CAbilityPurge) return;
    spell_target = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target);
    (void)purge.ability->proc(attacker, A_EXECUTE,
        &(abilityCall_t){ .item = &purge, .target = &spell_target });
}

/* Retail oslo carries AIsb (DataA attack bonus, DataB/C/D proc chances,
 * UnitID=AIos). Use the authored UnitID ability for target validation and effects. */
static void orb_slow_on_hit(edict_t *attacker, edict_t *target) {
    uint32_t proc_id;
    abilityitem_t slow;
    spellTarget_t spell_target;
    abilityCall_t call;
    uint32_t const orb = attacker && target ? orb_alias(attacker, ID_ORB_SLOW) : 0;
    if (!orb || (float)(G_Rand() % 100) >= orb_proc_chance(orb, target)) return;
    proc_id = G_AbilityLevel(orb, 1)->unitID;
    slow = S_AbilityItem(proc_id ? proc_id : ID_ORB_SLOW_PROC);
    /* Anya's banshees curse with it. */
    if (!slow.ability || (slow.ability->proc != CAbilitySlow && slow.ability->proc != CAbilityCurse)) return;
    spell_target = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target);
    call = MAKE(abilityCall_t, .item = &slow, .target = &spell_target);
    if (!slow.ability->proc(attacker, A_VALIDATE, &call)) return;
    (void)slow.ability->proc(attacker, A_EXECUTE, &call);
}

/* Chance spells stay after the weapon damage, including on a missile that applies a buff first. */
void S_OrbProc(edict_t *attacker, edict_t *target) {
    if (!attacker || !target || !S_SpellIsEnemy(attacker, target)) return;
    orb_slow_on_hit(attacker, target);
    orb_lightning_on_hit(attacker, target);
}

/* The same orb on the unit and a held item applies only once. */
bool S_OrbOnHit(edict_t *attacker, edict_t *target) {
    uint32_t seen[sizeof(orb_codes) / sizeof(orb_codes[0])] = {0};
    if (!attacker || !target || !S_SpellIsEnemy(attacker, target)) return true;
    FOR_LOOP(o, sizeof(orb_codes) / sizeof(orb_codes[0])) {
        /* Owned map aliases carry their own BuffID and duration. */
        abilityAliasRef_t const ref = S_ResolveAbilityAlias(attacker, orb_codes[o]);
        uint32_t const code = ref.alias ? ref.alias : orb_codes[o];
        if (!G_UnitAbilityLevel(attacker, code)) continue;
        seen[o] = code;
        if (!orb_apply(attacker, target, code)) return false;
    }
    if (!G_InventoryCanUseItems(attacker)) return true;
    FOR_LOOP(i, FIRST_BAG) {
        edict_t *item = G_InventoryItem(attacker, i);
        cstring_t abilities;
        if (!item) continue;
        abilities = G_ItemAbilityList(item);
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t code = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            FOR_LOOP(o, sizeof(orb_codes) / sizeof(orb_codes[0])) {
                if (code != orb_codes[o] || code == seen[o]) continue;
                seen[o] = code;
                if (!orb_apply(attacker, target, code)) return false;
            }
        }
    }
    return true;
}
