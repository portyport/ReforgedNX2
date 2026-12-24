/*
 * moving_building.c - unit types marked as a building (ubdg=1) that have a speed (#3245).
 *
 * 1.29.2 gives Move to every type with a speed, also to a building: LegoWars' Lesser Graveyard hovers about and its
 * Siege Tower rolls on. Such a building walks as its movement type does and meets others as a unit. What was laid down
 * where it was made stays there: the footprint, the ground texture and the building shadow (measured:
 * docs/games/warcraft-3/moving-buildings.md). The engine locked every building type to its place.
 *
 * The left things belong to an edict of their own, which is no unit: its `owner` is the building and `damage` the
 * building's spawn time. The router blocks by its footprint as it does by a destructable's.
 */
#include "moving_building.h"
#include "skills/s_skills.h"

/* At a spawn or a morph: whether the type keeps to its place. An Ancient has a speed for its uprooted form alone. */
bool G_BuildingTypeStays(edict_t const *unit) {
    return unit->data.UnitBalance->speed <= 0.0f || (G_UnitIsBuilding(unit->class_id) && S_AncientHasRootAbility(unit));
}

/* A building that nobody can send anywhere, as every stock one is. The others are followed and sent off as units are. */
bool G_BuildingStays(edict_t const *ent) {
    return G_UnitIsStructure(ent) && ((ent->aiflags & AI_IMMOBILE) || G_BuildingTypeStays(ent));
}

/* What cannot walk now. A building at work refuses every order that walks in 1.29.2: one under construction, and a
 * Barracks with a speed while it trains (moving-building-work.j). One that upgrades refuses nearly all orders. */
bool G_UnitStandsFast(edict_t const *unit) {
    return (unit->aiflags & AI_IMMOBILE) || (G_UnitIsStructure(unit) &&
        (G_GetConstruction(unit) || G_BuildingUpgradeActive(unit) || G_StructureHasTrainingQueue(unit)));
}

/* A building that others meet at its footprint alone. One without a footprint whose type names a movement type stands
 * in the way as a unit does, also when its speed is 0: 1.29.2's Footman stepped 80 aside for it. */
bool G_BlocksByFootprint(edict_t const *ent) {
    return G_UnitIsStructure(ent) && (ent->pathtex || M_UnitMoveDisabled(ent));
}

#define HELD_ORDER_LASTS 200u // ms; 1.29.2 ended the Move of a building its footprint holds in 0.2 to 0.3 s (moving-building-held.j)

/* A building on foot cannot step out of its own footprint. */
bool G_FootprintHolds(edict_t const *ent) {
    return ent->pathtex && G_UnitIsStructure(ent) && !(ent->aiflags & AI_FLYING) && !G_UnitHasFlag(ent, UNIT_FLAG_NO_PATHING);
}

/* Its Move and its Attack-Move are over soon, so that a tower sent off goes on to shoot. Its Patrol goes on. */
bool G_HeldOrderIsOver(edict_t const *ent) {
    return ent->movement && G_FootprintHolds(ent) && level.time - ent->movement->leg_started >= HELD_ORDER_LASTS;
}

static bool left_footprint_of(edict_t const *left, edict_t const *building) {
    return left->inuse && left->think == left_footprint_think && left->owner == building &&
        left->damage == building->spawn_time;
}

/* Only a walked building has one, and its own footprint is gone then, so that nearly every call ends before the scan. */
static edict_t *left_footprint(edict_t const *building) {
    if (building->pathtex || !G_UnitIsStructure(building) || G_BuildingTypeStays(building)) return NULL;
    FILTER_EDICTS(left, left_footprint_of(left, building)) return left;
    return NULL;
}

/* Whether ENT is a left footprint whose building is dead, removed or hidden: that opens the ground at once, as under a
 * building that never walked. */
bool G_LeftFootprintIsGone(edict_t const *ent) {
    return ent->think == left_footprint_think && (!left_footprint_of(ent, ent->owner) ||
        (ent->owner->svflags & SVF_DEADMONSTER) || (ent->owner->s.renderfx & RF_HIDDEN));
}

