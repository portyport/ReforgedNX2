#include "units/acquisition.h"
#include "units/buff_filter.h"
#include "units/construction_cancel.h"
#include "units/corpse_decay.h"
#include "units/hero_level.h"
#include "skills/s_cargo_query.h"
#include "skills/s_immolation.h"
#include "skills/s_pulse_marks.h"
#include "skills/s_skills.h"
#include "units/hero_ability_delete.h"
#include "units/inventory_size.h"
#include "units/leave_orders.h"
#include "units/script_clip.h"
#include "units/script_order.h"
#include "../common/w3_pathing.h"
#include "player/script_selection.h"
#include "script/region_walk.h"
#include "script/unit_state_death.h"
#include "world/minimap_icons.h"
#include "api_order_result.h"

extern player_t *currentplayer;

#define UNIT_TYPED_ACCESS(NAME, FIELD, TYPE) \
uint32_t SetUnit##NAME(jass_t *j) {  \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");  \
    if (whichUnit) { \
        memcpy(&whichUnit->FIELD, jass_checkhandle(j, 2, #TYPE), sizeof(whichUnit->FIELD)); \
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty(); \
        gi.LinkEntity(whichUnit); \
    } \
    return 0; \
}  \
uint32_t GetUnit##NAME(jass_t *j) {  \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");  \
    return whichUnit ? jass_pushlighthandle(j, &whichUnit->FIELD, #TYPE) : jass_pushnullhandle(j, #TYPE); \
}

#define UNIT_ACCESS(NAME, FIELD) \
uint32_t SetUnit##NAME(jass_t *j) {  \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");  \
    if (whichUnit) { \
        whichUnit->FIELD = jass_checknumber(j, 2); \
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty(); \
    } \
    return 0; \
}  \
uint32_t GetUnit##NAME(jass_t *j) {  \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");  \
    return jass_pushnumber(j, whichUnit ? whichUnit->FIELD : 0); \
}

#define UNITINFO_ACCESS(FIELD) UNIT_ACCESS(FIELD, unitinfo.FIELD)

#define UNIT_POSITION_ACCESS(NAME, FIELD) \
uint32_t SetUnit##NAME(jass_t *j) { \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit"); \
    if (whichUnit) { \
        vec2_t old_position = whichUnit->s.origin2; \
        whichUnit->FIELD = jass_checknumber(j, 2); \
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty(); \
        gi.LinkEntity(whichUnit); \
        G_UnitPositionChanged(whichUnit, &old_position); \
    } \
    return 0; \
} \
uint32_t GetUnit##NAME(jass_t *j) { \
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit"); \
    return jass_pushnumber(j, whichUnit ? whichUnit->FIELD : 0); \
}

UNIT_POSITION_ACCESS(X, s.origin.x);
UNIT_POSITION_ACCESS(Y, s.origin.y);
#undef UNIT_POSITION_ACCESS

/* Whether a script sees the unit paused. Fix (#3342): ours answered true for a Blademaster hidden by Mirror Image, which
 * only the engine pauses; 1.29.2 answers false unless a script paused it as well (mirror-hidden.j). */
static bool api_unit_paused(edict_t const *unit) {
    return G_UnitHasFlag(unit, S_MirrorImageHides(unit) ? UNIT_FLAG_SCRIPT_PAUSED : UNIT_FLAG_PAUSED);
}

/* Fix (#3007): the position natives give the unit a "stop" first, whatever it was doing: 1.29.2 ran the order's event
 * inside the call, the unit still at its old place, and read no current order after (teleport-orders.j). A paused or a
 * dead unit got none. Ours ended a "move" and nothing else, without an event, so units on an attack-move, a patrol or a
 * right click walked back to their old goal. A Blademaster that Mirror Image hides gets it too (#3342). */
static void jass_set_unit_position(edict_t *unit, vec2_t const *requested) {
    box2_t const bounds = CM_GetWorldBounds();
    vec2_t old, pos;

    if (!api_unit_paused(unit)) G_ScriptImmediateOrder(unit, G_OrderId("stop"));
    G_RunEventsNow();
    if (!unit->inuse || G_IsDeferredFree(unit)) return; /* the stop's trigger removed it */
    old = unit->s.origin2;
    G_FindUnitUnstuckPosition(unit, requested, &pos);
    /* Retail keeps the world minimum and stops one pathing cell short of the world maximum. */
    unit->s.origin.x = MAX(bounds.min.x, MIN(pos.x, bounds.max.x - W3_PATH_CELL));
    unit->s.origin.y = MAX(bounds.min.y, MIN(pos.y, bounds.max.y - W3_PATH_CELL));
    if (unit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    gi.LinkEntity(unit);
    G_UnitPositionChanged(unit, &old);
}

uint32_t SetUnitPositionLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    vec2_t const *whichLocation = jass_checkhandle(j, 2, "location");

    if (whichUnit && whichLocation) jass_set_unit_position(whichUnit, whichLocation);
    return 0;
}
uint32_t GetUnitPositionLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) return jass_pushnullhandle(j, "location");
    API_ALLOC(vec2_t, location);
    *location = whichUnit->s.origin2;
    return 1;
}
uint32_t SetUnitMoveSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) whichUnit->unitinfo.MoveSpeed = S_UnitSetMoveSpeed(whichUnit, jass_checknumber(j, 2));
    return 0;
}
/* Fix (#1664, #1693): the speed the unit moves at, modifiers and limits included, as 1.29.2 answers (a slowed Footman
 * 150, a Paladin with Boots of Speed 350). It answered the base SetUnitMoveSpeed stores, 270 and 290. */
uint32_t GetUnitMoveSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit ? S_UnitMoveSpeed(whichUnit) : 0);
}

uint32_t SetUnitFlyHeight(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float const newHeight = jass_checknumber(j, 2);
    (void)jass_checknumber(j, 3); /* Warsmash currently ignores rate too. */
    if (whichUnit) {
        /* Fix (#2939): no lower than the type's moveFloor: 1.29.2's Gryphon set to 0 or 50 read 90 (its umvf). */
        whichUnit->unitinfo.FlyHeight = MAX(newHeight, whichUnit->data.UnitData->moveFloor);
        M_CheckGround(whichUnit);
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
        gi.LinkEntity(whichUnit);
    }
    return 0;
}

uint32_t GetUnitFlyHeight(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit ? S_UnitFlyHeight(whichUnit) : 0);
}
/* The 1.29.2 query also returned true for Locust, hidden units and retained corpses (#2001). */
uint32_t BlzIsUnitSelectable(jass_t *j) {
    return jass_pushboolean(j, jass_checkhandle(j, 1, "unit") != NULL);
}

uint32_t BlzUnitInterruptAttack(jass_t *j) {
    S_AttackInterrupt(jass_checkhandle(j, 1, "unit"));
    return 0;
}

/* Retail 1.31+ BlzGetUnitZ returns terrain height under the unit without GetUnitFlyHeight. */
uint32_t BlzGetUnitZ(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit ? CM_GetHeightAtPoint(whichUnit->s.origin2.x, whichUnit->s.origin2.y) : 0.0f);
}
/* The turn speed unit_turn_toward reads, in UnitData turnRate's radians per 0.03 s. Retail's setter (Warcraft III.exe
 * 0x8009d0, 0x803990) keeps the value modulo 2 pi with a floor of 0.001. The natives wrote a field nothing read. */
uint32_t SetUnitTurnSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float const speed = fmodf((float)jass_checknumber(j, 2), 2.0f * (float)M_PI);
    if (whichUnit) whichUnit->unitinfo.TurnSpeed = MAX(speed, UNIT_TURN_MIN);
    return 0;
}
uint32_t GetUnitTurnSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit ? whichUnit->unitinfo.TurnSpeed : 0);
}
/* The range the idle scan acquires with (G_AcquisitionRange). The natives used to write and read
 * unitinfo.AcquireRange, which nothing consumed, so a melee map's SetUnitAcquireRange(u, 200.0) on each creep
 * did nothing and camps attacked from their UnitWeapons acquire of 500 or 600. */
#define ACQUIRE_RANGE_FLOOR 50.0f // world units; 1.29.2 refuses a SetUnitAcquireRange of 50 or less, takes 51 (#1740)
/* Fix (#1740): 1.29.2 keeps the current range when a script sets 0, 1 or 50 (a Footman and a Rifleman alike, after a
 * set of 300 too; tools/parity/probes/acquire-zero.j). Ours stored it, and a unit set to 0 never acquired anything.
 * TODO: values between 50 and 51 were not measured. */
uint32_t SetUnitAcquireRange(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float const range = jass_checknumber(j, 2);
    if (whichUnit && range > ACQUIRE_RANGE_FLOOR) whichUnit->runtime.acquisition_range = range;
    return 0;
}
/* An unarmed structure reads 0, as 1.29.2 answers for a Scout Tower and a Farm (tools/parity/probes/combat-upgrades.j);
 * ours read their authored 800 or the half-sight fallback, 450 (#1806). So does a unit without damage dice, while one
 * whose weapons are only off keeps its range (empty-unit-fields.j, #2939). The scan keeps its range: such a unit
 * acquires nothing anyway. */
uint32_t GetUnitAcquireRange(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool const unarmed = whichUnit && (!S_UnitHasWeapon(whichUnit) ||
                                       (G_UnitIsStructure(whichUnit) && !S_UnitWeaponsOn(whichUnit)));
    return jass_pushnumber(j, whichUnit && !unarmed ? whichUnit->runtime.acquisition_range : 0);
}

/* UnitData.uprw is authored in degrees, while the native setter/getter use
 * radians. Keep the runtime value in native units for movement and JASS. */
uint32_t SetUnitPropWindow(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) whichUnit->unitinfo.PropWindow = (float)jass_checknumber(j, 2);
    return 0;
}
uint32_t GetUnitPropWindow(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit ? whichUnit->unitinfo.PropWindow : 0);
}

uint32_t GetUnitFacing(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) {
        return jass_pushnumber(j, 0);
    }
    /* 0 to 360: a unit facing south reads 270 in 1.29.2 (remove-move.j); it read -90. */
    float angle = fmodf(RAD2DEG(whichUnit->s.angle), 360.0f);
    if (angle < 0.0f) angle += 360.0f;
    return jass_pushnumber(j, angle < 360.0f ? angle : 0.0f); /* a hair below 0 rounds up to 360 */
}

uint32_t SetUnitFacing(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float facingAngle = jass_checknumber(j, 2);
    if (whichUnit) whichUnit->facing = DEG2RAD(facingAngle), whichUnit->facestep = 0.0f;
    return 0;
}

/* Fix (#1568): the facing turns over the duration (M_TurnTimed), the short way, by the angle's share of each 0.03 s
 * update; it was set at once, the duration ignored. A duration of 0 sets it at once, as 1.29.2's did. */
uint32_t SetUnitFacingTimed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float const goal = DEG2RAD(jass_checknumber(j, 2)), duration = jass_checknumber(j, 3);
    if (!whichUnit) return 0;
    if (duration <= 0.0f) {
        whichUnit->facing = goal, whichUnit->facestep = 0.0f;
        return 0;
    }
    whichUnit->facegoal = goal, whichUnit->facefrom = level.timer_at ? level.timer_at : level.time;
    whichUnit->facestep = fabsf(remainderf(goal - whichUnit->facing, 2.0f * (float)M_PI)) * 0.03f / duration; /* s, MOVE_TURN_STEP */
    return 0;
}

