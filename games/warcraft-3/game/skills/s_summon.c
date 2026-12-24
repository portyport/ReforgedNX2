#include "s_skills.h"
#include "s_hit_clock.h"
#include "s_immolation.h"

/* A separate, saveable controller owns each summoned Lava Spawn's successful-hit
 * count, generation and pending split deadline. Idle controllers have no think
 * callback: combat is event-driven, not an every-frame scan. The live entity
 * pointers are validated with their saved incarnation IDs. */
#define ID_LAVA_SPAWN MAKEFOURCC('A','N','l','m')
#define ID_LAVA_CONTROLLER MAKEFOURCC('L','v','S','p')
#define ID_TIMED_LIFE MAKEFOURCC('B','T','L','F')
#define ID_DREADLORD_INFERNO MAKEFOURCC('A','U','i','n')
#define WOLF_CORPSE_TIME 1.8f // seconds until a Spirit Wolf's handle becomes invalid (#1792)

static bool is_spirit_wolf(edict_t const *unit) {
    return unit->summon_ability == MAKEFOURCC('A', 'O', 's', 'f') &&
        (unit->aiflags & AI_SUMMON_EXPLODES_ON_DEATH);
}

/* #1792: KillUnit hid these summons but discarded their handles on the next
 * entity pass. The first invalid polls were 1.8 s and 2.6 s after the call. */
void S_KeepSummonCorpse(edict_t *unit) {
    if (is_spirit_wolf(unit)) unit->wait = WOLF_CORPSE_TIME;
    else if (G_AbilityCode(unit->summon_ability) == MAKEFOURCC('A','N','e','f')) {
        unit->s.renderfx |= RF_HIDDEN;
        unit->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
        unit_begin_decay(unit);
        unit->wait = 2.5f + FRAMETIME / 1000.0f;
    }
}

void S_ExpireTimedLife(edict_t *unit) {
    uint32_t const serial = unit->serial;
    bool const feral_spirit = is_spirit_wolf(unit);
    bool const image = unit->aiflags & AI_ILLUSION;
    bool const hidden = unit->s.renderfx & RF_HIDDEN;

    G_SetHealth(unit, 0.0f);
    SAFE_CALL(unit->die, unit, unit->owner);
    if ((!feral_spirit && !image) || !unit->inuse || unit->serial != serial) return;
    /* #1792: the wolf's explosion hid it before its death triggers, while
     * the image stayed visible afterward. Both keep their original visibility
     * through the callback and disappear before the next timer poll. */
    if (!hidden) unit->s.renderfx &= ~RF_HIDDEN;
    G_RunEventsNow();
    if (!unit->inuse || unit->serial != serial || !M_IsDead(unit) || G_IsDeferredFree(unit)) return;
    unit->s.renderfx |= RF_HIDDEN;
    /* Natural expiry occurs inside the wolf's own tick, which consumes one step. */
    if (feral_spirit) unit->wait = WOLF_CORPSE_TIME + FRAMETIME / 1000.0f;
    G_InvalidateUnitShortcutsForUnit(unit);
}

static edict_t *lava_controller(edict_t const *unit) {
    if (!unit || !unit->inuse) return NULL;
    FILTER_EDICTS(marker, marker->class_id == ID_LAVA_CONTROLLER &&
                  marker->owner == unit && G_GetChannel(marker) &&
                  G_GetChannel(marker)->owner_spawn_time == unit->spawn_time)
        return marker;
    return NULL;
}

static edict_t *lava_attach(edict_t *unit, edict_t *caster, uint32_t code, uint32_t rank, uint32_t generation) {
    edict_t *marker;
    channel_t *identity;
    if (!unit || !caster) return NULL;
    marker = G_Spawn();
    if (!marker) return NULL;
    marker->class_id = ID_LAVA_CONTROLLER;
    marker->svflags |= SVF_NOCLIENT;
    marker->owner = unit;
    marker->goalentity = caster;
    marker->resources = generation;
    marker->variation = code; /* preserve the authored alias for custom maps */
    marker->wait = (float)rank;
    identity = G_AddChannel(marker);
    if (!identity) { G_FreeEdict(marker); return NULL; }
    identity->owner_spawn_time = unit->spawn_time;
    identity->target_spawn_time = caster->spawn_time;
    return marker;
}

static edict_t *lava_caster(edict_t const *marker) {
    channel_t *identity = G_GetChannel((edict_t *)marker);
    edict_t *caster = marker ? marker->goalentity : NULL;
    return identity && caster && caster->inuse &&
        caster->spawn_time == identity->target_spawn_time ? caster : NULL;
}

/* Extend the authoritative BTLF clock instead of creating a second expiry.
 * Child's lifetime inherits the parent's remaining time plus DataE seconds. */
static float lava_extend_timed_life(edict_t *unit, float bonus) {
    heroabilitystatus_t *life = unit_findstatus(unit, ID_TIMED_LIFE);
    uint32_t const now = G_Time();
    uint32_t extension = (uint32_t)(MAX(0.0f, bonus) * 1000.0f);
    uint32_t remaining;
    if (!life || !life->timestamp || life->timestamp <= now) return 0.0f;
    remaining = life->timestamp - now;
    life->timestamp += extension;
    life->duration_ms += extension;
    return (remaining + extension) / 1000.0f;
}

