#include "s_skills.h"

#define UNHOLY_FRENZY_TICK_MS 1000u // milliseconds; 1.29.2 deals DataB once a second, the first at the cast (#3115)
#define REJUV_TICK_MS 1000u // milliseconds; 1.29.2 heals Rejuvenation in steps a second apart, the first at 1 s (#1662)

/* ROC AbilityData omits BuffID; apply the TFT token like Aams→Bams / Acyc→Bcyc. */
static cstring_t melee_buff_fallback(uint32_t code) {
    static struct { uint32_t code; cstring_t buff; } const table[] = {
        { MAKEFOURCC('A', 'b', 'l', 'o'), "Bblo" },
        { MAKEFOURCC('A', 'C', 'b', 'l'), "Bblo" },
        { MAKEFOURCC('A', 'C', 'b', 'b'), "Bblo" },
        { MAKEFOURCC('A', 'f', 'a', 'e'), "Bfae" },
        { MAKEFOURCC('A', 's', 'h', 's'), "Bshs" },
        { MAKEFOURCC('A', 'b', 's', 'k'), "Bbsk" },
        { MAKEFOURCC('A', 'f', 'a', '2'), "Bfae" },
        { MAKEFOURCC('A', 'r', 'e', 'j'), "Brej" },
        { MAKEFOURCC('A', 'r', 'o', 'a'), "Broa" },
        { MAKEFOURCC('A', 'c', 'r', 's'), "Bcrs" },
        { MAKEFOURCC('A', 'C', 'c', 's'), "Bcrs" },
        { MAKEFOURCC('A', 'u', 'h', 'f'), "BUhf" },
        { MAKEFOURCC('A', 'C', 'u', 'f'), "BUhf" },
        { MAKEFOURCC('S', 'u', 'h', 'f'), "BUhf" },
        { MAKEFOURCC('A', 'f', 'z', 'y'), "Bfzy" },
        { MAKEFOURCC('A', 'C', 'r', 'o'), "Broa" },
        { MAKEFOURCC('A', 'C', 'r', '1'), "Broa" },
        { MAKEFOURCC('A', 'C', 'r', 'j'), "Brej" },
        { MAKEFOURCC('A', 'C', 'r', '2'), "Brej" },
        { MAKEFOURCC('A', 'C', 'f', 'f'), "Bfae" },
    };
    FOR_LOOP(i, sizeof(table) / sizeof(table[0]))
        if (table[i].code == code) return table[i].buff;
    return NULL;
}

static cstring_t melee_buff(abilityitem_t const *spell, uint32_t level) {
    cstring_t buff = S_SpellBuffId(spell->code, level);
    return buff ? buff : melee_buff_fallback(spell->code);
}

/* True when the unit is currently transformed into its Abrf Bear Form (UnitID1). */
static bool melee_unit_is_bear_form(edict_t const *unit) {
    abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)unit, MAKEFOURCC('A','b','r','f'));
    uint32_t bear;
    if (!ref.alias) return false;
    bear = S_SpellUnitId(ref.alias, ref.level);
    return unit->class_id == (bear ? bear : MAKEFOURCC('e','d','c','m'));
}

static void melee_status_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    cstring_t buff = melee_buff(spell, level);
    if (!st.entity || !buff) return;
    heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(st.entity, spell->code, level, buff,
                                  S_SpellHeroDuration(spell->code, level, st.entity));
    if (status && status->code == MAKEFOURCC('B','b','l','o')) {
        status->buff_flags = WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_MAGICAL |
                             WC3_STATUS_BUFF_TRANSFERABLE | WC3_STATUS_BUFF_TARGET_ART;
        G_SpawnStatusEffectTarget(status->code, st.entity, "origin");
    }
    else if (status && (status->code == MAKEFOURCC('B','f','a','e') ||
                        status->code == MAKEFOURCC('B','s','h','s'))) {
        status->buff_flags = WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL | WC3_STATUS_BUFF_TRANSFERABLE;
        /* The vision buff stores the casting player (+1, so zero is no reveal).
         * Its existing duration/removal lifecycle owns sight. */
        status->data = caster->s.player < MAX_PLAYERS ? caster->s.player + 1 : 0;
    }
    else if (status && (status->code == MAKEFOURCC('B','r','e','j') ||
                        status->code == MAKEFOURCC('B','r','o','a'))) {
        status->buff_flags |= WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_MAGICAL;
        /* Rejuvenation's first heal is a second after the effect; a recast restarts the count (#1662). */
        if (status->code == MAKEFOURCC('B','r','e','j')) status->next_tick = G_Time() + REJUV_TICK_MS;
    }
    else if (status && status->code == MAKEFOURCC('B','c','r','s')) {
        status->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
        unit_status_enabletargetart(st.entity, status, "overhead");
    }
    else if (status && (status->code == MAKEFOURCC('B','U','h','f') ||
                        status->code == MAKEFOURCC('B','u','h','f'))) {
        /* Positive in 1.29.2: an enemy's Abolish Magic takes it and an ally's leaves it (dispel-magic.md). It was
         * marked negative, the other way round. */
        status->buff_flags |= WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_MAGICAL;
        unit_status_enabletargetart(st.entity, status, "origin");
    }
}

