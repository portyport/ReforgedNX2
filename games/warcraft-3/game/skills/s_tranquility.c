/*
 * s_tranquility.c: Tranquility (AEtq), the Keeper of the Grove's channelled heal (#3129).
 *
 * 1.29.2 heals through the buff the row names (AEtr). It is on every unit the spell reaches, and while it is, the unit
 * regains DataA / DataB life a second more than by itself, in every step of the clock: 40 a second is 0.8 in each
 * 0.02 s. The spell looks for units as it starts and every TRANQ_BEAT_MS after that, so one that walks in or out is
 * healed, or no longer healed, from the next beat on. The heal ends with the channel. Ours gave whole pulses of DataA
 * every DataB seconds from the first moment, 79 life in the two seconds in which 1.29.2 gives 51
 * (tools/parity/probes/heal-steps.j, tranquility-area.j).
 * TODO: 1.29.2 does not heal a unit any more once a map took AEtr off it with UnitRemoveAbility; here the next beat
 * lays it again.
 */
#include "s_skills.h"
#include "s_hit_clock.h"
#include "s_channel_pulse.h"

#define ID_TRANQUILITY MAKEFOURCC('A','E','t','q')
#define TRANQ_BEAT_MS 500 // ms; from one look for units to the next: one put in at 1.30 s was healed from 1.71, at 1.80 from 2.21
#define TRANQ_ETHEREAL 1.66f // times the life; what S_SpellHeal gives an ethereal unit too

/* The status a Tranquility heals `unit` through, or NULL. */
static heroabilitystatus_t *tranq_status(edict_t const *unit) {
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *slot = unit->unit_state->statuses + i;
        if (slot->level && slot->source_ability && G_AbilityCode(slot->source_ability) == ID_TRANQUILITY) return slot;
    }
    return NULL;
}

static float tranq_rate(uint32_t code, uint32_t rank) {
    float const every = S_SpellData(code, rank, 2);
    return S_SpellData(code, rank, 1) / (every > 0.0f ? every : 1.0f);
}

/* Life a second that Tranquility adds to the unit's regeneration. A banished Knight regained 1.66 times as much. */
float S_TranquilityRegen(edict_t const *unit) {
    heroabilitystatus_t const *slot = tranq_status(unit);
    if (!slot) return 0.0f;
    return tranq_rate(slot->source_ability, slot->rank) *
        (unit_hasstatusstate(unit, WC3_STATUS_STATE_ETHEREAL) ? TRANQ_ETHEREAL : 1.0f);
}

static bool tranq_reaches(edict_t *area, uint32_t rank, edict_t *unit) {
    return S_SpellIsAliveTarget(unit) && S_SpellInArea(unit, &area->s.origin2, area->collision) &&
        S_SpellAllowsAreaTargetLevel(area->class_id, rank, area->owner, unit);
}

/* The unit's regeneration changes now, between two frames as well (S_AdvanceFrameRegen). A row without a buff heals
 * through a status of the spell's own code. No dispel takes the buff: UnitRemoveBuffs left it on a Knight. */
static void tranq_lay(edict_t *area, uint32_t rank, edict_t *unit) {
    cstring_t const named = S_SpellBuffToken(S_SpellBuffId(area->class_id, rank), 0);
    float const before = G_HealthRegenRate(unit);
    unit_applystatus(unit, &MAKE(status_application_t, .buff = named ? named : GetClassName(area->class_id), .level = 1,
        .source = area, .source_ability = area->class_id, .rank = rank, .buff_flags = WC3_STATUS_BUFF_UNDISPELLABLE));
    if (level.timer_at) S_StartWardRegen(unit, before);
}

/* Off `unit` with the buff, or over to another Tranquility that reaches it: with two casts and one stopped, 1.29.2's
 * Knight kept the buff and the heal without a gap. */
static void tranq_lift(edict_t *area, edict_t *unit, heroabilitystatus_t *slot) {
    unit_removestatus(unit, slot, STATUS_REMOVE_EXPIRE);
    S_EndFrameRegen(unit);
    FILTER_EDICTS(other, other->inuse && other->think == tranquility_think && other != area &&
                  S_AreaChannelContinues(other, other->serial)) {
        uint32_t const rank = S_SpellLevel(other->owner, other->class_id);
        if (!tranq_reaches(other, rank, unit)) continue;
        tranq_lay(other, rank, unit);
        return;
    }
}

/* One beat: the buff on whom the spell reaches, off whom it no longer does, and off everyone once it is `over`. Two
 * Tranquilities do not add up: a unit keeps the one it has while that lasts. */
static void tranq_beat(edict_t *area, bool over) {
    uint32_t const rank = over ? 0 : S_SpellLevel(area->owner, area->class_id);
    FILTER_EDICTS(unit, unit->inuse && unit->unit_state && !G_IsDeferredFree(unit)) {
        heroabilitystatus_t *slot = tranq_status(unit);
        bool const ours = slot && slot->source == area && slot->source_spawn_time == area->spawn_time;
        if (!over && tranq_reaches(area, rank, unit)) {
            if (!slot) tranq_lay(area, rank, unit);
        } else if (ours) tranq_lift(area, unit, slot);
    }
}

/* freetime is the next beat or the end, whichever comes first, and spawn_time the end. s_hit_clock.c runs it at that
 * moment between two frames. */
void tranquility_think(edict_t *ent) {
    uint32_t const now = S_CastTime();
    if (!S_SpellChannelActive(ent) || now >= ent->spawn_time) {
        tranq_beat(ent, true);
        S_SpellEndAreaPresentation(ent);
        S_SpellEndChannel(ent);
        return;
    }
    if (now < ent->freetime) return;
    tranq_beat(ent, false);
    ent->freetime = MIN(now + TRANQ_BEAT_MS, ent->spawn_time);
    S_QueueFrameMove(ent);
}

/* Name=Tranquility
 * Ubertip="Causes rains of healing energy to pour down in a large area, healing friendly allied units for
 *          <AEtq,DataA1> hit points per second. Lasts <AEtq,Dur1> seconds."
 */
BZ_SIMPLE_SPELL_PROC(AbilityTranquility) {
    uint32_t const rank = S_SpellLevel(caster, spell->code);
    float const invuln = S_SpellData(spell->code, rank, 4), dur = S_SpellDuration(spell->code, rank, false);
    edict_t *area = S_SpellChannelThinker(caster, spell->code);
    area->s.origin2 = caster->s.origin2;
    area->s.origin.x = caster->s.origin.x;
    area->s.origin.y = caster->s.origin.y;
    area->collision = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, rank);
    area->spawn_time = S_CastTime() +
        (uint32_t)lroundf(1000.0f * MAX(0.1f, dur > 0.0f ? dur : S_SpellDuration(spell->code, rank, true)));
    /* Retail Tranquility grants initial invulnerability (DataD = 3.0s) on cast. */
    if (invuln > 0.0f) {
        heroabilitystatus_t *status = S_SpellApplyTimedStatus(caster, "BEtq", rank, invuln);
        if (status) {
            status->state_mask |= WC3_STATUS_STATE_INVULNERABLE;
            status->buff_flags |= WC3_STATUS_BUFF_UNDISPELLABLE;
        }
    }
    S_SpellBeginAreaPresentation(area, spell->code, rank, &area->s.origin2);
    area->think = tranquility_think;
    tranquility_think(area);
}
