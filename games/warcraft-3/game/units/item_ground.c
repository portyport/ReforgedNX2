/*
 * item_ground.c — where an item comes to lie that is put at a point (#3251). Measured in 1.29.2 with item-ground.j and
 * item-ground2.j: docs/games/warcraft-3/item-ground.md.
 */
#include "item_ground.h"
#include "../core/g_footprint.h"

#define ITEM_RINGS 31 // rings of pathing cells, 992 units; the limit of the unit search (g_spawn.c), whose walk this is

/* Whether no building, tree or other object covers the pathing cell at this point. Closed ground does not count: 1.29.2
 * leaves an item on cells that SetTerrainPathable closed, and puts one there from under a tower beside them.
 * TODO: a cell that is closed and covered reads as open, because the path map holds one flag for both. */
static bool item_cell_open(void *ctx, vec2_t const *at) {
    uint8_t all, ground;
    (void)ctx;
    if (!CM_GetPathingFlagsAt(at, &all)) return false;
    return !(all & CM_PATHING_UNWALKABLE) || (CM_GetTerrainPathingFlagsAt(at, &ground) && ground & CM_PATHING_UNWALKABLE);
}

/* The point itself, or the middle of the first open cell round one that an object covers, in the unit search's order.
 * Fix (#3251): CreateItem and SetItemPosition left an item under the building or tree, where nobody can take it. */
vec2_t G_ItemGround(vec2_t const *at) {
    box2_t const cell = G_FootprintBox(at, 0.0f);
    vec2_t const centre = Box2_center(&cell);
    vec2_t out = *at;
    uint8_t flags;
    if (CM_GetPathingFlagsAt(at, &flags) && !item_cell_open(NULL, at))
        G_WalkFreeSpotRings(&centre, W3_PATH_CELL, ITEM_RINGS, item_cell_open, NULL, &out);
    return out;
}

void G_LayItem(edict_t *item, vec2_t const *at) {
    vec2_t const place = G_ItemGround(at);
    item->s.origin2 = place;
    item->s.origin.z = CM_GetHeightAtPoint(place.x, place.y);
    gi.LinkEntity(item);
}