void lava_spawn_split_think(edict_t *marker) {
    edict_t *parent = marker ? marker->owner : NULL;
    edict_t *caster = lava_caster(marker);
    channel_t *identity = G_GetChannel(marker);
    uint32_t rank, unit_id, max_generations, code;
    float bonus, factor, life;
    vec2_t loc;
    edict_t *child;
    if (!parent || !parent->inuse || !identity ||
        parent->spawn_time != identity->owner_spawn_time || M_IsDead(parent)) {
        G_FreeEdict(marker);
        return;
    }
    if (G_Time() < marker->freetime) return;
    /* The original may remain summoned after its caster dies; it cannot
     * generate a new child with a stale owner/player incarnation. */
    if (!caster) { G_FreeEdict(marker); return; }
    rank = (uint32_t)marker->wait;
    code = marker->variation;
    max_generations = (uint32_t)MAX(0.0f, S_SpellData(code, rank, 6));
    if (marker->resources >= max_generations) { marker->think = NULL; return; }
    unit_id = parent->class_id;
    bonus = S_SpellData(code, rank, 5);
    factor = MAX(0.0f, S_SpellData(code, rank, 4));
    /* Fix (#3110): the copy stood on a ring round its parent, facing south. 1.29.2 puts it the row's Area ahead of the
     * parent, facing as the parent does (summon-spots.j, lava-split); the free-spot search moves it from there. */
    loc = S_SummonPoint(parent, code, rank);
    { heroabilitystatus_t const *clock = unit_findstatus(parent, ID_TIMED_LIFE);
      if (!clock || !clock->timestamp || clock->timestamp <= G_Time()) {
          G_FreeEdict(marker);
          return;
      }
      life = (clock->timestamp - G_Time()) / 1000.0f + MAX(0.0f, bonus);
    }
    /* Retail publishes SUMMON for the original cast only (#1855). */
    child = S_SummonAbilityQuietAt(caster, code, unit_id, &loc, life);
    if (child) {
        child->s.angle = child->facing = parent->facing;
        (void)lava_extend_timed_life(parent, bonus);
        cstring_t buff = S_SpellBuffId(code, rank);
        /* DataD restores parent health; child spawns with parent's current HP. */
        G_AddHealth(parent, MIN(parent->health.max_value - parent->health.value,
                                parent->health.max_value * factor));
        G_SetHealth(child, MIN(child->health.max_value, MAX(1.0f, parent->health.value)));
        if (buff && strlen(buff) >= 4) unit_addstatus(child, buff, rank);
        (void)lava_attach(child, caster, code, rank, marker->resources + 1);
        G_SetUnitAnimation(child, "birth");
        G_SpawnAbilityEffectTarget(code, WC3_EFFECT_SPECIAL, 0, child, NULL, true);
        marker->resources++;
        marker->damage = 0;
        marker->freetime = 0;
        marker->think = NULL;
        G_SetUnitAnimation(parent, "stand alternate");
    } else {
        /* A failed placement must not permanently lock replication. */
        marker->freetime = G_Time() + 100;
    }
}

void S_LavaSpawnRegister(edict_t *unit, edict_t *caster, uint32_t code, uint32_t rank) {
    if (unit && code && G_AbilityCode(code) == ID_LAVA_SPAWN &&
        !lava_controller(unit))
        (void)lava_attach(unit, caster, code, rank, 0);
}

void S_LavaSpawnRelease(edict_t *unit) {
    edict_t *marker;
    if (!unit || !unit->summon_ability ||
        G_AbilityCode(unit->summon_ability) != ID_LAVA_SPAWN) return;
    marker = lava_controller(unit);
    if (marker) G_FreeEdict(marker);
}

bool S_LavaSpawnIsSplitting(edict_t const *unit) {
    edict_t *marker;
    if (!unit || !unit->summon_ability ||
        G_AbilityCode(unit->summon_ability) != ID_LAVA_SPAWN) return false;
    marker = lava_controller(unit);
    return marker && marker->think == lava_spawn_split_think;
}

void S_LavaSpawnAttackHit(edict_t *unit) {
    edict_t *marker;
    uint32_t threshold, generations, rank, code;
    if (!unit || !unit->summon_ability || M_IsDead(unit) ||
        G_AbilityCode(unit->summon_ability) != ID_LAVA_SPAWN) return;
    marker = lava_controller(unit);
    if (!marker || marker->think) return;
    rank = (uint32_t)marker->wait;
    code = marker->variation;
    generations = (uint32_t)MAX(0.0f, S_SpellData(code, rank, 6));
    if (marker->resources >= generations) return;
    threshold = (uint32_t)MAX(1.0f, S_SpellData(code, rank, 3));
    if (++marker->damage < threshold) return;
    marker->freetime = G_Time() + (uint32_t)(MAX(0.0f,
        S_SpellData(code, rank, 2)) * 1000.0f);
    marker->think = lava_spawn_split_think;
    G_SetUnitAnimation(unit, "morph");
}

/* Spirit/beast summons vanish in a magical burst when killed or expired.
 * Keep ordinary summoned units on their existing death path. */
static bool summon_magical_death(uint32_t code) {
    return code == MAKEFOURCC('A','O','s','f') || /* Feral Spirit */
           code == MAKEFOURCC('A','C','s','7') || /* Akama Feral Spirit */
           code == MAKEFOURCC('A','N','s','g') || /* Summon Grizzly */
           code == MAKEFOURCC('A','N','s','q') || /* Summon Quilbeast */
           code == MAKEFOURCC('A','N','s','w') || /* Summon Hawk */
           code == MAKEFOURCC('A','r','s','g') || /* Campaign Misha */
           code == MAKEFOURCC('A','r','s','q');   /* Campaign Quilbeast */
}

