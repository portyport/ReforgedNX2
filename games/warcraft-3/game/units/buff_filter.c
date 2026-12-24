/*
 * buff_filter.c - the buffs that UnitCountBuffsEx and UnitHasBuffsEx count and that UnitRemoveBuffs, UnitRemoveBuffsEx and
 * UnitRemoveAbility take away.
 *
 * All of them read the same seven questions. 1.29.2 was asked with a timed life, Inner Fire, Slow and the four fires of
 * Immolation under every filter (tools/parity/probes/life-filters.j, fire-filters.j, life-removal.j, #3216).
 */

#include "skills/s_skills.h"
#include "skills/s_immolation.h"
#include "script/unit_state_death.h"
#include "units/buff_filter.h"

/* Whether `status` answers to the filter. A side or a kind nobody asked for counts every one, and a filter that names both
 * kinds finds nothing, for a buff has one at most. A timed life and the unit's own fires are positive buffs of neither
 * kind that no automatic dispel reaches; a timed life answers only to a filter that asks for it. Ours counted nothing but
 * timed lives with that option, and with no kind given it took nothing away. */
static bool filter_takes(edict_t const *unit, heroabilitystatus_t const *status, buffFilter_t const *filter) {
    bool const life = S_StatusIsTimedLife(status);
    uint32_t const side = life || S_IsOwnFire(unit, status) ? WC3_STATUS_BUFF_POSITIVE : unit_status_side(status);
    if (life && !filter->timed_life) return false;
    if (filter->auto_dispel && !unit_status_can_magic_dispel(status)) return false;
    if (filter->sides && side && !(filter->sides & side)) return false;
    return (status->buff_flags & filter->kinds) == filter->kinds;
}

/* Auras are outside both spell kinds and out of an automatic dispel's reach (#2044). */
static bool filter_takes_auras(buffFilter_t const *filter) { return filter->aura && !filter->kinds && !filter->auto_dispel; }

static bool status_runs(heroabilitystatus_t const *status) {
    return status->level && (!status->timestamp || status->timestamp > G_Time());
}

int32_t G_CountBuffs(edict_t *unit, buffFilter_t const *filter) {
    bool const auras = unit && filter_takes_auras(filter);
    int32_t count = 0;
    if (auras && filter->sides != WC3_STATUS_BUFF_NEGATIVE) count += S_CountAuraBuffs(unit, true);
    if (auras && filter->sides != WC3_STATUS_BUFF_POSITIVE) count += S_CountAuraBuffs(unit, false);
    FOR_LOOP(i, unit && unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t const *status = unit->unit_state->statuses + i;
        if (status_runs(status) && filter_takes(unit, status, filter)) count++;
    }
    return count;
}

/* The statuses of a filter that a script may take: those with a clear side that a dispel could end. An unknown or a mixed
 * side stays, and so does a status without an end, whose owner takes it back itself. */
static bool filter_removes(edict_t const *unit, heroabilitystatus_t const *status, buffFilter_t const *filter) {
    uint32_t const side = unit_status_side(status);
    return unit_status_can_dispel(status) && (side == WC3_STATUS_BUFF_POSITIVE || side == WC3_STATUS_BUFF_NEGATIVE) &&
           filter_takes(unit, status, filter);
}

/* A removal takes nothing unless a side is asked for. The timed life goes last: it takes the unit with it. */
void G_RemoveBuffs(edict_t *unit, buffFilter_t const *filter) {
    bool changed = false, life = false, fire = false;
    if (!unit || !filter->sides) return;
    FOR_LOOP(i, unit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *status = unit->unit_state->statuses + i;
        if (!status_runs(status)) continue;
        if (S_StatusIsTimedLife(status)) life = life || filter_takes(unit, status, filter);
        else if (S_IsOwnFire(unit, status)) fire = fire || filter_takes(unit, status, filter);
        else if (filter_removes(unit, status, filter)) {
            unit_removestatus_deferred(unit, status, STATUS_REMOVE_SCRIPT);
            changed = true;
        }
    }
    if (changed) unit_refreshstatusflags(unit), G_InvalidateUnitInfoPanel(unit);
    if (fire) S_PutOutFire(unit, 0);
    if (filter_takes_auras(filter) && (filter->sides & WC3_STATUS_BUFF_POSITIVE)) S_RemoveAuraBuffs(unit, true);
    if (filter_takes_auras(filter) && (filter->sides & WC3_STATUS_BUFF_NEGATIVE)) S_RemoveAuraBuffs(unit, false);
    if (life) G_TakeTimedLife(unit);
}

/* The unit's status that 1.29.2 calls `buff`: one of that code, or one shown as it. The engine's stun is Bstu and
 * shows as BPSE; matching the code alone left GetUnitAbilityLevel(u, 'BPSE') at 0 on a stun and made
 * UnitRemoveAbility(u, 'BPSE') remove nothing, where 1.29.2 frees the unit (#1785, stun-bpse.j). */
heroabilitystatus_t *G_UnitBuff(edict_t *unit, uint32_t buff) {
    /* #2453: the internal stun is neither readable nor removable as Bstu. */
    if (!unit || !unit->unit_state || buff == MAKEFOURCC('B','s','t','u')) return NULL;
    heroabilitystatus_t *status = unit_findstatus(unit, buff);
    /* Fix: rawcode 0 names no buff; a status that shows none (G_UnitStatusBuffCode 0) matched it, so
     * GetUnitAbilityLevel(u, 0) read 1 and UnitRemoveAbility(u, 0) took that status off (hero-morphs.j). */
    FOR_LOOP(i, !status && buff ? MAX_UNIT_STATUSES : 0)
        if (G_UnitStatusBuffCode(unit->unit_state->statuses + i) == buff) return unit->unit_state->statuses + i;
    return status;
}

bool G_RemoveUnitBuff(edict_t *unit, uint32_t buff) {
    if (buff && S_PutOutFire(unit, buff)) return true;
    heroabilitystatus_t *status = G_UnitBuff(unit, buff);
    if (!status) return false;
    if (S_StatusIsTimedLife(status)) G_TakeTimedLife(unit);
    else unit_removestatus(unit, status, STATUS_REMOVE_SCRIPT);
    return true;
}

/* 1.29.2 kills a unit whose timed life is taken away, inside the call and whatever took it (life-removal-end.j). Fix
 * (#3216): UnitRemoveBuffs passed it by, and UnitRemoveAbility(u, 'BTLF') let the unit live for good. */
bool G_TakeTimedLife(edict_t *unit) {
    uint32_t const start = level.events.write;
    if (!S_SpellRemoveTimedLife(unit)) return false;
    S_ExpireTimedLife(unit);
    G_RunJassUnitDeathEventsNow(unit, start);
    return true;
}
