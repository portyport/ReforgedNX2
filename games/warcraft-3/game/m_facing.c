/*
 * m_facing.c — the drawn facing, entityState_t.angle, follows the gameplay facing as 1.29.2's mover does (#1493).
 *
 * 1.29.2 keeps two angles in a unit's mover. The facing (mover + 0x8c) turns at turnRate an update, and the prop window
 * and the swing's facing gate test it; game code keeps it in edict_t.facing. The visual facing (mover + 0xc8) is what
 * the model shows and what GetUnitFacing reads (0x497650). Once per 0.03 s movement update, 0x8b0900 accelerates it
 * toward the facing by the curve UnitData orientInterp names, with a top speed that eases off near the end. Every other
 * entity shows its facing as it is. Doc: docs/games/warcraft-3/unit-facing.md.
 */
#include "g_local.h"

/* One orientInterp level's curve, in radians and radians per 0.03 s update. Owned here; read by M_TurnFacing. */
typedef struct {
    float accel; /* speed gained each update toward the facing */
    float vmax;  /* top speed */
    float slow;  /* within this angle of the facing the top speed eases off */
    float power; /* the top speed is scaled by (angle off / slow) to this power */
} facingCurve_t;

#define FACING_SNAP 0.001f // radians; Warcraft III.exe 0x1162d00, set at 0x4109d0: nearer than this the drawn facing snaps
#define FACING_TIMED_STOP 0.2f // radians; 1.29.2's SetUnitFacingTimed stops on the update that brings it this near its goal (set-unit-facing-timed.j, 63 turns); the swing's facing gate is the same angle

/* Warcraft III.exe 1.29.2: the static initializer at 0x4109f0 fills 0x1162c00 with these from string literals, 16 bytes
 * a level, and sets levels 9 to 15 like level 0. The table is in no data file. Matched in retail by
 * tools/parity/probes/unit-facing.j within half a degree for levels 0 to 5. */
static facingCurve_t const facing_curves[] = {
    { 0.07f, 0.2f, 0.2f, 0.25f },
    { 0.03f, 0.1f, 0.2f, 0.25f },
    { 0.015f, 0.4f, 0.8f, 0.25f },
    { 0.005f, 0.1f, 1.2f, 0.5f },
    { 0.04f, 0.15f, 1.2f, 0.6f },
    { 0.05f, 0.18f, 1.2f, 0.6f },
    { 0.1f, 0.3f, 0.8f, 0.4f },
    { 0.003f, 0.08f, 1.2f, 0.5f },
    { 0.001f, 0.05f, 1.4f, 0.5f },
};

/* Turn one entity's drawn facing through this tick's updates; a unit by its curve (0x8b0900), anything else at once. */
static void M_TurnFacing(edict_t *ent, uint32_t updates) {
    UnitData_t const *row = ent->data.UnitData;
    uint32_t const level = row ? (uint32_t)row->orientationInterpolation : 0;
    facingCurve_t const *curve = &facing_curves[level < sizeof(facing_curves) / sizeof(facing_curves[0]) ? level : 0];

    FOR_LOOP(i, row ? updates : 0) {
        float const diff = remainderf(ent->facing - ent->s.angle, 2.0f * (float)M_PI), off = fabsf(diff);
        float top = MIN(curve->vmax, off);
        if (off < FACING_SNAP)
            break;
        if (off < curve->slow)
            top *= powf(off / curve->slow, curve->power);
        ent->turnvel += diff > 0 ? curve->accel : -curve->accel;
        ent->turnvel = copysignf(MIN(fabsf(ent->turnvel), top), ent->turnvel);
        ent->s.angle = remainderf(ent->s.angle + ent->turnvel, 2.0f * (float)M_PI);
    }
    if (!row || fabsf(remainderf(ent->facing - ent->s.angle, 2.0f * (float)M_PI)) < FACING_SNAP)
        ent->s.angle = ent->facing, ent->turnvel = 0;
}

/* A SetUnitFacingTimed turn of the gameplay facing (#1568): facestep toward facegoal on each update of this tick after
 * the call, until the facing is within FACING_TIMED_STOP of the goal. 1.29.2's stopped there, short of the goal: 172.8
 * degrees for 180 over 1.0 s. TODO: a step longer than the angle left was not measured; it stops at the goal. */
static void M_TurnTimed(edict_t *ent) {
    float off = remainderf(ent->facegoal - ent->facing, 2.0f * (float)M_PI);
    FOR_LOOP(i, move_turn_count(ent->facefrom)) {
        if (fabsf(off) <= FACING_TIMED_STOP)
            break;
        ent->facing = remainderf(ent->facing + copysignf(MIN(ent->facestep, fabsf(off)), off), 2.0f * (float)M_PI);
        off = remainderf(ent->facegoal - ent->facing, 2.0f * (float)M_PI);
    }
    if (fabsf(off) <= FACING_TIMED_STOP)
        ent->facestep = 0.0f;
}

/* After every entity thought: run each timed turn, then turn each drawn facing toward its gameplay facing for the
 * updates of this tick. */
void M_RunFacings(void) {
    uint32_t const updates = move_turn_updates();
    FOR_LOOP(i, globals.num_edicts) {
        if (!g_edicts[i].inuse)
            continue;
        if (g_edicts[i].facestep > 0.0f)
            M_TurnTimed(&g_edicts[i]);
        M_TurnFacing(&g_edicts[i], updates);
    }
}
