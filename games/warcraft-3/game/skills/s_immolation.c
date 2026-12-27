/*
 * s_immolation.c - the fires that burn the units around their holder: the lit Immolation (AEim, ACim), the ones a unit
 * has for good (ANpi, Apig) and the Cloak of Flames (AIcf).
 *
 * Name=Immolation
 * Ubertip="Immolates nearby enemy units, dealing damage over time."
 * Untip="Deactivate Immolation"
 *
 * A fire is a status on its holder: its buff with the art, `next_tick` the next burn and `duration_ms` the count of its
 * steps. DataA is the damage of a burn, one a second, DataB the mana a second of the lit one, Area its reach.
 */
#include "s_skills.h"
#include "s_hit_clock.h"
#include "s_immolation.h"
#include "s_pulse_marks.h"

#define IMMOLATION_TICK_MS 1000u // milliseconds; from one burn to the next
#define IMMOLATION_FIRST_MS 10u // milliseconds; from the lighting to the first burn (input-immolation.j, fire-again.j)
#define IMMOLATION_MANA_STEPS 7u // a second; the lit one's mana goes a point at a time for the stock DataB of 7
#define LIT_STEPS (IMMOLATION_MANA_STEPS + 1u) // steps of a lit fire a second, its burn and those that take mana
#define ID_PERMANENT_IMMOLATION MAKEFOURCC('A','N','p','i')
#define ID_PIG_IMMOLATION MAKEFOURCC('A','p','i','g')
#define ID_ITEM_IMMOLATION MAKEFOURCC('A','I','c','f')

typedef enum { FIRE_LIT, FIRE_PERMANENT, FIRE_CLOAK, FIRE_KINDS } fireKind_t;

/* The buff an Immolation keeps on its holder: the one its row names, with the fire its Targetart shows, and the family's
 * own where the row has none (ROC's table has no BuffID column). Fix (#3156): every kind wore BEim, the Demon Hunter's
 * green fire. 1.29.2 (input-immolation.j) gives the Fire panda Bpig, red, and an Infernal BNpi, which shows nothing. */
static cstring_t immolation_buff(uint32_t code, uint32_t level) {
    uint32_t const family = G_AbilityCode(code);
    cstring_t const buff = S_SpellBuffId(code, level);
    return buff ? buff : family == ID_PERMANENT_IMMOLATION ? "BNpi" : family == ID_PIG_IMMOLATION ? "Bpig" : "BEim";
}

/* Which of the unit's own fires a status is, FIRE_KINDS for none. The source tells it from the same buff laid on this unit
 * by someone else's. The three kinds never share one: a cloak cannot switch off the unit's own Immolation. */
static fireKind_t fire_kind(edict_t const *unit, heroabilitystatus_t const *status) {
    bool const own = status->level && status->source_ability && status->source == unit;
    ability_t const *ability = own ? S_AbilityItem(status->source_ability).ability : NULL;
    if (ability && ability->proc == CAbilityItemImmolation) return FIRE_CLOAK;
    if (!ability || ability->proc != CAbilityImmolation) return FIRE_KINDS;
    return ability->flags & AB_PASSIVE ? FIRE_PERMANENT : FIRE_LIT;
}

bool S_IsOwnFire(edict_t const *unit, heroabilitystatus_t const *status) { return fire_kind(unit, status) != FIRE_KINDS; }

static heroabilitystatus_t *fire_status(edict_t *ent, fireKind_t kind) {
    FOR_LOOP(i, ent && ent->unit_state ? MAX_UNIT_STATUSES : 0)
        if (fire_kind(ent, ent->unit_state->statuses + i) == kind) return ent->unit_state->statuses + i;
    return NULL;
}

heroabilitystatus_t *S_ImmolationStatus(edict_t *ent, bool permanent) { return fire_status(ent, permanent ? FIRE_PERMANENT : FIRE_LIT); }

/* Fix (#3216): the first burn falls as the fire starts, not a second later. #2453: an Infernal's landing gave 50 at
 * 1.300 s and its fire's first burn at 1.310 s. */