static bool melee_status_capacity(edict_t *caster, edict_t *target, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    cstring_t const buff = melee_buff(spell, level);
    wc3_status_apply_check_t const check = buff ? unit_status_checkapplication(target,
        &(status_application_t){ .buff = buff, .level = level }) : WC3_STATUS_APPLY_INVALID;
    return check == WC3_STATUS_APPLY_REUSE || check == WC3_STATUS_APPLY_FREE_SLOT;
}

static bool bloodlust_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    return spell && st.entity && !S_UnitHasStatus(st.entity, MAKEFOURCC('B','b','l','o')) &&
        S_SpellIsAliveTarget(st.entity) && S_SpellIsFriend(caster, st.entity) &&
        melee_status_capacity(caster, st.entity, spell);
}

/* Bloodlust autocast is combat-driven: only consider friendly units that have
 * actually entered an attack order against a live enemy. */
static bool bloodlust_autocast_acquire(edict_t *caster, uint32_t code) {
    edict_t *best = NULL;
    float best_distance = FLT_MAX;
    uint32_t level;
    float range;
    abilityitem_t item = S_AbilityItem(code);

    if (!caster || !code || !item.ability) return false;
    level = S_SpellLevel(caster, code);
    range = S_SpellRange(code, level);
    if (range <= 0.0f) range = 600.0f;
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target)) {
        edict_t *enemy = target->combatentity;
        float distance;
        if (!target->currentmove || target->currentmove->proc != CAbilityAttack ||
            !enemy || !enemy->inuse || !S_SpellIsAliveTarget(enemy) ||
            !S_SpellIsEnemy(target, enemy) || !S_SharesSpells(caster, target) ||
            S_SpellTargetHasOwnBuff(target, code) || /* was Bblo only: a map's Bloodlust buff went on again */
            !S_SpellAllowsTarget(code, caster, target)) continue;
        distance = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        if (distance > range || distance >= best_distance) continue;
        spellTarget_t spell_target = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target);
        abilityCall_t call = MAKE(abilityCall_t, .item = &item, .target = &spell_target);
        if (!S_AbilityMessage(caster, A_VALIDATE, &call)) continue;
        best = target;
        best_distance = distance;
    }
    return best && S_CastUnitTargetSpell(caster, code, best);
}

/* Fix (#1660): the targs mask decides the side; an enemy test refused 1.29.2's cast at a Neutral Passive unit, which
 * its `neutral` token takes (unit-buff-timers.j). */
static bool faerie_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    return spell && st.entity && S_SpellIsAliveTarget(st.entity) && S_SpellAllowsTarget(spell->code, caster, st.entity) &&
        melee_status_capacity(caster, st.entity, spell);
}

/* DataA is the total healing over Dur seconds, given in steps of REJUV_TICK_MS (#1662). It used to be continuous
 * regeneration from the effect (S_RejuvHealRate in g_phys.c), a step ahead of 1.29.2 the whole time. */
static float rejuv_step(heroabilitystatus_t const *status) {
    uint32_t code = status->source_ability ? status->source_ability : MAKEFOURCC('A', 'r', 'e', 'j');
    uint32_t level = status->rank ? status->rank : status->level;
    float const duration = S_SpellDuration(code, level, false);
    return duration > 0.0f ? S_SpellData(code, level, 1) * (REJUV_TICK_MS / 1000.0f) / duration : 0.0f;
}

static bool rejuv_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level;
    cstring_t buff;
    wc3_status_apply_check_t check;
    if (melee_unit_is_bear_form(caster) || !spell || !st.entity ||
        !S_SpellIsAliveTarget(st.entity) || !S_SpellIsFriend(caster, st.entity))
        return false;
    level = S_SpellLevel(caster, spell->code);
    buff = melee_buff(spell, level);
    if (!buff) return false;
    check = unit_status_checkapplication(st.entity, &(status_application_t){ .buff = buff, .level = level });
    return check == WC3_STATUS_APPLY_REUSE || check == WC3_STATUS_APPLY_FREE_SLOT;
}