uint32_t KillUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    /* KillUnit is a death transition, not a raw life write; unit_die owns the death animation, events, and cleanup. */
    if (whichUnit && whichUnit->inuse && !(whichUnit->svflags & SVF_DEADMONSTER)) {
        uint32_t const start = level.events.write;
        unit_die(whichUnit, NULL);
        if (whichUnit->inuse && whichUnit->summon_ability) S_KeepSummonCorpse(whichUnit);
        /* 1.29.2 runs the death triggers inside KillUnit: one disabled around the call never runs, and the next line
         * sees what they did. Queued for the frame's pass, Battleships Crossfire's victory trigger, disabled while
         * the map killed the empty Goblins' castle, ran after it was enabled again and ended the game at the start. */
        G_RunJassUnitDeathEventsNow(whichUnit, start);
    }
    return 0;
}
uint32_t RemoveUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) {
        gameClient_t *owner = G_GetPlayerClientByNumber(whichUnit->s.player);
        /* 1.29.2 cuts a removed caster's channel inside RemoveUnit: ENDCAST alone, naming its target, its triggers run
         * before the call returns and still read the caster and its order (#1388). The engine freed the channel with
         * the unit and fired nothing. Cut before the removal queues, which turns the unit's handle null. A repair, load
         * or unload (#3201) and a begun cast (#3278) likewise; after the call the unit reads no order. */
        G_CutChannelForOrder(whichUnit);
        if (G_CancelSiteOfBuilder(whichUnit)) G_RunEventsNow(); /* within the call too (#3326) */
        if (S_MirrorImagesGo(whichUnit)) G_RunEventsNow(); /* a Blademaster's images die with him (#3350) */
        if (owner && owner->ps.number == whichUnit->s.player) G_InvalidateCommands(owner);
        G_DeferScriptUnitRemoval(whichUnit);
        G_EndCurrentOrder(whichUnit);
    }
    return 0;
}
uint32_t ShowUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool show = jass_checkboolean(j, 2);
    bool was_hidden;
    bool is_hidden;
    if (!whichUnit) {
        return 0;
    }
    if (show && !G_UnitIsWorldActive(whichUnit)) {
        return 0;
    }
    was_hidden = !!(whichUnit->s.renderfx & RF_HIDDEN);
    if (show) {
        whichUnit->s.renderfx &= ~RF_HIDDEN;
    } else {
        whichUnit->s.renderfx |= RF_HIDDEN;
        G_ScriptDropHidden(whichUnit);
    }
    G_SetUnitFlag(whichUnit, UNIT_FLAG_SCRIPT_HIDDEN, !show);
    is_hidden = !!(whichUnit->s.renderfx & RF_HIDDEN);
    if (was_hidden != is_hidden) {
        /* Visibility is authoritative for static footprint stamping. */
        if (whichUnit->s.flags & EF_BUILDING) CM_BakeStaticObstacles();
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
        /* Visibility is part of idle-worker eligibility, not of a Hero's button, which 1.29.2 keeps (#3047).
         * Rebuild only on a real transition. */
        G_InvalidateUnitShortcuts(G_GetPlayerClientByNumber(whichUnit->s.player));
    }
    return 0;
}

uint32_t SetUnitState(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    UNITSTATE *whichUnitState = jass_checkhandle(j, 2, "unitstate");
    float newVal = jass_checknumber(j, 3);
    if (!whichUnit || !whichUnitState) return 0;

    if (*whichUnitState == WC3_UNIT_STATE_LIFE) G_JassSetUnitLife(whichUnit, newVal);
    else if (*whichUnitState == WC3_UNIT_STATE_MANA)
        whichUnit->mana.value = MAX(0.0f, MIN(whichUnit->mana.max_value, newVal));
    /* MAX_LIFE and MAX_MANA are read-only through this legacy native. */
    return 0;
}
//uint32_t SetUnitState(jass_t *j) {
//    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
//    UNITSTATE *whichUnitState = jass_checkhandle(j, 2, "unitstate");
//    float newVal = jass_checknumber(j, 3);
//    (&whichUnit->health.value)[*whichUnitState] = newVal;
//    return 0;
//}
uint32_t GetUnitState(jass_t *j) {
    handle_t first = jass_checkhandle(j, 1, "unit");
    handle_t second = jass_checkhandle(j, 2, "unitstate");
    edict_t *whichUnit = NULL;
    UNITSTATE *whichUnitState = NULL;
    float value = 0.0f;

    /* Some retail scripts pass (unitstate, unit) to this native via the
     * Blizzard GetUnitStateSwap wrapper. Identify live edict handles by
     * membership before dereferencing either argument as a unit. */
    FILTER_EDICTS(ent, true) {
        if ((handle_t)ent == first) whichUnit = ent;
        if ((handle_t)ent == second) whichUnit = ent;
    }
    if (whichUnit == (edict_t *)first) whichUnitState = second;
    else if (whichUnit == (edict_t *)second) whichUnitState = first;

    if (whichUnit && whichUnitState) {
        switch (*whichUnitState) {
        case WC3_UNIT_STATE_LIFE: value = whichUnit->health.value; break;
        case WC3_UNIT_STATE_MAX_LIFE: value = whichUnit->health.max_value; break;
        case WC3_UNIT_STATE_MANA: value = whichUnit->mana.value; break;
        case WC3_UNIT_STATE_MAX_MANA: value = whichUnit->mana.max_value; break;
        }
    }
    return jass_pushnumber(j, value);
}
uint32_t SetUnitPosition(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    vec2_t requested = MAKE(vec2_t, jass_checknumber(j, 2), jass_checknumber(j, 3));

    if (whichUnit) jass_set_unit_position(whichUnit, &requested);
    return 0;
}
uint32_t GetUnitDefaultAcquireRange(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, G_DefaultAcquisitionRange(whichUnit));
}
uint32_t GetUnitDefaultTurnSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    /* The type's turnRate (Warcraft III.exe 0x497570), whatever SetUnitTurnSpeed stored; it returned the stored value. */
    return jass_pushnumber(j, whichUnit && whichUnit->data.UnitData ? MAX(0.0f, whichUnit->data.UnitData->turnRate) : 0);
}
uint32_t GetUnitDefaultPropWindow(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit && whichUnit->data.UnitData
        ? whichUnit->data.UnitData->propWin : 0);
}
uint32_t GetUnitDefaultFlyHeight(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushnumber(j, whichUnit && whichUnit->data.UnitData
        ? whichUnit->data.UnitData->moveHeight : 0);
}
uint32_t SetUnitOwner(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t const *whichPlayer = jass_checkhandle(j, 2, "player");
    bool change_color = jass_checkboolean(j, 3);
    if (whichUnit && whichPlayer) {
        uint32_t const previous_player = whichUnit->s.player;
        uint32_t const previous_color = G_GetUnitTeamColor(whichUnit);
        /* Fix (#3199): 1.29.2 stopped every unit given to another player, its "stop" triggers running for the old owner
         * inside the call, and then issued its Defend's or Immolation's off order for the new one (owner-pause-events.j,
         * undefend-events.j). A walking Knight stood. Ours walked on and raised neither. */
        if (previous_player != PLAYER_NUM(whichPlayer)) unit_issueimmediateorder(whichUnit, "stop"), G_RunEventsNow();
        if (G_UnitIsHero(whichUnit) && previous_player != PLAYER_NUM(whichPlayer))
            BZ_WC3_SCORE_LOG("score hero lifecycle event=owner_change rawcode=%08x entity=%u from=%u to=%u level=%u xp=%u",
                whichUnit->class_id, whichUnit->s.number, previous_player,
                PLAYER_NUM(whichPlayer), whichUnit->unit_state->hero.level, whichUnit->unit_state->hero.xp);
        G_SetUnitPlayer(whichUnit, PLAYER_NUM(whichPlayer));
        if (change_color) {
            G_ClearUnitColorOverride(whichUnit);
            G_SetUnitTeamColor(whichUnit, whichPlayer->color);
        } else if (previous_player != PLAYER_NUM(whichPlayer)) {
            G_SetUnitColorOverride(whichUnit, previous_color);
        }
        /* #2020: delaying change-owner callbacks until the frame hid the transfer from the calling script. */
        if (previous_player != PLAYER_NUM(whichPlayer)) G_PublishLeaveOrders(whichUnit), G_RunEventsNow();
    }
    return 0;
}
uint32_t SetUnitColor(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *pColor = jass_checkhandle(j, 2, "playercolor");
    if (whichUnit && pColor) G_SetUnitColorOverride(whichUnit, *pColor);
    return 0;
}
uint32_t SetUnitScale(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float scaleX = jass_checknumber(j, 2);
    (void)jass_checknumber(j, 3);
    (void)jass_checknumber(j, 4);
    if (whichUnit) {
        /* Warsmash applies WC3's XYZ API as uniform model scale from X. */
        whichUnit->s.scale = scaleX;
        if (whichUnit->s.flags & EF_FOW_BLOCKER) G_FowMarkBlockersDirty();
    }
    return 0;
}
uint32_t SetUnitTimeScale(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float timeScale = jass_checknumber(j, 2);

    if (whichUnit) whichUnit->animation_speed = MAX(0.0f, timeScale);
    return 0;
}
uint32_t SetUnitBlendTime(jass_t *j) {
    //edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    //float blendTime = jass_checknumber(j, 2);
    return 0;
}
/* Store the clamped persistent RGBA override consumed by the WC3 presentation datagram. */
uint32_t SetUnitVertexColor(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t red = jass_checkinteger(j, 2);
    int32_t green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4);
    int32_t alpha = jass_checkinteger(j, 5);
    if (whichUnit) {
        whichUnit->vertex_color = MAKE(color32_t,
            BZ_CLAMP_U8(red), BZ_CLAMP_U8(green), BZ_CLAMP_U8(blue), BZ_CLAMP_U8(alpha));
        G_SetUnitFlag(whichUnit, UNIT_FLAG_VERTEX_COLOR_SET, true);
        G_SetUnitFlag(whichUnit, UNIT_FLAG_VERTEX_COLOR_OVERRIDE_SET, true);
        G_InvalidateUnitPortrait(whichUnit);
    }
    return 0;
}
uint32_t SetUnitUserData(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) whichUnit->user_data = jass_checkinteger(j, 2);
    return 0;
}
uint32_t GetUnitUserData(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? whichUnit->user_data : 0);
}
/* Buildings only, whatever the flag: 1.29.2 answered true for a Farm, set or cleared, and false for a Footman, a Grunt
 * and an Ogre Warrior, whose flag stayed clear (#2868, campaign-ai-model-cinematic.md#unit-alarms). Every unit took the
 * flag here and answered true. BZ_COMPAT_GUESS: null answers false, unmeasured. */
uint32_t UnitIgnoreAlarm(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    bool const ignore = jass_checkboolean(j, 2), takes = unit && unit->inuse && G_UnitIsBuilding(unit->class_id);
    if (takes) G_SetUnitFlag(unit, UNIT_FLAG_IGNORE_ALARM, ignore);
    return jass_pushboolean(j, takes);
}
uint32_t UnitIgnoreAlarmToggled(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, unit && unit->inuse && G_UnitHasFlag(unit, UNIT_FLAG_IGNORE_ALARM));
}
uint32_t UnitSetUsesAltIcon(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) G_SetUnitUsesAltIcon(whichUnit, jass_checkboolean(j, 2));
    return 0;
}
uint32_t QueueUnitAnimation(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) G_ScriptQueueClip(whichUnit, jass_checkstring(j, 2));
    return 0;
}
uint32_t SetUnitAnimation(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) G_ScriptSetClip(whichUnit, jass_checkstring(j, 2), false);
    return 0;
}
uint32_t SetUnitAnimationByIndex(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit) G_ScriptSetClipIndex(whichUnit, jass_checkinteger(j, 2));
    return 0;
}
uint32_t SetUnitAnimationWithRarity(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *rarity = jass_checkhandle(j, 3, "raritycontrol");
    if (whichUnit) G_ScriptSetClip(whichUnit, jass_checkstring(j, 2), rarity && *rarity == 1);
    return 0;
}
uint32_t AddUnitAnimationProperties(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    cstring_t animProperties = jass_checkstring(j, 2);
    bool add = jass_checkboolean(j, 3);
    if (whichUnit) G_ScriptAddAnimationProperties(whichUnit, animProperties, add);
    return 0;
}

