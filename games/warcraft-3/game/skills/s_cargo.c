#include <float.h>

#include "s_skills.h"
#include "hud/command_card_refresh.h"
#include "s_cargo_turn.h"
#include "s_cargo_query.h"
#include "s_cargo_load.h"
#include "s_graveyard.h"
#include "units/corpse_decay.h"

static void cargo_unload_all(edict_t *transport);
static umove_t cargo_move_unload = { "stand", cargo_unload_all, NULL, CAbilityCargoDrop };
static bool cargo_unload_move_arrive(edict_t *, abilityCall_t const *);

BZ_ABILITY_PROC(CAbilityCargoDrop);

static uint32_t cargo_actor_ability_alias(edict_t *ent, uint32_t base_code) {
    return S_CargoActorAbilityAlias(ent, base_code);
}

static uint32_t cargo_living_hold_alias(edict_t *transport) {
    return S_CargoLivingHoldAlias(transport);
}

static uint32_t cargo_hold_alias(edict_t *transport) {
    return S_CargoHoldAlias(transport);
}

/* Does `unit` fit into the seats that are free? A large unit asks for several, and one without a size never fits. The
 * list's own end counts too: a passenger that turned into a type without a size takes no seat but keeps its entry. */
static bool cargo_has_room(edict_t *transport, edict_t const *unit) {
    cargo_t const *hold = G_GetCargo(transport);
    uint32_t const seats = S_CargoSeats(unit);
    return seats && (!hold || hold->count < MAX_CARGO) &&
           S_CargoSeatsTaken(transport) + seats <= S_CargoCapacity(transport);
}

/* Cargo Hold is a passive capability row; load/drop commands own interaction. */
BZ_ABILITY_PROC(CAbilityCargoHold) {
    return CAbilityPassive(ent, msg, call);
}

/* Identify Entangled Mines so their cargo count can drive the authored model animation. */
static bool cargo_is_entangled_mine(edict_t *transport) {
    return cargo_actor_ability_alias(transport, MAKEFOURCC('A','e','g','m')) != 0;
}

/* Map the occupied Wisp count to the Required Animation Name used by the mine model. */
static cstring_t cargo_count_animation_tag(uint32_t count) {
    static cstring_t const tags[] = { NULL, "first", "second", "third", "fourth", "fifth" };
    return count < sizeof(tags) / sizeof(tags[0]) ? tags[count] : NULL;
}

/* Replace the previous cargo-count animation tag after a Wisp enters or leaves. */
static void cargo_update_entangled_animation(edict_t *transport, uint32_t old_count) {
    cstring_t old_tag, new_tag;

    if (!transport || !cargo_is_entangled_mine(transport)) return;
    old_tag = cargo_count_animation_tag(old_count);
    new_tag = cargo_count_animation_tag(G_GetCargo(transport)->count);
    if (old_tag) G_AddUnitAnimationProperties(transport, old_tag, false);
    if (new_tag) G_AddUnitAnimationProperties(transport, new_tag, true);
}

bool S_CargoAttacksEnabled(edict_t const *ent) {
    cargo_t const *hold;
    if (!ent) return false;
    if (!S_CargoIsBurrow((edict_t *)ent)) return true;
    hold = G_GetCargo(ent);
    return hold && hold->count > 0 && !hold->muted;
}

static void cargo_update_burrow_attacks(edict_t *transport) {
    UnitWeapons_t const *weapons;
    float divisor;

    if (!transport || !S_CargoIsBurrow(transport)) return;
    weapons = G_UnitWeapons(transport->class_id);
    if (!weapons) return;
    float const old = transport->unit_state->attack1.cooldown;
    /* Retail 1.29.2 Orc Burrow (cool1=4.0) scales as cool / (1 + N):
     * 1->2.00s, 2->1.33s, 3->1.00s, 4->0.80s (previously used 2^N, which
     * yielded 0.25s at 4 Peons and left the scaled cooldown stale when emptied).
     * N is the seats taken, not the Peons: a map's Peon of two seats counts twice (#3311, burrow-seats.j). */
    divisor = (float)(1u + S_CargoSeatsTaken(transport));
    if (weapons->attack1.cooldown > 0.0f)
        transport->unit_state->attack1.cooldown = weapons->attack1.cooldown / divisor;
    if (weapons->attack2.cooldown > 0.0f)
        transport->unit_state->attack2.cooldown = weapons->attack2.cooldown / divisor;
    /* The cooldown that runs already changes with it (#3280). */
    if (old > 0.0f) S_AttackCooldownScaled(transport, transport->unit_state->attack1.cooldown / old);
}

void S_CargoInitUnit(edict_t *unit) {
    cargo_t *hold = G_GetCargo(unit);
    if (!unit) return;
    /* Empty Burrows retain authored weapon data for HUD/upgrades but combat
     * gates attacks through S_CargoAttacksEnabled(). */
    if (hold && hold->count > 0) cargo_update_burrow_attacks(unit);
    if (cargo_is_entangled_mine(unit) && hold && hold->count > 0)
        cargo_update_entangled_animation(unit, 0);
}

/* Fix (#3073): nothing raised the load events, so no script heard of a passenger. 1.29.2 raises them for the unit that
 * is taken, for its owner and then for the unit itself, from every hold: transports, Burrows, Entangled Gold Mines, the
 * corpses of a Meat Wagon or Exhume and Devour's stomach (load-events.j). The holder is GetTransportUnit. */
