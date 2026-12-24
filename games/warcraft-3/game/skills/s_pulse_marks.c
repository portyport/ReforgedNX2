/*
 * s_pulse_marks.c - the buff that repeated area damage leaves on each unit it hits (#3114, #3202).
 *
 * 1.29.2 lays it for the time until the source's next pulse, and as long as it lies no other source of its kind hurts the
 * unit (pulse-stack.j, pulse-ranks.j): two Demon Hunters burn it as one, and so do two Blizzards, Flame Strikes, Rains of
 * Fire or Earthquakes. The first source keeps the unit. A stronger one takes the mark over with the pulse that finds it,
 * without damage, and hurts the unit from its next pulse on. A paused unit keeps every mark, so its own source spares it
 * too (held-area.j, held-beats.j). Ours let every source hit. (docs/games/warcraft-3/status-effects.md)
 */
#include "s_skills.h"
#include "s_pulse_marks.h"

/* Immolation, Lightning Shield and Bladestorm leave the carrier's own buff on the units they hit. Here that code means
 * that the unit burns or spins itself, so a victim's is the same code with a small first letter: the private `bEim`. */
#define PULSE_MARK(BUFF) ((BUFF) | 0x20u)

/* What a mark on the unit does to a pulse: nothing, for its own source's; it gives way to a stronger source; or it keeps
 * the pulse away. */
typedef enum { MARK_HITS, MARK_YIELDS, MARK_SPARES } markVerdict_t;

static bool mark_lies(heroabilitystatus_t const *status) { return status && status->level && status->timestamp > G_Time(); }

static markVerdict_t mark_verdict(edict_t const *target, heroabilitystatus_t const *mark, edict_t const *source, uint32_t rank) {
    if (!mark_lies(mark)) return MARK_HITS;
    if (S_BuffTimeStands(target)) return MARK_SPARES;
    if (source && mark->source == source && mark->source_spawn_time == source->spawn_time) return MARK_HITS;
    return mark->rank < rank ? MARK_YIELDS : MARK_SPARES;
}

/* A mark of a kind keeps the kind in its data, whatever the buff: a Cloak of Flames spares what a Demon Hunter burns. */
static heroabilitystatus_t *kind_mark(edict_t *target, pulseKind_t kind) {
    FOR_LOOP(i, target->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = target->unit_state->statuses + i;
        if (mark_lies(status) && (status->code & 0xFFu) == 'b' && status->data == (uint32_t)kind) return status;
    }
    return NULL;
}

/* One millisecond longer than the interval: of two sources that pulse in one frame, the one that has the unit keeps it. */
static void lay_kind_mark(edict_t *target, pulseHit_t const *hit) {
    char code[5] = { 0 };
    uint32_t const mark = PULSE_MARK(hit->buff);
    if (!target->inuse || G_IsDeferredFree(target) || M_IsDead(target)) return;
    memcpy(code, &mark, sizeof(mark));
    unit_applystatus(target, &MAKE(status_application_t, .buff = code, .level = 1, .duration = (float)(hit->ms + 1u) / 1000.0f,
        .buff_flags = WC3_STATUS_BUFF_UNDISPELLABLE, .data = hit->kind, .source = hit->source, .rank = hit->rank));
}

/* One hit of an Immolation, a Bladestorm or a Lightning Shield, true if it hurt the unit. */
bool S_PulseDamage(edict_t *target, pulseHit_t const *hit) {
    uint32_t const serial = target->serial;
    heroabilitystatus_t *const mark = kind_mark(target, hit->kind);
    markVerdict_t const verdict = mark_verdict(target, mark, hit->source, hit->rank);
    /* A fire lit again within a second of its last burn does not burn that unit at once, but a second later: the mark of
     * the burn before it went out still lies there (fire-again.j). */
    if (verdict == MARK_SPARES || (verdict == MARK_HITS && mark && hit->first)) return false;
    if (verdict == MARK_YIELDS) {
        unit_removestatus(target, mark, STATUS_REMOVE_REPLACED);
        lay_kind_mark(target, hit);
        return false;
    }
    if (!(hit->ultimate ? S_SpellDamageUltimate(target, hit->source, hit->damage, false) : S_SpellDamage(target, hit->source, hit->damage)))
        return false;
    if (target->serial == serial) lay_kind_mark(target, hit);
    return true;
}

/* GetUnitAbilityLevel answers 1 on a victim for the carrier's buff (held-beats.j). */
bool S_UnitHasPulseMark(edict_t const *unit, uint32_t buff) { return S_UnitHasStatus(unit, PULSE_MARK(buff)); }

/* Whether a wave hurts `target`. Its mark is a buff of its own row, Blizzard's BHbz, and lies before the damage, whose
 * triggers see it (#1786). */
bool S_WaveLands(edict_t *target, waveHit_t const *hit) {
    heroabilitystatus_t *mark = hit->buff ? unit_findstatus(target, FS_SLKKey(hit->buff)) : NULL;
    markVerdict_t const verdict = mark_verdict(target, mark, hit->wave, hit->rank);
    if (verdict == MARK_SPARES) return false;
    mark = hit->buff && hit->secs > 0.0f ? S_SpellApplyTimedStatus(target, hit->buff, hit->rank, hit->secs) : NULL;
    if (mark) mark->source = hit->wave, mark->source_spawn_time = hit->wave->spawn_time, mark->rank = hit->rank;
    return verdict == MARK_HITS;
}
