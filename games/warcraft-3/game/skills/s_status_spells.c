#include "s_skills.h"

static cstring_t status_buff_fallback(uint32_t code) {
    if (code == MAKEFOURCC('A', 'c', 'r', 'i') || code == MAKEFOURCC('A', 'C', 'c', 'r')) return "Bcri";
    if (code == MAKEFOURCC('A', 'N', 's', 'o')) return "BNso";
    return NULL;
}

static cstring_t status_buff(abilityitem_t const *spell, uint32_t level) {
    cstring_t buff = S_SpellBuffId(spell->code, level);
    return buff ? buff : status_buff_fallback(spell->code);
}

static bool status_can_allocate(edict_t *caster, edict_t *target, abilityitem_t const *spell) {
    uint32_t level;
    cstring_t buff;
    wc3_status_apply_check_t result;
    if (!caster || !target || !spell) return false;
    level = S_SpellLevel(caster, spell->code);
    buff = status_buff(spell, level);
    result = unit_status_checkapplication(target, &(status_application_t){ .buff = buff, .level = level });
    return result == WC3_STATUS_APPLY_FREE_SLOT || result == WC3_STATUS_APPLY_REUSE;
}

static void status_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    cstring_t buff = status_buff(spell, level);
    if (!st.entity || !buff) return;
    heroabilitystatus_t *status = S_SpellApplyTimedTargetStatus(st.entity, spell->code, level, buff,
                                  S_SpellResistantDuration(spell->code, level, st.entity));
    if (status && status->code == MAKEFOURCC('B','c','r','i')) {
        status->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL |
                              WC3_STATUS_BUFF_TARGET_ART;
        unit_status_enabletargetart(st.entity, status, "origin");
    }
    else if (status && status->code == MAKEFOURCC('B','N','s','o')) {
        status->buff_flags |= WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL;
        status->source = caster;
        status->source_spawn_time = caster ? caster->spawn_time : 0;
        status->data = (int32_t)G_Time(); /* the first tick as it takes hold (#1816, S_SoulBurnTick) */
    }
}

/* ---- Cripple (Acri) -------------------------------------------------------
 * Name=Cripple
 * Ubertip="Reduces movement speed by <Acri,DataA1,%>%, attack rate by <Acri,DataB1,%>%, and damage by <Acri,DataC1,%>% of a target enemy unit. |nLasts <Acri,Dur1> seconds."
 */
/* Fix (#1660): the targs mask decides the side; an enemy test refused 1.29.2's cast at a Neutral Passive unit, which
 * its `neutral` token takes (unit-buff-timers.j). */
static bool cripple_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    return spell && st.entity && S_SpellIsAliveTarget(st.entity) && S_SpellAllowsTarget(spell->code, caster, st.entity) &&
        status_can_allocate(caster, st.entity, spell);
}

BZ_VALIDATED_SPELL_PROC(AbilityCripple, cripple_validate, status_execute)

/* DataA = movement speed reduction fraction; DataB = attack rate reduction; DataC = damage reduction. */
float S_CrippleMoveReduction(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'c', 'r', 'i'));
    return level ? S_SpellData(MAKEFOURCC('A', 'c', 'r', 'i'), level, 1) : 0.0f;
}

float S_CrippleAttackReduction(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'c', 'r', 'i'));
    return level ? S_SpellData(MAKEFOURCC('A', 'c', 'r', 'i'), level, 2) : 0.0f;
}

float S_CrippleDamageReduction(edict_t const *unit) {
    uint32_t level = G_UnitStatusLevel(unit, MAKEFOURCC('B', 'c', 'r', 'i'));
    return level ? S_SpellData(MAKEFOURCC('A', 'c', 'r', 'i'), level, 3) : 0.0f;
}

/* ---- Soul Burn (ANso) -----------------------------------------------------
 * Name=Soul Burn
 * Ubertip="Wreaths an enemy unit in magical flames which cause <ANso,DataA1> damage per second, prevent the casting of spells, and reduce attack damage by <ANso,DataC1,%>%.|nLasts <ANso,Dur1> seconds."
 */
#define BZ_SILENCE_BUFF MAKEFOURCC('B', 'N', 's', 'i') // rawcode; Silence (ANsi) cast lock
#define BZ_SOUL_BURN_BUFF MAKEFOURCC('B', 'N', 's', 'o') // rawcode; Soul Burn cast lock + drain

/* BNsi (Silence) and BNso (Soul Burn) both reject spell casts with "Silenced." */
bool S_UnitIsSilenced(edict_t const *unit) {
    return unit_hasstatusstate(unit, WC3_STATUS_STATE_SILENCED);
}

