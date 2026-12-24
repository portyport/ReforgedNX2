#include "s_skills.h"
#include "../script/region_walk.h"
#include "units/ability_ranks.h"

/* Stock Phoenix morphing uses unit objects, not a timed summon. In particular
 * neither Dispel Magic nor the generic summoned-unit limit may destroy hphx. */
#define PHOENIX_UNIT MAKEFOURCC('h','p','h','x') // rawcode; stock Phoenix unit restored when its egg hatches
#define PHOENIX_EGG MAKEFOURCC('h','p','x','e') // rawcode; stock temporary egg form during rebirth
#define PHOENIX_MORPH MAKEFOURCC('A','p','h','x') // rawcode; stock Phoenix Egg rebirth ability
#define PHOENIX_HATCH_MS 10000u // milliseconds; authored Phoenix Egg lifetime before rebirth completes
#define PHOENIX_FIRE_TICK_MS 1000u // milliseconds; authored cadence for Phoenix Fire self-damage ticks

static void phoenix_fire_impact(edict_t *missile);
static umove_t phoenix_fire_missile_move = { "stand", NULL, phoenix_fire_impact, CAbilityPhoenixFire };

static float phoenix_fire_missile_speed(uint32_t code) {
    cstring_t value = S_SpellString(code, "Missilespeed", 0);
    float speed;
    if (!value && G_AbilityCode(code) != code)
        value = S_SpellString(G_AbilityCode(code), "Missilespeed", 0);
    speed = value ? atof(value) : 0.0f;
    return speed > 0.0f ? speed : 900.0f;
}

/* Resolve a unit's Phoenix Morphing (Aphx or custom w3a alias) normal and egg
 * unit rawcodes from AbilityData DataA1 / UnitID1, falling back to stock
 * hphx/hpxe only when a minimal fixture omits those fields on stock Aphx. */
static bool phoenix_morph_types(edict_t const *ent, uint32_t *bird_out, uint32_t *egg_out) {
    abilityAliasRef_t const ref = S_ResolveAbilityAlias((edict_t *)ent, PHOENIX_MORPH);
    uint32_t bird, egg;
    if (!ref.alias) return false;
    bird = S_SpellDataId(ref.alias, ref.level, 1);
    egg = S_SpellUnitId(ref.alias, ref.level);
    if (ref.alias == PHOENIX_MORPH) {
        if (!bird) bird = PHOENIX_UNIT;
        if (!egg) egg = PHOENIX_EGG;
    }
    if (bird_out) *bird_out = bird;
    if (egg_out) *egg_out = egg;
    return bird != 0 || egg != 0;
}

static bool phoenix_egg_matches(edict_t const *egg, uint32_t unit_id) {
    uint32_t bird = 0, egg_id = 0;
    if (!egg || !egg->phoenix_hatch_ms) return false;
    if (phoenix_morph_types(egg, &bird, &egg_id)) return bird == unit_id;
    return unit_id == PHOENIX_UNIT && egg->class_id == PHOENIX_EGG;
}

/* The Blood Mage replaces an existing Phoenix with a normal unit, without
 * timed life, summon identity or summon-damage bonuses. Use the spell's UnitID
 * and each unit's Aphx DataA1/UnitID1 so custom w3u/w3a Phoenix/Egg pairs
 * follow the exact same rebirth and recast-replacement contract (1.29.2). */
void S_SummonPhoenix(edict_t *caster, uint32_t code) {
    uint32_t unit_id;
    edict_t *created;

    if (!caster || !code) return;
    unit_id = S_SpellUnitId(code, S_SpellLevel(caster, code));
    if (!unit_id) return;
    /* Recast replaces only this Blood Mage's previous Phoenix. The owner
     * pointer alone is insufficient: its edict slot may have been recycled. */
    FILTER_EDICTS(old, old->inuse && !M_IsDead(old) && old->s.player == caster->s.player &&
                  old->owner == caster &&
                  old->phoenix_owner_spawn_time == caster->spawn_time &&
                  (old->class_id == unit_id || phoenix_egg_matches(old, unit_id))) {
        /* Recast replacement is terminal; unlike combat death it must not
         * leave a second, independently hatching Phoenix Egg. */
        if (old->class_id == unit_id) old->aiflags |= AI_SCRIPT_EXPLODED;
        if (old->die) old->die(old, caster);
        else unit_die(old, caster);
    }
    vec2_t const at = S_SummonPoint(caster, code, S_SpellLevel(caster, code));
    created = S_SummonQuietFacing(caster, unit_id, &at);
    if (!created) return;
    created->phoenix_owner_spawn_time = caster->spawn_time;
    G_PublishSummonEvents(caster, created); /* 1.29.2 fires SUMMON for the Phoenix at EFFECT (#1379) */
}

