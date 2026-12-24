/*
 * s_item_procs.c — the abilities of Reforged 3.0's equipment that cast another one: on a basic attack (Aoas), on a
 * spell (Asas) and on being attacked (Atds).
 *
 * Which of them a unit holds is kept with the ratings (s_item_ratings.c), so they come, go and are saved like those,
 * and a unit without any pays one test. DataA names the spell, DataB its chance and DataC whom it is cast at. The unit
 * that holds the item casts it, at its own place, without a cast time or an event of its own, as the Orb of Slow casts
 * its spell. What the data does not say is in docs/games/warcraft-3/item-ratings.md.
 *
 * The hero spells of the Forsaken Kingdom that answer an attack (Deathseeker Arrows, Grit, ...) are kept and found the
 * same way: docs/games/warcraft-3/forsaken-heroes.md.
 */
#include "s_item_procs.h"
#include "s_forsaken.h"
#include "s_item_ratings.h"
#include "s_skills.h"

#define PROC_CHANCE 2 // Data column; DataB, whole percent of the occasions that count at all
#define PROC_AT_ENEMY 3 // Data column; DataC, proctargetType: 0 the unit itself, 1 the other one
#define PROC_UNIT_CHANCE 4 // Data column; Aoas DataD, whole percent on a unit
#define PROC_HERO_CHANCE 5 // Data column; Aoas DataE, whole percent on a Hero
#define PROC_SUMMON_CHANCE 6 // Data column; Aoas DataF, whole percent on a summoned unit
#define PROC_CRITICAL_CHANCE 7 // Data column; Aoas DataG, whole percent when the blow was a critical strike
#define PROC_HURT_BY 4 // Data column; Atds DataD, damageType: 0 melee, 1 ranged, 2 all
#define PROC_HURT_BY_ALL 2 // damageType; every attack

/* What happened to the unit that holds the items. */
typedef struct {
    rating_t kind;     /* RATING_ON_ATTACK, RATING_ON_CAST or RATING_ON_HURT */
    edict_t *other;    /* the unit it struck or that struck it, NULL for a cast */
    uint32_t serial;   /* and its serial, since one spell may free it before the next */
    bool critical;     /* RATING_ON_ATTACK: the blow was a critical strike */
    bool melee;        /* RATING_ON_HURT */
} procCause_t;

/* Whether the ability's targs name the other unit. Not S_SpellAllowsTarget: the blow that kills counts too, and an
 * item that heals its owner needs no leave of a spell-immune enemy. */
static bool proc_takes(uint32_t code, uint32_t level, edict_t *unit, edict_t *other) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    uint32_t const mask = row && row->targs ? S_SpellTargetMask(row->targs) : 0;
    if (!other->unit_state) return false; /* a tree or a gate */
    if (!mask) return true;
    if (G_UnitIsStructure(other) && !(mask & BZ_TARG_BIT(TARG_STRUCTURE))) return false;
    if (other->targtype == TARG_WARD && !(mask & BZ_TARG_BIT(TARG_WARD))) return false;
    if ((mask & BZ_TARG_BIT(TARG_ORGANIC)) && G_UnitIsMechanical(other)) return false;
    return S_ListAllowsSide(mask, unit, other);
}

/* The chance in percent, both of an Aoas row's rolls in one: DataB is 100 in every row that has the second. */
static float proc_chance(uint32_t code, uint32_t level, procCause_t const *cause) {
    float const chance = S_SpellData(code, level, PROC_CHANCE);
    uint32_t column = PROC_UNIT_CHANCE;
    if (cause->kind != RATING_ON_ATTACK) return chance;
    if (cause->critical) column = PROC_CRITICAL_CHANCE;
    else if (G_UnitIsHero(cause->other)) column = PROC_HERO_CHANCE;
    else if (cause->other->owner) column = PROC_SUMMON_CHANCE; /* as the orbs tell a summoned unit */
    return chance * S_SpellData(code, level, column) * 0.01f;
}

/* Where the spell goes: at a unit, or at its place when the spell takes a point or that unit has just died. */
static spellTarget_t proc_target(abilityitem_t const *spell, edict_t *at) {
    spellTargetType_t type = S_SpellTargetTypeForCode(spell->ability, spell->code);
    if (type == SPELL_TARGET_UNIT_OR_POINT) type = M_IsDead(at) ? SPELL_TARGET_POINT : SPELL_TARGET_UNIT;
    return MAKE(spellTarget_t, .type = type, .entity = type == SPELL_TARGET_UNIT ? at : NULL, .point = at->s.origin2);
}

