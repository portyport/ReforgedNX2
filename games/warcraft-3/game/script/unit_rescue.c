#include "g_local.h"
#include "core/map_control.h"
#include "region_walk.h"

/* Units that another player rescues by coming near (SetUnitRescuable, EVENT_PLAYER_UNIT_RESCUED, EVENT_UNIT_RESCUED).
 *
 * Fix (#3175): the natives did nothing and nothing raised the events. The engine raises them alone; Blizzard.j's
 * TriggerActionUnitRescuedBJ hands the unit over. All of it as 1.29.2 did it (tools/parity/probes/rescue-events.j,
 * rescue-range.j, rescue-marks.j, docs/games/warcraft-3/rescue.md). */

#define RESCUE_RANGE 384.0f // world units; a Footman (collision 31) rescued from 414.6 with no range set, not from 415.0
#define RESCUE_LOOK 500 // ms from the mark to the first look and between looks; each unit keeps its own beat

/* One unit has one mark, for the first player it is made for. 1.29.2 ignored every later one, for another player or for
 * the same after SetUnitRescuable(u, p, false), so of a force only the first player can rescue. */
static void rescue_mark(edict_t *unit, uint32_t player) {
    if (G_GetRescue(unit)) return;
    rescue_t *rescue = G_AddRescue(unit);
    rescue->player = player, rescue->range = RESCUE_RANGE, rescue->state = RESCUE_WAITING;
    rescue->look = (level.timer_at ? level.timer_at : level.time) + RESCUE_LOOK;
}

void G_SetUnitRescuable(edict_t *unit, uint32_t player, bool rescuable) {
    if (!unit) return;
    rescue_t *rescue = G_GetRescue(unit);
    if (rescuable) rescue_mark(unit, player);
    else if (rescue && rescue->player == player && rescue->state == RESCUE_WAITING) rescue->state = RESCUE_SHUT;
}

/* A range set before the mark is lost with 1.29.2 too: there is nothing to keep it yet. */
void G_SetUnitRescueRange(edict_t *unit, float range) {
    rescue_t *rescue = unit ? G_GetRescue(unit) : NULL;
    if (rescue) rescue->range = range;
}

/* A unit made for a player whose controller is MAP_CONTROL_RESCUABLE and who grants ALLIANCE_RESCUABLE is marked as it is
 * made, for the first player with the grant. Either setting alone, or one that comes later, marks nothing. */
void G_RescueUnitMade(edict_t *unit) {
    uint32_t const owner = unit->s.player;
    if (owner >= MAX_PLAYERS || G_GetPlayerClientByNumber(owner)->jass.controller != MAP_CONTROL_RESCUABLE) return;
    FOR_LOOP(player, MAX_PLAYERS)
        if (level.alliances[owner][player] & (1u << ALLIANCE_RESCUABLE)) { rescue_mark(unit, player); return; }
}

/* The oldest unit of the player within the range, not the nearest. A paused or invisible one and a building rescue; a
 * flyer, a hidden or dead unit and one with Locust do not. */
static edict_t *rescue_rescuer(edict_t const *unit, rescue_t const *rescue) {
    edict_t *oldest = NULL;
    FOR_LOOP(i, rescue->range > 0.0f ? globals.num_edicts : 0) {
        edict_t *ent = globals.edicts + i;
        if (!ent->inuse || ent->s.player != rescue->player || ent == unit || (ent->aiflags & AI_FLYING) ||
            !G_RangeFinds(ent) || (oldest && oldest->serial < ent->serial)) continue;
        if (Vector2_distance(&unit->s.origin2, &ent->s.origin2) <= rescue->range + G_RangeEdge(ent)) oldest = ent;
    }
    return oldest;
}

static void rescue_run(edict_t *unit, rescue_t *rescue) {
    if (rescue->state == RESCUE_DONE) { G_FreeRescue(unit); return; } /* from now on it can be marked anew */
    /* The wait stands still while PauseUnit holds the unit: one paused at its mark was rescued 0.5 s after it went on. */
    if (G_UnitHasFlag(unit, UNIT_FLAG_SCRIPT_PAUSED)) { rescue->look += FRAMETIME; return; }
    if (rescue->state != RESCUE_WAITING || M_IsDead(unit) || G_IsDeferredFree(unit) ||
        (int32_t)(G_Time() - rescue->look) < 0) return;
    rescue->look += RESCUE_LOOK;
    edict_t *rescuer = rescue_rescuer(unit, rescue);
    if (!rescuer) return;
    rescue->state = RESCUE_DONE;
    /* It stays the old owner's event: a trigger that hands the unit over does not start the new owner's with it. */
    gameEvent_t *event = G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_RESCUED, rescuer);
    if (event) event->player = unit->s.player + 1;
    G_PublishEventWithSource(unit, EVENT_UNIT_RESCUED, rescuer);
}

/* The frame's looks, after the units have moved. The triggers run on the event pass. */
void G_RunRescues(void) {
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *unit = globals.edicts + i;
        if (!unit->inuse || !unit->components || !(unit->svflags & SVF_MONSTER)) continue;
        rescue_t *rescue = G_GetRescue(unit);
        if (rescue) rescue_run(unit, rescue);
    }
}