/* Summon call sites often request the caster, a corpse, or a target's exact
 * location. Preserve that point when it is clear; otherwise move the spawned
 * unit to a legal point using the same bounded pathing and unit-collision
 * search as SetUnitPosition. Since each accepted summon is linked before the
 * next one is created, repeated summons naturally get separate positions. */
bool S_PlaceSummon(edict_t *summon, vec2_t const *requested) {
    vec2_t clear;
    if (!summon || !requested || !G_FindUnitUnstuckPosition(summon, requested, &clear)) return false;
    if (clear.x != summon->s.origin2.x || clear.y != summon->s.origin2.y) {
        summon->s.origin2 = clear;
        summon->s.origin.x = clear.x;
        summon->s.origin.y = clear.y;
        /* Recompute support and authored flight height at the accepted point;
         * raw terrain Z dropped displaced flyers to the ground. */
        M_CheckGround(summon);
        gi.LinkEntity(summon);
    }
    return true;
}

/* Where a summon of CODE beside UNIT (its caster, for a wand its target) stands before the free-spot search: ahead of
 * the unit, as far as the row's Area says.
 * Fix (#3110): the engine searched a ring round the unit, sized by the new unit's selection circle, from the south-west
 * on; beside trees it ended hundreds of units away. 1.29.2 put every summon of summon-spots.j on this point. */
vec2_t S_SummonPoint(edict_t const *unit, uint32_t code, uint32_t level) {
    float const area = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    return MAKE(vec2_t, unit->s.origin2.x + cosf(unit->facing) * area, unit->s.origin2.y + sinf(unit->facing) * area);
}

/* #1786: BTLF alone left scripts unable to identify these summons. As on Water
 * Elementals, the authored marker dies with the unit and BTLF owns the clock.
 * Other spells can name unrelated victim buffs in the same column. */
static void summon_mark_life(edict_t *summon, uint32_t code) {
    if (!unit_findstatus(summon, ID_TIMED_LIFE)) return;
    switch (G_AbilityCode(code)) {
    case MAKEFOURCC('A','O','s','f'):
    case MAKEFOURCC('A','O','w','d'):
    case MAKEFOURCC('A','E','f','n'):
    case MAKEFOURCC('A','E','s','t'):
    case MAKEFOURCC('A','N','e','f'): {
        uint32_t const rank = S_SpellLevel(summon->owner, code);
        cstring_t buff = S_SpellBuffToken(S_SpellBuffId(code, rank), 0);
        if (buff) unit_addstatus(summon, buff, rank);
        break;
    }
    }
}

static edict_t *summon_ability_unit(edict_t *caster, uint32_t code, uint32_t unit_id, uint32_t index,
                                    uint32_t count, float duration) {
    edict_t *summon = S_SummonAbilityAhead(caster, code, unit_id, duration);
    if (summon) {
        if (code == MAKEFOURCC('A','E','s','v') &&
            unit_id == MAKEFOURCC('e','s','p','v'))
            (void)G_SetUnitAutocast(summon, MAKEFOURCC('A','v','n','g'), true);
        if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
            fprintf(stderr, "WC3_MISHA summon-created caster=%u summon=%u id=%.4s owner=%u ability=%.4s index=%u/%u\n",
                    (unsigned)caster->s.number, (unsigned)summon->s.number,
                    (cstring_t)&summon->class_id, (unsigned)summon->s.player,
                    (cstring_t)&code, index + 1, count);
    } else if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g')) {
        fprintf(stderr, "WC3_MISHA summon-failed caster=%u unit=%.4s index=%u/%u\n",
                (unsigned)caster->s.number, (cstring_t)&unit_id, index + 1, count);
    }
    return summon;
}

/* How summon_quiet_at makes its unit. */
enum {
    SUMMON_PRECISE = 1 << 0,      /* its identity is the cast's time, not the frame's */
    SUMMON_FACES_CASTER = 1 << 1, /* turned as its caster is, else south */
};

/* A spawned summon joins its caster's side and the world. */
static edict_t *summon_enter(edict_t *summon, edict_t *caster, float duration) {
    summon->owner = caster; G_ActivateUnitFood(summon);
    if (summon->stand) summon->stand(summon);
    if (duration > 0.0f) S_SpellApplyTimedLife(summon, 1, duration);
    G_UnitEnteredWorld(summon);
    return summon;
}

/* S_SummonAt's unit without the SUMMON events. 1.29.2 fires none for a Locust, the Pocket Factory or its Clockwerk
 * Goblins (tools/parity/probes/summon-events.j, #1379); the engine fired one for each. */
static edict_t *summon_quiet_at(edict_t *caster, uint32_t unit_id, vec2_t const *loc, float duration, uint32_t flags) {
    edict_t *summon;
    if (!caster || !unit_id || !loc) return NULL;
    summon = flags & SUMMON_PRECISE ? SP_SpawnAtCastTime(unit_id, caster->s.player, loc) : SP_SpawnAtLocation(unit_id, caster->s.player, loc);
    if (!summon) return NULL;
    if (flags & SUMMON_FACES_CASTER) summon->s.angle = summon->facing = caster->facing;
    if (!S_PlaceSummon(summon, loc)) {
        G_FreeEdict(summon);
        return NULL;
    }
    return summon_enter(summon, caster, duration);
}

edict_t *S_SummonQuietAt(edict_t *caster, uint32_t unit_id, vec2_t const *loc, float duration) {
    return summon_quiet_at(caster, unit_id, loc, duration, 0);
}