BZ_ABILITY_PROC(CAbilityPhoenixMorphing) {
    uint32_t bird_id = 0, egg_id = 0;
    if (!ent) return false;
    /* Fix (#2824): previously gated on literal hphx/hpxe/Aphx, breaking custom w3u/w3a
     * Phoenix/Egg pairs. Retail 1.29.2 spawns Aphx's UnitID1 on death for any non-egg
     * carrier and hatches the egg back into Aphx's DataA1. */
    if (msg == A_DEATH && !(ent->aiflags & AI_SCRIPT_EXPLODED) &&
        phoenix_morph_types(ent, &bird_id, &egg_id) && egg_id && ent->class_id != egg_id) {
        edict_t *egg = SP_SpawnAtLocationNoBirth(egg_id, ent->s.player, &ent->s.origin2);
        if (!egg) return false;
        egg->arrival = ARRIVAL_NONE; /* 1.29.2's egg enters no region (enter-ways.j) */
        egg->owner = ent->owner;
        egg->phoenix_owner_spawn_time = ent->phoenix_owner_spawn_time;
        egg->phoenix_hatch_ms = G_Time() + PHOENIX_HATCH_MS;
        G_ActivateUnitFood(egg);
        if (egg->stand) egg->stand(egg);
        /* The Phoenix dies normally for triggers, scores and experience, but
         * its old visual must not overlap the newly created egg or yield a corpse. */
        ent->aiflags |= AI_CORPSE_UNRAISABLE | AI_CORPSE_NO_DECAY;
        ent->s.renderfx |= RF_HIDDEN;
        ent->wait = FRAMETIME / 1000.0f;
        return true;
    }
    if (msg == A_UPDATE && ent->phoenix_hatch_ms && !M_IsDead(ent) &&
        (int32_t)(G_Time() - ent->phoenix_hatch_ms) >= 0) {
        if (!phoenix_morph_types(ent, &bird_id, &egg_id) && ent->class_id == PHOENIX_EGG)
            bird_id = PHOENIX_UNIT;
        if (!bird_id || !G_TransformUnitType(ent, bird_id)) return false;
        ent->phoenix_hatch_ms = 0;
        memset(ent->phoenix_fire_next_ms, 0, sizeof(ent->phoenix_fire_next_ms));
        G_SetHealth(ent, ent->health.max_value);
        if (ent->stand) ent->stand(ent);
        return true;
    }
    return CAbilityPassive(ent, msg, call);
}

/* The shared timed-status dispatcher and source-incarnation guard handle save/load and slot reuse. */
static void phoenix_fire_burn(edict_t *target, heroabilitystatus_t *slot) {
    edict_t *source = S_SpellStatusSource(slot);
    /* The flame keeps burning until its authored duration expires, even if
     * the Phoenix has died or its edict slot has been recycled. In that case
     * apply damage without attributing it to a different unit incarnation. */
    while (unit_status_take_due_tick(slot, PHOENIX_FIRE_TICK_MS, G_Time())) {
        float const damage = S_SpellData(slot->data, slot->rank, 2);
        if (damage > 0.0f) S_SpellTickDamage(target, source, damage, TICK_PLAIN);
        if (M_IsDead(target)) break;
    }
}

/* The Phoenix Fire burn `target` still carries as this frame ends, whatever its buff is called. A naval map's cannon
 * burns for 0.01 s, which is over before another one's turn in the same frame. */
static heroabilitystatus_t *phoenix_fire_burning(edict_t *target) {
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *slot = target->unit_state->statuses + i;
        if (!slot->level || !slot->source_ability || (slot->timestamp && slot->timestamp < G_Time() + FRAMETIME)) continue;
        abilityitem_t const item = S_AbilityItem(slot->source_ability);
        if (item.ability && item.ability->proc == CAbilityPhoenixFire) return slot;
    }
    return NULL;
}