static void left_footprint_free(edict_t *left) {
    G_FreeEdict(left); /* opens its cells */
}

/* The ground texture lies there until the building's remains are gone; 1.29.2's fades out in about 6 s by then. */
void left_footprint_think(edict_t *left) {
    if (!left_footprint_of(left, left->owner)) left_footprint_free(left);
    else left->s.player = left->owner->s.player;
}

/* The edict to measure a building's footprint from: 1.29.2's Footman hits a Guard Tower that walked off from the edge
 * of the cells it left, 380 from the tower (moving-building-others.j). */
edict_t const *G_FootprintOf(edict_t const *building) {
    edict_t const *left = left_footprint(building);
    return left ? left : building;
}

/* A player who does not see the building walk forgets it. TODO (#3249): 1.29.2 goes on drawing it where it was last
 * seen; ours draws a known building where it is, which would give its way away. */
static void building_walks_unseen(edict_t *building) {
    uint32_t known = building->vision ? building->vision->seen : 0;
    while (known) {
        uint32_t const player = __builtin_ctz(known);
        known &= known - 1;
        if (!G_FowPointIsVisible(player, &building->s.origin2)) building->vision->seen &= ~(1u << player);
    }
}

/* Before the first step: what was laid down where the building stands stays there. A snapshot holds only what has a
 * model, so the ground has the building's, at alpha 0 and without its smoke. */
static void building_leaves(edict_t *building) {
    edict_t *left = G_Spawn();
    if (!left) return; /* G_Spawn logged it; the footprint goes along */
    left->owner = building;
    left->damage = building->spawn_time;
    left->spawn_time = G_Time();
    left->think = left_footprint_think;
    left->s.player = building->s.player;
    left->s.origin = building->s.origin;
    left->s.origin2 = building->s.origin2;
    left->s.angle = building->s.angle;
    left->s.scale = building->s.scale;
    left->s.model = building->s.model;
    left->s.flags = EF_NOT_SELECTABLE | EF_MDX_EMISSION_PAUSED | EF_MDX_ANIMATION_PAUSED;
    left->vertex_color = MAKE(color32_t, 255, 255, 255, 0);
    G_SetUnitFlag(left, UNIT_FLAG_VERTEX_COLOR_SET, true);
    left->s.splat = building->s.splat;
    left->s.shadow = building->s.shadow;
    left->pathtex = building->pathtex;
    building->s.splat = building->s.shadow = 0;
    building->pathtex = NULL;
    gi.LinkEntity(left);
}

void G_BuildingSteps(edict_t *building) {
    if (building->pathtex || building->s.splat || building->s.shadow) building_leaves(building);
    building_walks_unseen(building);
}

/* A script put the building somewhere: 1.29.2's has its footprint, ground texture and shadow there (SetUnitPosition on
 * a Guard Tower with a speed, before and after it walked). */
void G_CarryFootprint(edict_t *building) {
    edict_t *left = left_footprint(building);
    if (!left) return;
    building->pathtex = left->pathtex;
    building->s.splat = left->s.splat;
    building->s.shadow = left->s.shadow;
    left->pathtex = NULL;
    G_FreeEdict(left);
}

/* A morph lays the new form's footprint where the building stands now; what the old form left is gone. */
void G_DropFootprint(edict_t *building) {
    FILTER_EDICTS(left, left_footprint_of(left, building)) { left_footprint_free(left); return; }
}

/* LoadGame: the save holds no footprints, as the types name them. Fix (#3245): no unit's came back, so every building
 * let walkers through after a load. */
void G_RestoreFootprints(void) {
    FILTER_EDICTS(ent, ent->inuse) {
        bool const left = ent->think == left_footprint_think;
        edict_t const *unit = left ? ent->owner : ent;
        if (left ? !left_footprint_of(ent, unit) : !(ent->svflags & SVF_MONSTER) ||
            !(ent->runtime.flags & UNIT_BALANCE_BUILDING) || left_footprint(ent)) continue;
        ent->pathtex = M_LoadPathTex(unit->data.UnitData->pathingTexture);
    }
}