void S_CargoPublishLoaded(edict_t *unit, edict_t *holder) {
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_LOADED, holder);
    G_PublishEventWithSource(unit, EVENT_UNIT_LOADED, holder);
}

static void cargo_add_unit(edict_t *transport, edict_t *unit) {
    uint32_t old_count;

    if (!transport || !unit || !cargo_has_room(transport, unit)) return;
    cargo_t *hold = G_AddCargo(transport);
    old_count = hold->count;
    /* Fix (#3311): 1.29.2 gives a Burrow its attack when one seat is taken and takes it away when none is. A first
     * Peon of several seats skips the former and not the latter, so the Burrow has no attack, nor ever after. */
    if (!old_count && S_CargoSeats(unit) > 1) hold->muted = true;
    hold->units[hold->count++] = unit;
    if (!old_count && cargo_is_entangled_mine(transport))
        S_EntangledMineStartIncome(transport);
    G_ClearUnitOrderQueue(unit);
    unit->goalentity = NULL;
    unit->orders->resource_goal = NULL;
    G_ClearUnitGuardPosition(unit); /* it would walk back from where it is let out */
    unit_stand(unit);
    unit->s.renderfx |= RF_HIDDEN;
    G_SetUnitFlag(unit, UNIT_FLAG_PAUSED, true);
    G_InvalidateUnitShortcutsForUnit(unit);
    /* 1.29.2 sounds the hold's Effectsound (LoadUnload) at the transport for each unit it takes and lets out (#756,
     * measured with a Zeppelin); nothing played it before, as the hold is never cast. */
    G_PlayAbilityEffectSound(cargo_hold_alias(transport), &transport->s.origin2);
    cargo_update_burrow_attacks(transport);
    cargo_update_entangled_animation(transport, old_count);
    G_InvalidateUnitInfoPanel(transport);
    /* The selected-unit portrait is serialized on its own layer. Cargo
     * transitions replace only the stat subsection, so explicitly redraw the
     * holder portrait when occupancy changes instead of letting a stale/empty
     * portrait layer survive the info-panel update. */
    G_InvalidateUnitPortrait(transport);
    G_InvalidateCommands(G_GetPlayerClientByNumber(transport->s.player));
    S_CargoPublishLoaded(unit, transport);
}

/* Fix (#2179): an unloadall's units come out on its point, a single unit's unload on the transport's spot. 1.29.2 put a
 * Zeppelin's Footman 50 west of it for a point there, within Drop's range, and on a point it had flown to within that
 * range of (unload-spot.j). They all came out on the transport's spot. */
static void cargo_place_unloaded_unit(edict_t *transport, edict_t *unit) {
    vec2_t at, position;

    if (!transport || !unit) return;
    if (G_GetCurrentOrderId(transport) != G_OrderId("unloadall") || !G_GetIssuedOrderPoint(transport, &at))
        at = transport->s.origin2;
    if (!G_FindUnitUnstuckPosition(unit, &at, &position))
        position = at;
    unit->s.origin.x = position.x;
    unit->s.origin.y = position.y;
    gi.LinkEntity(unit);
}

static edict_t *cargo_drop_unit(edict_t *transport, uint32_t index) {
    cargo_t *hold = G_GetCargo(transport);
    edict_t *unit;
    uint32_t old_count;

    if (!transport || !hold || index >= hold->count) return NULL;
    old_count = hold->count;
    unit = hold->units[index];
    for (uint32_t i = index; i < hold->count - 1; i++)
        hold->units[i] = hold->units[i + 1];
    hold->count--;
    hold->units[hold->count] = NULL;
    if (!unit) return NULL;

    if (unit->orders && unit->orders->resource_goal == transport && cargo_is_entangled_mine(transport) &&
        S_HarvestRememberedGoalValid(unit, transport))
        S_HarvestRememberGoal(unit, NULL);
    {
        bool const was_corpse = S_CorpseCargoIsStored(unit);
        cargo_place_unloaded_unit(transport, unit);
        unit->s.renderfx &= ~RF_HIDDEN;
        G_SetUnitFlag(unit, UNIT_FLAG_PAUSED, false);
        unit->aiflags &= ~AI_CORPSE_IN_CARGO;
        if (was_corpse) G_RestartCorpseBoneDecayAfterCargo(unit);
    }
    G_PlayAbilityEffectSound(cargo_hold_alias(transport), &transport->s.origin2); /* as cargo_add_unit */
    G_InvalidateUnitShortcutsForUnit(unit);
    cargo_update_burrow_attacks(transport);
    cargo_update_entangled_animation(transport, old_count);
    G_InvalidateUnitInfoPanel(transport);
    /* The selected-unit portrait is serialized on its own layer. Cargo
     * transitions replace only the stat subsection, so explicitly redraw the
     * holder portrait when occupancy changes instead of letting a stale/empty
     * portrait layer survive the info-panel update. */
    G_InvalidateUnitPortrait(transport);
    G_InvalidateCommands(G_GetPlayerClientByNumber(transport->s.player));
    return unit;
}

edict_t *S_CargoUnitAt(edict_t const *transport, uint32_t index) {
    cargo_t *hold = G_GetCargo(transport);
    if (!transport || !hold || index >= hold->count) return NULL;
    return hold->units[index];
}

bool S_CargoUnloadAt(edict_t *transport, uint32_t index) {
    return cargo_drop_unit(transport, index) != NULL;
}