//JASS_API(SetUnitLookAt,
//(EDICT, whichUnit, "unit"),
//(string, whichBone),
//(EDICT, lookAtTarget, "unit"),
//(number, offsetX),
//(number, offsetY),
//(number, offsetZ))
//{
//}
uint32_t SetUnitLookAt(jass_t *j) {
//    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
//    cstring_t whichBone = jass_checkstring(j, 2);
//    handle_t lookAtTarget = jass_checkhandle(j, 3, "unit");
//    float offsetX = jass_checknumber(j, 4);
//    float offsetY = jass_checknumber(j, 5);
//    float offsetZ = jass_checknumber(j, 6);
    return 0;
}
uint32_t ResetUnitLookAt(jass_t *j) {
    //edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return 0;
}
uint32_t SetUnitRescuable(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *byWhichPlayer = jass_checkhandle(j, 2, "player");
    if (byWhichPlayer) G_SetUnitRescuable(whichUnit, PLAYER_NUM(byWhichPlayer), jass_checkboolean(j, 3));
    return 0;
}
uint32_t SetUnitRescueRange(jass_t *j) {
    G_SetUnitRescueRange(jass_checkhandle(j, 1, "unit"), jass_checknumber(j, 2));
    return 0;
}
uint32_t SetHeroStr(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t newStr = jass_checkinteger(j, 2);
    bool permanent = jass_checkboolean(j, 3);
    G_HeroSetBaseAttribute(whichHero, 0, newStr, permanent);
    return 0;
}
uint32_t SetHeroAgi(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t newAgi = jass_checkinteger(j, 2);
    bool permanent = jass_checkboolean(j, 3);
    G_HeroSetBaseAttribute(whichHero, 1, newAgi, permanent);
    return 0;
}
uint32_t SetHeroInt(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t newInt = jass_checkinteger(j, 2);
    bool permanent = jass_checkboolean(j, 3);
    G_HeroSetBaseAttribute(whichHero, 2, newInt, permanent);
    return 0;
}
uint32_t GetHeroXP(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichHero && whichHero->unit_state ? (int32_t)whichHero->unit_state->hero.xp : 0);
}
uint32_t SetHeroXP(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t newXpVal = jass_checkinteger(j, 2);
    if (whichHero && !whichHero->unit_state->hero.suspend_xp) {
        uint32_t const cap = G_HeroXPForLevel(G_MaxHeroLevel());
        G_HeroSetXPWithPresentation(whichHero, MIN(cap, (uint32_t)MAX(0, newXpVal)), jass_checkboolean(j, 3));
    }
    return 0;
}
uint32_t GetHeroSkillPoints(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t const points = whichHero && whichHero->data.UnitBalance && G_UnitIsHero(whichHero)
        ? (int32_t)whichHero->unit_state->hero.skillpoints : 0;
    return jass_pushinteger(j, points);
}
uint32_t UnitModifySkillPoints(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t const delta = jass_checkinteger(j, 2);
    bool const result = G_HeroModifySkillPoints(whichHero, delta);
    return jass_pushboolean(j, result);
}
uint32_t AddHeroXP(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t xpToAdd = jass_checkinteger(j, 2);
    if (whichHero && !whichHero->unit_state->hero.suspend_xp && xpToAdd > 0) {
        uint32_t add = (uint32_t)xpToAdd;
        uint32_t cur = whichHero->unit_state->hero.xp;
        /* Cap at INT32_MAX so GetHeroXP (signed return) never reads negative. */
        uint32_t sum = cur + add;
        G_HeroSetXPWithPresentation(whichHero, (sum < cur || sum > (uint32_t)INT32_MAX) ? (uint32_t)INT32_MAX : sum,
                                    jass_checkboolean(j, 3));
    }
    return 0;
}
uint32_t UnitStripHeroLevel(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t const levels = jass_checkinteger(j, 2);
    return jass_pushboolean(j, levels > 0 && G_HeroStripLevels(whichHero, (uint32_t)levels));
}
uint32_t SetHeroLevelBJ(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t const newLevel = jass_checkinteger(j, 2);
    /* The Blizzard.j wrapper uses SetHeroLevel and its presentation flag for raises, and the strip native for reductions. */
    if (!whichHero || !G_UnitIsHero(whichHero)) return 0;
    if (newLevel < (int32_t)whichHero->unit_state->hero.level) {
        int64_t const remove = (int64_t)whichHero->unit_state->hero.level - newLevel;
        G_HeroStripLevels(whichHero, (uint32_t)MIN(remove, (int64_t)UINT32_MAX));
    } else if (newLevel > (int32_t)whichHero->unit_state->hero.level) {
        G_HeroSetLevelWithPresentation(whichHero, (uint32_t)newLevel, jass_checkboolean(j, 3));
    }
    return 0;
}
uint32_t SetHeroLevel(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t level = jass_checkinteger(j, 2);
    if (whichHero && level > (int32_t)whichHero->unit_state->hero.level) {
        /* WC3 SetHeroLevel raises the level by granting enough XP to reach it
         * (level only increases). Route through the XP transition so skill
         * points and both Hero-level event families per crossed level stay
         * identical to ordinary XP gains. */
        G_HeroSetLevelWithPresentation(whichHero, (uint32_t)level, jass_checkboolean(j, 3));
    }
    return 0;
}
uint32_t GetHeroProperName(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    cstring_t name = whichHero && whichHero->unit_state ? whichHero->unit_state->proper_name : NULL;
    return jass_pushstring(j, name ? name : "");
}
/* The Hero's own name, read back by GetHeroProperName and shown as its title; a unit that is no Hero keeps none. */
uint32_t BlzSetHeroProperName(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    cstring_t name = jass_checkstring(j, 2);
    if (G_UnitIsHero(whichHero)) G_RenameUnit(whichHero, &whichHero->unit_state->proper_name, name);
    return 0;
}
uint32_t GetHeroLevel(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichHero ? whichHero->unit_state->hero.level : 0);
}
uint32_t SuspendHeroXP(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    if (whichHero) { G_InitUnitState(whichHero); whichHero->unit_state->hero.suspend_xp = flag; }
    return 0;
}
uint32_t IsSuspendedXP(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichHero && whichHero->unit_state->hero.suspend_xp);
}
uint32_t SelectHeroSkill(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    int32_t abilcode = jass_checkinteger(j, 2);
    if (whichHero) {
        G_HeroLearnSkill(whichHero, (uint32_t)abilcode);
    }
    return 0;
}
/* A timer can run before the status sweep. Sleep falls with SLEEPING (#2198)
 * and pulse markers end at their deadlines before same-time impacts (#1786). */
static bool api_unit_buff_active(edict_t *unit, uint32_t buff) {
    /* A unit that Immolation, Lightning Shield or Bladestorm hit carries their buff until the next pulse (#3114). */
    if (S_UnitHasPulseMark(unit, buff)) return true;
    /* Bladestorm keeps its immunity in BOww, but the spinning caster reads zero (#1786). */
    if (buff == MAKEFOURCC('B','O','w','w')) return false;
    if (S_UnitHasLifeDrainBuff(unit, buff)) return true;
    if (buff == MAKEFOURCC('B','N','b','f') && S_BreathWaveHit(unit)) return true;
    if (buff == MAKEFOURCC('B','U','s','l') || buff == MAKEFOURCC('B','H','b','z') ||
        buff == MAKEFOURCC('B','O','s','h') || buff == MAKEFOURCC('B','H','f','s'))
        return G_UnitStatusLevel(unit, buff) != 0;
    return G_UnitBuff(unit, buff) != NULL;
}

uint32_t GetUnitAbilityLevel(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t abilcode = jass_checkinteger(j, 2);
    /* A buff rawcode answers 1 while the unit has it, a common map test for "is this unit affected". 1.29.2 read 1
     * for buffs of rank 2 and 3 abilities (auras, Wind Walk, Frost Armor; #886); this returned the rank. */
    if (whichUnit && whichUnit->unit_state && !G_UnitAbilityLevel(whichUnit, (uint32_t)abilcode) &&
        (api_unit_buff_active(whichUnit, (uint32_t)abilcode) || S_UnitHasAuraBuff(whichUnit, (uint32_t)abilcode)))
        return jass_pushinteger(j, 1);
    if (whichUnit && (uint32_t)abilcode == ABILITY_RESCUABLE) return jass_pushinteger(j, G_GetRescue(whichUnit) != NULL);
    return jass_pushinteger(j, whichUnit ? (int32_t)G_UnitAbilityLevel(whichUnit, (uint32_t)abilcode) : 0);
}
uint32_t SetUnitAbilityLevel(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t abilcode = jass_checkinteger(j, 2);
    int32_t level = jass_checkinteger(j, 3);
    return jass_pushinteger(j, whichUnit ? (int32_t)G_UnitSetAbilityLevel(whichUnit, (uint32_t)abilcode, level) : 0);
}
uint32_t IncUnitAbilityLevel(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t abilcode = jass_checkinteger(j, 2);
    uint32_t cur;
    if (!whichUnit) return jass_pushinteger(j, 0);
    cur = G_UnitAbilityLevel(whichUnit, (uint32_t)abilcode);
    if (!cur) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)G_UnitSetAbilityLevel(whichUnit, (uint32_t)abilcode, (int32_t)cur + 1));
}
uint32_t DecUnitAbilityLevel(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const ability = (uint32_t)jass_checkinteger(j, 2);
    uint32_t const current = G_UnitAbilityLevel(unit, ability);
    if (current <= 1) return jass_pushinteger(j, (int32_t)current);
    return jass_pushinteger(j, (int32_t)G_UnitSetAbilityLevel(unit, ability, (int32_t)(current - 1)));
}
uint32_t GetHeroStr(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    bool includeBonuses = jass_checkboolean(j, 2);
    if (!whichHero || !whichHero->unit_state) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)whichHero->unit_state->hero.str - (includeBonuses ? 0 : whichHero->unit_state->hero.bonus_str));
}
uint32_t GetHeroAgi(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    bool includeBonuses = jass_checkboolean(j, 2);
    if (!whichHero || !whichHero->unit_state) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)whichHero->unit_state->hero.agi - (includeBonuses ? 0 : whichHero->unit_state->hero.bonus_agi));
}
uint32_t GetHeroInt(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    bool includeBonuses = jass_checkboolean(j, 2);
    if (!whichHero || !whichHero->unit_state) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)whichHero->unit_state->hero.intel - (includeBonuses ? 0 : whichHero->unit_state->hero.bonus_intel));
}
uint32_t GetUnitLevel(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) return jass_pushinteger(j, 0);
    /* #1792: a level-ten Blademaster's image reads five, the type's level.
     * The copied hero level still drives the image's attributes. */
    if (G_UnitIsHero(whichUnit) && !(whichUnit->aiflags & AI_ILLUSION))
        return jass_pushinteger(j, (int32_t)whichUnit->unit_state->hero.level);
    return jass_pushinteger(j, G_UnitLevel(whichUnit));
}
#define ORDER_ID_PAUSED 851973 // order id; what 1.29.2's GetUnitCurrentOrder reads for a script-paused unit (#1454)
/* A unit PauseUnit holds reads ORDER_ID_PAUSED from the pause to the end of the frame that lets it go, the unpausing
 * call included, then its own order again (pause-current-order.j: 0.05 s after the unpause the move read on). The
 * engine read the old order throughout. Only the script's answer changes: the order itself goes on under the pause.
 * Fix (#3218, #3179): so does a stunned or sleeping unit, a Storm Bolt's or Sleep's, and the order it takes then
 * (held-orders.j, buff-events.j). It read its old order or 0. */