static bool soul_burn_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    return st.entity && S_SpellIsAliveTarget(st.entity) && !S_SharesSpells(caster, st.entity) &&
        status_can_allocate(caster, st.entity, spell);
}

BZ_VALIDATED_SPELL_PROC(AbilitySoulBurn, soul_burn_validate, status_execute)

/* DataA = damage per second; DataC = attack damage reduction fraction. */
float S_SoulBurnDamageRate(edict_t const *unit) {
    heroabilitystatus_t const *slot = unit ? unit_findstatus((edict_t *)unit, BZ_SOUL_BURN_BUFF) : NULL;
    uint32_t const code = slot && slot->source_ability ? slot->source_ability : MAKEFOURCC('A', 'N', 's', 'o');
    return slot && slot->level ? S_SpellData(code, slot->level, 1) : 0.0f;
}

float S_SoulBurnDamageReduction(edict_t const *unit) {
    heroabilitystatus_t const *slot = unit ? unit_findstatus((edict_t *)unit, BZ_SOUL_BURN_BUFF) : NULL;
    uint32_t const code = slot && slot->source_ability ? slot->source_ability : MAKEFOURCC('A', 'N', 's', 'o');
    return slot && slot->level ? S_SpellData(code, slot->level, 3) : 0.0f;
}

/* Deal Soul Burn's periodic spell damage through S_SpellDamage so it is lethal, credits kills/XP,
 * and respects Invulnerability, Spell Immunity, Ethereal, Mana Shield, Spirit Link, and AMS. */
void S_SoulBurnTick(edict_t *unit) {
    heroabilitystatus_t *slot = unit ? unit_findstatus(unit, BZ_SOUL_BURN_BUFF) : NULL;
    uint32_t code, interval_ms;
    float rate, damage;
    if (!slot || !slot->level) return;
    code = slot->source_ability ? slot->source_ability : MAKEFOURCC('A', 'N', 's', 'o');
    rate = S_SpellData(code, slot->level, 1);
    if (rate <= 0.0f) return;
    { float const raw_period = S_SpellData(code, slot->level, 2);
      interval_ms = raw_period > 0.0f ? MAX(FRAMETIME, (uint32_t)lroundf(raw_period * 1000.0f)) : 1000u; }
    /* Fix (#1816): the first tick falls as the burn takes hold, and each keeps its fraction. 1.29.2's level 1 (7.81
     * a second, 16 s) dealt 16 x 7.81 = 125; the engine waited an interval and rounded each tick to 8, 15 x 8 = 120. */
    if (!slot->data) slot->data = (int32_t)G_Time();
    if ((int32_t)(G_Time() - (uint32_t)slot->data) < 0) return;
    slot->data = (int32_t)(G_Time() + interval_ms);
    damage = rate * ((float)interval_ms / 1000.0f);
    if (damage > 0.0f) S_SpellTickDamage(unit, S_SpellStatusSource(slot), damage, TICK_PLAIN);
}

/* ---- Taunt (Atau/ANta) ------------------------------------------------------
 * This is a one-shot order redirection, not a lasting forced-target status.
 * Retail caps the number affected at ten regardless of custom DataA values.
 */
#define TAUNT_MAX_TARGETS 10u
typedef struct {
    edict_t *unit;
    float distance;
} tauntTarget_t;

static bool taunt_target_is_repairing(edict_t const *target) {
    buildwork_t const *work = G_GetBuildwork((edict_t *)target);
    abilityitem_t item;
    abilityProc_t proc;

    if (!work || !work->ability) return false;
    item = S_AbilityItem(work->ability);
    proc = item.ability ? item.ability->proc : NULL;
    return proc == CAbilityRepair || proc == CAbilityRepairGeneric;
}

