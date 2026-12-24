/*
 * g_create_structure.c — where CreateUnit puts a structure, as 1.29.2 does (#684). Measured on a flat map and on
 * (4)LostTemple: docs/games/warcraft-3/create-structure-snap.md. A player's build order snaps its centre the same way
 * (both call WC3_SnapBuildPoint, build_grid.h) but does not walk the rings; this is the script path.
 */
#include "g_local.h"
#include "units/moving_building.h"

#define CREATE_CELL WC3_BUILD_CELL // world units, 32; one pathing cell, one path-texture texel, the ring walk's step
#define CREATE_BLOCKERS 4 // entities; bounded broad-phase results, any hit rejects the spot
#define CREATE_RINGS 31 // cell steps, as the unit walk's; 992 then snapped toward zero, why 1.29.2 reached a site 1056
                        // away from 32 but not from 2080 (#1077); struct-reach.j fits 30 to 32 (#2125)

/* One CreateUnit structure placement: the type's path texture and its preventPlace and requirePlace flags. */
typedef struct {
    pathTex_t *pt;
    uint8_t prevent, require;
    vec2_t centre; // snapped request, kept throughout the ring walk
    int32_t level; // cliff level of centre (G_NearestCliffLevel); a ring cell on another level does not fit
} createPlace_t;

static box2_t create_footprint; /* the footprint G_CreatedStructureBlocker tests units against */

/* A ground unit whose collision circle reaches into the footprint. Structures block through their baked footprints
 * and flyers do not block: 1.29.2 placed a Farm flush against another Farm and over a Gryphon Rider. */
static bool G_CreatedStructureBlocker(edict_t const *ent) {
    vec2_t const near = { MAX(create_footprint.min.x, MIN(create_footprint.max.x, ent->s.origin2.x)),
                          MAX(create_footprint.min.y, MIN(create_footprint.max.y, ent->s.origin2.y)) };
    if (!(ent->svflags & SVF_MONSTER) || IS_HOLLOW(ent) || ent->collision <= 0.0f || G_BlocksByFootprint(ent) ||
        (ent->runtime.flags & UNIT_BALANCE_NO_BUILD_BLOCK) || !M_UnitDynamicPathingFlags(ent, CM_PATHING_UNWALKABLE))
        return false;
    return Vector2_distance(&near, &ent->s.origin2) < ent->collision;
}

/* Whether the footprint of placement CTX fits centred on AT: every used texel's cell (terrain, another structure's
 * stamp and Blight) clear of the type's preventPlace and carrying its requirePlace, and no ground unit in it. Only the
 * data's flags count: unwalkable but buildable ground keeps a Farm ("unbuildable"), and a Ziggurat ("blighted") went to
 * Blight 1000 away in 1.29.2. */
static bool G_CreatedStructureFits(void *ctx, vec2_t const *at) {
    createPlace_t const *place = ctx;
    pathTex_t const *pt = place->pt;
    edict_t *blockers[CREATE_BLOCKERS];
    FOR_LOOP(y, pt->height) FOR_LOOP(x, pt->width) {
        vec2_t const cell = { at->x + ((float)x + 0.5f - (float)pt->width * 0.5f) * CREATE_CELL,
                              at->y + ((float)y + 0.5f - (float)pt->height * 0.5f) * CREATE_CELL };
        uint8_t flags;
        /* Fix (#1787): every texel that stamps anything, as a build order checks (#1646). Reading only .b (the file's
         * red) skipped the blue-only ring and let a created Gold Mine's ring lie on unbuildable ground: 1.29.2 kept it
         * 64 to 256 units farther in. */
        if (!WC3_PathTexelUsed(pt->map[x + y * pt->width])) continue;
        if (!CM_GetPathingFlagsAt(&cell, &flags)) return false;
        flags = G_IsPointBlighted(&cell) ? flags | WC3_PATH_BLIGHTED : flags & ~WC3_PATH_BLIGHTED;
        if (G_PlacementPathingPrevented(flags, place->prevent, false) || !G_PlacementPathingRequired(flags, place->require))
            return false;
    }
    create_footprint = MAKE(box2_t, .min = { at->x - pt->width * CREATE_CELL * 0.5f, at->y - pt->height * CREATE_CELL * 0.5f },
                                    .max = { at->x + pt->width * CREATE_CELL * 0.5f, at->y + pt->height * CREATE_CELL * 0.5f });
    return gi.BoxEdicts(&create_footprint, blockers, CREATE_BLOCKERS, G_CreatedStructureBlocker) == 0;
}

/* G_CreatedStructureFits at a ring cell snapped to the build grid as the request was, on the request's cliff level as
 * the unit walk keeps to it (#968). Fix (#2125): without the level test a Barracks asked for on (4)LostTemple's
 * unbuildable high ground went 700 down the cliff; 1.29.2 found no site on that level in reach and kept it. */
static bool G_CreatedStructureFitsSnapped(void *ctx, vec2_t const *at) {
    createPlace_t const *place = ctx;
    vec2_t spot = *at;
    WC3_SnapBuildPoint(&spot, place->pt->width, place->pt->height);
    return G_NearestCliffLevel(at) == place->level && G_CreatedStructureFits(ctx, &spot);
}

/* CreateUnit's place for a structure with a path texture: the snapped centre, or when its footprint does not fit
 * there, the first fitting spot of the unit free-spot walk (G_WalkFreeSpotRings) in 32-unit cells round it, each spot
 * snapped like the request. A structure that fits nowhere keeps the snapped centre and overlaps. */
void G_PlaceCreatedStructure(uint32_t building_id, vec2_t *point) {
    /* Retail 1.29.2 snaps CreateUnit whenever the unit type has a pathing texture,
     * even when w3u ubdg=0 clears its building flag (measured in #2796). */
    pathTex_t *pt = M_LoadPathTex(G_UnitData(building_id)->pathingTexture);
    UnitBalance_t const *balance = G_UnitBalance(building_id);
    UnitUI_t const *ui = G_UnitUI(building_id);
    createPlace_t place = { pt, G_PlacementFlags(balance->preventPlace ? balance->preventPlace : ui->preventPlace),
                            G_PlacementFlags(balance->requirePlace ? balance->requirePlace : ui->requirePlace) };
    if (!pt) return;
    WC3_SnapBuildPoint(point, pt->width, pt->height);
    place.centre = *point, place.level = G_NearestCliffLevel(point);
    /* Fix (#2125): rings of 64-unit grid steps took the first fit of a different order. 1.29.2 walks cells and
     * snaps each one toward zero, so the order turns with the quadrant: a Farm in an unbuildable square went to
     * S + (128, 192) south of y 0 and east of x 0, where 64-unit rings gave S - (128, 192) (struct-reach.j). */
    bool const found = G_CreatedStructureFits(&place, point) ||
        G_WalkFreeSpotRings(&place.centre, CREATE_CELL, CREATE_RINGS, G_CreatedStructureFitsSnapped, &place, point);
    WC3_SnapBuildPoint(point, pt->width, pt->height); // the ring cell found to its spot; a snapped point stays
    if (!found && ++level.spawn_overlaps == 1)
        fprintf(stderr, "WC3 CreateUnit: no clear place for structure %.4s near (%.1f, %.1f); placed overlapping, later "
                "ones on this map are not logged\n", (cstring_t)&building_id, point->x, point->y);
}