/* S_SummonQuietAt for a summon that faces as its caster does (S_SummonAbilityFacing). */
edict_t *S_SummonQuietFacing(edict_t *caster, uint32_t unit_id, vec2_t const *loc) {
    return summon_quiet_at(caster, unit_id, loc, 0.0f, SUMMON_FACES_CASTER);
}

edict_t *S_SummonAt(edict_t *caster, uint32_t unit_id, vec2_t const *loc, float duration) {
    edict_t *summon = S_SummonQuietAt(caster, unit_id, loc, duration);
    if (summon) G_PublishSummonEvents(caster, summon);
    return summon;
}

/* Ability-owned summons carry the concrete ability alias separately from the
 * generic owner pointer. Limit/recast/ward/dispel policy can then identify the
 * creating ability without every caller repeating this assignment. */
static edict_t *summon_ability_mark(edict_t *summon, uint32_t code) {
    if (summon) {
        summon->summon_ability = code;
        summon_mark_life(summon, code);
        if (summon_magical_death(code)) {
            summon->aiflags |= AI_SUMMON_EXPLODES_ON_DEATH;
            G_SpawnSummonMagicalEffect(summon);
        }
    }
    return summon;
}

edict_t *S_SummonAbilityAt(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration) {
    bool const ward = code == MAKEFOURCC('A','h','w','d');
    edict_t *summon = summon_quiet_at(caster, unit_id, loc, duration, ward ? SUMMON_PRECISE : 0);
    if (summon) G_PublishSummonEvents(caster, summon);
    return summon_ability_mark(summon, code);
}

/* S_SummonAbilityAt for a summon that faces as its caster does, as 1.29.2's do when the spell puts them beside it, and
 * Infernals (#3110); they faced south. Wards, Treants and factories at a cast point face south in both games. */
edict_t *S_SummonAbilityFacing(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration) {
    edict_t *summon = summon_quiet_at(caster, unit_id, loc, duration, SUMMON_FACES_CASTER);
    if (summon) G_PublishSummonEvents(caster, summon);
    return summon_ability_mark(summon, code);
}

/* The summon of a spell without a target: ahead of its caster. */
edict_t *S_SummonAbilityAhead(edict_t *caster, uint32_t code, uint32_t unit_id, float duration) {
    if (!caster || !unit_id) return NULL;
    vec2_t const at = S_SummonPoint(caster, code, S_SpellLevel(caster, code));
    return S_SummonAbilityFacing(caster, code, unit_id, &at, duration);
}

/* S_SummonAbilityAt without the SUMMON events (S_SummonQuietAt). */
edict_t *S_SummonAbilityQuietAt(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc, float duration) {
    return summon_ability_mark(S_SummonQuietAt(caster, unit_id, loc, duration), code);
}

/* S_SummonAbilityQuietAt on the very spot, blocked ground or not: 1.29.2 leaves a carrier's Plague Ward exactly where it
 * died, on a Farm's footprint and beside trees too (tools/parity/probes/disease-cloud-carrier.j). */
edict_t *S_SummonAbilityOnSpot(edict_t *caster, uint32_t code, uint32_t unit_id, vec2_t const *loc) {
    edict_t *summon = caster && unit_id ? SP_SpawnAtLocation(unit_id, caster->s.player, loc) : NULL;
    return summon ? summon_ability_mark(summon_enter(summon, caster, 0.0f), code) : NULL;
}

/* Common Object Editor summon contract used by simple campaign/requested
 * abilities: UnitID selects the unit, DataA is count (minimum one), and Dur is
 * timed life. Every result records the concrete ability alias; point-target
 * variants spawn at the authored target point and other variants ahead of the
 * caster. Fix (#3078): here and in every spell below that makes several units, one unit's summon triggers run before
 * the next unit is made, as in 1.29.2 (joins2.j, two Spirit Wolves). All were made first, so a trigger that counts,
 * orders or removes them met them all. */
void S_SummonAbilityUnits(edict_t *caster, uint32_t code, spellTarget_t const *target) {
    uint32_t level, unit_id, count;
    float duration;

    if (!caster || !code) return;
    level = S_SpellLevel(caster, code);
    unit_id = S_SpellUnitId(code, level);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 AEst describes the Owl Scout in its tooltip but leaves UnitID
     * empty. The stock summoned unit is nowl; later data authors UnitID. */
    if (!unit_id && code == MAKEFOURCC('A','E','s','t'))
        unit_id = MAKEFOURCC('n','o','w','l');
#endif
    count = (uint32_t)MAX(1.0f, S_SpellData(code, level, 1));
    duration = S_SpellDuration(code, level, false);
    if (WC3_MISHA_DEBUG_ENABLED() && code == MAKEFOURCC('A','r','s','g'))
        fprintf(stderr, "WC3_MISHA summon-request caster=%u ability=Arsg level=%u unit=%.4s count=%u duration=%.2f target_type=%u origin=(%.1f,%.1f)\n",
                (unsigned)caster->s.number, level, unit_id ? (cstring_t)&unit_id : "----",
                count, duration, target ? (unsigned)target->type : 0u,
                caster->s.origin2.x, caster->s.origin2.y);
    if (!unit_id) return;
    FOR_LOOP(i, count) {
        if (target && target->type == SPELL_TARGET_POINT)
            S_SummonAbilityAt(caster, code, unit_id, &target->point, duration);
        else
            summon_ability_unit(caster, code, unit_id, i, count, duration);
        G_RunEventsNow();
    }
}