uint32_t GetUnitCurrentOrder(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    unitState_t const *st = whichUnit ? whichUnit->unit_state : NULL;
    bool const freed = st && st->unpaused && st->unpaused == level.time; /* let go this frame */
    bool const stunned = whichUnit && !M_IsDead(whichUnit) && unit_hasstatusstate(whichUnit, WC3_STATUS_STATE_STUNNED);
    if (whichUnit && (G_UnitHasFlag(whichUnit, UNIT_FLAG_SCRIPT_PAUSED) || freed || stunned))
        return jass_pushinteger(j, ORDER_ID_PAUSED);
    /* Inside its own event a point patrol still reads 851990, as issued; 851991 only once the event has run
     * (input-order-events.j, stage 7, #3004). */
    jassContext_t const *event = jass_getcontext(j);
    uint32_t const current = whichUnit ? G_ScriptCurrentOrderId(whichUnit) : 0;
    uint32_t const order = current ? current : G_EndedOrderInItsEvent(whichUnit);
    bool const issuing = event->unit == whichUnit && (event->eventType == EVENT_PLAYER_UNIT_ISSUED_POINT_ORDER ||
                                                      event->eventType == EVENT_UNIT_ISSUED_POINT_ORDER);
    return jass_pushinteger(j, (int32_t)(issuing && order == ORDER_ID_PATROLLING ? (uint32_t)event->eventValue : order));
}
uint32_t UnitInventorySize(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? (int32_t)G_InventoryCapacity(whichUnit) : 0);
}
/* Fix (#3000): the player's own drop order, with no issued-order event: 1.29.2's carrier walks to the point, reading
 * 852001 (dropitem), and lets go from DropItemRange. An undroppable item and a paused or a dead carrier answer false
 * (drop-item-point.j). Ours put the item at the point at once, from any distance. */
uint32_t UnitDropItemPoint(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichItem = jass_checkhandle(j, 2, "item");
    vec2_t const point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return jass_pushboolean(j, whichUnit && !M_IsDead(whichUnit) && !G_UnitHasFlag(whichUnit, UNIT_FLAG_PAUSED) &&
                            G_IsItem(whichItem) && G_OrderDropItemAt(whichUnit, whichItem, &point));
}
uint32_t UnitDropItemSlot(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    edict_t *item = jass_checkhandle(j, 2, "item");
    uint32_t const slot = (uint32_t)jass_checkinteger(j, 3);
    return jass_pushboolean(j, G_MoveItemInInventory(unit, item, slot));
}
uint32_t UnitDropItemTarget(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichItem = jass_checkhandle(j, 2, "item");
    edict_t *target = jass_checkhandle(j, 3, "widget");
    /* Fix (#1715): onto a shop the drop is a sale, as a player's drag makes it; 1.29.2 answered true and sold
     * (drop-item-pawn.j). The engine only tried a handoff, which a shop refuses, and answered false. */
    return jass_pushboolean(j, G_OrderPawnItem(whichUnit, whichItem, target) || G_OrderGiveItemTarget(whichUnit, whichItem, target));
}
/* 1.29.2 (0x4aef70) refuses an attack type above 7, then hands the damage to the target's damage method, whose
 * attack/damage-type rules G_ScriptDamageAmount follows. A null attacktype or damagetype handle reads as 0.
 * Fix (#2953): otherwise it answers true, also for an amount of 0 or less and for an invulnerable or dead unit
 * (zero-damage.j); ours answered false to all of them. */
uint32_t UnitDamageTarget(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *target = jass_checkhandle(j, 2, "widget");
    float amount = jass_checknumber(j, 3);
    bool const attack = jass_checkboolean(j, 4);
    (void)jass_checkboolean(j, 5);
    uint32_t const *atk = jass_checkhandle(j, 6, "attacktype"), *dtype = jass_checkhandle(j, 7, "damagetype");
    uint32_t const *wtype = jass_checkhandle(j, 8, "weapontype");
    if (!whichUnit || !target || (atk && *atk >= SCRIPT_ATTACK_TYPES)) return jass_pushboolean(j, 0);
    if (G_IsItem(target)) { /* the whole amount, whatever its types, and true for a dead or an invulnerable one too */
        if (amount > 0.0f) G_DamageItem(target, amount);
        G_RunEventsNow();
        return jass_pushboolean(j, 1);
    }
    scriptDamage_t const dmg = { .source = whichUnit, .amount = amount, .atk = atk ? *atk : 0,
                                 .dtype = dtype ? *dtype : 0, .attack = attack };
    S_ScriptDamageTarget(target, &dmg, wtype ? *wtype : 0u);
    G_RunEventsNow(); /* a lethal hit's death triggers run before the native returns, as KillUnit's do */
    return jass_pushboolean(j, 1);
}
/* 1.29.2 (0x4aeea0) checks the attack type (7 at most) and the weapon type (24 at most), then hits the units at the
 * point as G_ScriptDamagePoint describes; it returns true for a living source whether or not anything was there. */
uint32_t UnitDamagePoint(jass_t *j) {
    edict_t *src = jass_checkhandle(j, 1, "unit");
    float const delay = jass_checknumber(j, 2), radius = jass_checknumber(j, 3);
    vec2_t const at = { jass_checknumber(j, 4), jass_checknumber(j, 5) };
    float const amount = jass_checknumber(j, 6);
    /* TODO: attack/ranged (the attack flag and the ranged bit) and the weapon type (its impact sound) are not used. */
    (void)jass_checkboolean(j, 7);
    (void)jass_checkboolean(j, 8);
    uint32_t const *atk = jass_checkhandle(j, 9, "attacktype"), *dtype = jass_checkhandle(j, 10, "damagetype");
    uint32_t const *wtype = jass_checkhandle(j, 11, "weapontype");
    if (!src || (atk && *atk >= SCRIPT_ATTACK_TYPES) || (wtype && *wtype > 24)) return jass_pushboolean(j, 0);
    scriptDamagePoint_t const hit = { .dmg = { .source = src, .amount = amount, .atk = atk ? *atk : 0,
                                               .dtype = dtype ? *dtype : 0 }, .at = at, .radius = radius, .delay = delay };
    G_ScriptDamagePoint(&hit);
    return jass_pushboolean(j, 1);
}
/* Retail 1.29.2 (probe-hero-ticks2.w3x, #2790): UnitAddType and UnitRemoveType mutate only the nine
 * classification words (G_UnitTypeWord: GIANT, SUMMONED, UNDEAD, MECHANICAL, PEON, SAPPER, TOWNHALL,
 * ANCIENT, TAUREN) and return false without modifying non-classification types (HERO, STRUCTURE, STUNNED...). */
uint32_t UnitAddType(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *whichUnitType = jass_checkhandle(j, 2, "unittype");
    if (!whichUnit || !whichUnitType || *whichUnitType >= 32 || !G_UnitTypeWord(*whichUnitType))
        return jass_pushboolean(j, 0);
    whichUnit->script_unit_types |= (1u << *whichUnitType);
    whichUnit->script_unit_types_removed &= ~(1u << *whichUnitType);
    return jass_pushboolean(j, 1);
}
uint32_t UnitRemoveType(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *whichUnitType = jass_checkhandle(j, 2, "unittype");
    if (!whichUnit || !whichUnitType || *whichUnitType >= 32 || !G_UnitTypeWord(*whichUnitType))
        return jass_pushboolean(j, 0);
    whichUnit->script_unit_types &= ~(1u << *whichUnitType);
    whichUnit->script_unit_types_removed |= 1u << *whichUnitType;
    return jass_pushboolean(j, 1);
}
/* The questions of the buff natives, arguments 2 to 8: positive, negative, magic, physical, timed life, aura, auto dispel. */
static uint32_t api_buff_sides(jass_t *j) {
    return (jass_checkboolean(j, 2) ? WC3_STATUS_BUFF_POSITIVE : 0) | (jass_checkboolean(j, 3) ? WC3_STATUS_BUFF_NEGATIVE : 0);
}
static buffFilter_t api_buff_filter(jass_t *j) {
    return (buffFilter_t){
        .sides = api_buff_sides(j),
        .kinds = (jass_checkboolean(j, 4) ? WC3_STATUS_BUFF_MAGICAL : 0) | (jass_checkboolean(j, 5) ? WC3_STATUS_BUFF_PHYSICAL : 0),
        .timed_life = jass_checkboolean(j, 6),
        .aura = jass_checkboolean(j, 7),
        .auto_dispel = jass_checkboolean(j, 8),
    };
}
static int32_t api_unit_count_buffs(jass_t *j) {
    buffFilter_t const filter = api_buff_filter(j);
    return G_CountBuffs(jass_checkhandle(j, 1, "unit"), &filter);
}
uint32_t UnitCountBuffsEx(jass_t *j) {
    return jass_pushinteger(j, api_unit_count_buffs(j));
}
uint32_t UnitHasBuffsEx(jass_t *j) {
    return jass_pushboolean(j, api_unit_count_buffs(j) != 0);
}
uint32_t UnitPauseTimedLife(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    uint32_t now;
    if (!whichUnit || G_UnitHasFlag(whichUnit, UNIT_FLAG_TIMED_LIFE_PAUSED) == flag) return 0;
    now = G_Time();
    FOR_LOOP(i, whichUnit->unit_state ? MAX_UNIT_STATUSES : 0) {
        heroabilitystatus_t *s = whichUnit->unit_state->statuses + i;
        if (!s->level || s->code != MAKEFOURCC('B', 'T', 'L', 'F')) continue;
        if (flag) {
            s->data = s->timestamp > now ? s->timestamp - now : 0;
            s->timestamp = 0;
        } else if (s->data) {
            s->timestamp = now + s->data;
            s->data = 0;
        }
    }
    G_SetUnitFlag(whichUnit, UNIT_FLAG_TIMED_LIFE_PAUSED, flag);
    unit_status_invalidate_update_mask(whichUnit);
    return 0;
}
uint32_t UnitResetCooldown(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    S_SpellScriptResetCooldowns(whichUnit);
    return 0;
}

uint32_t BlzGetUnitAbilityCooldownRemaining(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const abilityId = (uint32_t)jass_checkinteger(j, 2);
    return jass_pushnumber(j, S_SpellCooldownRemaining(whichUnit, abilityId));
}

uint32_t BlzEndUnitAbilityCooldown(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const abilityId = (uint32_t)jass_checkinteger(j, 2);
    S_SpellEndCooldown(whichUnit, abilityId);
    return 0;
}

/* The rank (1-based, as in 1.29.2's other Blz ability natives; level 0 writes nothing) of an ability the unit has;
 * another unit's copy and the type data stay as they are. A rank 1 cast after a set at level 1 waits the set
 * cooldown in 1.29.2; the level used to be read as 0-based (#1462). */
uint32_t BlzSetUnitAbilityCooldown(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    uint32_t const code = (uint32_t)jass_checkinteger(j, 2);
    int32_t const level = jass_checkinteger(j, 3);
    float const seconds = jass_checknumber(j, 4);
    if (unit && level >= 1 && G_UnitAbilityLevel(unit, code)) S_SpellSetUnitCooldown(unit, code, (uint32_t)level, seconds);
    return 0;
}

uint32_t SetUnitUseFood(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    G_SetUnitUseFood(unit, jass_checkboolean(j, 2));
    return 0;
}

uint32_t BlzStartUnitAbilityCooldown(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const abilityId = (uint32_t)jass_checkinteger(j, 2);
    float const cooldown = jass_checknumber(j, 3);
    S_SpellStartCooldownDuration(whichUnit, abilityId, cooldown);
    return 0;
}

/* 1.29.2 (enter-while-away.j): a Hero revived in another region than it fell in enters that one and leaves its own, the
 * filter inside the call and the triggers after the script. Neither happened here: G_RunEntities saw no step. */
static bool api_revive_hero(edict_t *hero, float x, float y) {
    vec2_t const fell = hero ? hero->s.origin2 : (vec2_t){ 0 };
    if (!G_ReviveHero(hero, x, y)) return false;
    G_PublishLeaveOrders(hero); /* a revived Paladin's Defend issued "undefend" inside the call (#3199) */
    G_UnitCrossed(hero, &fell);
    G_PublishEvent(hero, EVENT_PLAYER_HERO_REVIVE_FINISH);
    G_RunEventsNow();
    return true;
}