/* Name=Bloodlust
 * Ubertip="Increases a friendly unit's attack rate by <Ablo,DataA1,%>% and movement speed by <Ablo,DataB1,%>%. |nLasts <Ablo,Dur1> seconds."
 * Untip="|cffc3dbffRight-click to activate auto-casting.|r"
 * Unubertip="|cffc3dbffRight-click to deactivate auto-casting.|r"
 */
BZ_ABILITY_PROC(CAbilityBloodlust) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_VALIDATE: return bloodlust_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: melee_status_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return bloodlust_autocast_acquire(ent, code);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Name=Faerie Fire
 * Ubertip="Reduces a target enemy unit's armor by <Afae,DataA1> and gives vision of that unit. |nLasts <Afae,Dur1> seconds."
 * Untip="|cffc3dbffRight-click to activate auto-casting.|r"
 * Unubertip="|cffc3dbffRight-click to deactivate auto-casting.|r"
 */
BZ_ABILITY_PROC(CAbilityFaerieFire) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_VALIDATE: return faerie_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: melee_status_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE:
        /* Fae2 (Always Autocast) lets the crow pick an idle enemy. Waiting for an attack missed it (#2244). */
        if (S_SpellData(code, S_SpellLevel(ent, code), 2) != 0)
            return S_AutocastAcquireUnit(ent, code, false, false, G_AcquisitionRange(ent));
        return S_AutocastAcquireSensed(ent, code, S_AutocastFoeSense);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Wand of Shadowsight lends an enemy unit's sight to the item's owner for
 * the authored buff duration, without applying Faerie Fire's armor penalty. */
BZ_ABILITY_PROC(CAbilityShadowSight) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    abilityitem_t const *spell = call ? call->item : NULL;
    uint32_t level = spell ? S_SpellLevel(ent, spell->code) : 1;
    cstring_t buff = spell ? melee_buff(spell, level) : NULL;
    switch (msg) {
    case A_VALIDATE:
        return spell && target.entity && S_SpellIsAliveTarget(target.entity) &&
            S_SpellIsEnemy(ent, target.entity) && melee_status_capacity(ent, target.entity, spell);
    case A_EXECUTE: {
        heroabilitystatus_t *status;
        float duration;
        if (!spell || !target.entity || !buff) return false;
        duration = S_SpellHeroDuration(spell->code, level, target.entity);
        status = S_SpellApplyTimedTargetStatus(target.entity, spell->code, level, buff, duration);
        if (status) {
            status->buff_flags = WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL |
                                 WC3_STATUS_BUFF_TRANSFERABLE;
            status->data = ent && ent->s.player < MAX_PLAYERS ? ent->s.player + 1 : 0;
        }
        return status != NULL;
    }
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Name=Rejuvenation
 * Ubertip="Heals a target friendly unit for <Arej,DataA1> hit points over <Arej,Dur1> seconds."
 */
BZ_ABILITY_PROC(CAbilityRejuvination) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    heroabilitystatus_t *slot = (msg == A_STATUS_TICK || msg == A_STATUS_REMOVE) && call ? call->status.slot : NULL;
    switch (msg) {
    case A_VALIDATE: return rejuv_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: melee_status_execute(ent, target, call ? call->item : NULL); return true;
    case A_STATUS_TICK:
        while (unit_status_take_due_tick(slot, REJUV_TICK_MS, G_Time())) G_AddHealth(ent, rejuv_step(slot));
        return true;
    case A_STATUS_REMOVE:
        /* The sweep expires the buff before the step due at that same moment: the last step is given here. */
        if (call->status.reason == STATUS_REMOVE_EXPIRE && slot->next_tick && slot->next_tick <= slot->timestamp &&
            !M_IsDead(ent))
            G_AddHealth(ent, rejuv_step(slot));
        return CAbilitySimpleSpell(ent, msg, call);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* Name=Roar
 * Ubertip="Gives friendly nearby units a <Aroa,DataA1,%>% bonus to damage. |nLasts <Aroa,Dur1> seconds."
 */
BZ_SIMPLE_SPELL_PROC(AbilityRoar) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    cstring_t buff = melee_buff(spell, level);
    float duration = S_SpellDuration(spell->code, level, false);
    /* Fix (#2824): previously gated research only on literal edcm, bypassing Reeb on custom
     * w3u Bear Forms; Ara2 authors Requires=Reeb while Aroa has none. */
    if (!G_UnitAbilityResearchAvailable(caster, spell->code) || !buff) return;
    FILTER_EDICTS(target, S_SpellIsAliveTarget(target) && S_SpellAllowsSide(spell->code, caster, target) &&
                  Vector2_distance(&target->s.origin2, &caster->s.origin2) <= area) {
        heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(target, spell->code, level, buff, duration);
        if (status && status->code == MAKEFOURCC('B','r','o','a'))
            status->buff_flags |= WC3_STATUS_BUFF_POSITIVE | WC3_STATUS_BUFF_MAGICAL;
    }
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
}

/* DataA owns the attack-rate bonus as a fraction (0.4 = +40%); DataB owns move speed. */
float S_BloodlustAttackBonus(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'b', 'l', 'o'));
    return level ? S_SpellData(MAKEFOURCC('A', 'b', 'l', 'o'), level, 1) : 0.0f;
}

