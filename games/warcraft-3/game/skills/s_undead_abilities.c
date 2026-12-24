#include "s_skills.h"
#include "units/corpse_decay.h"

#define BZ_UPGRADE_RAISE_DEAD_LIFE MAKEFOURCC('r','r','a','i')
#define RAISE_DEAD_SUMMON_LIMIT 25u

#define UNDEAD_AUTOCAST_RADIUS 900.0f // world units; fallback acquisition radius when the spell range is zero
#define BZ_AMS_SHIELD MAKEFOURCC('B', 'a', 'm', '2') // rawcode; Bam2 DataC spell-damage absorption

static bool raise_dead_missing_rawcode(uint32_t code) {
    return !code || code == '-' || code == '_' ||
           code == MAKEFOURCC('-', '-', '-', '-') || code == MAKEFOURCC('_', '_', '_', '_');
}

static bool raise_dead_missing_buff(cstring_t buff) {
    return !buff || !strcmp(buff, "-") || !strcmp(buff, "_") ||
           !strcmp(buff, "----") || !strcmp(buff, "____");
}

/* The unit target and buff identity are known during cast validation. Reject
 * a full status array before resource commitment, including item/creep aliases.
 * Keep ROC's missing BuffID fallback identical to the execute path. */
static cstring_t anti_magic_shell_buff(abilityitem_t const *spell, uint32_t level) {
    float absorb = S_SpellData(spell->code, level, 3);
    cstring_t list = G_AbilityLevel(spell->code, level)->buffID;
    cstring_t buff = S_SpellBuffToken(list, absorb > 0.0f ? 1 : 0);
    return buff ? buff : (absorb > 0.0f ? "Bam2" : "Bams");
}

static bool anti_magic_shell_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level;
    cstring_t buff;
    wc3_status_apply_check_t check;
    /* Authored targs owns allegiance; the former friend check rejected valid Aams targets. */
    if (!caster || !spell || st.type != SPELL_TARGET_UNIT || !st.entity ||
        !S_SpellIsAliveTarget(st.entity) ||
        !S_SpellAllowsTarget(spell->code, caster, st.entity)) return false;
    level = S_SpellLevel(caster, spell->code);
    buff = anti_magic_shell_buff(spell, level);
    check = unit_status_checkapplication(st.entity, &(status_application_t){ .buff = buff, .level = level });
    return check == WC3_STATUS_APPLY_FREE_SLOT || check == WC3_STATUS_APPLY_REUSE;
}

/* DataC > 0 is the TFT melee shield (Aam2); empty DataC is ROC-style targeting immunity (Aams/ACam). */
static void anti_magic_shell_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float absorb = S_SpellData(spell->code, level, 3);
    cstring_t buff = anti_magic_shell_buff(spell, level);
    heroabilitystatus_t *slot;
    if (!st.entity) return;
    /* Anti-Magic Shell removes existing dispellable spell effects before
     * installing its barrier. Aura presentation is virtual source state, not
     * a timed magic status, so it remains active on the recipient. */
    FOR_LOOP(i, st.entity->unit_state ? MAX_UNIT_STATUSES : 0)
        if (unit_status_can_magic_dispel(st.entity->unit_state->statuses + i))
            unit_removestatus_deferred(st.entity, st.entity->unit_state->statuses + i, STATUS_REMOVE_DISPEL);
    unit_refreshstatusflags(st.entity);
    G_InvalidateUnitInfoPanel(st.entity);
    slot = S_SpellApplyTimedTargetStatus(st.entity, spell->code, level, buff,
                                         S_SpellResistantDuration(spell->code, level, st.entity));
    if (slot) {
        if (absorb > 0.0f) slot->pool = absorb;
        /* The model and overhead attachment are authored on Bams/Bam2,
         * not on the ability's TargetArt. Let the status own its lifetime. */
        unit_status_enabletargetart(st.entity, slot, "overhead");
    }
}

/* Name=Anti-magic Shell
 * Ubertip="Creates a barrier that stops spells from affecting a target unit. |nLasts <Aams,Dur1> seconds."
 * Aam2 Ubertip="Creates a barrier that stops <Aam2,DataC1> points of spell damage from affecting a target unit."
 */
BZ_VALIDATED_SPELL_PROC(AbilityAntiMagicShell, anti_magic_shell_validate, anti_magic_shell_execute)

/* Item Instant AMS (Aami/AIxs): same Bams/Bam2 DataC path; distinct TFT class, not an Aams alias. The drinker is the
 * target: 1.29.2 drinks an Anti-magic Potion at the click and refuses it on a unit (item-aims.j, #2995). It asked for
 * a unit here. Fix (#3293): a carried potion is used as the other potions are (AB_ITEM, G_UseItemNow), under its slot's
 * order, which its spell events read; ours cast it with no order. */
BZ_ABILITY_PROC(CAbilityAntiMagicShellInstant) {
    spellTarget_t const drinker = MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = ent);
    if (msg == A_VALIDATE) return anti_magic_shell_validate(ent, drinker, call ? call->item : NULL);
    if (msg != A_EXECUTE && msg != A_ITEM_USE) return CAbilitySimpleSpell(ent, msg, call);
    anti_magic_shell_execute(ent, drinker, call ? call->item : NULL);
    return true;
}