static heroabilitystatus_t *fire_light(edict_t *ent, uint32_t code, uint32_t rank, cstring_t buff) {
    heroabilitystatus_t *status = unit_applystatus(ent, &MAKE(status_application_t, .buff = buff, .level = 1,
        .source_ability = code, .data = code, .source = ent, .rank = rank, .buff_flags = WC3_STATUS_BUFF_TARGET_ART));
    if (!status) return NULL;
    status->next_tick = S_CastTime() + IMMOLATION_FIRST_MS;
    S_QueueFrameFire(ent); /* one that a timer lights may burn before this frame is over */
    return status;
}

/* The row of a Cloak of Flames allows mechanical units, which the others' leave out. */
static bool fire_reaches(edict_t *ent, edict_t *target, uint32_t code, fireKind_t kind) {
    if (target == ent || !S_SpellIsAliveTarget(target)) return false;
    if (kind == FIRE_CLOAK) return S_SpellAllowsAreaTarget(code, ent, target);
    if (!S_SpellHurtsSide(code, ent, target) || G_UnitTargetType(target) != TARG_GROUND) return false;
    return kind == FIRE_PERMANENT || (!G_UnitIsStructure(target) && !G_UnitIsMechanical(target));
}

/* One burn. False when the fire is out after it: its damage's triggers can kill the holder or take the buff away. */
static bool fire_burn(edict_t *ent, heroabilitystatus_t *status, fireKind_t kind, bool first) {
    uint32_t const code = status->source_ability, rank = status->rank;
    uint32_t const buff = status->code, instance = status->instance_id, serial = ent->serial;
    abilityLevel_t const *row = G_AbilityLevel(code, rank);
    float const damage = row->data[0].number, area = row->area;
    if (damage <= 0.0f || area <= 0.0f) return true;
    pulseHit_t const hit = { .source = ent, .buff = buff, .rank = rank, .ms = IMMOLATION_TICK_MS, .kind = PULSE_IMMOLATION,
                             .damage = damage, .first = first };
    FILTER_EDICTS(target, fire_reaches(ent, target, code, kind) &&
                  Vector2_distance(&target->s.origin2, &ent->s.origin2) <= area) {
        uint32_t const victim = target->serial;
        /* The buff's Specialart burns each unit the pulse damages, as 1.29.2 shows (issue #607). */
        if (S_PulseDamage(target, &hit) && target->inuse && target->serial == victim && !G_IsDeferredFree(target))
            G_SpawnBuffSpecialArt(buff, target);
        if (!ent->inuse || ent->serial != serial || G_IsDeferredFree(ent) || M_IsDead(ent) || !status->level ||
            status->code != buff || status->instance_id != instance) return false;
    }
    return true;
}

/* Whether the fire's next step is due. A holder that was hidden or in a Cyclone goes on from there: ours dealt every burn
 * it had missed at once. */
static bool fire_due(heroabilitystatus_t *status) {
    int32_t const late = (int32_t)(S_CastTime() - status->next_tick);
    if (late >= (int32_t)IMMOLATION_TICK_MS) status->next_tick = S_CastTime();
    return late >= 0;
}

/* The burns that are due of a fire that needs no mana. */
static void fire_run(edict_t *ent, heroabilitystatus_t *status, fireKind_t kind) {
    while (fire_due(status)) {
        bool const first = !status->duration_ms;
        status->duration_ms = 1, status->next_tick += IMMOLATION_TICK_MS; /* before the damage, whose triggers can end it */
        if (!fire_burn(ent, status, kind, first)) return;
    }
}

/* When step `step` of a lit fire falls, in milliseconds from its lighting. Each second has a burn and then the seven steps
 * that take its mana. */
static uint32_t lit_step_ms(uint32_t step) {
    uint32_t const part = step % LIT_STEPS, second = step / LIT_STEPS * IMMOLATION_TICK_MS;
    return second + (part ? (part * IMMOLATION_TICK_MS + IMMOLATION_MANA_STEPS - 1) / IMMOLATION_MANA_STEPS : IMMOLATION_FIRST_MS);
}