/* Casts `code` for `caster`, true when it took effect. It costs the mana its row names (the Stormwalkers' tooltip:
 * "drains 10 mana on triggering"), and nothing happens without that mana. A spell its caster has to channel is left
 * out: the unit goes on with its order, and the spell would end in the same frame. */
static bool proc_cast(edict_t *caster, uint32_t code, edict_t *at) {
    abilityitem_t const spell = S_AbilityItem(code);
    if (!spell.ability || !spell.ability->proc || (spell.ability->flags & AB_CHANNEL)) return false;
    uint32_t const level = S_SpellLevel(caster, code);
    spellTarget_t const target = proc_target(&spell, at);
    abilityCall_t const call = MAKE(abilityCall_t, .item = &spell, .target = &target);
    if (!S_SpellCanPay(caster, code, level)) return false;
    if (target.entity && !S_SpellAllowsTarget(code, caster, target.entity)) return false;
    /* A tome's ability (Yl'ztoth's Strength) has no cast, only its use. */
    if (spell.ability->flags & AB_POWERUP) return spell.ability->proc(caster, A_ITEM_USE, &call);
    if (!spell.ability->proc(caster, A_VALIDATE, &call)) return false;
    S_SpellSpendMana(caster, code, level);
    G_CastEffectSound(caster, code, &target);
    if (target.entity && !S_SpellShieldImpactDeferred(code) && S_TryBlockSpellShield(caster, code, target.entity)) return true;
    return spell.ability->proc(caster, A_EXECUTE, &call);
}

static void proc_try(edict_t *unit, uint32_t code, uint32_t level, procCause_t const *cause) {
    uint32_t const spell = S_SpellDataId(code, level, 1);
    float const chance = proc_chance(code, level, cause);
    if (!spell || chance <= 0.0f || (cause->other && !proc_takes(code, level, unit, cause->other))) return;
    if (cause->kind == RATING_ON_HURT) {
        uint32_t const by = (uint32_t)S_SpellData(code, level, PROC_HURT_BY);
        if (by != PROC_HURT_BY_ALL && (by == 0) != cause->melee) return;
    }
    if (!S_SpellCooldownReady(unit, code)) return;
    if (chance < 100.0f && (float)(G_Rand() % 100) >= chance) return;
    bool const at_other = S_SpellData(code, level, PROC_AT_ENEMY) != 0.0f;
    if (at_other && !cause->other) return;
    if (!proc_cast(unit, spell, at_other ? cause->other : unit)) return;
    /* Most rows write 0.01 s, less than a frame: no cooldown at all, and none of the unit's few places for one. */
    float const cooldown = S_SpellNumber(code, ABILITY_NUMBER_COOLDOWN, level);
    if (cooldown * 1000.0f > (float)FRAMETIME && unit->inuse && unit->unit_state)
        S_SpellStartCooldownDuration(unit, code, cooldown);
}

/* A spell can kill the unit, and with it the items leave the list, so each step looks at the list anew. */
static void procs_run(edict_t *unit, procCause_t const *cause) {
    uint32_t const serial = unit->serial;
    for (uint32_t i = 0; unit->inuse && unit->serial == serial && unit->unit_state && !M_IsDead(unit) &&
                         i < unit->unit_state->passive_count; i++) {
        unitPassiveModifier_t const entry = unit->unit_state->passive[i];
        if (cause->other && (!cause->other->inuse || cause->other->serial != cause->serial)) return;
        if (S_RatingCounts(unit, &entry, cause->kind)) proc_try(unit, entry.code, S_RatingLevel(unit, &entry), cause);
    }
}

/* An attack takes time off its unit's own spells: the third talents of Relentless Cleave and Withering Fire. */
static void haste_spell(heroHit_t const *hit) {
    uint32_t const ms = (uint32_t)(hit->entry->mod.value * 1000.0f);
    uint32_t max;
    S_AbilityCharges(hit->unit, hit->entry->code, &max);
    if (max) S_ChargeHasten(hit->unit, hit->entry->code, ms);
    else S_SpellHastenCooldown(hit->unit, hit->entry->code, ms);
}