void cargo_drop_all(edict_t *transport) {
    cargo_t *hold = G_GetCargo(transport);
    while (transport && hold && hold->count > 0)
        cargo_drop_unit(transport, hold->count - 1);
}

/* The stop event of a unit its holder lets go. Fix (#3286): the order ended here, so the event read none; 1.29.2's reads
 * the stop, which is over after it (G_IssuedOrderEventRan). */
void S_CargoPublishStop(edict_t *unit) {
    G_PublishIssuedImmediateOrder(unit, G_OrderId("stop"), unit->s.player, "stop");
}

/* The holder died or was removed: each living passenger gets a stop event on its way out, as 1.29.2's did from a Zeppelin,
 * a Burrow and an Entangled Gold Mine (passenger-stop.j). They got none here. */
void S_CargoHolderGone(edict_t *transport) {
    cargo_t const *hold = G_GetCargo(transport);
    FOR_LOOP(i, hold ? hold->count : 0) {
        edict_t *unit = hold->units[hold->count - 1 - i];
        if (unit && !S_CorpseCargoIsStored(unit)) S_CargoPublishStop(unit);
    }
    cargo_drop_all(transport);
}

uint32_t S_CargoUnloadInterval(edict_t *transport) {
    uint32_t const alias = cargo_hold_alias(transport);
    abilityLevel_t const *level = alias ? G_AbilityLevel(alias, 1) : NULL;
    float const seconds = level ? MAX(0.0f, level->dur) : 0.0f;

    /* Warsmash's Unload All behavior spaces passengers by Cargo Hold Dur.
     * A zero-duration custom hold still advances at most once per simulation
     * frame instead of collapsing the whole sequence into one tick. */
    return (uint32_t)MAX((float)FRAMETIME, seconds * 1000.0f);
}

/* Fix (#3201): the timed unload raises Drop's spell events, naming no unit and the place of the order, before the first
 * unit is let out (cargo-spell-events.j). Ours raised none. false: a trigger took the transport off it. */
static bool cargo_unload_cast(edict_t *transport) {
    uint32_t const drop = cargo_actor_ability_alias(transport, MAKEFOURCC('A','d','r','o'));
    vec2_t at;
    if (!drop || S_WorkCastActive(transport)) return true;
    bool const placed = G_GetCurrentOrderId(transport) == G_OrderId("unloadall") && G_GetIssuedOrderPoint(transport, &at);
    return S_WorkCastBegin(transport, drop, NULL, placed ? &at : NULL);
}

/* Unloading is the active order, so Stop/Move/death replace it and the
 * normal monster scheduler suspends it during pause/stun. An independent
 * thinker used to keep ejecting passengers after the order was cancelled. */
/* Fix (#2178): each unit let out gets a stop event, and the order lasts the hold's Dur past the last one, as 1.29.2's
 * did (unloadall-point.j: stops at 3.01 and 3.51, the order read none at 4.05). It ended with the last unit. */
static void cargo_unload_all(edict_t *transport) {
    cargo_t *hold = G_GetCargo(transport);
    edict_t *unit;
    if (M_IsDead(transport) || G_Time() < transport->freetime) return;
    if (!hold || hold->count == 0) {
        if (S_WorkCastFinish(transport)) unit_stand(transport);
        return;
    }
    if (!cargo_unload_cast(transport) || !hold->count) return; /* emptied by a trigger: it ends on the next think */
    unit = hold->units[0];
    if (unit && !S_CorpseCargoIsStored(unit)) S_CargoPublishStop(unit);
    S_CargoUnloadAt(transport, 0);
    transport->freetime = G_Time() + S_CargoUnloadInterval(transport);
    G_RunEventsNow(); /* as cargo_leave_out */
}

static bool cargo_unload_valid(edict_t *transport) {
    cargo_t *hold = G_GetCargo(transport);
    return transport && transport->inuse && hold && hold->count && !M_IsDead(transport) &&
        !G_UnitHasFlag(transport, UNIT_FLAG_PAUSED) && !unit_hasstatusstate(transport, WC3_STATUS_STATE_STUNNED) && cargo_living_hold_alias(transport);
}

/* The hold's timed unload as the current move; `now` lets the first unit out in this call, else on the next think
 * (a script's order: 1.29.2's first stop came a step after the transport's event). */
static void cargo_unload_start(edict_t *transport, bool now) {
    unit_setmove(transport, &cargo_move_unload);
    transport->freetime = 0;
    if (now) cargo_unload_all(transport);
}

/* The timed unload as a new order: whatever the transport did before stops first. */
static bool cargo_begin_unload_all(edict_t *transport, bool now) {
    if (!cargo_unload_valid(transport)) return false;
    if (transport->currentmove == &cargo_move_unload) return true;
    order_stop_cleanup(transport);
    cargo_unload_start(transport, now);
    return true;
}

bool S_CargoBeginUnloadAll(edict_t *transport) { return cargo_begin_unload_all(transport, true); }

static void cargo_clear_pending_unload(edict_t *transport) {
    if (!transport) return;
    transport->orders->cargo_unload_pending = false;
    transport->orders->cargo_unload_ability = 0;
    transport->orders->cargo_unload_goal = NULL;
    transport->orders->cargo_unload_goal_spawn_time = 0;
}