/* Fix (#3113): a unit has one burn, as in 1.29.2 (phoenix-fire.j), where every Phoenix lit one of its own here. One that
 * lasts as long as what is left or longer takes it over, with its damage and its owner, and the next tick stays where it
 * was; a shorter one leaves it. The first tick falls with the hit, not a second later, and a Hero burns for Dur like
 * anyone: 1.29.2 does not read the row's HeroDur. */
static void phoenix_fire_light(edict_t *target, edict_t *source, uint32_t code) {
    uint32_t const rank = MAX(1u, S_SpellLevel(source, code));
    float const duration = S_SpellDuration(code, rank, false);
    cstring_t buff = S_SpellBuffId(code, rank);
    heroabilitystatus_t *slot = phoenix_fire_burning(target);
    uint32_t next_tick = G_Time();
    if (duration <= 0.0f || (slot && slot->timestamp > G_Time() + (uint32_t)(duration * 1000.0f))) return;
    if (!buff) buff = "Bpxf"; /* ROC data can omit BuffID. */
    if (slot) {
        next_tick = slot->next_tick;
        if (slot->code != FS_SLKKey(buff)) unit_removestatus(target, slot, STATUS_REMOVE_REPLACED);
    }
    slot = unit_applystatus(target, &(status_application_t){
        .buff = buff, .level = rank, .duration = duration, .source_ability = code, .data = code,
        .source = source, .rank = rank, .buff_flags = WC3_STATUS_BUFF_NEGATIVE | WC3_STATUS_BUFF_MAGICAL
    });
    /* Bpxf's TargetArt burns on the target while the status lasts (unit_applystatus); a second one-shot copy of the same
     * model on every hit drew it twice. */
    if (slot) slot->next_tick = next_tick;
}

static void phoenix_fire_impact(edict_t *missile) {
    edict_t *target = S_SpellProjectileTarget(missile);
    edict_t *source = S_SpellProjectileOwner(missile);
    if (source && S_SpellIsAliveTarget(target) &&
        S_SpellIsEnemy(source, target) && S_SpellAllowsTarget(missile->class_id, source, target)) {
        float const damage = MAX(0.0f, S_SpellData(missile->class_id, missile->resources, 1));
        if (S_SpellTouch(target, source) && S_SpellDamage(target, source, damage) && !M_IsDead(target))
            phoenix_fire_light(target, source, missile->class_id);
    }
    G_FreeEdict(missile);
}

/* One Phoenix Fire instance shoots at the nearest allowed enemy in its area on each beat of its own clock. Fix (#3113):
 * a unit that burns is left alone until the burn is over, whoever lit it, as 1.29.2 does (phoenix-fire.j); it only came
 * after the others here, so a lone one took 20 every 0.5 s. Missiles in the air still land. The clock beats once per
 * cooldown, shot or not, from one cooldown after the ability came. Ours waited for a target and shot it the moment it
 * came or its burn went, up to a cooldown early. Every instance keeps a clock of its own: custom maps arm units with
 * several Apxf items, and with items that list one alias two to four times, and each of them fires. Returns false when
 * the alias has no usable level row. */
static bool phoenix_fire_shoot(edict_t *ent, uint32_t alias, uint32_t level, uint32_t *next_ms) {
    abilityLevel_t const *row = G_AbilityLevel(alias, level);
    uint32_t const now = G_Time();
    edict_t *best = NULL, *missile;
    float best_dist = 0.0f;
    if (!row || row->area <= 0.0f) return false;
    if (*next_ms && (int32_t)(now - *next_ms) < 0) return true;
    uint32_t const beat = (uint32_t)(MAX(0.05f, row->cool) * 1000.0f);
    bool const starts = !*next_ms;
    *next_ms = starts || (int32_t)(now - *next_ms - beat) >= 0 ? now + beat : *next_ms + beat;
    if (starts) return true;
    FILTER_EDICTS(target, target != ent && S_SpellIsAliveTarget(target) && S_SpellIsEnemy(ent, target)) {
        float const dx = target->s.origin2.x - ent->s.origin2.x, dy = target->s.origin2.y - ent->s.origin2.y;
        float dist;
        if (fabsf(dx) > row->area || fabsf(dy) > row->area) continue;
        dist = dx * dx + dy * dy;
        if (dist > row->area * row->area || (best && dist >= best_dist) || phoenix_fire_burning(target) ||
            !S_SpellAllowsTarget(alias, ent, target)) continue;
        best = target, best_dist = dist;
    }
    if (!best) return true;
    /* Apxf has a separate feather missile rather than consuming the Phoenix's
     * ordinary attack. The effect/caster and its travelling art are game-owned. */
    missile = S_SpawnUnitTargetSpellMissile(ent, alias, best, phoenix_fire_missile_speed(alias),
                                            &phoenix_fire_missile_move);
    if (missile) missile->resources = level; /* the impact reads its damage */
    return true;
}