/* Bam2 is not magic-immune: spells may target the unit, but S_SpellDamage consumes the authored pool first. */
float S_AntiMagicShellAbsorb(edict_t *target, float damage) {
    heroabilitystatus_t *slot = NULL;
    if (!target || damage <= 0.0f) return damage;
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0)
        if (target->unit_state->statuses[i].level && target->unit_state->statuses[i].code == BZ_AMS_SHIELD &&
            (!target->unit_state->statuses[i].timestamp || target->unit_state->statuses[i].timestamp > G_Time())) {
            slot = target->unit_state->statuses + i; break;
        }
    if (!slot) return damage;
    /* Fix (#1829): the pool is a real number, and the hit that empties it ends the shell. 1.29.2 (ams-fraction.j)
     * leaked 18.5 of the seventh 45.5 off a 300 pool and 33.0 of the tenth 33.3, and the buff was gone after the
     * third 100. Ours kept a whole number, took ceil(hit) off it and kept an empty shell until the next hit. */
    if (slot->pool > damage) { slot->pool -= damage; return 0.0f; }
    damage -= slot->pool;
    /* The shell is exhausted: retire its status through the normal lifecycle
     * so buff UI and any owned presentation are cleaned up immediately. */
    unit_removestatus(target, slot, STATUS_REMOVE_SCRIPT);
    return damage;
}

/* What a Replenish restores: Essence of Blight life, Spirit Touch mana, Replenish itself both. */
enum { REPLENISH_LIFE = 1 << 0, REPLENISH_MANA = 1 << 1 };

/* All area support casts use the same authored targs policy as combat AoE.
 * FILTER_EDICTS walks stable entity indexes, so a six-recipient limit is
 * deterministic across peers and independent of pointer/hash iteration. */
static bool undead_replenish_eligible(edict_t *caster, edict_t *target, uint32_t code, uint32_t parts) {
    if (!caster || !target || !S_SpellIsAliveTarget(target) ||
        !S_SpellIsFriend(caster, target) ||
        !S_SpellAllowsAreaTarget(code, caster, target)) return false;
    /* The recipient buff gates overlapping pulses from different Statues.
     * This uses normal timed status persistence, including save/load, rather
     * than a per-frame static cache that would desynchronize after loading. */
    {
        cstring_t buff = S_SpellBuffId(code, S_SpellLevel(caster, code));
        if (buff && strlen(buff) >= 4 && unit_findstatus(target, FS_SLKKey(buff))) return false;
    }
    return ((parts & REPLENISH_LIFE) && target->health.value < target->health.max_value) ||
        ((parts & REPLENISH_MANA) && target->mana.max_value > 0.0f && target->mana.value < target->mana.max_value);
}

static float undead_replenish_radius(edict_t *caster, uint32_t code) {
    float area = S_SpellNumber(code, ABILITY_NUMBER_AREA, S_SpellLevel(caster, code));
    return area > 0.0f ? area : UNDEAD_AUTOCAST_RADIUS;
}

/* Area autocast should not spend mana on healthy, ineligible or immune allies. */
static bool undead_area_autocast_acquire(edict_t *caster, uint32_t code, uint32_t parts) {
    float area;
    if (!caster) return false;
    area = undead_replenish_radius(caster, code);
    FILTER_EDICTS(target, undead_replenish_eligible(caster, target, code, parts) &&
                  Vector2_distance(&target->s.origin2, &caster->s.origin2) <= area)
        return S_CastNoTargetSpell(caster, code);
    return false;
}

/* ---- Area restoration (Arpb, and the Obsidian Statue's Arpl / Arpm) --------
 * Spell data supplies the amount and targs mask, with a six-unit recipient
 * limit. The basic ability cost is committed by s_spell.c before A_EXECUTE.
 * Additional per-recipient charges and overlap protection are implemented
 * below rather than inventing a second cast/commit pipeline. */
#define OBSIDIAN_REPLENISH_MAX_TARGETS 6u

static void undead_replenish_execute(edict_t *caster, abilityitem_t const *spell, uint32_t parts) {
    uint32_t level, recipients = 0;
    float area, life, mana, cost;
    cstring_t buff;
    if (!caster || !spell) return;
    level = S_SpellLevel(caster, spell->code);
    area = undead_replenish_radius(caster, spell->code);
    life = parts & REPLENISH_LIFE ? S_SpellData(spell->code, level, 1) : 0.0f;
    mana = parts & REPLENISH_MANA ? S_SpellData(spell->code, level, 2) : 0.0f;
    cost = MAX(0.0f, S_SpellUnitCost(caster, spell->code, level));
    buff = S_SpellBuffId(spell->code, level);
    if (life <= 0.0f && mana <= 0.0f) return;
    /* Caster and overhead art are different authored fields. Spawn them once
     * per cast, not once per recipient. The transient effect owner handles
     * model Birth/Death presentation and cleanup. */
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, "origin", true);
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_SPECIAL, 0, caster, "overhead", true);
    G_PlayAbilityEffectSound(spell->code, &caster->s.origin2);
    FILTER_EDICTS(target, undead_replenish_eligible(caster, target, spell->code, parts) &&
                  Vector2_distance(&target->s.origin2, &caster->s.origin2) <= area) {
        float duration;
        if (recipients >= OBSIDIAN_REPLENISH_MAX_TARGETS) break;
        /* The first recipient's base cost has already been charged by the
         * shared spell commit. Charge recipients 2–5 here; the sixth is free. */
        if (recipients > 0 && recipients < 5 && caster->mana.value < cost) break;
        duration = S_SpellDuration(spell->code, level, false);
        if (buff && strlen(buff) >= 4 &&
            !S_SpellApplyTimedTargetStatus(target, spell->code, level, buff,
                                          duration > 0.0f ? duration : 1.0f)) continue;
        if (recipients > 0 && recipients < 5) caster->mana.value -= cost;
        S_SpellHealFrom(caster, target, life);
        if (mana > 0.0f) target->mana.value = MIN(target->mana.max_value, target->mana.value + mana);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, target, NULL, true);
        recipients++;
    }
}