static bool cargo_begin_unload_at(edict_t *transport, vec2_t const *point, uint32_t ability_code) {
    cargo_t *hold = G_GetCargo(transport);
    vec2_t destination;
    edict_t *waypoint;

    if (!transport || !point || !transport->inuse || !hold || !hold->count || M_IsDead(transport) ||
        G_UnitHasFlag(transport, UNIT_FLAG_PAUSED) || unit_hasstatusstate(transport, WC3_STATUS_STATE_STUNNED) || !cargo_living_hold_alias(transport) || !ability_code) return false;
    destination = *point;
    if (!CM_ClosestPathablePointForRadiusFlags(point, transport->collision,
                                               M_UnitStaticPathingFlags(transport), &destination)) return false;
    cargo_clear_pending_unload(transport);
    waypoint = Waypoint_add(&destination);
    order_move(transport, waypoint);
    if (!move_is_active_order_walk(transport) || transport->goalentity != waypoint) return false;
    transport->orders->cargo_unload_ability = ability_code;
    transport->orders->cargo_unload_goal = transport->goalentity;
    transport->orders->cargo_unload_goal_spawn_time = transport->goalentity->spawn_time;
    transport->orders->cargo_unload_pending = true;
    return true;
}

/* A script's unloadall at a point (#2178): the transport's Drop lets everyone out there. 1.29.2 (unloadall-point.j)
 * refused it on an empty transport; within Drop's range of the point (a Zeppelin's Adro 80) the units come out at
 * once, farther it flies until the point is within that range, as a Zeppelin stopped 77 short of a point 400 away
 * (#2179: it flew onto the point). The units come out on the point (cargo_place_unloaded_unit). */
bool S_CargoOrderUnloadAll(edict_t *transport, vec2_t const *point) {
    uint32_t const drop = cargo_actor_ability_alias(transport, MAKEFOURCC('A','d','r','o'));
    float const range = drop ? MAX(0.0f, G_AbilityLevel(drop, 1)->range) : 0.0f;
    float const gap = point ? Vector2_distance(&transport->s.origin2, point) : 0.0f;
    vec2_t near;
    if (!drop || !point) return false;
    if (gap <= range) return cargo_begin_unload_all(transport, false);
    near = Vector2_lerp(point, &transport->s.origin2, range / gap);
    return cargo_begin_unload_at(transport, &near, drop);
}

static bool cargo_unload_move_arrive(edict_t *transport, abilityCall_t const *call) {
    if (!transport || !transport->orders || !transport->orders->cargo_unload_pending || !call || !call->item ||
        call->item->code != transport->orders->cargo_unload_ability) return false;
    if (transport->goalentity != transport->orders->cargo_unload_goal ||
        !transport->orders->cargo_unload_goal || !transport->orders->cargo_unload_goal->inuse ||
        transport->orders->cargo_unload_goal->spawn_time != transport->orders->cargo_unload_goal_spawn_time) {
        cargo_clear_pending_unload(transport);
        return false;
    }
    cargo_clear_pending_unload(transport);
    /* Arrived under its unload order: no Stop, whose stand ended the order (#2178; 1.29.2 kept it current until Dur
     * after the last unit). */
    if (cargo_unload_valid(transport)) cargo_unload_start(transport, true);
    return true;
}

edict_t *S_CargoTransportForUnit(edict_t const *unit) {
    if (!unit || !G_AnyComponent(COMPONENT_CARGO)) return NULL;
    FILTER_EDICTS(transport, transport->inuse) {
        cargo_t const *hold = G_GetCargo(transport);
        if (!hold || hold->count == 0) continue;
        FOR_LOOP(i, hold->count) {
            if (hold->units[i] == unit) return transport;
        }
    }
    return NULL;
}

/* Release a worker from its transport before the worker edict is removed or retasked. */
void S_CargoReleaseUnit(edict_t *unit) {
    edict_t *transport;
    cargo_t const *hold;

    if (!unit || !(transport = S_CargoTransportForUnit(unit))) return;
    hold = G_GetCargo(transport);
    FOR_LOOP(i, hold->count) {
        if (hold->units[i] == unit) {
            cargo_drop_unit(transport, i);
            return;
        }
    }
}

/* ---- Load (Aloa): load a unit into a transport -------------------------- */

static bool cargo_load_type_allowed(edict_t *transport, edict_t *target) {
    uint32_t const load_alias = cargo_actor_ability_alias(transport, MAKEFOURCC('A','l','o','a'));
    uint32_t const battle_alias = cargo_actor_ability_alias(transport, MAKEFOURCC('A','b','t','l'));
    uint32_t allowed = load_alias ? G_AbilityLevel(load_alias, 1)->unitID : 0;

    /* Orc Burrows use Battle Stations' Allowed Unit Type even when they do not
     * expose a separate Aloa object on the building. */
    if (!allowed && battle_alias) allowed = G_AbilityLevel(battle_alias, 1)->unitID;
    return !allowed || target->class_id == allowed;
}

static bool cargo_load_target_allowed(edict_t *transport, edict_t *target) {
    uint32_t const hold_alias = cargo_hold_alias(transport);
    return !hold_alias || S_SpellAllowsTarget(hold_alias, transport, target);
}

static float cargo_load_range(edict_t *transport) {
    uint32_t const hold_alias = cargo_hold_alias(transport);
    return hold_alias ? MAX(0.0f, G_AbilityLevel(hold_alias, 1)->range) : 0.0f;
}