/* The lit fire burns once a second, whatever its mana costs: a step count that followed DataB changed the damage of a map's
 * own rate and never burned at 0. `burns` is false beside a permanent fire: one Immolation at a time burns a unit in
 * 1.29.2, so the lit one only drains mana. */
static void lit_fire_run(edict_t *ent, heroabilitystatus_t *status, bool burns) {
    while (fire_due(status)) {
        uint32_t const step = status->duration_ms++;
        float const mana = G_AbilityLevel(status->source_ability, status->rank)->data[1].number;
        status->next_tick += lit_step_ms(step + 1) - lit_step_ms(step);
        if (step % LIT_STEPS == 0) {
            if (burns && !fire_burn(ent, status, FIRE_LIT, !step)) return;
            continue;
        }
        if (mana <= 0.0f) continue;
        ent->mana.value = MAX(0.0f, ent->mana.value - mana / IMMOLATION_MANA_STEPS);
        G_InvalidateUnitInfoPanel(ent);
        if (ent->mana.value > 0.0f) continue;
        unit_removestatus(ent, status, STATUS_REMOVE_SCRIPT);
        G_InvalidateUnitCommands(ent);
        return;
    }
}

/* The unit's Immolation without a button. Rows can be authored as standalone passive IDs whose code= points to
 * themselves; the shared alias resolver treats those as their own family, so concrete ownership is asked too. */
static abilityAliasRef_t permanent_fire(edict_t *ent) {
    abilityAliasRef_t passive = S_ResolveAbilityAlias(ent, ID_PERMANENT_IMMOLATION);
    if (!passive.alias) passive = S_ResolveAbilityAlias(ent, ID_PIG_IMMOLATION);
    if (!passive.alias && G_ActorHasSkill(ent, "ANpi")) passive = (abilityAliasRef_t){ .alias = ID_PERMANENT_IMMOLATION, .level = 1 };
    if (!passive.alias && G_ActorHasSkill(ent, "Apig")) passive = (abilityAliasRef_t){ .alias = ID_PIG_IMMOLATION, .level = 1 };
    return passive;
}

/* A permanent Immolation needs no click, no mana and no order: owning the ability lights it. True while it burns. */
bool S_UpdatePermanentImmolation(edict_t *ent) {
    if (!ent || !ent->unit_state || !S_AuraUnitActive(ent)) return false;
    abilityAliasRef_t const passive = permanent_fire(ent);
    /* A Cloak of Flames whose row is coded as ANpi burns by itself (CAbilityItemImmolation). */
    ability_t const *ability = S_AbilityItem(passive.alias).ability;
    if (!ability || ability->proc != CAbilityImmolation || G_UnitHasFlag(ent, UNIT_FLAG_FIRE_OUT)) return false;
    cstring_t const buff = immolation_buff(passive.alias, passive.level);
    heroabilitystatus_t *status = fire_status(ent, FIRE_PERMANENT);
    if (status && status->code != FS_SLKKey(buff)) {
        unit_removestatus(ent, status, STATUS_REMOVE_SCRIPT);
        status = NULL;
    }
    if (!status) status = fire_light(ent, passive.alias, passive.level, buff);
    if (!status) return true;
    /* A custom map may change ability rank while the passive is running. */
    status->data = status->source_ability = passive.alias, status->rank = passive.level;
    fire_run(ent, status, FIRE_PERMANENT);
    return true;
}

/* The Cloak of Flames `unit` carries, or its AIcf of its own, 0 for none. Several cloaks are one fire; whether they are in
 * 1.29.2 is not measured. */
static uint32_t cloak_ability(edict_t *unit, edict_t const *exclude) {
    if (!unit || !unit->unit_state) return 0;
    if (unit->inventory && G_InventoryCanUseItems(unit)) FOR_LOOP(i, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem(unit, i);
        cstring_t const list = item && item != exclude ? G_ItemAbilityList(item) : NULL;
        if (!list) continue;
        PARSE_LIST(list, token, parse_segment) {
            uint32_t const code = strlen(token) == 4 ? FS_SLKKey(token) : 0;
            ability_t const *ability = code ? S_AbilityItem(code).ability : NULL;
            if (ability && ability->proc == CAbilityItemImmolation) return code;
        }
    }
    return G_ActorHasSkill(unit, "AIcf") ? ID_ITEM_IMMOLATION : 0;
}