/* Name=Replenish
 * Untip="Right-click to activate auto-casting."
 * DataA = life restored, DataB = mana restored, Area. Fix (#3065): it asked for a unit. 1.29.2 refuses "replenish" at
 * any unit and casts it without one, CHANNEL inside the order (spell-order-targets.j). */
BZ_ABILITY_PROC(CAbilityReplenish) {
    uint32_t const code = call && call->item ? call->item->code : 0, both = REPLENISH_LIFE | REPLENISH_MANA;
    switch (msg) {
    case A_EXECUTE: undead_replenish_execute(ent, call ? call->item : NULL, both); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return undead_area_autocast_acquire(ent, code, both);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

BZ_ABILITY_PROC(CAbilityReplenishLife) {
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_EXECUTE: undead_replenish_execute(ent, call ? call->item : NULL, REPLENISH_LIFE); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return undead_area_autocast_acquire(ent, code, REPLENISH_LIFE);
    case A_ORDER:
        if (!code || !call || !call->order) return false;
        if (!strcmp(call->order, "replenishlifeon")) return S_AutocastOrder(ent, code, true);
        if (!strcmp(call->order, "replenishlifeoff")) return S_AutocastOrder(ent, code, false);
        return false;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

BZ_ABILITY_PROC(CAbilityReplenishMana) {
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_EXECUTE: undead_replenish_execute(ent, call ? call->item : NULL, REPLENISH_MANA); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return undead_area_autocast_acquire(ent, code, REPLENISH_MANA);
    case A_ORDER:
        if (!code || !call || !call->order) return false;
        if (!strcmp(call->order, "replenishmanaon")) return S_AutocastOrder(ent, code, true);
        if (!strcmp(call->order, "replenishmanaoff")) return S_AutocastOrder(ent, code, false);
        return false;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* ---- Cannibalize (Acan)-----------------------------------------------------
 * Name=Cannibalize
 * Ubertip="Consumes a nearby corpse to restore hit points over time."
 * DataA = HP restored per second, DataB = corpse acquisition radius, Dur = channel duration.
 */
static void show_no_usable_corpse(edict_t *caster) {
    if (!caster) return;
    G_ShowCommandErrorKey(G_GetPlayerEntityByNumber(caster->s.player),
                          "Cantfindcorpse", "There are no usable corpses nearby.");
}

edict_t *S_CannibalizeCorpse(edict_t *caster, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float range = S_SpellData(spell->code, level, 2), best = FLT_MAX;
    edict_t *corpse = NULL;

    FILTER_EDICTS(unit, !G_UnitIsHero(unit) && !G_UnitStatusLevel(unit, spell->code)) {
        vec2_t position;
        float distance;
        if (!S_SpellCorpseTargetPosition(spell->code, caster, unit, &position)) continue;
        distance = Vector2_distance(&position, &caster->s.origin2);
        if (distance <= range && distance < best) { corpse = unit; best = distance; }
    }
    return corpse;
}

static edict_t *cannibalize_approach_target(edict_t *corpse) {
    edict_t *holder;

    if (!corpse) return NULL;
    if (!S_CorpseCargoIsStored(corpse)) return corpse;
    holder = S_CargoTransportForUnit(corpse);
    return holder && holder->inuse ? holder : NULL;
}

/* Cannibalize approaches the holder as an interaction, not as a free-space
 * destination.  The wagon remains a live collision entity, but it is the
 * interaction target; treating it as a blocker leaves the Ghoul rotating at
 * the wagon's edge instead of reaching the channel boundary. */
static void cannibalize_approach_walk(edict_t *caster) {
    if (!caster || !caster->goalentity) return;
    unit_changeangle_interaction_ignore_units(caster);
    unit_moveindirection_ignore_units(caster);
}

static umove_t cannibalize_approach_move = { "walk", cannibalize_approach_walk, NULL, CAbilityMove, .travel = true };

static bool cannibalize_corpse_allowed(edict_t *caster, uint32_t code, edict_t *corpse) {
    return S_SpellCorpseTargetPosition(code, caster, corpse, NULL);
}

static bool cannibalize_can_approach(edict_t *caster) {
    return caster && !S_GoldMineWorkerIsInside(caster) && !(caster->aiflags & AI_IMMOBILE) &&
        !S_UnitIsCycloned(caster) && !G_UnitStatusLevel(caster, MAKEFOURCC('B', 'E', 'e', 'r')) &&
        !S_UnitIsEnsnared(caster) && !S_PurgeIsImmobilized(caster);
}

static bool cannibalize_in_range(edict_t *caster, edict_t *corpse) {
    vec2_t position;
    edict_t *target;

    if (!caster || !corpse || !S_CorpseCargoPosition(corpse, &position) ||
        !(target = cannibalize_approach_target(corpse))) return false;
    return Vector2_distance(&caster->s.origin2, &position) <= caster->collision + target->collision;
}

static void cannibalize_approach_cancel(edict_t *thinker) {
    edict_t *caster = thinker ? thinker->owner : NULL;

    if (caster && caster->inuse && caster->currentmove == &cannibalize_approach_move)
        unit_stand(caster);
    if (thinker) G_FreeEdict(thinker);
}

void cannibalize_approach_think(edict_t *thinker) {
    edict_t *caster = thinker ? thinker->owner : NULL;
    edict_t *corpse = S_SpellChannelTarget(thinker);
    edict_t *approach = cannibalize_approach_target(corpse);

    if (!thinker || !caster || !caster->inuse || M_IsDead(caster) || !corpse || !approach ||
        !cannibalize_corpse_allowed(caster, thinker->class_id, corpse)) {
        cannibalize_approach_cancel(thinker);
        return;
    }
    if (caster->goalentity != approach || caster->currentmove != &cannibalize_approach_move) {
        G_FreeEdict(thinker);
        return;
    }
    if (!cannibalize_in_range(caster, corpse)) return;
    uint32_t const code = thinker->class_id;
    unit_stand(caster);
    G_FreeEdict(thinker);
    S_CastNoTargetSpell(caster, code);
}

static bool cannibalize_command(edict_t *caster, edict_t *clent, abilityitem_t const *spell) {
    edict_t *corpse, *thinker;

    if (!caster || !spell) return false;
    if (caster->health.value >= caster->health.max_value) {
        G_ShowCommandErrorKey(clent, "UnitHPmaxed", "Already at full health.");
        return false;
    }
    corpse = S_CannibalizeCorpse(caster, spell);
    if (!corpse) {
        show_no_usable_corpse(caster);
        return false;
    }
    /* Fix (#3292): one that stands at the corpse begins after its order too, as in 1.29.2; it cast inside the call.
     * Only one that cannot walk, whose approach would be refused, still does. */
    if (cannibalize_in_range(caster, corpse) && !cannibalize_can_approach(caster))
        return S_CastNoTargetSpell(caster, spell->code);
    {
        edict_t *approach = cannibalize_approach_target(corpse);
        if (!approach || !cannibalize_can_approach(caster)) return false;
        order_move(caster, approach);
        unit_setmove(caster, &cannibalize_approach_move);
        if (caster->goalentity != approach || caster->currentmove != &cannibalize_approach_move) return false;
    }
    thinker = G_Spawn();
    if (!thinker) return false;
    thinker->owner = caster;
    thinker->goalentity = corpse;
    thinker->class_id = spell->code;
    G_AddChannel(thinker);
    G_GetChannel(thinker)->target_spawn_time = corpse->spawn_time;
    thinker->think = cannibalize_approach_think;
    return true;
}

static bool cannibalize_reserved_corpse_valid(edict_t const *thinker, edict_t const *corpse) {
    return thinker && corpse && S_SpellChannelTarget(thinker) == corpse &&
        (corpse->svflags & SVF_DEADMONSTER) && M_IsDead(corpse);
}

static void cannibalize_finish(edict_t *thinker) {
    edict_t *corpse = thinker ? thinker->goalentity : NULL;
    uint32_t code = thinker ? thinker->class_id : 0;

    if (cannibalize_reserved_corpse_valid(thinker, corpse)) {
        S_SpellReleaseCorpse(corpse, code);
        G_FreeEdict(corpse);
    }
    if (thinker) S_SpellEndChannel(thinker);
}

/* Warsmash models DataA as an HP-regeneration stat buff.  Open Work Work applies the
 * same continuous HP/sec amount on the simulation cadence while the channel is
 * active, which preserves fractional healing and ends immediately at full HP. */
void cannibalize_think(edict_t *thinker) {
    edict_t *caster = thinker ? thinker->owner : NULL;
    edict_t *corpse = thinker ? thinker->goalentity : NULL;
    uint32_t const now = G_Time();

    if (!thinker) return;
    if (!S_SpellChannelActive(thinker)) {
        cannibalize_finish(thinker); return;
    }
    if (!cannibalize_reserved_corpse_valid(thinker, corpse)) {
        S_SpellEndChannel(thinker); return;
    }
    if (!caster || caster->health.value >= caster->health.max_value || now >= thinker->freetime) {
        cannibalize_finish(thinker);
        return;
    }
    S_SpellHeal(caster, thinker->velocity * ((float)FRAMETIME / 1000.0f));
    if (caster->health.value >= caster->health.max_value) cannibalize_finish(thinker);
}

static bool cannibalize_validate(edict_t *caster, abilityitem_t const *spell) {
    if (caster && caster->health.value >= caster->health.max_value) {
        G_ShowCommandErrorKey(G_GetPlayerEntityByNumber(caster->s.player),
                              "UnitHPmaxed", "Already at full health.");
        return false;
    }
    if (caster && spell && S_CannibalizeCorpse(caster, spell)) return true;
    if (caster && spell) show_no_usable_corpse(caster);
    return false;
}

BZ_ABILITY_PROC(CAbilityCannibalize) {
    abilityitem_t const *spell = call ? call->item : NULL;
    switch (msg) {
    case A_COMMAND:
        return cannibalize_command(ent, call ? call->entity : NULL, spell);
    case A_VALIDATE:
        return spell && G_UnitAbilityResearchAvailable(ent, spell->code) && cannibalize_validate(ent, spell);
    case A_EXECUTE: {
        uint32_t level;
        edict_t *corpse, *thinker;
        if (!ent || !spell) return false;
        level = S_SpellLevel(ent, spell->code);
        corpse = S_CannibalizeCorpse(ent, spell);
        if (!corpse) {
            S_SpellCancelChannel(ent); return false;
        }
        S_SpellReserveCorpse(corpse, spell->code, level);
        thinker = S_SpellChannelTargetThinker(ent, spell->code, corpse);
        thinker->velocity = MAX(0.0f, S_SpellData(spell->code, level, 1));
        thinker->freetime = G_Time() + (uint32_t)(MAX(0.0f, S_SpellDuration(spell->code, level, false)) * 1000.0f);
        thinker->think = cannibalize_think;
        return true;
    }
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* ---- Raise Dead (Arai/ACrd/AIrd) --------------------------------------------
 * The Raise Dead object-data family authors two summon groups:
 * DataA x DataC and DataB x DataD.  BuffID is the summoned timed-life buff.
 */
/* How far apart the caster's edge and a corpse's edge may be: the caster type's UnitWeapons acquire. 1.29.2 searched
 * so for the command-card cast and autocast alike; the ability's Area and cast range and a script's
 * SetUnitAcquireRange did not move it (raise-dead.md). It was the current acquisition range, centre to centre. */
static float raise_dead_search_range(edict_t const *caster) {
    return caster && caster->data.UnitWeapons ? MAX(0.0f, caster->data.UnitWeapons->acquisitionRange) : 0.0f;
}

/* Rusm is a TFT rlev rank-up for the stock Necromancer. Resolve that research
 * directly as well as honoring the unit's stored ability rank: some map/unit
 * creation paths can leave the runtime rank stale after the research event. */
static uint32_t raise_dead_ability_level(edict_t *caster, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t const mastery = MAKEFOURCC('R','u','s','m');
    uint32_t const ability_code = MAKEFOURCC('A','r','a','i');
    bool const expansion = gi.CvarString && atoi(gi.CvarString("fs_expansion", "0")) != 0;
    gameClient_t *owner;
    AbilityData_t const *ability;
    uint32_t researched_rank;
    /* Fix (#2824): previously hardcoded unec; custom w3u Necromancers using Rusm also rank up (1.29.2). */
    if (!caster || G_AbilityCode(spell->code) != ability_code || !expansion ||
        !G_UnitUsesUpgrade(caster, mastery)) return level;
    owner = G_GetPlayerClientByNumber(caster->s.player);
    if (!owner || owner->ps.number != caster->s.player) return level;
    researched_rank = (uint32_t)MAX(0, G_GetPlayerTechResearchedLevel(owner, mastery)) + 1u;
    ability = G_AbilityData(spell->code);
    if (ability && ability->id == spell->code && ability->levels > 0)
        researched_rank = MIN(researched_rank, (uint32_t)ability->levels);
    return MAX(level, researched_rank);
}

/* Retail Raise Dead preserves more valuable corpses by preferring the lowest-
 * ranked eligible corpse; distance is only the tie-breaker.  UnitBalance.level
 * is already the engine's corpse-power rank for Resurrection/Animate Dead. */
static edict_t *raise_dead_corpse(edict_t *caster, uint32_t code, float range) {
    float best_distance = FLT_MAX;
    int32_t best_rank = 0;
    edict_t *corpse = NULL;

    FILTER_EDICTS(unit, !G_UnitIsHero(unit)) {
        vec2_t position;
        float distance;
        int32_t rank;
        if (!S_SpellCorpseTargetPosition(code, caster, unit, &position)) continue;
        distance = Vector2_distance(&position, &caster->s.origin2);
        rank = G_CorpseUnitLevel(unit);
        if (distance - caster->collision - unit->collision > range) continue;
        if (!corpse || rank < best_rank || (rank == best_rank && distance < best_distance)) {
            corpse = unit; best_rank = rank; best_distance = distance;
        }
    }
    return corpse;
}

/* The corpse `caster`'s Raise Dead `code` would raise now, which its events name (spell_cast_event); NULL for none. */
edict_t *S_RaiseDeadCorpse(edict_t *caster, uint32_t code) {
    return raise_dead_corpse(caster, code, raise_dead_search_range(caster));
}

static bool raise_dead_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    float range;
    (void)st;
    if (!caster || !spell) return false;
    range = raise_dead_search_range(caster);
    if (raise_dead_corpse(caster, spell->code, range)) return true;
    show_no_usable_corpse(caster);
    return false;
}

static void raise_dead_add_authored_buff(edict_t *summon, cstring_t buff_list, uint32_t level) {
    char buff[5] = {0};
    if (!summon || !buff_list || strlen(buff_list) < 4) return;
    memcpy(buff, buff_list, 4);
    unit_addstatus(summon, buff, level);
}

static void raise_dead_spawn_group(edict_t *caster, abilityitem_t const *spell, edict_t *corpse,
                                   uint32_t level, uint32_t unit_id, uint32_t count, float duration,
                                   cstring_t buff) {
    vec2_t position;

    if (!unit_id || !count || !corpse || !S_CorpseCargoPosition(corpse, &position)) return;
    FOR_LOOP(i, count) {
        edict_t *summon = S_SummonAbilityAt(caster, spell->code, unit_id, &position, duration);
        if (!summon) continue;
        summon->s.angle = summon->facing = corpse->facing;
        raise_dead_add_authored_buff(summon, buff, level);
        G_SpawnAbilityEffectAtPoint(spell->code, WC3_EFFECT_EFFECT, 0, &summon->s.origin2, true);
        gi.LinkEntity(summon);
        G_RunEventsNow(); /* one Skeleton's before the next is raised (#3078, S_SummonAbilityUnits) */
    }
}

static void raise_dead_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level, count_a, count_b, unit_a, unit_b;
    float duration, range;
    cstring_t buff;
    edict_t *corpse;
    (void)st;

    if (!caster || !spell) return;
    level = raise_dead_ability_level(caster, spell);
    range = raise_dead_search_range(caster);
    corpse = raise_dead_corpse(caster, spell->code, range);
    if (!corpse) return;

    count_a = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 1));
    count_b = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 2));
    unit_a = S_SpellDataId(spell->code, level, 3);
    unit_b = S_SpellDataId(spell->code, level, 4);
    duration = S_SpellDuration(spell->code, level, false) +
        G_UnitUpgradeEffectBonus(caster, BZ_UPGRADE_RAISE_DEAD_LIFE);
    buff = S_SpellBuffId(spell->code, level);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 authors only Arai.DataA=2 and Dur1=40; its summon UnitID,
     * DataC and BuffID fields are absent. The stock result is two warriors. */
    if (raise_dead_missing_rawcode(unit_a) && G_AbilityCode(spell->code) == MAKEFOURCC('A','r','a','i')) {
        unit_a = MAKEFOURCC('u','s','k','e');
        if (raise_dead_missing_buff(buff)) buff = "Brai";
    }
#endif

    raise_dead_spawn_group(caster, spell, corpse, level, unit_a, count_a, duration, buff);
    raise_dead_spawn_group(caster, spell, corpse, level, unit_b, count_b, duration, buff);
    /* Raiu/UnitID is specifically the unit type used for Raise Dead's fixed
     * retail summon-limit check.  A blank custom-map field disables the cap. */
    S_EnforceSummonedUnitTypeLimit(caster, S_SpellUnitId(spell->code, level), RAISE_DEAD_SUMMON_LIMIT);
    G_FreeEdict(corpse);
}