/* Some Warcraft summon abilities cap one authored unit type rather than all
 * results of the cast.  Keep the eviction primitive generic: callers supply
 * the Object Editor limit-check type and the retail cap, while summoned-unit
 * identity comes from the shared summon_ability marker. */
uint32_t S_EnforceSummonedUnitTypeLimit(edict_t *caster, uint32_t unit_id, uint32_t max_count) {
    uint32_t removed = 0;

    if (!caster || !unit_id || !max_count) return 0;
    for (;;) {
        edict_t *oldest = NULL;
        uint32_t count = 0;

        FILTER_EDICTS(unit, unit->inuse && !M_IsDead(unit) && unit->s.player == caster->s.player &&
                      unit->class_id == unit_id && unit->summon_ability) {
            count++;
            if (!oldest || unit->spawn_time < oldest->spawn_time ||
                (unit->spawn_time == oldest->spawn_time && unit->s.number < oldest->s.number))
                oldest = unit;
        }
        if (count <= max_count || !oldest) break;
        if (oldest->die) oldest->die(oldest, caster);
        else unit_die(oldest, caster);
        removed++;
    }
    return removed;
}

/* Inferno blast hits living ground/structure enemies; air is out of authored targs. */
static bool inferno_hits(edict_t *caster, edict_t *target, float radius, vec2_t const *origin) {
    if (!S_SpellAreaReaches(target) || !S_SpellIsEnemy(caster, target)) return false;
    if (Vector2_distance(&target->s.origin2, origin) > radius) return false;
    if (G_UnitTargetType(target) == TARG_AIR) return false;
    return G_UnitTargetType(target) == TARG_GROUND || G_UnitTargetType(target) == TARG_STRUCTURE;
}

/* DataA damage and the shared stun begin when the meteor lands. */
static void inferno_blast(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *point) {
    float area = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    float const damage = S_SpellData(code, level, 1);

    FILTER_EDICTS(target, inferno_hits(caster, target, area, point)) {
        uint32_t const victim = target->serial, source = caster->serial;
        S_SpellDamageUltimate(target, caster, damage, false);
        if (!caster->inuse || caster->serial != source || G_IsDeferredFree(caster)) return;
        if (!target->inuse || target->serial != victim || G_IsDeferredFree(target) || M_IsDead(target)) continue;
        heroabilitystatus_t *stun = S_SpellApplyStun(target, S_SpellResistantDuration(code, level, target));
        if (stun && G_AbilityCode(code) == ID_DREADLORD_INFERNO) stun->source_ability = code;
    }
}

static uint32_t inferno_unit_id(uint32_t code, uint32_t level) {
    uint32_t const unit_id = S_SpellUnitId(code, level);
    if (!unit_id) fprintf(stderr, "WC3 Inferno: missing UnitID for %.4s\n", (cstring_t)&code);
    return unit_id;
}

static void inferno_impact(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *point) {
    inferno_blast(caster, code, level, point);
    uint32_t const unit_id = inferno_unit_id(code, level);
    /* Facing as the caster does: summon-spots.j, inferno and inferno-north (#3110). */
    if (unit_id) S_SummonAbilityFacing(caster, code, unit_id, point, S_SpellData(code, level, 2));
}

/* The Dreadlord's SUMMON callback sees the live Infernal at the cast point. The landing
 * owns placement, birth, and timed life, even if a script removes the pending unit. */
static void inferno_prepare_summon(edict_t *thinker, uint32_t level) {
    uint32_t const unit_id = inferno_unit_id(thinker->class_id, level);
    edict_t *summon;

    /* The saved goalentity holds the pending unit. Damage and resources hold
     * the unit and caster serials, respectively. */
    thinker->resources = thinker->owner->serial;
    if (!unit_id) return;
    summon = SP_SpawnAtLocationNoBirth(unit_id, thinker->owner->s.player, &thinker->s.origin2);
    if (!summon) return;
    summon->s.angle = summon->facing = thinker->owner->facing; /* as 1.29.2's: summon-spots.j, dreadlord-north */
    summon->owner = thinker->owner;
    summon->summon_ability = thinker->class_id;
    summon->s.renderfx |= RF_HIDDEN;
    summon->currentmove = NULL;
    thinker->goalentity = summon;
    thinker->damage = summon->serial;
    G_PublishSummonEvents(thinker->owner, summon);
}

static edict_t *inferno_pending_summon(edict_t const *thinker) {
    edict_t *summon = thinker->goalentity;
    if (!summon || !summon->inuse || summon->serial != thinker->damage || G_IsDeferredFree(summon)) return NULL;
    return summon;
}

static void inferno_finish_summon(edict_t *summon, edict_t const *thinker) {
    float const life = S_SpellData(thinker->class_id, (uint32_t)thinker->wait, 2);
    if (!summon || M_IsDead(summon)) return;
    if (!S_PlaceSummon(summon, &thinker->s.origin2)) {
        G_FreeEdict(summon);
        return;
    }
    if (!G_UnitHasFlag(summon, UNIT_FLAG_SCRIPT_HIDDEN)) summon->s.renderfx &= ~RF_HIDDEN;
    SAFE_CALL(summon->birth, summon);
    G_ActivateUnitFood(summon);
    SAFE_CALL(summon->stand, summon);
    if (life > 0.0f) S_SpellApplyTimedLife(summon, 1, life);
    S_UpdatePermanentImmolation(summon);
}