static bool cargo_target_in_range(edict_t *transport, edict_t *target) {
    float const range = cargo_load_range(transport);
    float tcol;

    if (!transport || !target) return false;
    /* Fix (#1680): a Wisp boards an Entangled Mine once its pathing cell (its place floored to 32) lies within the
     * hold's range plus the mine's data collision (120 + 50) of the centre on both axes, a box: in 1.29.2 it boarded
     * from (0, +170) at once but walked from (0, -170) to -156, and from (250, 0) to 187. Measured 136 from the 8x8
     * no-walk core, it went in from 264 at once. TODO: only stock data was measured; any reach in [160, 192) fits. */
    if (cargo_is_entangled_mine(transport)) {
        float const reach = range + G_UnitRowsCollision(transport->data.UnitBalance, transport->data.UnitData);
        float const dx = floorf((target->s.origin2.x - transport->s.origin2.x) / WC3_BUILD_CELL) * WC3_BUILD_CELL;
        float const dy = floorf((target->s.origin2.y - transport->s.origin2.y) / WC3_BUILD_CELL) * WC3_BUILD_CELL;
        return fabsf(dx) <= reach && fabsf(dy) <= reach;
    }
    /* Fix (#2158): any other building, a Burrow, is boarded from a circle of the hold's range plus its authored
     * collision and the boarder's: a Peon went in at 203 from a Burrow's centre on the axes and 202 to 214 on the
     * diagonals (wisp-board-range.j; 120 + 72 + 16 = 208). Measured 136 from the 6x6 footprint it went in at 225 and on
     * the diagonals at (179, 179); a building's edict collision is its pathing core (g_monster.c), not this size. */
    tcol = G_UnitIsStructure(transport) ? G_UnitRowsCollision(transport->data.UnitBalance, transport->data.UnitData) : transport->collision;
    return Vector2_distance(&transport->s.origin2, &target->s.origin2) <= range + tcol + target->collision;
}

/* Fix (#3215): a unit still in its death time is no corpse for the wagon, ours took it at once. 1.29.2 refused
 * "loadcorpse" at a Footman dead for 2 s of his 3 and took one dead for 3.5 (corpse-orders.j, corpse-orders-late.j). */
bool S_CorpseCargoTargetValid(edict_t *transport, edict_t *target) {
    uint32_t alias;

    if (!transport || !target || !S_CargoIsCorpseHolder(transport) ||
        M_IsDead(transport) || !G_UnitIsRaisableCorpse(target) || target->currentmove == &unit_move_death ||
        S_CorpseCargoIsStored(target) || (target->s.renderfx & RF_HIDDEN) ||
        S_CargoTransportForUnit(target) || !cargo_has_room(transport, target)) return false;
    alias = cargo_actor_ability_alias(transport, MAKEFOURCC('A','m','e','l'));
    return alias && S_SpellAllowsCorpseTarget(alias, transport, target);
}

static bool cargo_try_load(edict_t *transport, edict_t *target, bool ordered) {
    if (!transport || !target || target == transport || M_IsDead(transport) || M_IsDead(target)) return false;
    /* Retail permits Wisps to rally to an unfinished Entangled Mine, but the
     * cargo transition itself must wait until its construction is complete. */
    if (cargo_is_entangled_mine(transport) && G_GetConstruction(transport)) return false;
    if (target->s.player != transport->s.player) return false;
    /* Amtc is the Meat Wagon corpse hold, not a normal transport hold.  Keep
     * living-unit Load/Smart boarding on Acar/Abun/Aenc so a Wagon can never
     * accept a live unit merely because its corpse hold has free slots. */
    if (!cargo_living_hold_alias(transport) || !cargo_has_room(transport, target)) return false;
    if (S_CargoTransportForUnit(target) || (target->s.renderfx & RF_HIDDEN)) return false;
    if (!cargo_load_type_allowed(transport, target)) return false;
    if (!cargo_load_target_allowed(transport, target)) return false;
    if (!cargo_target_in_range(transport, target)) return false;
    /* A mine's explicit Load gives the Wisp Board then Stop. Harvest boards on its own order. */
    if (ordered && cargo_is_entangled_mine(transport)) {
        G_PublishIssuedTargetOrder(target, G_OrderId("board"), transport, target->s.player, "board");
        G_PublishIssuedImmediateOrder(target, G_OrderId("stop"), target->s.player, "stop");
    }
    cargo_add_unit(transport, target);
    return S_CargoTransportForUnit(target) == transport;
}

bool S_CargoTryLoad(edict_t *transport, edict_t *target) {
    return cargo_try_load(transport, target, false);
}

bool S_CargoTryLoadOrdered(edict_t *transport, edict_t *target) { return cargo_try_load(transport, target, true); }

bool S_CargoIsEntangledHarvester(edict_t const *unit, edict_t *mine) {
    cargo_t const *hold = G_GetCargo(mine);
    if (!hold || !unit || !unit->orders || unit->orders->resource_goal != mine ||
        !S_HarvestRememberedGoalValid(unit, mine) || M_IsDead(mine) || !cargo_is_entangled_mine(mine))
        return false;
    FOR_LOOP(i, hold->count)
        if (hold->units[i] == unit) return true;
    return false;
}