uint32_t ReviveHero(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    //bool doEyecandy = jass_checkboolean(j, 4);
    return jass_pushboolean(j, api_revive_hero(whichHero, x, y));
}
uint32_t ReviveHeroLoc(jass_t *j) {
    edict_t *whichHero = jass_checkhandle(j, 1, "unit");
    vec2_t const *location = jass_checkhandle(j, 2, "location");
    //bool doEyecandy = jass_checkboolean(j, 3);
    return jass_pushboolean(j, whichHero && location &&
        api_revive_hero(whichHero, location->x, location->y));
}
uint32_t SetUnitExploded(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool exploded = jass_checkboolean(j, 2);
    if (whichUnit && !(whichUnit->svflags & SVF_DEADMONSTER)) {
        if (exploded) whichUnit->aiflags |= AI_SCRIPT_EXPLODED;
        else whichUnit->aiflags &= ~AI_SCRIPT_EXPLODED;
    }
    return 0;
}
uint32_t SetUnitInvulnerable(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    if (whichUnit) G_SetUnitFlag(whichUnit, UNIT_FLAG_INVULNERABLE, flag);
    return 0;
}
uint32_t PauseUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    bool const was = whichUnit && G_UnitHasFlag(whichUnit, UNIT_FLAG_SCRIPT_PAUSED);
    if (!whichUnit) return 0;
    G_PauseUnit(whichUnit, flag);
    if (was == flag) return 0;
    if (flag) S_CargoHolderPaused(whichUnit);
    /* Fix (#3199): 1.29.2 raised a point order 851973 at (0, 0) for every unit it paused, then Defend's or Immolation's
     * off order, their triggers inside the call; a second pause raised nothing. The unpause issued the off order
     * after the script (owner-pause-events.j, undefend-events.j). Ours raised none of them. A stop held through the
     * pause took the off order's place at the unpause (#3218, held-orders.j case 0). */
    if (flag) G_PublishPointOrderEvents(whichUnit, ORDER_ID_PAUSED, &(vec2_t){ 0.0f, 0.0f });
    if (flag || !G_GetHeldOrder(whichUnit)) G_PublishLeaveOrders(whichUnit);
    if (flag) return G_RunEventsNow(), 0;
    G_UnpauseOrders(whichUnit); /* its order's event again, after the off orders, unless a stop waits (#3218) */
    S_RelightFire(whichUnit); /* a permanent Immolation that a script had put out (#3216, fire-return.j) */
    return 0;
}
uint32_t IsUnitPaused(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichUnit && api_unit_paused(whichUnit));
}
uint32_t SetUnitPathing(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool flag = jass_checkboolean(j, 2);
    if (whichUnit) G_SetUnitFlag(whichUnit, UNIT_FLAG_NO_PATHING, !flag || S_UnitWalksFreely(whichUnit));
    return 0;
}
uint32_t GetUnitPointValue(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? G_UnitData(whichUnit->class_id)->points : 0);
}
uint32_t GetUnitPointValueByType(jass_t *j) {
    return jass_pushinteger(j, G_UnitData((uint32_t)jass_checkinteger(j, 1))->points);
}
/* 1.29.2 runs the triggers of a script's pickup, use or drop before the native returns (item-death.j, item-life.j);
 * ours ran them at the frame's end, after the script had gone on. */
static uint32_t api_item_done(jass_t *j, bool done) {
    G_RunEventsNow();
    return jass_pushboolean(j, done);
}
uint32_t UnitAddItem(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichItem = jass_checkhandle(j, 2, "item");
    if (!whichUnit || !whichItem) return jass_pushboolean(j, false);
    if (G_ItemAbilityScriptedReattach(whichUnit, whichItem)) return api_item_done(j, true);
    item_t const *rec = G_ItemState(whichItem);
    if (rec && !rec->in_world)
        return api_item_done(j, G_TransferCarriedItem(whichUnit, whichItem));
    return api_item_done(j, G_PickupItem(whichUnit, whichItem));
}
uint32_t UnitAddItemById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t itemId = jass_checkinteger(j, 2);
    if (!whichUnit) return jass_pushnullhandle(j, "item");
    edict_t *item = SP_SpawnAtLocation(itemId, whichUnit->s.player, &whichUnit->s.origin2);
    if (item && G_PickupItem(whichUnit, item)) {
        G_RunEventsNow();
        return jass_pushlighthandle(j, item, "item");
    } else {
        if (item) G_RemoveItem(item);
        return jass_pushnullhandle(j, "item");
    }
}
uint32_t UnitAddItemToSlotById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t itemId = jass_checkinteger(j, 2);
    int32_t itemSlot = jass_checkinteger(j, 3);
    if (!whichUnit || itemSlot < 0 || (uint32_t)itemSlot >= G_InventoryCapacity(whichUnit)) {
        return jass_pushboolean(j, false);
    }
    edict_t *item = SP_SpawnAtLocation(itemId, whichUnit->s.player, &whichUnit->s.origin2);
    if (item && G_AddItemToSlot(whichUnit, item, (uint32_t)itemSlot)) {
        return api_item_done(j, true);
    } else {
        if (item) G_RemoveItem(item);
        return jass_pushboolean(j, false);
    }
}
/* 1.29.2 reports a script's drop too (item-life.j); ours said nothing. */
static void api_item_dropped(edict_t *unit, edict_t *item) {
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_DROP_ITEM, item);
    G_PublishEventWithSource(unit, EVENT_UNIT_DROP_ITEM, item);
    G_RunEventsNow();
}
uint32_t UnitRemoveItem(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichItem = jass_checkhandle(j, 2, "item");
    if (!whichUnit || !whichItem) {
        return 0;
    }
    FOR_LOOP(i, ITEM_PLACES) {
        if (G_InventoryItem(whichUnit, i) == whichItem) {
            if (!G_ItemAbilityScriptedRemove(whichUnit, whichItem) &&
                G_DropItemAtScripted(whichUnit, i, &whichUnit->s.origin2)) api_item_dropped(whichUnit, whichItem);
            break;
        }
    }
    return 0;
}
uint32_t UnitRemoveItemFromSlot(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t itemSlot = jass_checkinteger(j, 2);
    if (!whichUnit || itemSlot < 0 || (uint32_t)itemSlot >= G_InventoryCapacity(whichUnit)) {
        return jass_pushnullhandle(j, "item");
    }
    edict_t *item = G_InventoryItem(whichUnit, itemSlot);
    if (!item) return jass_pushnullhandle(j, "item");
    if (!G_ItemAbilityScriptedRemove(whichUnit, item)) {
        if (!G_DropItemAtScripted(whichUnit, (uint32_t)itemSlot, &whichUnit->s.origin2))
            return jass_pushnullhandle(j, "item");
        api_item_dropped(whichUnit, item);
    }
    return jass_pushlighthandle(j, item, "item");
}
uint32_t UnitHasItem(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichItem = jass_checkhandle(j, 2, "item");
    if (!whichUnit || !whichItem) return jass_pushboolean(j, 0);
    FOR_LOOP(i, ITEM_PLACES) {
        if (G_InventoryItem(whichUnit, i) == whichItem) return jass_pushboolean(j, 1);
    }
    return jass_pushboolean(j, 0);
}
uint32_t UnitItemInSlot(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t itemSlot = jass_checkinteger(j, 2);
    if (!whichUnit || itemSlot < 0 || (uint32_t)itemSlot >= G_InventoryCapacity(whichUnit)) {
        return jass_pushnullhandle(j, "item");
    }
    edict_t *item = G_InventoryItem(whichUnit, itemSlot);
    if (!item) return jass_pushnullhandle(j, "item");
    return jass_pushlighthandle(j, item, "item");
}
/* The three use natives order the unit to use an item it carries as a click on that item's slot does
 * (G_OrderUseItem): with no target, at a point, or on a widget. They return whether the order was taken; they were
 * stubs that returned false, so Monolith's computer ally never used its shard. */
uint32_t UnitUseItem(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit"), *whichItem = jass_checkhandle(j, 2, "item");
    return api_item_done(j, G_ScriptUseItem(whichUnit, whichItem));
}
uint32_t UnitUseItemPoint(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit"), *whichItem = jass_checkhandle(j, 2, "item");
    spellTarget_t const aim = { .type = SPELL_TARGET_POINT, .point = { jass_checknumber(j, 3), jass_checknumber(j, 4) } };
    /* 1.29.2 answers false whether the item was used or not: a Flare Gun, a Crystal Ball and a Staff of Silence fired,
     * a Flare Gun at a point off the map and a potion did not (#1525, tools/parity/probes/unit-use-item-more.j). This
     * answered whether the use was taken. */
    G_OrderUseItem(whichUnit, whichItem, &aim);
    return jass_pushboolean(j, false);
}
uint32_t UnitUseItemTarget(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit"), *whichItem = jass_checkhandle(j, 2, "item");
    edict_t *target = jass_checkhandle(j, 3, "widget");
    return jass_pushboolean(j, G_OrderUseItem(whichUnit, whichItem, &MAKE(spellTarget_t, .type = SPELL_TARGET_UNIT, .entity = target)));
}
uint32_t GetUnitRallyPoint(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    vec2_t point;
    /* Null without a rally point, as 1.29.2 answers; its coordinates still read 0. Ours made a location at (0, 0). */
    rallyTargetType_t const type = G_ResolveRallyTarget(whichUnit, &point, NULL);
    if (type == RALLY_TARGET_SELF || type == RALLY_TARGET_NONE) return jass_pushnullhandle(j, "location");
    API_ALLOC(vec2_t, location);
    *location = point;
    return 1;
}
uint32_t GetUnitRallyUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *target = NULL;
    rallyTargetType_t type;

    if (!whichUnit) return jass_pushnullhandle(j, "unit");
    type = G_ResolveRallyTarget(whichUnit, NULL, &target);
    if ((type == RALLY_TARGET_SELF || type == RALLY_TARGET_ENTITY) &&
        target && (target->svflags & SVF_MONSTER)) {
        return jass_pushlighthandle(j, target, "unit");
    }
    return jass_pushnullhandle(j, "unit");
}
uint32_t GetUnitRallyDestructable(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *target = NULL;
    rallyTargetType_t type;

    if (!whichUnit) return jass_pushnullhandle(j, "destructable");
    type = G_ResolveRallyTarget(whichUnit, NULL, &target);
    if (type == RALLY_TARGET_ENTITY && target && G_IsDestructable(target)) {
        return jass_pushlighthandle(j, target, "destructable");
    }
    return jass_pushnullhandle(j, "destructable");
}
uint32_t GetUnitLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    API_ALLOC(vec2_t, location);
    if (whichUnit) {
        *location = whichUnit->s.origin2;
    }
    return 1;
}
uint32_t GetUnitDefaultMoveSpeed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    /* The type's UnitBalance spd; it returned the current base speed, so after SetUnitMoveSpeed a script's
     * "reset to default" kept the set speed. */
    return jass_pushnumber(j, whichUnit && whichUnit->data.UnitBalance ? whichUnit->data.UnitBalance->speed : 0);
}
uint32_t GetOwningPlayer(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) {
        return jass_pushnullhandle(j, "player");
    }
    return jass_pushlighthandle(j, G_GetPlayerByNumber(whichUnit->s.player), "player");
}
uint32_t GetUnitTypeId(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? (int32_t)whichUnit->class_id : 0);
}
static uint32_t JassPushRaceHandle(jass_t *j, int32_t value);
uint32_t GetUnitRace(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t race = whichUnit && whichUnit->data.UnitData
        ? WC3_JassRaceFromString(whichUnit->data.UnitData->race) : 0;
    return JassPushRaceHandle(j, race);
}
uint32_t GetUnitName(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    cstring_t name = whichUnit ? G_UnitDisplayName(whichUnit) : NULL;
    return jass_pushstring(j, name ? name : "");
}
/* Names this one unit (GetUnitName, info panel, hover); other units of its type keep the type's Name. */
uint32_t BlzSetUnitName(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    cstring_t name = jass_checkstring(j, 2);
    if (whichUnit && *name) G_InitUnitState(whichUnit), G_RenameUnit(whichUnit, &whichUnit->unit_state->name, name);
    return 0;
}
uint32_t GetUnitFoodUsed(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? whichUnit->data.UnitBalance->foodUsed : 0);
}
uint32_t GetUnitFoodMade(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? whichUnit->data.UnitBalance->foodMade : 0);
}
uint32_t IsUnitInGroup(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    ggroup_t *whichGroup = jass_checkhandle(j, 2, "group");
    if (!whichUnit || !whichGroup) return jass_pushboolean(j, 0);
    FOR_LOOP(i, whichGroup->num_units) {
        if (whichGroup->units[i] == whichUnit) return jass_pushboolean(j, 1);
    }
    return jass_pushboolean(j, 0);
}
uint32_t IsUnitInForce(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *whichForce = jass_checkhandle(j, 2, "force");
    if (!whichUnit || !whichForce) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, (*whichForce) & (1 << whichUnit->s.player));
}
uint32_t IsUnitOwnedByPlayer(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, whichUnit->s.player == PLAYER_NUM(whichPlayer));
}
uint32_t IsUnitAlly(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j,
        G_PlayerTreatsPlayerAsAlly(PLAYER_NUM(whichPlayer), whichUnit->s.player));
}
uint32_t IsUnitEnemy(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j,
        !G_PlayerTreatsPlayerAsAlly(PLAYER_NUM(whichPlayer), whichUnit->s.player));
}
uint32_t IsUnitVisible(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    uint32_t viewer;
    if (!whichUnit || !whichUnit->inuse || !whichPlayer) return jass_pushboolean(j, 0);
    viewer = PLAYER_NUM(whichPlayer);
    /* Neutral viewers see even a hidden unit without a sight source. Their terrain queries
     * still read the fog grid (neutral-sight.j, #1117). */
    if (viewer >= PLAYER_NEUTRAL_AGGRESSIVE && viewer <= PLAYER_NEUTRAL_PASSIVE)
        return jass_pushboolean(j, 1);
    /* A hidden unit can still sit on visible ground (#2451). Stealth keeps its detection rules. */
    if ((whichUnit->s.renderfx & RF_HIDDEN) && !S_UnitUsesInvisibilityRenderFlag(whichUnit))
        return jass_pushboolean(j, G_FowPointState(viewer, &whichUnit->s.origin2) == WC3_FOG_STATE_VISIBLE);
    /* The native asks for current unit visibility, not remembered buildings
     * in explored fog. This includes Faerie Fire's target-only sight. */
    return jass_pushboolean(j, !S_UnitIsHiddenFromPlayer(whichUnit, viewer) &&
        G_FowPlayerCanHoverEntity(viewer, whichUnit));
}
uint32_t IsUnitDetected(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, S_UnitIsDetectedByPlayer(whichUnit, PLAYER_NUM(whichPlayer)));
}
uint32_t IsUnitInvisible(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, S_UnitIsInvisibleToPlayer(whichUnit, PLAYER_NUM(whichPlayer)));
}
/* Retail 1.29.2 (fog-blackmask-probe.j, #2794): IsUnitFogged/IsUnitMasked answer true when a unit is not
 * currently visible to the viewer and its terrain point is in the queried fog/mask state. Both were stubbed 0. */