void inferno_think(edict_t *ent) {
    uint32_t now = G_Time();
    if (ent->freetime && now < ent->freetime) return;
    /* Fix (#2824): check base code via G_AbilityCode so custom w3a copies of AUin
     * also prepare their pending Infernal before the meteor delay (measured in 1.29.2). */
    if (G_AbilityCode(ent->class_id) == ID_DREADLORD_INFERNO) {
        if (ent->owner && ent->owner->inuse && ent->owner->serial == ent->resources && !G_IsDeferredFree(ent->owner)) {
            /* #2453: damage triggers see the pending Infernal as the source.
             * Recheck its lifetime after triggers before revealing it. */
            edict_t *pending = inferno_pending_summon(ent);
            inferno_blast(pending ? pending : ent->owner, ent->class_id, (uint32_t)ent->wait, &ent->s.origin2);
            inferno_finish_summon(inferno_pending_summon(ent), ent);
        } else {
            edict_t *pending = inferno_pending_summon(ent);
            if (pending) G_FreeEdict(pending);
        }
    } else if (ent->owner && ent->owner->inuse) {
        inferno_impact(ent->owner, ent->class_id, (uint32_t)ent->wait, &ent->s.origin2);
    }
    G_FreeEdict(ent);
}

/* DataC<=0 impacts immediately; otherwise a thinker owns the meteor delay. */
void S_InfernoLand(edict_t *caster, uint32_t code, uint32_t level, vec2_t const *point) {
    float delay;
    edict_t *thinker;
    if (!caster || !point) return;
    delay = S_SpellData(code, level, 3);
    if (delay <= 0.0f) { inferno_impact(caster, code, level, point); return; }
    /* G_Spawn is NULL with the edict table full (issue #493); this wrote through it. */
    if (!(thinker = G_Spawn())) {
        fprintf(stderr, "WC3 Inferno: no edict for %.4s; the meteor does not land\n", (cstring_t)&code);
        return;
    }
    thinker->owner = caster; thinker->class_id = code; thinker->wait = (float)level;
    thinker->s.origin2 = *point; thinker->s.origin.x = point->x; thinker->s.origin.y = point->y;
    thinker->freetime = G_Time() + (uint32_t)(delay * 1000.0f);
    thinker->think = inferno_think;
    if (G_AbilityCode(code) == ID_DREADLORD_INFERNO) inferno_prepare_summon(thinker, level);
}

/* Name=Inferno
 * Ubertip: area damage + stun on land, then summon Infernal for DataB seconds after DataC delay.
 */
BZ_SIMPLE_SPELL_PROC(AbilityInferno) {
    S_InfernoLand(caster, spell->code, S_SpellLevel(caster, spell->code), &st.point);
}

/* Rain of Chaos resolves each landing through the Inferno ability linked by DataA. */
void rain_of_chaos_think(edict_t *ent) {
    uint32_t now = G_Time(), level = (uint32_t)ent->wait, inferno = ent->damage, code = ent->class_id;
    float angle, radius;
    vec2_t loc = ent->s.origin2;
    if (!ent->owner || !ent->owner->inuse || !ent->resources) { G_FreeEdict(ent); return; }
    if (ent->freetime && now < ent->freetime) return;
    angle = ((float)G_Rand() / (float)G_RAND_MAX) * 2.0f * (float)M_PI;
    radius = sqrtf((float)G_Rand() / (float)G_RAND_MAX) * ent->collision;
    loc.x += cosf(angle) * radius; loc.y += sinf(angle) * radius;
    S_InfernoLand(ent->owner, inferno, level, &loc);
    if (!--ent->resources) { G_FreeEdict(ent); return; }
    /* Zero Dur cannot schedule the next landing; stop rather than spin every frame. */
    if (ent->velocity <= 0.0f) {
        fprintf(stderr, "WC3 Rain of Chaos: landing interval became zero for %.4s\n", (cstring_t)&code);
        G_FreeEdict(ent); return;
    }
    ent->freetime = now + (uint32_t)(ent->velocity * 1000.0f);
}

/* Unlike Rain of Fire, Rain of Chaos is not channeled: its effect owns the remaining landings after cast. */
BZ_SIMPLE_SPELL_PROC(AbilityRainOfChaos) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *thinker = G_Spawn();
    /* G_Spawn is NULL with the edict table full (issue #493); this wrote through it. */
    if (!thinker) {
        fprintf(stderr, "WC3 Rain of Chaos: no edict for %.4s; no infernals land\n", (cstring_t)&spell->code);
        return;
    }
    thinker->owner = caster; thinker->class_id = spell->code; thinker->s.origin2 = st.point;
    thinker->collision = MAX(0.0f, S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level));
    thinker->damage = S_SpellDataId(spell->code, level, 1);
    thinker->resources = (uint32_t)MAX(1.0f, S_SpellData(spell->code, level, 2));
    thinker->velocity = MAX(0.0f, S_SpellDuration(spell->code, level, false));
    thinker->wait = (float)level; thinker->think = rain_of_chaos_think;
    rain_of_chaos_think(thinker);
}

static void summon_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t unit_id = S_SpellUnitId(spell->code, level);
    uint32_t count = (uint32_t)S_SpellData(spell->code, level, 1);
    float duration = S_SpellDuration(spell->code, level, false);

    if (!caster || !unit_id || !count) return;
    FOR_LOOP(i, count) {
        edict_t *summon = summon_ability_unit(caster, spell->code, unit_id, i, count, duration);
        if (!summon) continue;
        if (!summon_magical_death(spell->code))
            G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, summon, NULL, true);
        G_RunEventsNow();
    }
}