static void cloak_update(edict_t *unit, edict_t const *excluded, bool burns) {
    uint32_t const code = cloak_ability(unit, excluded);
    heroabilitystatus_t *status = fire_status(unit, FIRE_CLOAK);
    if (!unit || !unit->unit_state) return;
    if (!code) G_SetUnitFlag(unit, UNIT_FLAG_CLOAK_OUT, false);
    if (!code || M_IsDead(unit)) {
        if (status) unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
        return;
    }
    cstring_t const buff = S_SpellBuffId(code, 1);
    if (G_UnitHasFlag(unit, UNIT_FLAG_CLOAK_OUT) || !buff || strlen(buff) < 4) return;
    if (status && status->code != FS_SLKKey(buff)) {
        unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
        status = NULL;
    }
    if (!status) status = fire_light(unit, code, 1, buff);
    if (!status) return;
    status->data = status->source_ability = code;
    if (burns && S_AuraUnitActive(unit)) fire_run(unit, status, FIRE_CLOAK);
}

BZ_ABILITY_PROC(CAbilityItemImmolation) {
    switch (msg) {
    case A_ITEM_ADD:
    case A_ENABLE:
        G_SetUnitFlag(ent, UNIT_FLAG_CLOAK_OUT, false);
        cloak_update(ent, NULL, false);
        return true;
    case A_ITEM_REMOVE:
        cloak_update(ent, call ? call->source_item : NULL, false);
        return true;
    case A_DISABLE:
        cloak_update(ent, NULL, false);
        return true;
    case A_UPDATE:
        if (ent && ent->unit_state) cloak_update(ent, NULL, true);
        return true;
    default:
        return CAbilityPassive(ent, msg, call);
    }
}

/* A click or its order lights the toggled one or puts it out. Lighting it is an instant cast (AB_INSTANT, #1381): the
 * cast paid the cost before this effect, as 1.29.2's FINISH read it spent. */
static void lit_fire_toggle(edict_t *ent, uint32_t code) {
    heroabilitystatus_t *status = fire_status(ent, FIRE_LIT);
    uint32_t const level = MAX(1u, S_SpellLevel(ent, code));
    if (status) unit_removestatus(ent, status, STATUS_REMOVE_SCRIPT);
    else if (!fire_light(ent, code, level, immolation_buff(code, level))) return;
    G_InvalidateUnitInfoPanel(ent);
    G_InvalidateUnitCommands(ent);
}

/* A permanent one that comes burns from that moment, whatever a script did to the one before; one that goes takes its
 * buff along. False for the toggled one. */
static bool permanent_fire_switched(edict_t *ent, abilityCall_t const *call, bool on) {
    heroabilitystatus_t *const status = fire_status(ent, FIRE_PERMANENT);
    if (!call || !call->item || !call->item->ability || !(call->item->ability->flags & AB_PASSIVE)) return false;
    G_SetUnitFlag(ent, UNIT_FLAG_FIRE_OUT, false);
    if (!on && status) unit_removestatus(ent, status, STATUS_REMOVE_SCRIPT);
    S_UpdatePermanentImmolation(ent);
    return true;
}

/* The unit's own two: a permanent one, and the lit one, which burns nobody beside it. */
static void own_fires_run(edict_t *ent) {
    bool const permanent = S_UpdatePermanentImmolation(ent);
    if (!ent || !ent->inuse || !ent->unit_state || !S_AuraUnitActive(ent)) return;
    heroabilitystatus_t *const status = fire_status(ent, FIRE_LIT);
    if (status) lit_fire_run(ent, status, !permanent);
}