static bool raise_dead_autocast_acquire(edict_t *caster, uint32_t code) {
    float const range = raise_dead_search_range(caster);
    return raise_dead_corpse(caster, code, range) && S_CastNoTargetSpell(caster, code);
}

BZ_ABILITY_PROC(CAbilityRaiseDead) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    uint32_t code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_VALIDATE: return raise_dead_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: raise_dead_execute(ent, target, call ? call->item : NULL); return true;
    case A_AUTOCAST_ON: return ent && ent->unit_state->autocast == code;
    case A_AUTOCAST_SET: return true;
    case A_AUTOCAST_ACQUIRE: return raise_dead_autocast_acquire(ent, code);
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* ---- Possession (Apos / ACps instant; Aps2 channeled) -------------------------
 * Not Charm. Instant rows destroy the caster immediately; Aps2 locks for Dur then
 * transfers. Bpoc must not set stunned or spell_run_frame cancels the channel.
 */
#define BZ_BPOS MAKEFOURCC('B', 'p', 'o', 's') // rawcode; target Possession stun
#define BZ_BPOC MAKEFOURCC('B', 'p', 'o', 'c') // rawcode; caster Possession damage amp
#define BZ_POS_MAGIC_IMMUNE 1u // Bpos.data bit; authored DataD > 0 during channel