float S_BloodlustMoveBonus(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'b', 'l', 'o'));
    return level ? S_SpellData(MAKEFOURCC('A', 'b', 'l', 'o'), level, 2) : 0.0f;
}

/* DataA owns the armor reduction as a flat amount. */
float S_FaerieArmorDelta(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'f', 'a', 'e'));
    return level ? -S_SpellData(MAKEFOURCC('A', 'f', 'a', 'e'), level, 1) : 0.0f;
}

/* DataA owns the damage bonus as a fraction (0.25 = +25%). */
float S_RoarDamageBonus(edict_t const *unit) {
    heroabilitystatus_t const *slot = unit ? unit_findstatus((edict_t *)unit, MAKEFOURCC('B','r','o','a')) : NULL;
    if (!slot || !slot->level) return 0.0f;
    uint32_t const code = slot->source_ability ? slot->source_ability : MAKEFOURCC('A','r','o','a');
    return S_SpellData(code, slot->level, 1);
}

/* Name=Frenzy
 * Ubertip="Increases the unit's attack rate by <Afzy,DataA1,%>% and movement speed by <Afzy,DataB1,%>% for <Afzy,Dur1> seconds."
 * Untip="|cffc3dbffRight-click to activate auto-casting.|r"
 * Unubertip="|cffc3dbffRight-click to deactivate auto-casting.|r"
 */
BZ_ABILITY_PROC(CAbilityFrenzy) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : 0;
    /* By AbilityData code: a map's copy of Berserk was taken for Bloodlust, which wants a unit target, and refused. */
    if (G_AbilityCode(code) == MAKEFOURCC('A','b','s','k')) {
        switch (msg) {
        case A_VALIDATE:
            return target.type == SPELL_TARGET_NONE && S_SpellIsAliveTarget(ent);
        case A_EXECUTE: {
            uint32_t const level = S_SpellLevel(ent, code);
            heroabilitystatus_t *status;
            cstring_t const buff = melee_buff(call ? call->item : NULL, level);
            if (!buff) return false;
            status = S_SpellApplyTimedStatusFromAbility(ent, code, level, buff,
                S_SpellHeroDuration(code, level, ent));
            /* No side: 1.29.2's Abolish Magic leaves Berserk on an enemy and on an ally (dispel-magic.md); it was
             * marked positive, so an enemy's Abolish took it. */
            if (status) status->buff_flags |= WC3_STATUS_BUFF_MAGICAL;
            return status != NULL;
        }
        default: return CAbilitySimpleSpell(ent, msg, call);
        }
    }
    /* Fix (#3065): Frenzy asked for a unit, though its list is `self`. 1.29.2 refuses "frenzy" at any unit, the caster
     * too, and casts it without one (spell-order-targets.j). */
    target = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = ent);
    switch (msg) {
    case A_VALIDATE: return bloodlust_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: melee_status_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return !S_SpellTargetHasOwnBuff(ent, code) && S_CastNoTargetSpell(ent, code);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* DataA owns the attack-rate bonus as a fraction; DataB the movement-speed bonus as a fraction. */
float S_FrenzyAttackBonus(edict_t const *unit) {
    (void)unit;
    return 0.0f; /* Consumed through WC3_STATUS_MOD_ATTACK_SPEED_PERCENT. */
}

float S_FrenzyArmorDelta(edict_t const *unit) {
    (void)unit;
    return 0.0f; /* Afzy authors no armor change: its DataB is movement speed. */
}

/* Name=Unholy Frenzy
 * Ubertip="Increases the attack rate of a target unit by <Auhf,DataA1,%>%, but drains <Auhf,DataB1> hit points per second. |nLasts <Auhf,Dur1> seconds."
 * targs are air,ground,organic with no allegiance token; enemy casts are legal.
 */
static bool unholy_frenzy_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    return spell && st.entity && S_SpellIsAliveTarget(st.entity) &&
        S_SpellAllowsTarget(spell->code, caster, st.entity);
}