BZ_SIMPLE_SPELL_PROC(AbilityTaunt) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    uint32_t limit;
    tauntTarget_t *targets;
    uint32_t count = 0;

    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    if (!globals.num_edicts) return;
    limit = MIN(TAUNT_MAX_TARGETS, globals.num_edicts);
    targets = gi.MemAlloc((size_t)limit * sizeof(*targets));
    if (!targets) return;

    FILTER_EDICTS(target, target != caster && S_SpellAllowsAreaTarget(spell->code, caster, target) &&
                  S_AttackCanTarget(target, caster)) {
        float distance = Vector2_distance(&target->s.origin2, &caster->s.origin2);
        uint32_t insert = 0;
        channel_t const *channel = G_GetChannel(target);
        /* Issuing Attack cancels active channels and repair abilities. Taunt
         * must not interrupt those orders; defer to the unit's current action. */
        if ((channel && channel->code) || taunt_target_is_repairing(target)) continue;
        /* Fix (#2213): 1.29.2 reaches an enemy while its distance is at most Area plus both collisions, and leaves
         * out one its player cannot see (taunt-reach-2.j: a Giant, collision 48, Area 450, turned Footmen, 31, at 520
         * but not 530, Archers, 32, at 530 but not 540, and no Footman in its fog or invisible). Ours measured Area
         * from the centre and took unseen enemies. */
        if (distance > area + caster->collision + target->collision || !S_SpellCasterSees(caster, target)) continue;
        while (insert < count &&
               (targets[insert].distance < distance ||
                (targets[insert].distance == distance &&
                 targets[insert].unit->s.number < target->s.number))) insert++;
        if (insert >= limit) continue;
        if (count < limit) count++;
        for (uint32_t i = count - 1; i > insert; i--) targets[i] = targets[i - 1];
        targets[insert] = (tauntTarget_t){ .unit = target, .distance = distance };
    }
    /* Fix (#1754): each enemy gets an Attack order on the caster, as 1.29.2's did: the issued target order event fired
     * inside the cast and GetUnitCurrentOrder read 851983 after it (taunt-reach.j). order_attack only acquired the
     * caster, as a unit does by itself: no order, no event, and a script read 0. */
    FOR_LOOP(i, count) unit_issuetargetorder(targets[i].unit, "attack", caster);
    gi.MemFree(targets);
}

/* ---- Poison attacks (Aven/Apoi/Apo2) ---------------------------------------
 * Name=Envenomed Spears / Poison Sting / Orb of Venom (Poison Attack)
 * Ubertip="Deals <Aven,DataA1> poison damage per second. |nLasts <Aven,Dur1> seconds."
 * Passive on-hit poison like Slow Poison. ROC omits BuffID; TFT authors the
 * "Bpoi,Bpsd" pair (Aven/Apoi) or "BIpb,BIpd" (Apo2 item orb).
 * DataA is authored poison DPS. The first buff token owns a deterministic
 * one-second status pulse; the second token remains presentation/state only.
 */
#define ID_VENOM_SPEARS MAKEFOURCC('A', 'v', 'e', 'n')
#define ID_POISON_ATTACK MAKEFOURCC('A', 'p', 'o', 'i')
#define ID_POISON_ORB MAKEFOURCC('A', 'p', 'o', '2')
#define ID_SLOW_POISON MAKEFOURCC('A', 's', 'p', 'o')

#define POISON_TICK_MS 1000 // milliseconds; DataA is poison damage per second