/* The possessed unit becomes the selection of each of the player's machines that had the caster selected (`had`, the
 * caster's `selected` before it died), or of the player's own when none had; only the view in place got it, so a
 * co-op guest who had the caster selected lost it and got nothing (#1392). */
static void possession_select_target(edict_t *target, uint32_t had) {
    gameClient_t *client;
    uint32_t const player = target ? target->s.player : MAX_PLAYERS;
    if (player >= MAX_PLAYERS || !(client = G_GetPlayerClientByNumber(player)) ||
        !client->connected || client->ps.number != player) return;
    uint32_t const mask = had & G_ClientSelectionMask(client) ? had : 1u << player;
    FOR_SELECTING_VIEWS(client, mask) {
        FILTER_EDICTS(selected, selected->inuse && (selected->selected & G_ClientViewBit(client)))
            G_DeselectEntity(client, selected);
        G_SelectEntity(client, target);
        G_FocusSelectedUnit(client, target);
    }
    G_SyncClientSelection(client);
}

static bool possession_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *target = st.entity;
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t max_level = (uint32_t)S_SpellData(spell->code, level, 1);
    if (!target || !target->data.UnitBalance) return false;
    if (S_UnitIsResistant(target)) return false;
    if (S_SharesSpells(caster, target)) return false;
    if (max_level && (uint32_t)target->data.UnitBalance->level > max_level) return false;
    return true;
}