static uint32_t G_UnitFogStateIs(jass_t *j, uint32_t state) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    player_t *player = jass_checkhandle(j, 2, "player");
    uint32_t viewer;
    if (!unit || !unit->inuse || !player) return jass_pushboolean(j, 0);
    viewer = PLAYER_NUM(player);
    if (viewer >= PLAYER_NEUTRAL_AGGRESSIVE && viewer <= PLAYER_NEUTRAL_PASSIVE) return jass_pushboolean(j, 0);
    if (!((unit->s.renderfx & RF_HIDDEN) && !S_UnitUsesInvisibilityRenderFlag(unit)) &&
        !S_UnitIsHiddenFromPlayer(unit, viewer) && G_FowPlayerCanHoverEntity(viewer, unit))
        return jass_pushboolean(j, 0);
    return jass_pushboolean(j, G_FowPointState(viewer, &unit->s.origin2) == state);
}
uint32_t IsUnitFogged(jass_t *j) { return G_UnitFogStateIs(j, WC3_FOG_STATE_FOGGED); }
uint32_t IsUnitMasked(jass_t *j) { return G_UnitFogStateIs(j, WC3_FOG_STATE_MASKED); }
uint32_t IsUnitSelected(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    if (!whichUnit || !whichPlayer) return jass_pushboolean(j, 0);
    /* Selected on any machine that plays the player (g_views.c). */
    return jass_pushboolean(j, !!(whichUnit->selected & G_PlayerSelectionMask(PLAYER_NUM(whichPlayer))));
}
/* Retail 1.29.2 (probe-hero-ticks.w3x, #2790): IsUnitRace compares the unit's UnitData race against the
 * JASS race handle; this was stubbed false. */
uint32_t IsUnitRace(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t const *whichRace = jass_checkhandle(j, 2, "race");
    if (!whichUnit || !whichUnit->data.UnitData || !whichRace) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, WC3_JassRaceFromString(whichUnit->data.UnitData->race) == *whichRace);
}

/* Retail 1.29.2 (probe-hero-ticks.w3x / probe-hero-ticks2.w3x, #2790): UNIT_TYPE_GROUND holds for ground
 * movement classes (foot, horse, hover) and is false for fly, amph, float and no-movement structures/units. */
static bool api_unit_is_ground(edict_t const *u) {
    cstring_t const move = u && u->data.UnitData ? u->data.UnitData->moveTypeName : NULL;
    if (!u || (u->aiflags & AI_FLYING)) return false;
    return move && (!strcasecmp(move, "foot") || !strcasecmp(move, "horse") || !strcasecmp(move, "hover"));
}

/* Whether the weapon's target list names the type. One that names none hits ground and air units, yet 1.29.2's Footman
 * with an empty list was neither type (empty-unit-fields.j, #2939). A row built in code has no list. */
static bool api_weapon_lists(UnitWeapon_t const *row, uint32_t targs, uint32_t flag, cstring_t word) {
    if (!row || !row->targetsAllowedText) return (targs & flag) != 0;
    PARSE_LIST(row->targetsAllowedText, name, parse_segment) if (!strcasecmp(name, word)) return true;
    return false;
}

static bool api_weapon_matches_unit_type(UnitWeapon_t const *row, weaponType_t weapon, uint32_t targs, uint32_t type) {
    switch (type) {
    case 5: return api_weapon_lists(row, targs, WC3_TARGET_FLAG_AIR, "air"); /* UNIT_TYPE_ATTACKS_FLYING */
    case 6: return api_weapon_lists(row, targs, WC3_TARGET_FLAG_GROUND, "ground"); /* UNIT_TYPE_ATTACKS_GROUND */
    case 7: return weapon == WPN_NORMAL; /* UNIT_TYPE_MELEE_ATTACKER */
    case 8: return weapon != WPN_NONE && weapon != WPN_NORMAL; /* UNIT_TYPE_RANGED_ATTACKER */
    default: return false;
    }
}

static bool api_unit_attack_matches_type(edict_t const *u, uint32_t type) {
    uint32_t const mask = S_UnitWeaponsOn(u);
    if (!u || !u->unit_state || !mask) return false;
    UnitWeapons_t const *w = u->data.UnitWeapons;
    unitAttack_t const *one = &u->unit_state->attack1, *two = &u->unit_state->attack2;
    if ((mask & 1u) && api_weapon_matches_unit_type(w ? &w->attack1 : NULL, one->weapon, one->targetsAllowed, type)) return true;
    if ((mask & 2u) && api_weapon_matches_unit_type(w ? &w->attack2 : NULL, two->weapon, two->targetsAllowed, type)) return true;
    return false;
}

static bool api_unit_id_attack_matches_type(UnitWeapons_t const *w, uint32_t type) {
    extern cstring_t weapon_type[];
    if (!w || !w->attacksEnabled) return false;
    if ((w->attacksEnabled & 1u) && w->attack1.damageDice > 0 &&
        api_weapon_matches_unit_type(&w->attack1, (weaponType_t)FindEnumValue(w->attack1.weaponType, weapon_type),
                                     (uint32_t)w->attack1.targetsAllowed, type))
        return true;
    if ((w->attacksEnabled & 2u) && w->attack2.damageDice > 0 &&
        api_weapon_matches_unit_type(&w->attack2, (weaponType_t)FindEnumValue(w->attack2.weaponType, weapon_type),
                                     (uint32_t)w->attack2.targetsAllowed, type))
        return true;
    return false;
}

static bool api_unit_has_any_buff(edict_t const *u, uint32_t const *codes, uint32_t count) {
    FOR_LOOP(i, count) if (S_UnitHasStatus(u, codes[i])) return true;
    return false;
}

static bool api_unit_is_snared(edict_t const *u) {
    static uint32_t const buffs[] = {
        MAKEFOURCC('B','e','n','s'), MAKEFOURCC('B','e','n','a'), MAKEFOURCC('B','e','n','g'),
        MAKEFOURCC('B','w','e','a'), MAKEFOURCC('B','w','e','b'),
    };
    return api_unit_has_any_buff(u, buffs, sizeof(buffs) / sizeof(*buffs));
}

static bool api_unit_is_poisoned(edict_t const *u) {
    static uint32_t const buffs[] = {
        MAKEFOURCC('B','s','p','o'), MAKEFOURCC('B','s','s','d'), MAKEFOURCC('B','p','o','i'),
        MAKEFOURCC('B','p','s','d'), MAKEFOURCC('B','I','p','b'), MAKEFOURCC('B','I','p','d'),
    };
    return api_unit_has_any_buff(u, buffs, sizeof(buffs) / sizeof(*buffs));
}

/* Retail 1.29.2 (probe-hero-ticks.w3x / probe-hero-ticks2.w3x, #2790): evaluate every UNIT_TYPE_* from
 * authoritative unit state, enabled weapons, and classification words. Previously weapon types (5..8) and
 * status types (12, 13, 21, 24..26) returned false, UNDEAD checked UnitData.race instead of classification,
 * and SUMMONED ignored utyp="summoned" and UnitRemoveType. */
