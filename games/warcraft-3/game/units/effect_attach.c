#include "g_local.h"
#include "units/effect_draw.h"
#include "games/warcraft-3/common/build_grid.h"

/* Publish the render hint for a unit whose UI row opts into water-level rings, and only while water supports it: the
 * client renderer stays independent of WC3 terrain data. */
static bool G_UnitRingOnWater(edict_t const *unit, entityState_t const *state) {
    if (!unit->data.UnitUI || !unit->data.UnitUI->selectionCircleOnWater) return false;
    float const ground_z = CM_GetHeightAtPoint(state->origin.x, state->origin.y);
    float const water_z = CM_GetWaterHeightAtPoint(state->origin.x, state->origin.y);
    return water_z > ground_z + 0.01f && fabsf(state->origin.z - (water_z + state->ground_offset)) <= 1.0f;
}

/* Where the viewer draws the unit's selection ring: in the air, on the water or (neither flag) on the ground. */
void G_CustomizeRing(edict_t const *unit, entityState_t *state) {
    /* The data gives a ring height to flyers alone; the ring of a hovering or a lifted ground unit stays on the ground
     * (#3118). TODO: the snapshot says only that there is one, so a map's own height draws as the usual 230. */
    if (unit->data.UnitUI && unit->data.UnitUI->selectionCircleHeight > 0) state->flags |= EF_RING_ALOFT;
    if (G_UnitRingOnWater(unit, state)) state->flags |= EF_SELECTION_CIRCLE_ON_WATER;
}

/* Move origin from the unit's position to where the client draws its model: an even footprint's centre is half a cell
 * west and south of it (WC3_PositionModel). */
static void unit_draw_place(edict_t const *unit, vec3_t *origin) {
    entityState_t drawn = unit->s;
    SET_FLAG(drawn.flags, EF_SELECTION_CIRCLE_ON_WATER, G_UnitRingOnWater(unit, &drawn));
    WC3_PositionModel(&drawn, origin);
}

/* 1.29.2 has a unit's "+10" and its blow's "90!" rise from there too (input-gain-place.j, #2139). */
vec3_t G_UnitDrawPlace(edict_t const *unit) {
    vec3_t origin = unit->s.origin;
    unit_draw_place(unit, &origin);
    return origin;
}

/* Size and place of the art a unit wears, in a snapshot or, when the art leaves the unit, in its own state.
 * Fix (#3109): the art kept its own size on a scaled unit. 1.29.2 draws it at the unit's live scale, from the unit's
 * data or SetUnitScale, and leaves out what BlzSetSpecialEffectScale gave it (input-effect-scale.j).
 * Art on the origin also stood half a cell north-east of a unit with an even footprint: the client draws that unit's
 * model on its footprint's centre (WC3_PositionModel) and cannot tell whose art this is. */
void G_PoseAttachedEffect(edict_t const *effect, entityState_t *state) {
    edict_t const *unit = G_EffectWearer(effect);
    if (!G_UnitHasFlag(effect, UNIT_FLAG_SPECIAL_EFFECT) || effect->movetype != MOVETYPE_LINK || !unit) return;
    state->scale = unit->s.scale;
    unit_draw_place(unit, &state->origin);
}