typedef struct {
    edict_t *unit;
    uint32_t count; /* Phoenix Fires seen so far, each with the clock of its place */
    bool shot;
} ownFires_t;

static void phoenix_fire_try(ownFires_t *own, uint32_t code) {
    char name[5] = { 0 };
    uint32_t const alias = code ? S_EngineeringResolve(own->unit, code) : 0;
    ability_t const *ability = alias ? S_AbilityItem(alias).ability : NULL;
    memcpy(name, &code, 4);
    if (!ability || ability->proc != CAbilityPhoenixFire || own->count == MAX_ITEM_ABILITIES || !G_ActorHasSkill(own->unit, name)) return;
    uint32_t *const next = own->unit->phoenix_fire_next_ms + own->count++;
    own->shot |= phoenix_fire_shoot(own->unit, alias, G_AbilityRank(own->unit, code), next);
}

/* Fix (#3191): every Phoenix Fire of a unit's own has its clock, as in 1.29.2 (phoenix-fire.j, "two cannons": 25 each
 * second and 7 each 0.7 s). They shared one, so only the first fired. One custom map's tower lists its form twice in uabi
 * for two shots; whether 1.29.2 fires both is not measured. */
static bool phoenix_fire_own(edict_t *ent) {
    ownFires_t own = { .unit = ent };
    unitState_t const *state = ent->unit_state;
    uint32_t contained[32];
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            if (strlen(token) == 4) phoenix_fire_try(&own, FS_SLKKey(token));
        }
    }
    FOR_LOOP(i, state ? ARRAY_COUNT(state->overrides.added) : 0) phoenix_fire_try(&own, state->overrides.added[i]);
    uint32_t const count = S_SpellBookCollectContained(ent, contained, sizeof(contained) / sizeof(*contained));
    FOR_LOOP(i, count) phoenix_fire_try(&own, contained[i]);
    return own.shot;
}

BZ_ABILITY_PROC(CAbilityPhoenixFire) {
    bool shot = false;
    if (msg == A_STATUS_TICK && call && call->status.slot) {
        phoenix_fire_burn(ent, call->status.slot);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        unit_expirestatus(ent, call->status.slot);
        return true;
    }
    if (msg != A_UPDATE || !S_AuraUnitActive(ent) ||
        G_UnitHasFlag(ent, UNIT_FLAG_PAUSED) ||
        unit_hasstatusstate(ent, WC3_STATUS_STATE_STUNNED))
        return CAbilityPassive(ent, msg, call);
    shot = phoenix_fire_own(ent);
    /* Each carried item's Apxf entries fire on the item's own clocks, by their place in its abilList: an item that
     * lists an alias twice fires twice, and a cannon moved to another unit keeps its cooldown. Previously only the
     * unit's own list was read and Apxf items never fired. */
    if (G_InventoryCanUseItems(ent)) FOR_LOOP(slot, G_EffectSlots(ent)) {
        edict_t *const item = G_InventoryItem(ent, slot);
        item_t *const held = item ? G_GetItem(item) : NULL;
        cstring_t const list = held ? G_ItemAbilityList(item) : NULL;
        uint32_t index = 0;
        if (!list) continue;
        PARSE_LIST(list, token, parse_segment) {
            if (index >= MAX_ITEM_ABILITIES) break; /* the World Editor's limit; no retail item lists more */
            uint32_t const alias = strlen(token) == 4 ? FS_SLKKey(token) : 0;
            abilityitem_t const entry = alias ? S_AbilityItem(alias) : (abilityitem_t){ 0 };
            if (entry.ability && entry.ability->proc == CAbilityPhoenixFire)
                shot |= phoenix_fire_shoot(ent, alias, 1, &held->phoenix_fire_next_ms[index]);
            index++;
        }
    }
    return shot;
}