uint32_t IsUnitType(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t *whichUnitType = jass_checkhandle(j, 2, "unittype");
    if (!whichUnit || !whichUnitType) return jass_pushboolean(j, 0);
    switch (*whichUnitType) {
    case 0: return jass_pushboolean(j, G_UnitIsHero(whichUnit)); /* UNIT_TYPE_HERO */
    case 1: return jass_pushboolean(j, M_IsDead(whichUnit)); /* UNIT_TYPE_DEAD */
    case WC3_UNIT_TYPE_STRUCTURE: return jass_pushboolean(j, G_UnitIsStructure(whichUnit));
    case 3: return jass_pushboolean(j, (whichUnit->aiflags & AI_FLYING) != 0); /* UNIT_TYPE_FLYING */
    case WC3_UNIT_TYPE_GROUND: return jass_pushboolean(j, api_unit_is_ground(whichUnit));
    case 5: /* UNIT_TYPE_ATTACKS_FLYING */
    case 6: /* UNIT_TYPE_ATTACKS_GROUND */
    case 7: /* UNIT_TYPE_MELEE_ATTACKER */
    case 8: /* UNIT_TYPE_RANGED_ATTACKER */
        return jass_pushboolean(j, api_unit_attack_matches_type(whichUnit, *whichUnitType));
    case WC3_UNIT_TYPE_SUMMONED:
        if (whichUnit->script_unit_types_removed & (1u << WC3_UNIT_TYPE_SUMMONED)) return jass_pushboolean(j, 0);
        return jass_pushboolean(j, whichUnit->summon_ability != 0 || G_UnitHasClassification(whichUnit, WC3_UNIT_TYPE_SUMMONED));
    case 11: /* UNIT_TYPE_STUNNED: 1.29.2 answers false through Storm Bolt/War Stomp/Sleep and rejects UnitAddType (#1785, #2790). */
        return jass_pushboolean(j, 0);
    case 12: /* UNIT_TYPE_PLAGUED */
        return jass_pushboolean(j, S_UnitHasStatus(whichUnit, MAKEFOURCC('B','a','p','l')));
    case 13: /* UNIT_TYPE_SNARED */
        return jass_pushboolean(j, api_unit_is_snared(whichUnit));
    case 21: /* UNIT_TYPE_POISONED */
        return jass_pushboolean(j, api_unit_is_poisoned(whichUnit));
    case WC3_UNIT_TYPE_POLYMORPHED: return jass_pushboolean(j, S_UnitPolymorphed(whichUnit));
    /* Fix (#2156): Sleep's target reads SLEEPING too, as 1.29.2's did (sleep-spell.j); only night sleep did. */
    case 23: /* UNIT_TYPE_SLEEPING */
        return jass_pushboolean(j, G_UnitIsSleeping(whichUnit) || unit_hasstatusstate(whichUnit, WC3_STATUS_STATE_SLEEPING));
    case 24: /* UNIT_TYPE_RESISTANT */ return jass_pushboolean(j, S_UnitIsResistant(whichUnit));
    case 25: /* UNIT_TYPE_ETHEREAL */ return jass_pushboolean(j, unit_hasstatusstate(whichUnit, WC3_STATUS_STATE_ETHEREAL));
    case 26: /* UNIT_TYPE_MAGIC_IMMUNE */ return jass_pushboolean(j, S_UnitSpellImmune(whichUnit));
    default:
        /* Giant, undead, mechanical, peon, sapper, townhall, ancient, tauren: unit classification words. */
        return jass_pushboolean(j, G_UnitHasClassification(whichUnit, *whichUnitType));
    }
}
uint32_t IsUnit(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichSpecifiedUnit = jass_checkhandle(j, 2, "unit");
    return jass_pushboolean(j, whichUnit != NULL && whichUnit == whichSpecifiedUnit);
}
uint32_t IsUnitInRange(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *otherUnit = jass_checkhandle(j, 2, "unit");
    float distance = jass_checknumber(j, 3);
    if (!whichUnit || !otherUnit) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, Vector2_distance(&whichUnit->s.origin2, &otherUnit->s.origin2) <= distance);
}
uint32_t IsUnitInRangeXY(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float x = jass_checknumber(j, 2);
    float y = jass_checknumber(j, 3);
    float distance = jass_checknumber(j, 4);
    if (!whichUnit) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, Vector2_distance(&whichUnit->s.origin2, &MAKE(vec2_t, x, y)) <= distance);
}
uint32_t IsUnitInRangeLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    vec2_t const *whichLocation = jass_checkhandle(j, 2, "location");
    float distance = jass_checknumber(j, 3);
    if (!whichUnit || !whichLocation) return jass_pushboolean(j, 0);
    return jass_pushboolean(j, Vector2_distance(&whichUnit->s.origin2, whichLocation) <= distance);
}
/* Hidden is ShowUnit(u, false), cargo and the like, never invisibility, which shares RF_HIDDEN: 1.29.2 answers false
 * for a unit under Invisibility or in Wind Walk, so scripts that skip hidden units skipped every invisible one (#1686). */
uint32_t IsUnitHidden(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichUnit && (whichUnit->s.renderfx & RF_HIDDEN) && !S_UnitUsesInvisibilityRenderFlag(whichUnit));
}
uint32_t IsUnitIllusion(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichUnit && (whichUnit->aiflags & AI_ILLUSION));
}
uint32_t IsUnitInTransport(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    edict_t *whichTransport = jass_checkhandle(j, 2, "unit");
    return jass_pushboolean(j, whichUnit && whichTransport &&
                              S_UnitHolder(whichUnit) == whichTransport);
}
uint32_t IsUnitLoaded(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichUnit && S_UnitHolder(whichUnit) != NULL);
}
/* A hero's rawcode starts with a capital letter, the rule World Editor follows when it numbers custom heroes (H000)
 * and units (h000). The id arrives in engine byte order, first letter in the low byte. */
uint32_t IsHeroUnitId(jass_t *j) { return jass_pushboolean(j, G_UnitIdIsHero((uint32_t)jass_checkinteger(j, 1))); }
/* The UNIT_TYPE_* a unit type's data answers: hero, structure, its movement, enabled weapons, and the words of its
 * classification list. States of a live unit (dead, stunned, polymorphed...) are false for a type. */
uint32_t IsUnitIdType(jass_t *j) {
    uint32_t id = (uint32_t)jass_checkinteger(j, 1);
    uint32_t const *type = jass_checkhandle(j, 2, "unittype");
    UnitData_t const *data = G_UnitData(id);
    bool flying = data && data->moveTypeName && !strcasecmp(data->moveTypeName, "fly");
    if (!type) return jass_pushboolean(j, 0);
    switch (*type) {
    case 0: return jass_pushboolean(j, G_UnitIdIsHero(id)); /* UNIT_TYPE_HERO */
    case WC3_UNIT_TYPE_STRUCTURE: return jass_pushboolean(j, G_UnitIsBuilding(id));
    case 3: return jass_pushboolean(j, flying); /* UNIT_TYPE_FLYING */
    case WC3_UNIT_TYPE_GROUND: return jass_pushboolean(j, !flying);
    case 5: /* UNIT_TYPE_ATTACKS_FLYING */
    case 6: /* UNIT_TYPE_ATTACKS_GROUND */
    case 7: /* UNIT_TYPE_MELEE_ATTACKER */
    case 8: /* UNIT_TYPE_RANGED_ATTACKER */
        return jass_pushboolean(j, api_unit_id_attack_matches_type(G_UnitWeapons(id), *type));
    }
    cstring_t const word = G_UnitTypeWord(*type);
    return jass_pushboolean(j, word && G_UnitRowsHaveClassification(G_UnitBalance(id), data, word));
}
uint32_t UnitShareVision(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    player_t *whichPlayer = jass_checkhandle(j, 2, "player");
    bool share = jass_checkboolean(j, 3);
    if (whichUnit && whichPlayer)
        G_SetUnitSharedVision(whichUnit, PLAYER_NUM(whichPlayer), share);
    return 0;
}
uint32_t UnitSuspendDecay(jass_t *j) {
    G_SuspendDecay(jass_checkhandle(j, 1, "unit"), jass_checkboolean(j, 2));
    return 0;
}
uint32_t UnitAddAbility(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t abilityId = jass_checkinteger(j, 2);
    return jass_pushboolean(j, G_ActorAddSkill(whichUnit, abilityId));
}
uint32_t UnitRemoveAbility(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t abilityId = jass_checkinteger(j, 2);
    /* Defend or Immolation issues its off order twice inside the call, the level reading 0 (#3199). */
    if (G_RemoveLeaveToggle(whichUnit, abilityId)) return G_RunEventsNow(), jass_pushboolean(j, true);
    if (G_DeleteHeroAbility(whichUnit, abilityId)) return jass_pushboolean(j, true);
    /* Retail also removes a buff by its rawcode. */
    return jass_pushboolean(j, G_RemoveUnitBuff(whichUnit, abilityId));
}
uint32_t BlzDeleteHeroAbility(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    G_DeleteHeroAbility(unit, (uint32_t)jass_checkinteger(j, 2));
    return 0;
}
uint32_t UnitMakeAbilityPermanent(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool permanent = jass_checkboolean(j, 2);
    uint32_t abilityId = jass_checkinteger(j, 3);
    return jass_pushboolean(j, G_ActorSetSkillPermanent(whichUnit, abilityId, permanent));
}
/* The plain native asks for no kind, a timed life and auras: 1.29.2 answers both alike (life-removal.j). */
uint32_t UnitRemoveBuffs(jass_t *j) {
    buffFilter_t const filter = { .sides = api_buff_sides(j), .timed_life = true, .aura = true };
    G_RemoveBuffs(jass_checkhandle(j, 1, "unit"), &filter);
    return 0;
}
uint32_t UnitRemoveBuffsEx(jass_t *j) {
    buffFilter_t const filter = api_buff_filter(j);
    G_RemoveBuffs(jass_checkhandle(j, 1, "unit"), &filter);
    return 0;
}
uint32_t UnitAddSleep(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    bool add = jass_checkboolean(j, 2);
    G_UnitSetCanSleep(whichUnit, add);
    return 0;
}
uint32_t UnitCanSleep(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, G_UnitCanSleep(whichUnit));
}
uint32_t UnitAddSleepPerm(jass_t *j) {
    /* Sleep Always (Asla) has separate ability-owned semantics (including its
     * Sleep Once/Allow On Any Player Slot data). Keep this native conservative
     * until that ability is represented instead of aliasing it to night sleep. */
    (void)j;
    return 0;
}
uint32_t UnitCanSleepPerm(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, whichUnit && G_ActorHasSkill(whichUnit, "Asla"));
}
uint32_t UnitIsSleeping(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, G_UnitIsSleeping(whichUnit));
}
uint32_t UnitWakeUp(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    G_UnitWakeUp(whichUnit);
    return 0;
}
uint32_t UnitApplyTimedLife(jass_t *j) {
    /* Scripts spawn effect dummies this way; a stub left them (and their looping models) alive forever. */
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    float duration = jass_checknumber(j, 3);
    if (!whichUnit || !whichUnit->inuse || duration <= 0.0f) return 0;
    S_SpellApplyTimedLife(whichUnit, 1, duration);
    /* Fix (#1741): the unit becomes a summon, as 1.29.2's did: IsUnitType(u, UNIT_TYPE_SUMMONED) read true and Purge,
     * Dispel Magic and Control Magic took it (unit-buff-timers-3.j). UnitRemoveType takes it back, as for UnitAddType. */
    whichUnit->script_unit_types |= 1u << WC3_UNIT_TYPE_SUMMONED;
    whichUnit->script_unit_types_removed &= ~(1u << WC3_UNIT_TYPE_SUMMONED);
    return 0;
}

uint32_t BlzUnitCancelTimedLife(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    /* Retail expires the timer immediately, including while paused. The summoned type alone is insufficient. */
    if (S_SpellRemoveTimedLife(whichUnit)) return KillUnit(j);
    return 0;
}
/* The string-order natives resolve their string as retail does (the order table, then a unit type's UnitUI name:
 * "footman" trains, "barracks" builds) and issue that id exactly as their ById sibling; a string that is neither
 * returns false, a rawcode string ("hfoo") included. */