static float possession_missile_speed(uint32_t code) {
    cstring_t value = S_SpellString(code, "Missilespeed", 0);
    float speed;
    if (!value && G_AbilityCode(code) != code)
        value = S_SpellString(G_AbilityCode(code), "Missilespeed", 0);
    speed = value ? (float)atof(value) : 0.0f;
    return speed > 0.0f ? speed : 1500.0f;
}

static void possession_clear_status(edict_t *ent, uint32_t code) {
    if (!ent) return;
    FOR_LOOP(i, ent->unit_state ? MAX_UNIT_STATUSES : 0)
        if (ent->unit_state->statuses[i].level && ent->unit_state->statuses[i].code == code)
            unit_removestatus(ent, ent->unit_state->statuses + i, STATUS_REMOVE_TRANSFORM);
}

static void possession_takeover(edict_t *caster, edict_t *target) {
    uint32_t const had = caster->selected; /* the caster's death clears it */
    /* Apos/ACps do not apply the Bpos/Bpoc channel statuses. Retail still
     * plays their authored one-shot models at both endpoints on completion. */
    G_SpawnAbilityEffectTarget(BZ_BPOC, WC3_EFFECT_TARGET, 0, caster, "overhead", true);
    G_SetUnitPlayer(target, caster->s.player);
    target->owner = NULL;
    target->combatentity = NULL;
    if (target->stand) target->stand(target);
    G_SetHealth(caster, 0);
    if (caster->die) caster->die(caster, caster);
    else unit_die(caster, caster);
    /* Spawn after the ownership and caster-death transitions so neither can
     * replace the target's presentation state before this one-shot is queued. */
    G_SpawnAbilityEffectTarget(BZ_BPOS, WC3_EFFECT_TARGET, 0, target, "overhead", true);
    possession_select_target(target, had);
}