/* What a hero spell does when its unit's attack lands, or when its unit is attacked. */
typedef struct {
    rating_t kind;
    bool hurt;       /* its unit was attacked */
    bool lists;      /* only for a unit that the row's targs name; else for any but a friend's */
    void (*run)(heroHit_t const *hit);
} heroProc_t;
static heroProc_t const hero_procs[] = {
    { RATING_HEADSPLIT, false, true, S_HeadsplitterHit },
    { RATING_DEATHSEEKER, false, true, S_DeathseekerAttack },
    { RATING_MAGIC_MARK, false, true, S_MagicMarkAttack },
    { RATING_ATTACK_HASTE, false, false, haste_spell },
    { RATING_GUARD_HASTE, true, false, S_GuardAttacked },
    { RATING_GRIT, true, false, S_GritAttacked },
};

/* proc_takes, and the kind of unit when the row names one: a banshee's mark is for ground units alone. */
static bool hero_proc_takes(uint32_t code, uint32_t level, edict_t *unit, edict_t *other) {
    abilityLevel_t const *row = G_AbilityLevel(code, level);
    uint32_t const mask = row && row->targs ? S_SpellTargetMask(row->targs) : 0;
    uint32_t const kinds = mask & (BZ_TARG_BIT(TARG_AIR) | BZ_TARG_BIT(TARG_GROUND));
    if (kinds && !G_UnitIsStructure(other) && !(kinds & BZ_TARG_BIT(G_UnitTargetType(other)))) return false;
    return proc_takes(code, level, unit, other);
}

/* As procs_run, an entry at a time: each of them may kill either unit. */
static void hero_procs_run(edict_t *unit, edict_t *other, uint32_t other_serial, bool hurt) {
    uint32_t const serial = unit->serial;
    for (uint32_t i = 0; unit->inuse && unit->serial == serial && unit->unit_state && !M_IsDead(unit) &&
                         i < unit->unit_state->passive_count; i++) {
        unitPassiveModifier_t const entry = unit->unit_state->passive[i];
        if (!other->inuse || other->serial != other_serial) return;
        FOR_LOOP(p, sizeof(hero_procs) / sizeof(*hero_procs)) {
            heroProc_t const *proc = hero_procs + p;
            if (proc->hurt != hurt || !S_RatingCounts(unit, &entry, proc->kind)) continue;
            uint32_t const level = S_RatingLevel(unit, &entry);
            if (proc->lists ? hero_proc_takes(entry.code, level, unit, other) : !S_SpellIsFriend(unit, other))
                proc->run(&MAKE(heroHit_t, .unit = unit, .other = other, .entry = &entry, .level = level));
            break; /* an entry is of one kind */
        }
    }
}

static bool has_procs(edict_t const *unit) {
    return unit->inuse && unit->unit_state && unit->unit_state->passive_count && !(unit->aiflags & AI_ILLUSION);
}

void S_ItemProcsOnHit(edict_t *attacker, edict_t *target, bool critical) {
    procCause_t cause = { .kind = RATING_ON_ATTACK, .other = target, .serial = target->serial, .critical = critical };
    uint32_t const attacker_serial = attacker->serial, target_serial = target->serial;
    if (!has_procs(attacker) && !has_procs(target)) return;
    bool const melee = S_AttackProfileIsMelee(S_AttackWeapon(attacker, target));
    if (has_procs(attacker)) procs_run(attacker, &cause);
    if (has_procs(attacker) && attacker->serial == attacker_serial) hero_procs_run(attacker, target, cause.serial, false);
    if (!attacker->inuse || attacker->serial != attacker_serial || target->serial != cause.serial || !has_procs(target)) return;
    cause = MAKE(procCause_t, .kind = RATING_ON_HURT, .other = attacker, .serial = attacker_serial, .melee = melee);
    procs_run(target, &cause);
    if (target->serial == target_serial && has_procs(target)) hero_procs_run(target, attacker, attacker_serial, true);
}

void S_ItemProcsOnCast(edict_t *caster) {
    if (has_procs(caster)) procs_run(caster, &MAKE(procCause_t, .kind = RATING_ON_CAST));
}