uint32_t IssueImmediateOrder(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return api_order_result(j, G_ScriptImmediateOrder(whichUnit, G_StringOrderId(jass_checkstring(j, 2))));
}
uint32_t IssueImmediateOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return api_order_result(j, G_ScriptImmediateOrder(whichUnit, (uint32_t)jass_checkinteger(j, 2)));
}
uint32_t IssuePointOrder(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    vec2_t const point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return api_script_point_order(j, whichUnit, order, &point);
}
uint32_t IssuePointOrderLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    return api_script_point_order(j, whichUnit, order, jass_checkhandle(j, 3, "location"));
}
uint32_t IssuePointOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    vec2_t const point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return api_script_point_order(j, whichUnit, order, &point);
}
uint32_t IssuePointOrderByIdLoc(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    return api_script_point_order(j, whichUnit, order, jass_checkhandle(j, 3, "location"));
}
uint32_t IssueTargetOrder(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = G_StringOrderId(jass_checkstring(j, 2));
    return api_order_result(j, G_ScriptTargetOrder(whichUnit, order, jass_checkhandle(j, 3, "widget")));
}
uint32_t IssueTargetOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    return api_order_result(j, G_ScriptTargetOrder(whichUnit, order, jass_checkhandle(j, 3, "widget")));
}
uint32_t BlzQueueImmediateOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    cstring_t name;
    if (!whichUnit || M_IsDead(whichUnit)) return jass_pushboolean(j, false);
    if (!G_UnitHasActiveOrder(whichUnit)) return jass_pushboolean(j, G_IssueImmediateOrderById(whichUnit, order));
    name = G_OrderId2String(order);
    return jass_pushboolean(j, name && G_QueueUnitOrder(whichUnit, name, UNIT_ORDER_TARGET_NONE,
                                                        NULL, NULL, whichUnit->s.player, 0.0f, 0));
}
uint32_t BlzQueuePointOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    vec2_t point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    cstring_t name;
    if (!whichUnit || M_IsDead(whichUnit)) return jass_pushboolean(j, false);
    if (!G_UnitHasActiveOrder(whichUnit)) return jass_pushboolean(j, G_IssuePointOrderById(whichUnit, order, &point));
    name = G_OrderId2String(order);
    return jass_pushboolean(j, name && G_IssueUnitPointOrder(whichUnit, name, &point, true, whichUnit->s.player, 0.0f));
}
uint32_t BlzQueueTargetOrderById(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    uint32_t const order = (uint32_t)jass_checkinteger(j, 2);
    edict_t *target = jass_checkhandle(j, 3, "widget");
    cstring_t name;
    if (!whichUnit || M_IsDead(whichUnit)) return jass_pushboolean(j, false);
    if (!G_UnitHasActiveOrder(whichUnit)) return jass_pushboolean(j, G_IssueTargetOrderById(whichUnit, order, target));
    name = G_OrderId2String(order);
    return jass_pushboolean(j, name && G_IssueUnitTargetOrder(whichUnit, name, target, true, whichUnit->s.player));
}
/* The one it is on and those behind it. */
uint32_t BlzGetUnitOrderCount(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit || M_IsDead(whichUnit)) return jass_pushinteger(j, 0);
    return jass_pushinteger(j, (int32_t)(G_UnitQueuedOrderCount(whichUnit) + G_UnitHasActiveOrder(whichUnit)));
}
uint32_t BlzUnitClearOrders(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) return 0;
    G_ClearUnitOrderQueue(whichUnit);
    if (!jass_checkboolean(j, 2)) G_EndUnitOrder(whichUnit);
    return 0;
}
uint32_t BlzUnitForceStopOrder(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (!whichUnit) return 0;
    if (jass_checkboolean(j, 2)) G_ClearUnitOrderQueue(whichUnit);
    G_EndUnitOrder(whichUnit);
    return 0;
}
/* TODO: one unit's two weapons share their cooldown here, so either index ends it. */
uint32_t BlzResetUnitAttack(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    if (whichUnit && whichUnit->unit_state) whichUnit->unit_state->attack_cooldown_end_time = 0;
    return 0;
}
uint32_t IssueInstantTargetOrder(jass_t *j) {
    //edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    //cstring_t order = jass_checkstring(j, 2);
    //handle_t targetWidget = jass_checkhandle(j, 3, "widget");
    //handle_t instantTargetWidget = jass_checkhandle(j, 4, "widget");
    return jass_pushboolean(j, 0);
}
uint32_t IssueInstantTargetOrderById(jass_t *j) {
    //edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    //int32_t order = jass_checkinteger(j, 2);
    //handle_t targetWidget = jass_checkhandle(j, 3, "widget");
    //handle_t instantTargetWidget = jass_checkhandle(j, 4, "widget");
    return jass_pushboolean(j, 0);
}
/* IssueBuildOrderById with the building named by its UnitUI name ("barracks"); false for a name no unit has. */
uint32_t IssueBuildOrder(jass_t *j) {
    edict_t *whichPeon = jass_checkhandle(j, 1, "unit");
    uint32_t const type = G_UnitIdByName(jass_checkstring(j, 2));
    vec2_t point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    return api_order_result(j, whichPeon && type && G_IssueBuildOrder(whichPeon, type, &point));
}
uint32_t IssueBuildOrderById(jass_t *j) {
    edict_t *whichPeon = jass_checkhandle(j, 1, "unit");
    uint32_t unitId = (uint32_t)jass_checkinteger(j, 2);
    vec2_t point = { jass_checknumber(j, 3), jass_checknumber(j, 4) };
    bool accepted;

    accepted = G_IssueBuildOrder(whichPeon, unitId, &point);
    return api_order_result(j, accepted);
}
/* The three natives work on the unit asked for: a Haunted or Entangled mine and the Gold Mine under it have a count each
 * in 1.29.2 (covered-mine-gold.j, #3338). They worked on the covered mine for both (#1679). */
uint32_t SetResourceAmount(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t amount = jass_checkinteger(j, 2);
    if (whichUnit) whichUnit->resources = MAX(0, amount);
    return 0;
}
uint32_t AddResourceAmount(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t amount = jass_checkinteger(j, 2);
    if (whichUnit) whichUnit->resources += amount;
    return 0;
}
uint32_t GetResourceAmount(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    return jass_pushinteger(j, whichUnit ? whichUnit->resources : 0);
}
uint32_t WaygateGetDestinationX(jass_t *j) {
    edict_t *waygate = jass_checkhandle(j, 1, "unit");
    vec2_t destination = {0};
    S_WaygateGetDestination(waygate, &destination);
    return jass_pushnumber(j, destination.x);
}
uint32_t WaygateGetDestinationY(jass_t *j) {
    edict_t *waygate = jass_checkhandle(j, 1, "unit");
    vec2_t destination = {0};
    S_WaygateGetDestination(waygate, &destination);
    return jass_pushnumber(j, destination.y);
}
uint32_t WaygateSetDestination(jass_t *j) {
    edict_t *waygate = jass_checkhandle(j, 1, "unit");
    vec2_t destination = { jass_checknumber(j, 2), jass_checknumber(j, 3) };
    S_WaygateSetDestination(waygate, &destination);
    return 0;
}
uint32_t WaygateActivate(jass_t *j) {
    edict_t *waygate = jass_checkhandle(j, 1, "unit");
    bool activate = jass_checkboolean(j, 2);
    S_WaygateSetActive(waygate, activate);
    return 0;
}
uint32_t WaygateIsActive(jass_t *j) {
    edict_t *waygate = jass_checkhandle(j, 1, "unit");
    return jass_pushboolean(j, S_WaygateIsActive(waygate));
}
uint32_t UnitAddIndicator(jass_t *j) {
    edict_t *whichUnit = jass_checkhandle(j, 1, "unit");
    int32_t red = jass_checkinteger(j, 2);
    int32_t green = jass_checkinteger(j, 3);
    int32_t blue = jass_checkinteger(j, 4);
    int32_t alpha = jass_checkinteger(j, 5);
    color32_t color = MAKE(color32_t,
        (uint8_t)MAX(0, MIN(255, red)),
        (uint8_t)MAX(0, MIN(255, green)),
        (uint8_t)MAX(0, MIN(255, blue)),
        (uint8_t)MAX(0, MIN(255, alpha)));

    G_SendWidgetIndicator(whichUnit, color, currentplayer);
    return 0;
}
/* Creep leash opt-in/out is separate from AI's replaceable guard-post roster. */
uint32_t SetUnitCreepGuard(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    bool enabled = jass_checkboolean(j, 2);
    if (unit) G_CreepGuardSetEnabled(unit, enabled);
    return 0;
}
uint32_t RemoveGuardPosition(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_BotRemoveGuardPosition(unit);
    return 0;
}
uint32_t RecycleGuardPosition(jass_t *j) {
    edict_t *unit = jass_checkhandle(j, 1, "unit");
    if (unit) G_BotRecycleGuardPosition(unit);
    return 0;
}
/* 1.29.2 runs the order triggers of the unit a script creates before the native returns: a computer's unit logged
 * stop and 851974, a Priest healon, ahead of the script's next line (#1256). Queued for the frame's pass, they ran
 * after it, so a trigger saw the script's later state. Earlier queued events go first, as with KillUnit.
 * A rawcode no unit table names (a typo, a unit the map's object data lost) gives null in 1.29.2; ours made a
 * ghost unit with no life or weapon that never died (#1746). */
static edict_t *api_create_unit(uint32_t player, uint32_t type, vec2_t const *at, float facing) {
    if (!G_UnitTypeExists(type)) return NULL;
    edict_t *unit = unit_create(player, type, at, facing);
    G_RunEventsNow();
    return unit;
}
uint32_t CreateUnit(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t unitid = jass_checkinteger(j, 2);
    vec2_t location = MAKE(vec2_t, jass_checknumber(j, 3), jass_checknumber(j, 4));
    float facing = jass_checknumber(j, 5);
    if (!player) {
        return jass_pushnullhandle(j, "unit");
    }
    edict_t *unit = api_create_unit(PLAYER_NUM(player), unitid, &location, facing);
    return jass_pushlighthandle(j, unit, "unit");
}
uint32_t BlzCreateUnitWithSkin(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t unitid = (uint32_t)jass_checkinteger(j, 2);
    vec2_t location = MAKE(vec2_t, jass_checknumber(j, 3), jass_checknumber(j, 4));
    float facing = jass_checknumber(j, 5);
    uint32_t const skin = (uint32_t)jass_checkinteger(j, 6);
    edict_t *unit = player ? api_create_unit(PLAYER_NUM(player), unitid, &location, facing) : NULL;
    if (skin) G_SetSkin(unit, skin);
    return jass_pushlighthandle(j, unit, "unit");
}
/* CreateUnit with the type named by its UnitUI name ("footman"); a name no unit has gives null, as in retail. */
uint32_t CreateUnitByName(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t const type = G_UnitIdByName(jass_checkstring(j, 2));
    vec2_t location = MAKE(vec2_t, jass_checknumber(j, 3), jass_checknumber(j, 4));
    float facing = jass_checknumber(j, 5);
    edict_t *unit = player && type ? api_create_unit(PLAYER_NUM(player), type, &location, facing) : NULL;
    return unit ? jass_pushlighthandle(j, unit, "unit") : jass_pushnullhandle(j, "unit");
}
uint32_t CreateUnitAtLoc(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t unitid = jass_checkinteger(j, 2);
    vec2_t const *location = jass_checkhandle(j, 3, "location");
    float facing = jass_checknumber(j, 4);
    if (!player || !location) {
        return jass_pushnullhandle(j, "unit");
    }
    edict_t *unit = api_create_unit(PLAYER_NUM(player), unitid, location, facing);
    return jass_pushlighthandle(j, unit, "unit");
}
/* CreateUnitAtLoc with the type named by its UnitUI name; null for a name no unit has. */
uint32_t CreateUnitAtLocByName(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t const type = G_UnitIdByName(jass_checkstring(j, 2));
    vec2_t const *location = jass_checkhandle(j, 3, "location");
    float facing = jass_checknumber(j, 4);
    edict_t *unit = player && type && location ? api_create_unit(PLAYER_NUM(player), type, location, facing) : NULL;
    return unit ? jass_pushlighthandle(j, unit, "unit") : jass_pushnullhandle(j, "unit");
}
uint32_t CreateCorpse(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    uint32_t const type = (uint32_t)jass_checkinteger(j, 2);
    vec2_t const at = MAKE(vec2_t, jass_checknumber(j, 3), jass_checknumber(j, 4));
    edict_t *corpse = player ? G_CreateCorpse(PLAYER_NUM(player), type, &at, jass_checknumber(j, 5)) : NULL;
    if (!corpse) return jass_pushnullhandle(j, "unit");
    G_RunEventsNow(); /* 1.29.2 runs the decay triggers before the native returns (create-corpse.j) */
    return jass_pushlighthandle(j, corpse, "unit");
}
uint32_t CreateBlightedGoldmine(jass_t *j) {
    player_t *player = jass_checkhandle(j, 1, "player");
    vec2_t origin = MAKE(vec2_t, jass_checknumber(j, 2), jass_checknumber(j, 3));
    float facing = jass_checknumber(j, 4);
    edict_t *mine;

    if (!player || !(mine = S_CreateBlightedGoldmine(PLAYER_NUM(player), &origin, facing)))
        return jass_pushnullhandle(j, "unit");
    return jass_pushlighthandle(j, mine, "unit");
}