bool S_CorpseCargoTryLoad(edict_t *transport, edict_t *target) {
    umove_t *move;
    float wait;

    if (!S_CorpseCargoTargetValid(transport, target) || !cargo_target_in_range(transport, target)) return false;
    move = target->currentmove;
    wait = target->wait;
    cargo_add_unit(transport, target);
    target->currentmove = move;
    target->wait = wait;
    target->aiflags |= AI_CORPSE_IN_CARGO;
    S_GraveyardCorpseTaken(target);
    return S_CargoTransportForUnit(target) == transport;
}

static bool load_selecttarget(edict_t *clent, edict_t *target) {
    return S_CargoTryLoad(G_GetMainSelectedUnit(clent->client), target);
}

BZ_ABILITY_PROC(CAbilityCargoLoad) {
    switch (msg) {
    case A_ISSUED_TARGET_ORDER:
        if (!call || !call->order) return ABILITY_ORDER_UNHANDLED;
        /* Fix (#3037): a Zeppelin's Smart at a unit it can carry loads it, the order staying smart until then
         * (1.29.2); it only flew there. A transport that stands keeps its own Smart. */
        if (!strcmp(call->order, "smart") && !(ent->aiflags & AI_IMMOBILE) && S_UnitCanTranslate(ent) &&
            S_CargoBoardTargetValid(call->entity, ent))
            return S_CargoOrderLoad(ent, call->entity) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
        if (G_OrderId(call->order) != G_OrderId("load")) return ABILITY_ORDER_UNHANDLED;
        return S_CargoOrderLoad(ent, call->entity) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
    case A_MOVE_LEAVE:
        return S_CargoLoadMoveLeave(ent, call);
    case A_COMMAND: {
        edict_t *clent = call && call->entity ? call->entity : ent;
        if (!clent || !clent->client) return false;
        UI_AddCancelButton(clent);
        clent->client->menu.on_entity_selected = load_selecttarget;
        return true;
    }
    default:
        return false;
    }
}

/* ---- Battle Stations (Abtl): call nearby allowed units into cargo -------- */

static uint32_t battlestations_alias(edict_t *transport) {
    return cargo_actor_ability_alias(transport, MAKEFOURCC('A','b','t','l'));
}

bool S_CargoBoardTargetValid(edict_t *unit, edict_t *transport) {
    if (!unit || !transport || unit == transport || M_IsDead(unit) || M_IsDead(transport)) return false;
    if (G_UnitHasFlag(unit, UNIT_FLAG_PAUSED) || G_UnitHasFlag(transport, UNIT_FLAG_PAUSED) || unit->s.player != transport->s.player) return false;
    if (!cargo_living_hold_alias(transport) || !cargo_has_room(transport, unit)) return false;
    /* Keep the approach order alive through Entangled Mine construction. The
     * final load attempt is retried by this same movement order on completion. */
    if (S_CargoTransportForUnit(unit) || (unit->s.renderfx & RF_HIDDEN)) return false;
    if (!cargo_load_type_allowed(transport, unit)) return false;
    /* Incomplete Entangled Mines are valid rally destinations. They become
     * loadable on this existing approach order as soon as construction ends. */
    return cargo_load_target_allowed(transport, unit);
}

static bool cargo_prepare_board_approach(edict_t *unit, edict_t *transport) {
    vec2_t approach;
    /* An Entangled Mine's reach is a box round its centre (cargo_target_in_range) that holds its no-walk core: walk up
     * to the core and board on the way, where the box begins. Walking at the mine itself routed Wisps round to one
     * side, up to 1.5 s later than 1.29.2's. Any other transport is walked at, and boarded on entering its circle. */
    float const interaction_range = unit->collision;

    if (!unit || !transport) return false;
    if (cargo_is_entangled_mine(transport) && transport->pathtex &&
        !G_UnitHasFlag(unit, UNIT_FLAG_NO_PATHING) && !(unit->aiflags & AI_FLYING) &&
        CM_FindApproachPointToFootprintForRadius(transport, &unit->s.origin2,
                                                 interaction_range, unit->collision, &approach)) {
        unit->goalentity = Waypoint_add(&approach);
    } else {
        unit->goalentity = transport;
    }
    if (!unit->goalentity) return false;
    unit->orders->resource_goal = transport;
    move_reset_progress(unit);
    return true;
}

static void cargo_board_cancel(edict_t *unit) {
    if (!unit) return;
    unit->goalentity = NULL;
    unit->orders->resource_goal = NULL;
    move_reset_progress(unit);
    unit_stand(unit);
}

static umove_t cargo_board_move_walk, cargo_board_move_wait;

bool S_BoardFrameDeadline(edict_t *unit, uint64_t *remaining) {
    return cargo_turning(unit) && S_CargoBoardTargetValid(unit, unit->goalentity) &&
        cargo_target_in_range(unit->goalentity, unit) && cargo_turn_due(unit, remaining);
}

/* Worker-initiated boarding keeps the mine as the worker's resource goal while it harvests.
 * A transport-initiated load still clears the passenger's goal in cargo_add_unit. */
static bool cargo_board_worker(edict_t *unit, edict_t *transport) {
    if (!S_CargoTryLoad(transport, unit)) return false;
    if (cargo_is_entangled_mine(transport)) S_HarvestRememberGoal(unit, transport);
    return true;
}