/* When in this frame the next step of the unit's fires falls, one before the timer that runs now left out. Burns fall
 * between the script's timers, as an Infernal's first one did (#2453). */
bool S_FireDeadline(edict_t *ent, uint64_t *remaining) {
    uint32_t left = UINT32_MAX, used = ent->inuse ? unit_status_occupied_mask(ent->unit_state) : 0;
    for (; used; used &= used - 1) {
        heroabilitystatus_t const *status = ent->unit_state->statuses + __builtin_ctz(used);
        uint32_t const age = G_Time() - status->next_tick;
        if (!status->level || !status->next_tick || age >= FRAMETIME || !S_IsOwnFire(ent, status)) continue;
        if (level.timer_at && (int32_t)(status->next_tick - level.timer_at) < 0) continue;
        if (left == UINT32_MAX || age > left) left = age;
    }
    *remaining = left * TIMER_TICKS_PER_MS;
    return left != UINT32_MAX;
}

void S_FireStep(edict_t *ent) {
    if (!S_AuraUnitActive(ent)) return;
    own_fires_run(ent);
    if (ent->inuse && ent->unit_state) cloak_update(ent, NULL, true);
}

BZ_ABILITY_PROC(CAbilityImmolation) {
    uint32_t const code = call && call->item ? call->item->code : 0;
    switch (msg) {
    case A_TOGGLE_ON:
        return fire_status(ent, FIRE_LIT) != NULL;
    case A_UPDATE:
        own_fires_run(ent);
        return true;
    case A_ENABLE:
    case A_DISABLE:
        return permanent_fire_switched(ent, call, msg == A_ENABLE) || CAbilitySimpleSpell(ent, msg, call);
    case A_EXECUTE:
        if (code && ent && ent->unit_state) lit_fire_toggle(ent, code);
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* UnitRemoveBuffs and UnitRemoveAbility put a unit's fires out at once, `buff` one of them and 0 all, and no order tells
 * of it. Fix (#3216): the lit one was left burning, and a permanent one or a cloak's came back at the next update. In
 * 1.29.2 it stays out until S_RelightFire's moments (fire-back.j, fire-return.j). */
bool S_PutOutFire(edict_t *unit, uint32_t buff) {
    static uint32_t const flags[FIRE_KINDS] = { 0, UNIT_FLAG_FIRE_OUT, UNIT_FLAG_CLOAK_OUT };
    bool out = false;
    FOR_LOOP(kind, FIRE_KINDS) {
        heroabilitystatus_t *const status = fire_status(unit, (fireKind_t)kind);
        if (!status || (buff && status->code != buff)) continue;
        unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
        G_SetUnitFlag(unit, flags[kind], true);
        level.fires_out = level.fires_out || flags[kind];
        out = true;
    }
    if (out) G_InvalidateUnitInfoPanel(unit), G_InvalidateUnitCommands(unit);
    return out;
}

/* Lights again what a script put out on `unit`. */
void S_RelightFire(edict_t *unit) {
    if (!G_UnitHasFlag(unit, UNIT_FLAG_FIRE_OUT | UNIT_FLAG_CLOAK_OUT)) return;
    G_SetUnitFlag(unit, UNIT_FLAG_FIRE_OUT | UNIT_FLAG_CLOAK_OUT, false);
    S_UpdatePermanentImmolation(unit);
    cloak_update(unit, NULL, false);
}

/* 1.29.2 looks through a player's abilities again whenever a unit of theirs comes, dies, goes or changes its owner and
 * whenever a research is set, and lights every fire that is out (fire-return.j). level.fires_out keeps the common case,
 * no fire put out anywhere, free of the pass over the entities. */
void S_RelightFires(uint32_t player) {
    bool out = false;
    if (!level.fires_out) return;
    FILTER_EDICTS(unit, unit->inuse && G_UnitHasFlag(unit, UNIT_FLAG_FIRE_OUT | UNIT_FLAG_CLOAK_OUT)) {
        if (unit->s.player == player && !M_IsDead(unit)) S_RelightFire(unit);
        else out = true;
    }
    level.fires_out = out;
}
