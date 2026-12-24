#include "ai/bot_tree.h"
#include "ai/bot_route.h"

#define BOT_TREE_RANGE 1200.0f // world units from town to tree; retail lists 1195.6 but skips 1202.5 (#1296)
#define BOT_TREE_CELL 256.0f // world units per enumeration cell, measured with tied trees across row boundaries

static bool G_BotTreeLive(botTree_t const *slot) {
    edict_t const *tree = slot->tree;
    return tree && tree->inuse && tree->spawn_time == slot->spawn_time && tree->targtype == TARG_TREE && !M_IsDead(tree);
}

static bool G_BotTreeListed(botTown_t const *town, edict_t const *tree) {
    FOR_LOOP(i, BOT_TOWN_TREES) if (town->trees[i].tree == tree && G_BotTreeLive(town->trees + i)) return true;
    return false;
}

/* Newest first within one cell. CM_ReadDoodads prepends records, so the last placement
 * in the file has the lowest serial. Scripted trees follow the placements in creation order. */
static int tree_order(void const *pa, void const *pb) {
    edict_t const *tree = *(edict_t *const *)pa, *other = *(edict_t *const *)pb;
    vec2_t const a = tree->s.origin2, b = other->s.origin2;
    if (floorf(a.y / BOT_TREE_CELL) != floorf(b.y / BOT_TREE_CELL)) return a.y < b.y ? -1 : 1;
    if (floorf(a.x / BOT_TREE_CELL) != floorf(b.x / BOT_TREE_CELL)) return a.x < b.x ? -1 : 1;
    destructable_t const *left = G_GetDestructable(tree), *right = G_GetDestructable(other);
    bool const placed = left && left->map_placed, other_placed = right && right->map_placed;
    if (placed != other_placed) return placed ? 1 : -1;
    int const order = (tree->serial < other->serial) - (tree->serial > other->serial);
    return placed ? -order : order;
}

/* #1296: filling the list in sorted order kept the wrong ties. A nearer late arrival displaces
 * the first farthest entry in place. Only then does each slot swap with the nearest left.
 * #2725: a refill is the same fill begun on the standing list. Ranking the survivors anew took the
 * trips of a stand already cut open and moved them. 1.29.2 keeps each listed tree's trip, gives the
 * gone ones' slots to the newcomers in order, and sorts a slot left over by the trip of the tree it held. */
static void G_BotListTrees(botTown_t *town) {
    edict_t **nearby = gi.MemAlloc(globals.num_edicts * sizeof(*nearby));
    uint32_t count = 0;
    FILTER_EDICTS(ent, ent->inuse && ent->targtype == TARG_TREE && !M_IsDead(ent) && !G_BotTreeListed(town, ent))
        if (Vector2_distance(&town->origin, &ent->s.origin2) <= BOT_TREE_RANGE) nearby[count++] = ent;
    if (!count) {
        gi.MemFree(nearby);
        return;
    }
    qsort(nearby, count, sizeof(*nearby), tree_order);
    botRoutes_t *routes = G_BotRoutes(town->origin, town);
    bool joined = false;
    FOR_LOOP(i, count) {
        int32_t const trip = G_BotTreeRoute(routes, nearby[i]);
        if (trip < 0) continue;
        uint32_t slot = 0;
        while (slot < BOT_TOWN_TREES && G_BotTreeLive(town->trees + slot)) slot++;
        if (slot == BOT_TOWN_TREES) {
            slot = 0;
            FOR_LOOP(j, BOT_TOWN_TREES) if (town->trees[j].trip > town->trees[slot].trip) slot = j;
            if (trip >= town->trees[slot].trip) continue;
        }
        town->trees[slot] = MAKE(botTree_t, nearby[i], nearby[i]->spawn_time, trip);
        joined = true;
    }
    gi.MemFree(routes);
    gi.MemFree(nearby);
    if (!joined) return;
    FOR_LOOP(i, BOT_TOWN_TREES) {
        uint32_t best = i;
        for (uint32_t j = i + 1; j < BOT_TOWN_TREES; j++)
            if (town->trees[j].trip < town->trees[best].trip) best = j;
        botTree_t const tree = town->trees[best];
        town->trees[best] = town->trees[i];
        town->trees[i] = tree;
    }
}

/* #1296. Waiting for the first free worker used the later route grid if the first pass
 * had no workers. A dead slot with no replacement is skipped in place across passes. */
void G_BotPrepareTrees(botTown_t *town) {
    uint32_t live = 0;
    FOR_LOOP(i, BOT_TOWN_TREES) live += G_BotTreeLive(town->trees + i);
    if (live < BOT_TOWN_TREES) G_BotListTrees(town);
}

/* Keep the cursor across passes and refills. Five workers took slots 1-5, then the
 * next eight took 6, 7, 8, 1, ..., 5 while the original five kept cutting. */
edict_t *G_BotNextTree(botTown_t *town) {
    FOR_LOOP(i, BOT_TOWN_TREES) {
        botTree_t const *slot = town->trees + town->nexttree;
        town->nexttree = (town->nexttree + 1) % BOT_TOWN_TREES;
        if (G_BotTreeLive(slot)) return slot->tree;
    }
    return NULL;
}