/* Persist this callback while the impact animation is still playing. */
void possession_projectile_death_think(edict_t *missile) {
    M_MoveFrame(missile);
}

static umove_t possession_projectile_death_move = { "death", NULL, G_FreeEdict, CAbilityPossession };

static void possession_projectile_hit(edict_t *missile) {
    edict_t *caster = S_SpellProjectileOwner(missile);
    edict_t *target = S_SpellProjectileTarget(missile);
    abilityitem_t spell = S_AbilityItem(missile->class_id);
    if (caster && !M_IsDead(caster) && target &&
        possession_validate(caster, (spellTarget_t){ .type = SPELL_TARGET_UNIT, .entity = target }, &spell) &&
        S_SpellTouch(target, caster))
        possession_takeover(caster, target);
    if (G_GetAnimation(missile->s.model, "Death")) {
        missile->goalentity = NULL;
        missile->movetype = MOVETYPE_NONE;
        missile->think = possession_projectile_death_think;
        missile->animation_speed = 1.0f;
        unit_setmove(missile, &possession_projectile_death_move);
    } else {
        G_FreeEdict(missile);
    }
}

static umove_t possession_projectile_move = { "stand", NULL, possession_projectile_hit, CAbilityPossession };

static void possession_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    edict_t *missile;
    if (!st.entity) return;
    missile = S_SpawnUnitTargetSpellMissile(caster, spell->code, st.entity,
                                            possession_missile_speed(spell->code),
                                            &possession_projectile_move);
    if (!missile) {
        if (S_SpellTouch(st.entity, caster)) possession_takeover(caster, st.entity);
        return;
    }
    /* The authored missile has a short Birth sequence before its Stand travel
     * loop. The projectile physics advances it and transitions to Stand. */
    animation_t const *birth = G_GetAnimation(missile->s.model, "Birth");
    if (birth) {
        missile->animation = birth;
        missile->s.frame = birth->interval[0];
    }
}

static void possession_strip_channel(edict_t *thinker) {
    edict_t *caster = S_SpellChannelOwner(thinker), *target = S_SpellChannelTarget(thinker);
    if (target) {
        possession_clear_status(target, BZ_BPOS);
        if (thinker->damage) G_SetUnitFlag(target, UNIT_FLAG_INVULNERABLE, G_UnitHasFlag(thinker, UNIT_FLAG_INVULNERABLE));
    }
    if (caster) possession_clear_status(caster, BZ_BPOC);
}