static void ai_cargo_board_walk(edict_t *unit) {
    edict_t *transport = unit ? unit->orders->resource_goal : NULL;
    float distance, step;

    if (!S_CargoBoardTargetValid(unit, transport)) {
        cargo_board_cancel(unit);
        return;
    }
    if (cargo_target_in_range(transport, unit)) {
        if (cargo_turn_pending(unit)) return;
        if (cargo_is_entangled_mine(transport) && G_GetConstruction(transport)) {
            if (unit->goalentity && unit->goalentity != transport &&
                unit->goalentity->class_id == 0)
                G_FreeEdict(unit->goalentity);
            unit->goalentity = transport;
            unit->orders->resource_goal = transport;
            move_reset_progress(unit);
            /* Keep the boarding owner active while presenting a stand pose.
             * The same behavior retries on the first tick after construction
             * completes, matching rallied-Wisp automatic mine entry. */
            unit_setmove(unit, &cargo_board_move_wait);
            return;
        }
        if (!cargo_board_worker(unit, transport)) cargo_board_cancel(unit);
        return;
    }
    /* Fix (#2139): the finished mine's footprint puts a Wisp that waited beside its core out of reach. It kept the waiting
     * move and slid back in its stand pose, and once its standing clip began again it had no movement record left, which
     * ended the game. It walks in from there as from an order. */
    bool const waited = unit->currentmove == &cargo_board_move_wait;
    if (waited || !unit->goalentity || !unit->goalentity->inuse) {
        if (!cargo_prepare_board_approach(unit, transport)) {
            cargo_board_cancel(unit);
            return;
        }
        if (waited) unit_setmove(unit, &cargo_board_move_walk);
    }
    distance = M_DistanceToGoal(unit);
    step = unit_movedistance(unit);
    if (move_is_blocked(unit, distance, step) || unit->movement->flow_unreachable) {
        cargo_board_cancel(unit);
        return;
    }
    float const before = unit->facing;
    unit_changeangle_for_radius_worker(unit, unit->collision);
    if (unit->movement->flow_goal_reached && !cargo_target_in_range(transport, unit)) {
        cargo_board_cancel(unit);
        return;
    }
    if (!cargo_is_entangled_mine(transport)) {
        if (S_CargoIsBurrow(transport) && cargo_lane_taken(unit, transport)) return;
        unit_moveindirection(unit);
        return;
    }
    S_MoveWorkerStep(unit, before, false);
    if (cargo_target_in_range(transport, unit) && !G_GetConstruction(transport) &&
        !cargo_board_worker(unit, transport)) cargo_board_cancel(unit);
}

static umove_t cargo_board_move_walk = { "walk", ai_cargo_board_walk, NULL, CAbilityBattlestations, .travel = true };
static umove_t cargo_board_move_wait = { "stand", ai_cargo_board_walk, NULL, CAbilityBattlestations };

bool S_CargoOrderBoard(edict_t *unit, edict_t *transport) {
    if (!S_CargoBoardTargetValid(unit, transport)) return false;
    bool const near = cargo_target_in_range(transport, unit);
    if (near && !S_CargoIsBurrow(transport)) {
        if (cargo_is_entangled_mine(transport) && G_GetConstruction(transport)) {
            G_ClearUnitOrderQueue(unit);
            unit->goalentity = transport;
            unit->orders->resource_goal = transport;
            move_reset_progress(unit);
            unit_setmove(unit, &cargo_board_move_wait);
            return true;
        }
        return cargo_board_worker(unit, transport);
    }
    /* Immediate boarding erased a Move's last turn before a recall (#2273). */
    if (near) S_FinishPointTurn(unit);
    G_ClearUnitOrderQueue(unit);
    unit->orders->follow_target = NULL;
    unit->orders->attackmove_waypoint = NULL;
    unit->orders->patrol_a = NULL;
    unit->orders->patrol_b = NULL;
    unit->orders->patrol_target = NULL;
    unit->orders->holding_position = false;
    if (!cargo_prepare_board_approach(unit, transport)) return false;
    unit_setmove(unit, &cargo_board_move_walk);
    if (near) cargo_start_turn(unit);
    return true;
}

/* The campaign scripts use autoharvestgold for Wisps. Resolve that order to
 * the nearest owned Entangled Mine and keep all boarding checks in Cargo. */
bool S_CargoOrderNearestEntangledMine(edict_t *unit) {
    edict_t *best = NULL;
    float best_distance = FLT_MAX;

    if (!unit) return false;
    FILTER_EDICTS(transport, transport != unit && cargo_is_entangled_mine(transport) &&
                  S_CargoBoardTargetValid(unit, transport)) {
        float const distance = Vector2_distance(&unit->s.origin2, &transport->s.origin2);
        if (distance >= best_distance || !S_HarvestAutoFinds(unit, transport)) continue;
        best = transport;
        best_distance = distance;
    }
    return best && S_CargoOrderBoard(unit, best);
}

static bool battlestations_busy_allowed(uint32_t alias) {
    /* Retail AbilityMetaData Btl2 (DataB, index 1) is Summon Busy Units;
     * previously read DataA (index 0), so working Peons never answered Battle Stations. */
    return alias && G_AbilityLevel(alias, 1)->data[1].number != 0.0f;
}

static bool battlestations_candidate(edict_t *transport, edict_t *unit, uint32_t alias, uint32_t allowed_type, float area) {
    if (!S_CargoBoardTargetValid(unit, transport)) return false;
    if (allowed_type && unit->class_id != allowed_type) return false;
    if (!S_SpellAllowsTarget(alias, transport, unit)) return false;
    /* Skip Peons already boarding a Burrow so multiple selected Burrows split workers cleanly. */
    if (unit->currentmove && unit->currentmove->proc == CAbilityBattlestations) return false;
    if (!battlestations_busy_allowed(alias) && unit->currentmove && unit->currentmove->proc) return false;
    return Vector2_distance(&transport->s.origin2, &unit->s.origin2) <= area;
}