static void poison_tick(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *source;
    float damage;

    if (!target || !slot || !slot->level || !slot->data || !slot->rank) return;
    source = slot->source;
    if (!source || !source->inuse || source->spawn_time != slot->source_spawn_time) return;
    damage = MAX(0.0f, S_SpellData(slot->data, slot->rank, 1));
    while (unit_status_take_due_tick(slot, POISON_TICK_MS, G_Time())) {
        /* Damage updates victim statuses too; advance before applying it so the
         * recursive update cannot repeat this pulse. */
        /* Deadline already advanced by the shared scheduler helper. */
        if (damage > 0.0f) S_SpellTickDamage(target, source, damage, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

BZ_ABILITY_PROC(CAbilityPoisonAttack) {
    if (msg == A_STATUS_TICK && call && call->status.slot) { poison_tick(ent, call->status.slot); return true; }
    if (msg == A_STATUS_DEATH && call && call->status.slot) { unit_expirestatus(ent, call->status.slot); return true; }
    return CAbilityPassive(ent, msg, call);
}

static uint32_t const poison_codes[] = { ID_VENOM_SPEARS, ID_POISON_ATTACK, ID_POISON_ORB };

static cstring_t poison_buffs(uint32_t code) {
    static struct { uint32_t code; cstring_t buffs; } const fallback[] = {
        { ID_VENOM_SPEARS, "Bpoi,Bpsd" },
        { ID_POISON_ATTACK, "Bpoi,Bpsd" },
        { ID_POISON_ORB, "BIpb,BIpd" },
        { ID_SLOW_POISON, "Bspo" },
    };
    cstring_t buffs = G_AbilityLevel(code, 1)->buffID;
    if (buffs && strlen(buffs) >= 4) return buffs;
    FOR_LOOP(i, sizeof(fallback) / sizeof(fallback[0]))
        if (fallback[i].code == G_AbilityCode(code)) return fallback[i].buffs;
    return NULL;
}

/* A missile's zero event precedes the buff and its weapon damage. The first pulse follows on the
 * next update (0.715 impact, 0.720 pulse in the firing range), then every second without restarting
 * the phase on refresh. Normal and instant hits also start promptly, without the zero event. */
static bool poison_apply(edict_t *attacker, edict_t *target, uint32_t code) {
    cstring_t buffs = poison_buffs(code);
    uint32_t const level = MAX(1, G_UnitAbilityLevel(attacker, code));
    bool const slow = G_AbilityCode(code) == ID_SLOW_POISON;
    weaponType_t const weapon = S_AttackWeapon(attacker, target)->weapon;
    bool const prompt = G_AbilityCode(code) != ID_POISON_ORB &&
                        (weapon == WPN_MISSILE || weapon == WPN_NORMAL || weapon == WPN_INSTANT);
    if (!buffs) return true;
    if (prompt && weapon == WPN_MISSILE && !S_DisableEvent(target, attacker)) return false;
    /* Stock Wind Rider poison reports only Bpoi, even with two attackers (#1756). */
    if (code == ID_VENOM_SPEARS && !strcmp(buffs, "Bpoi,Bpsd")) buffs = "Bpoi";
    for (uint32_t buff_index = 0;; buff_index++) {
        cstring_t buff = S_SpellBuffToken(buffs, buff_index);
        heroabilitystatus_t *slot;
        uint32_t next_tick = 0;

        if (!buff) break;
        if (buff_index == 0) {
            slot = unit_findstatus(target, FS_SLKKey(buff));
            if (slot && slot->data == code && slot->source == attacker &&
                slot->source_spawn_time == attacker->spawn_time) next_tick = slot->next_tick;
        }
        float const duration = S_SpellResistantDuration(code, level, target);
        slot = slow && !buff_index ? S_SpellApplyTimedStatusFromAbility(target, code, level, buff, duration)
                                   : S_SpellApplyTimedStatus(target, buff, level, duration);
        /* When a poison applies both tokens, only the first owns the pulse.
         * Same-source refresh keeps its existing pulse deadline; a new source
         * starts a fresh one-second phase. */
        /* Poison attack tokens are physical; never grant spell-transfer
         * eligibility. Custom BuffIDs are left unclassified. */
        if (slot && (slot->code == MAKEFOURCC('B','p','o','i') ||
                     slot->code == MAKEFOURCC('B','p','s','d') ||
                     slot->code == MAKEFOURCC('B','I','p','b') ||
                     slot->code == MAKEFOURCC('B','I','p','d')))
            slot->buff_flags = (slot->buff_flags & ~(WC3_STATUS_BUFF_MAGICAL | WC3_STATUS_BUFF_TRANSFERABLE)) |
                               WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_PHYSICAL;
        if (slot && buff_index == 0) {
            slot->data = code;
            slot->source_ability = code;
            slot->rank = level;
            slot->source = attacker;
            slot->source_spawn_time = attacker->spawn_time;
            slot->next_tick = next_tick ? next_tick : G_Time() + (prompt ? 1 : POISON_TICK_MS);
            if (slow) unit_status_enabletargetart(target, slot, "origin");
        }
    }
    return true;
}

bool S_SlowPoisonOnHit(edict_t *attacker, edict_t *target) {
    abilityAliasRef_t const ref = S_ResolveAbilityAlias(attacker, ID_SLOW_POISON);
    if (!ref.level || !target || !S_SpellAllowsTarget(ref.alias, attacker, target)) return true;
    return poison_apply(attacker, target, ref.alias);
}

/* Called from S_ResolveAttackHit after a hit lands on an enemy. Checks native
 * poison ownership and held poison-orb items; the same poison from both applies once. */
bool S_PoisonOnHit(edict_t *attacker, edict_t *target) {
    uint32_t seen[sizeof(poison_codes) / sizeof(poison_codes[0])] = {0};
    if (!attacker || !target || !S_SpellIsEnemy(attacker, target)) return true;
    /* Resolve the owned alias: a custom alias authors its own BuffID and
     * duration, which map triggers may test on the target. */
    FOR_LOOP(o, sizeof(poison_codes) / sizeof(poison_codes[0])) {
        abilityAliasRef_t const ref = S_ResolveAbilityAlias(attacker, poison_codes[o]);
        uint32_t const code = ref.alias ? ref.alias : poison_codes[o];
        if (!G_UnitAbilityLevel(attacker, code)) continue;
        seen[o] = code;
        if (!poison_apply(attacker, target, code)) return false;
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
            FOR_LOOP(o, sizeof(poison_codes) / sizeof(poison_codes[0])) {
                if (code != poison_codes[o] || code == seen[o]) continue;
                seen[o] = code;
                if (!poison_apply(attacker, target, code)) return false;
            }
        }
    }
    return true;
}