void possession_two_think(edict_t *thinker) {
    edict_t *caster = S_SpellChannelOwner(thinker), *target = S_SpellChannelTarget(thinker);
    if (!S_SpellChannelActive(thinker) || !S_SpellIsAliveTarget(target)) {
        possession_strip_channel(thinker);
        S_SpellEndChannel(thinker);
        return;
    }
    if (G_Time() < thinker->spawn_time) return;
    possession_strip_channel(thinker);
    S_SpellEndChannel(thinker);
    if (caster && caster->inuse && !M_IsDead(caster) && S_SpellIsAliveTarget(target))
        possession_takeover(caster, target);
}

/* Possession Two owns both sides of the channel. Reusing another channel's
 * Bpos/Bpoc record would replace its owner; require fresh slots on both sides.
 * Validate before spell_commit and repeat before applying either status. */
static bool possession_two_capacity(edict_t *caster, edict_t *target, abilityitem_t const *spell,
                                    char target_buff[5], char caster_buff[5]) {
    uint32_t level;
    cstring_t buffs;
    if (!caster || !target || !spell) return false;
    level = S_SpellLevel(caster, spell->code);
    buffs = G_AbilityLevel(spell->code, level)->buffID;
    memcpy(target_buff, "Bpos", 5);
    memcpy(caster_buff, "Bpoc", 5);
    if (buffs && sscanf(buffs, "%4[^,],%4s", target_buff, caster_buff) != 2) return false;
    return unit_status_checkapplication(target, &(status_application_t){
        .buff = target_buff, .level = level }) == WC3_STATUS_APPLY_FREE_SLOT &&
        unit_status_checkapplication(caster, &(status_application_t){
        .buff = caster_buff, .level = level }) == WC3_STATUS_APPLY_FREE_SLOT;
}

static bool possession_two_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    char target_buff[5], caster_buff[5];
    return possession_validate(caster, st, spell) &&
        possession_two_capacity(caster, st.entity, spell, target_buff, caster_buff);
}

static void possession_two_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float duration = S_SpellResistantDuration(spell->code, level, st.entity);
    float damage_mult = S_SpellData(spell->code, level, 2);
    float invuln = S_SpellData(spell->code, level, 3);
    float magic_imm = S_SpellData(spell->code, level, 4);
    char target_buff[5], caster_buff[5];
    edict_t *thinker;
    heroabilitystatus_t *target_slot, *caster_slot;

    if (!possession_two_capacity(caster, st.entity, spell, target_buff, caster_buff)) return;
    /* Acquire both status records before creating a thinker or changing target
     * invulnerability. A second failure must undo only our newly owned slot. */
    target_slot = S_SpellApplyTimedStatus(st.entity, target_buff, level, duration);
    if (!target_slot) return;
    caster_slot = S_SpellApplyTimedStatus(caster, caster_buff, level, duration);
    if (!caster_slot) {
        unit_removestatus(st.entity, target_slot, STATUS_REMOVE_SCRIPT);
        return;
    }
    target_slot->data = magic_imm > 0.0f ? BZ_POS_MAGIC_IMMUNE : 0;
    caster_slot->data = (uint32_t)(damage_mult * 1000.0f + 0.5f);

    thinker = S_SpellChannelTargetThinker(caster, spell->code, st.entity);
    thinker->spawn_time = G_Time() + (uint32_t)(duration * 1000.0f);
    thinker->damage = invuln > 0.0f ? 1 : 0;
    G_SetUnitFlag(thinker, UNIT_FLAG_INVULNERABLE, G_UnitHasFlag(st.entity, UNIT_FLAG_INVULNERABLE));
    thinker->think = possession_two_think;
    if (invuln > 0.0f) G_SetUnitFlag(st.entity, UNIT_FLAG_INVULNERABLE, true);
}

bool S_PossessionSpellImmune(edict_t const *unit) {
    if (!unit) return false;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0)
        if (unit->unit_state->statuses[i].level && unit->unit_state->statuses[i].code == BZ_BPOS &&
            (unit->unit_state->statuses[i].data & BZ_POS_MAGIC_IMMUNE) &&
            (!unit->unit_state->statuses[i].timestamp || unit->unit_state->statuses[i].timestamp > G_Time()))
            return true;
    return false;
}

/* DataB lives on Bpoc.data as milli-units (1.66 → 1660). Attack hits only. */
float S_PossessionDamageTaken(edict_t *target, float damage) {
    uint32_t milli = 0;
    if (!target || damage <= 0.0f) return damage;
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0)
        if (target->unit_state->statuses[i].level && target->unit_state->statuses[i].code == BZ_BPOC &&
            (!target->unit_state->statuses[i].timestamp || target->unit_state->statuses[i].timestamp > G_Time())) {
            milli = target->unit_state->statuses[i].data; break;
        }
    if (!milli) return damage;
    return damage * (float)milli / 1000.0f;
}

BZ_VALIDATED_SPELL_PROC(AbilityPossession, possession_validate, possession_execute)

BZ_ABILITY_PROC(CAbilityPossessionTwo) {
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ?
        *call->target : MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    switch (msg) {
    case A_VALIDATE: return possession_two_validate(ent, target, call ? call->item : NULL);
    case A_EXECUTE: possession_two_execute(ent, target, call ? call->item : NULL); return true;
    default: return CAbilityPossession(ent, msg, call);
    }
}