static uint32_t battlestations_collect(edict_t *transport, edict_t * *out, uint32_t max_count) {
    uint32_t const alias = battlestations_alias(transport);
    uint32_t const allowed_type = alias ? G_AbilityLevel(alias, 1)->unitID : 0;
    float const area = alias ? MAX(0.0f, G_AbilityLevel(alias, 1)->area) : 0.0f;
    float distances[MAX_CARGO];
    uint32_t count = 0;

    if (!alias || !out || !max_count) return 0;
    FILTER_EDICTS(unit, unit != transport && (unit->svflags & SVF_MONSTER)) {
        float distance;
        uint32_t slot;
        if (!battlestations_candidate(transport, unit, alias, allowed_type, area)) continue;
        distance = Vector2_distance(&transport->s.origin2, &unit->s.origin2);
        slot = count;
        while (slot > 0 && distances[slot - 1] > distance) {
            if (slot < max_count) {
                distances[slot] = distances[slot - 1];
                out[slot] = out[slot - 1];
            }
            slot--;
        }
        if (slot < max_count) {
            distances[slot] = distance;
            out[slot] = unit;
            if (count < max_count) count++;
        }
    }
    return count;
}

/* The Peons Battle Stations would call to this Burrow now: the nearest ones, as many as it has room for. */
static uint32_t battlestations_peons(edict_t *transport, edict_t * *out) {
    uint32_t const taken = S_CargoSeatsTaken(transport);
    uint32_t const capacity = S_CargoIsBurrow(transport) ? S_CargoCapacity(transport) : 0;
    return capacity > taken ? battlestations_collect(transport, out, MIN(capacity - taken, (uint32_t)MAX_CARGO)) : 0;
}

/* Battle Stations on one Burrow: the nearest Peons fill its free slots. 1.29.2 gave each a stop and a board target
 * order on the Burrow, with their issued-order events, and they read board while they ran in (burrow-stations.j). Fix
 * (#3286): the stop's event ran after the board was given and read that. A Peon its trigger took away is not called. */
static bool battlestations_call(edict_t *transport) {
    edict_t *peons[MAX_CARGO];
    uint32_t const count = battlestations_peons(transport, peons);
    FOR_LOOP(i, count) {
        S_CargoPublishStop(peons[i]);
        G_RunEventsNow();
        if (!peons[i]->inuse || !S_CargoBoardTargetValid(peons[i], transport)) continue;
        G_PublishIssuedTargetOrder(peons[i], G_OrderId("board"), transport, peons[i]->s.player, "board");
        S_CargoOrderBoard(peons[i], transport);
    }
    return count != 0;
}

/* Fix (#3272): Battle Stations called the Peons without a word and stayed the Burrow's order. In 1.29.2 it is a cast
 * with its spell events, over after the Burrow's backswing (burrow-spell-events.j), so the shared cast path runs it. It
 * refuses the order with no Peon to call (order-table.j, #3096). This is also the procedure of a Peon's walk aboard. */
BZ_ABILITY_PROC(CAbilityBattlestations) {
    edict_t *peons[MAX_CARGO];
    switch (msg) {
    case A_VALIDATE: return battlestations_peons(ent, peons) != 0;
    case A_EXECUTE: return battlestations_call(ent);
    case A_COMMAND: S_CargoBurrowsOrder(call && call->entity ? call->entity : ent, "battlestations"); return true;
    default: return CAbilitySimpleSpell(ent, msg, call);
    }
}

/* ---- Drop (Adro): drop cargo at a point --------------------------------- */

static bool drop_selectlocation(edict_t *clent, vec2_t const *point) {
    edict_t *caster = G_GetMainSelectedUnit(clent->client);
    cargo_t *hold = G_GetCargo(caster);

    if (!caster || !hold || hold->count == 0 || !point) return false;
    return cargo_begin_unload_at(caster, point, clent->client->menu.ability_code);
}

static void drop_command(edict_t *clent) {
    UI_AddCancelButton(clent);
    clent->client->menu.on_location_selected = drop_selectlocation;
}

BZ_ABILITY_PROC(CAbilityCargoDrop) {
    if (msg == A_MOVE_ARRIVE && cargo_unload_move_arrive(ent, call)) return true;
    if (msg == A_DISABLE && ent && call && call->item && ent->orders->cargo_unload_pending && call->item->code == ent->orders->cargo_unload_ability) {
        cargo_clear_pending_unload(ent);
        return true;
    }
    if (msg == A_MOVE_LEAVE && ent && ent->currentmove == &cargo_move_unload) S_WorkCastCut(ent);
    if (msg == A_MOVE_LEAVE && ent && ent->orders->cargo_unload_pending) {
        cargo_clear_pending_unload(ent);
        return true;
    }
    if (msg == A_POINT_ORDER) /* unloadall, its one point order */
        return S_CargoOrderUnloadAll(ent, call->point) ? ABILITY_ORDER_ACCEPTED : ABILITY_ORDER_REJECTED;
    if (msg != A_COMMAND) return 0;
    drop_command(call && call->entity ? call->entity : ent);
    return true;
}