/* Name=Summon Water Elemental
 * Ubertip="Summons a Water Elemental to fight for the caster."
 */
BZ_SIMPLE_SPELL_PROC(AbilityWaterElemental) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t unit_id = S_SpellUnitId(spell->code, level);
    uint32_t count = (uint32_t)S_SpellData(spell->code, level, 1);
    float duration = S_SpellDuration(spell->code, level, false);
    cstring_t buff = S_SpellBuffId(spell->code, level);

#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 stores the summon unit rawcode in DataA and leaves UnitID
     * empty. Its DataA number is therefore zero; later data uses DataA as
     * the summon count and puts the rawcode in UnitID. */
    if (spell->code == MAKEFOURCC('A','H','w','e') && !unit_id) {
        uint32_t const legacy_unit_id = S_SpellDataId(spell->code, level, 1);
        if (legacy_unit_id && G_UnitData(legacy_unit_id)->id == legacy_unit_id) {
            unit_id = legacy_unit_id;
            count = 1;
        }
    }
#endif
    if (!caster || !unit_id || !count) return;
    FOR_LOOP(i, count) {
        /* Fix (#3110): it stood 32 further than the row's Area, and several stood in a ring round that point. */
        edict_t *summon = S_SummonAbilityAhead(caster, spell->code, unit_id, duration);
        if (!summon) continue;
        /* Warsmash's CBuffTimedLife uses the ability's authored BuffID.
         * Open Work Work keeps BTLF as the authoritative timed-life clock (needed
         * by UnitPauseTimedLife/the timed-life bar), while this persistent
         * authored status supplies the correct buff identity/presentation for
         * Water Elemental without creating a second expiry clock. */
        if (buff && strlen(buff) >= 4) unit_addstatus(summon, buff, level);
        if (G_AbilityCode(spell->code) == ID_LAVA_SPAWN) S_LavaSpawnRegister(summon, caster, spell->code, level);
        G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, summon, NULL, true);
        G_RunEventsNow();
    }
}

/* Name=Feral Spirit
 * Ubertip="Summons Spirit Wolf companions."
 */
/* Replace only the caster's prior Feral Spirit summons before spawning the new cast. */
BZ_SIMPLE_SPELL_PROC(AbilitySpiritWolf) {
    uint32_t level, unit_id, count;
    float duration;

    if (!caster) return;
    level = S_SpellLevel(caster, spell->code);
    unit_id = S_SpellUnitId(spell->code, level);
    count = (uint32_t)S_SpellData(spell->code, level, 2);
    duration = S_SpellDuration(spell->code, level, false);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 AOsf has no UnitID or Area: its rank selects osw1-osw3,
     * DataB remains the summon count, and the wolves spawn at the caster. */
    if (spell->code == MAKEFOURCC('A','O','s','f') && !unit_id) {
        static uint32_t const legacy_wolves[] = {
            MAKEFOURCC('o','s','w','1'), MAKEFOURCC('o','s','w','2'), MAKEFOURCC('o','s','w','3')
        };
        uint32_t const rank = MIN(level, 3u) - 1;
        if (G_UnitData(legacy_wolves[rank])->id == legacy_wolves[rank]) unit_id = legacy_wolves[rank];
    }
#endif
    if (!unit_id || !count) return;

    /* Warsmash keeps the previous Feral Spirit cast as ability-owned summons:
     * recasting kills only surviving wolves from that caster's prior cast. */
    FILTER_EDICTS(unit, unit->inuse && unit->owner == caster &&
                  unit->summon_ability == spell->code && !M_IsDead(unit)) {
        if (unit->die) unit->die(unit, caster);
        else unit_die(unit, caster);
    }

    FOR_LOOP(i, count) {
        S_SummonAbilityAhead(caster, spell->code, unit_id, duration);
        G_RunEventsNow();
    }
}

static uint32_t force_of_nature_unit_id(uint32_t code, uint32_t level) {
    uint32_t unit_id = S_SpellUnitId(code, level);
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 leaves AEfn UnitID empty; the authored result is efon. */
    if (!unit_id && code == MAKEFOURCC('A','E','f','n'))
        unit_id = MAKEFOURCC('e','f','o','n');
#endif
    return unit_id;
}

static bool force_of_nature_tree(edict_t const *tree) {
    destructable_t const *destructable;
    if (!tree || !tree->inuse || tree->targtype != TARG_TREE || !G_IsDestructable(tree)) return false;
    destructable = G_GetDestructable(tree);
    return destructable && !destructable->dead && !G_UnitHasFlag(tree, UNIT_FLAG_INVULNERABLE);
}

static uint32_t force_of_nature_count_trees(vec2_t const *point, float area) {
    uint32_t count = 0;
    FILTER_EDICTS(tree, force_of_nature_tree(tree) &&
                  Vector2_distance(&tree->s.origin2, point) <= area) count++;
    return count;
}

static bool force_of_nature_validate(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level, unit_id, count;
    float area;
    vec2_t point;
    if (!caster || !spell) {
        return false;
    }
    if (st.type == SPELL_TARGET_POINT) point = st.point;
    else if (st.type == SPELL_TARGET_UNIT && st.entity && st.entity->inuse)
        point = st.entity->s.origin2;
    else {
        return false;
    }
    level = S_SpellLevel(caster, spell->code);
    unit_id = force_of_nature_unit_id(spell->code, level);
    count = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 1));
    area = MAX(0.0f, S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level));
    /* Fix (#1374): one tree in the area is enough; force_of_nature_execute makes as many Treants as trees, up to DataA.
     * The engine asked for DataA trees, and 1.29.2's rank 1 Keeper (2 Treants) cast on a lone tree for one Treant. */
    return unit_id && count && area > 0.0f && force_of_nature_count_trees(&point, area) > 0;
}