/* Fix (#3115): DataB is a hit of spell damage by the caster as the buff takes hold and every second after, 45 of 4.0 in
 * 45 s, that raises the damage event and gives the caster the kill; a Hero takes 0.7 of it (1.29.2, frenzy-ticks.j). Ours
 * took the life away a little each frame, from a Hero in full, without an event or a killer. It goes on without its
 * caster. A buff without a beat, fresh or from an older save, starts one now. */
static void unholy_frenzy_tick(edict_t *unit, heroabilitystatus_t *slot) {
    float const damage = S_SpellData(slot->source_ability, slot->level, 2);
    if (!slot->next_tick) slot->next_tick = G_Time();
    while (unit_status_take_due_tick(slot, UNHOLY_FRENZY_TICK_MS, G_Time())) {
        if (damage > 0.0f) S_SpellTickDamage(unit, S_SpellStatusSource(slot), damage, TICK_PLAIN);
        if (M_IsDead(unit) || !slot->level) break;
    }
}

/* Another caster's Unholy Frenzy takes the old one over, time and source, at the old beat (frenzy-ticks.j). */
static void unholy_frenzy_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    cstring_t const buff = melee_buff(spell, S_SpellLevel(caster, spell->code));
    heroabilitystatus_t *status = buff && st.entity ? unit_findstatus(st.entity, FS_SLKKey(buff)) : NULL;
    uint32_t const beat = status ? status->next_tick : 0;
    melee_status_execute(caster, st, spell);
    if (!buff || !st.entity || !(status = unit_findstatus(st.entity, FS_SLKKey(buff)))) return;
    S_DisableSource(status, caster, spell->code);
    status->next_tick = beat;
}

BZ_ABILITY_PROC(CAbilityUnholyFrenzy) {
    spellTarget_t const target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    switch (msg) {
    case A_VALIDATE: return unholy_frenzy_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: unholy_frenzy_execute(ent, target, call ? call->item : NULL); return true;
    case A_STATUS_TICK: if (call && call->status.slot) unholy_frenzy_tick(ent, call->status.slot); return true;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* DataA owns the attack-rate bonus as a fraction. */
float S_UnholyFrenzyAttackBonus(edict_t const *unit) {
    (void)unit;
    return 0.0f; /* Consumed through WC3_STATUS_MOD_ATTACK_SPEED_PERCENT. */
}

/* #2291: the creation scan precedes first contact. A camp earlier in edict order could
 * draw Curse in the same pass that alerted it. G_CreepGuardAutoCombat starts the guard
 * clock on entry. A real hit refreshes it too, but also stamps hurt_time. */
static bool curse_foe(edict_t *caster, uint32_t code, edict_t *target) {
    if (!S_AutocastFoeSense(caster, code, target)) return false;
    unitOrders_t const *guard = target->orders;
    return !guard || guard->creep_guard_phase != CREEP_GUARD_COMBAT ||
        guard->creep_guard_last_hit_ms != level.time || target->hurt_time == level.time ||
        caster->unit_state->autocast_scan != caster->spawn_time + AUTOCAST_SCAN_PERIOD;
}

/* Name=Curse
 * Ubertip="Curses a target enemy unit, giving it a <Acrs,DataA1,%>% chance to miss when attacking. |nLasts <Acrs,Dur1> seconds."
 * Untip="|cffc3dbffRight-click to activate auto-casting.|r"
 * Unubertip="|cffc3dbffRight-click to deactivate auto-casting.|r"
 */
BZ_ABILITY_PROC(CAbilityCurse) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_VALIDATE: return faerie_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: melee_status_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return S_AutocastAcquireSensed(ent, code, curse_foe);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* DataA owns the miss chance as a fraction (0.33 = 33% miss chance). */
float S_CurseMissChance(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'c', 'r', 's'));
    return level ? S_SpellData(MAKEFOURCC('A', 'c', 'r', 's'), level, 1) : 0.0f;
}
