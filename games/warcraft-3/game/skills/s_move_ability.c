/*
 * s_move_ability.c - Move ('Amov') as an ability a unit has, and types without a movement type (#2939).
 *
 * 1.29.2 gives Move to every type with a base speed. UnitRemoveAbility takes it once: the unit stops where it is, reads
 * level 0 and speed 0, refuses every order that walks and Hold Position, and still attacks what it reaches, without
 * turning. UnitAddAbility never gives it back, a morph does, an Ancient's uprooting does not
 * (tools/parity/probes/remove-move.j, remove-move-morph.j). The engine's units had no Move to take, so the native
 * answered false and the unit walked on.
 */
#include "s_skills.h"

/* AI_IMMOBILE is the engine's "does not walk or turn"; the removed-ability list (overrides.removed) keeps the reason,
 * so a save needs nothing more. */
static void move_removed(edict_t *unit) {
    bool const walking = G_UnitIsMoving(unit);
    unit->aiflags |= AI_IMMOBILE;
    if (walking) order_stop(unit), G_EndCurrentOrder(unit);
}

BZ_ABILITY_PROC(CAbilityMove) {
    if (msg == A_COMMAND) S_MoveCommand(call && call->entity ? call->entity : ent);
    else if (msg == A_DISABLE && ent) move_removed(ent);
    else return false;
    return true;
}

/* An Ancient that uproots walks again, unless a script took its Move while it was rooted. */
void S_MoveUnlock(edict_t *unit) {
    if (!G_ActorSkillRemoved(unit, BZ_AMOV)) unit->aiflags &= ~AI_IMMOBILE;
}

/* A type with a speed whose movement type a map emptied: terrain, buildings and units do not hold it, nor it them. A
 * building type too: 1.29.2's Guard Tower with a speed walks out of its own footprint (#3245). */
bool S_UnitWalksFreely(edict_t const *unit) {
    return M_UnitMoveDisabled(unit) && unit->data.UnitBalance->speed > 0;
}

/* At a spawn or a morph, on the unit's new rows. UNIT_FLAG_NO_PATHING is what SetUnitPathing(u, false) sets, which walks
 * the same way; a morph out of such a type gives the pathing back. */
void S_MoveFreeWalker(edict_t *unit, uint32_t previous_type) {
    if (S_UnitWalksFreely(unit)) G_SetUnitFlag(unit, UNIT_FLAG_NO_PATHING, true);
    else if (previous_type && G_UnitBalance(previous_type)->speed > 0 && M_MoveTypeIsNone(G_UnitData(previous_type)->moveTypeName))
        G_SetUnitFlag(unit, UNIT_FLAG_NO_PATHING, false);
}