static void force_of_nature_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t unit_id = force_of_nature_unit_id(spell->code, level);
    uint32_t count = (uint32_t)MAX(0.0f, S_SpellData(spell->code, level, 1)), felled = 0;
    float const area = MAX(0.0f, S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level));
    float const duration = S_SpellDuration(spell->code, level, false);
    vec2_t point;
    if (!caster || !spell || !force_of_nature_validate(caster, st, spell) || !unit_id || !count) {
        return;
    }
    point = st.type == SPELL_TARGET_POINT ? st.point : st.entity->s.origin2;
    /* Fix (#3110): one tree fell for each Treant, which stood in its place. 1.29.2 fells every tree in the area, also
     * beyond the DataA Treants it makes, and then puts them at the point of the cast and the free spots round it
     * (summon-spots.j, treants: four trees felled for two Treants). */
    FILTER_EDICTS(tree, force_of_nature_tree(tree) && Vector2_distance(&tree->s.origin2, &point) <= area)
        if (G_KillDestructable(tree, caster)) felled++;
    FOR_LOOP(i, MIN(count, felled)) {
        edict_t *summon = S_SummonAbilityAt(caster, spell->code, unit_id, &point, duration);
        if (!summon) continue;
        if (!summon_magical_death(spell->code))
            G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_TARGET, 0, summon, NULL, true);
        G_RunEventsNow();
    }
}

/* Name=Force of Nature
 * Ubertip="Converts trees in a target area into Treants."
 * The creeps' version (ACfr) and a map's copy turn trees too, as in 1.29.2 (item-ability-units.j). Only the Hero's own
 * code did here: theirs summoned Treants beside the caster, without a tree (found by the sweep of #2995).
 */
BZ_ABILITY_PROC(CAbilityForceOfNature) {
    abilityitem_t const *spell = call ? call->item : NULL;
    /* Only a cast carries a target: the range query's number sits in the same field and was read as one, which ended
     * the game. */
    spellTarget_t target = (msg == A_VALIDATE || msg == A_EXECUTE) && call && call->target ? *call->target :
        MAKE(spellTarget_t, .type = SPELL_TARGET_NONE);
    if (msg == A_SPELL_TARGET_MODE) {
        if (call) ((abilityCall_t *)call)->spell_entity_target_mode = true;
        return true;
    }
    /* spell_approach_range dispatches with a NULL caster and seeds the
     * field from the authored Rng value. Do not pass that query through
     * generic spell handling, which expects a live unit. */
    if (msg == A_SPELL_APPROACH_RANGE) return true;
    if (msg == A_VALIDATE) return force_of_nature_validate(ent, target, spell);
    if (msg == A_EXECUTE) { force_of_nature_execute(ent, target, spell); return true; }
    return CAbilitySimpleSpell(ent, msg, call);
}

/* Spawn Spiderling, Spider, Hydra, Hydra Hatchling and Skeleton (Assp, Aspd, Aspy, Aspt, Asod): DataA units of the type
 * DataB come as their carrier dies, on its side and turned as it was. They stand beside the body, which still takes its
 * place while the spots are searched, and are neither summoned units nor timed (death-spawns.j). Fix (#3155): the five
 * were spells that read UnitID, which their rows leave out, and made nothing. */
static void spawn_at_death(edict_t *carrier, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(carrier, spell->code), type = S_SpellDataId(spell->code, level, 2);
    uint32_t const serial = carrier->serial, dead = carrier->svflags & SVF_DEADMONSTER;
    FOR_LOOP(i, (uint32_t)S_SpellData(spell->code, level, 1)) {
        carrier->svflags &= ~SVF_DEADMONSTER;
        edict_t *const unit = S_SummonQuietFacing(carrier, type, &carrier->s.origin2);
        carrier->svflags |= dead;
        if (!unit) continue;
        G_PublishSummonEvents(carrier, unit);
        G_RunEventsNow();
        if (!carrier->inuse || carrier->serial != serial) return;
    }
}

BZ_ABILITY_PROC(CAbilitySpawnSpiders) {
    if (msg == A_DEATH && call && call->item) spawn_at_death(ent, call->item);
    return CAbilityPassive(ent, msg, call);
}

/* Name=Summon Bear
 * Ubertip="Summons Misha, a powerful bear, to attack your enemies."
 */
/* Retail Summon Bear replaces the Beastmaster's previous Bear on recast (1-bear cap). */
BZ_SIMPLE_SPELL_PROC(AbilitySummonGrizzly) {
    if (caster && spell) {
        FILTER_EDICTS(unit, unit->inuse && unit->owner == caster &&
                      unit->summon_ability == spell->code && !M_IsDead(unit)) {
            if (unit->die) unit->die(unit, caster);
            else unit_die(unit, caster);
        }
    }
    summon_execute(caster, st, spell);
}
/* Name=Summon Quilbeast
 * Ubertip="Summons an angry quilbeast to fling spines at your enemies."
 */
BZ_SIMPLE_SPELL_PROC(AbilitySummonQuillbeast) { summon_execute(caster, st, spell); }
/* Name=Summon Hawk
 * Ubertip="Summons a hawk to fight for the caster."
 */
BZ_SIMPLE_SPELL_PROC(AbilitySummonWarEagle) { summon_execute(caster, st, spell); }
