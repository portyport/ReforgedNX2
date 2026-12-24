/*
 * g_click_target.c — the entity a player's click names (#2208, docs/architecture/fog-leaks.md). The universal client
 * names a clicked entity by its number ("select N", "smart N"), and the server took any in-use number: a forged one
 * aimed a point spell at a unit in fog, or walked a unit after it and flashed its ring. A click names only what the
 * client was sent, so the server takes an entity only while it is in the player's snapshot (`CanSeeEntity`): seen
 * units, explored buildings, scenery under explored ground. Scripts' orders are the map's own and are not asked.
 */
#include <stdlib.h>
#include <string.h>
#include "player/click_target.h"
#include "g_minimap_markers.h"

edict_t *G_ClickTarget(gameClient_t const *client, uint32_t number) {
    edict_t *ent = number < globals.num_edicts ? &globals.edicts[number] : NULL;
    if (!ent || !ent->inuse || !G_SnapshotCanSeeEntity(client->ps.number, ent)) return NULL;
    /* 1.29.2 clicks the ground where a dead item lies (input-item-death.txt, #2988). */
    return G_ItemIsDead(ent) ? NULL : ent;
}

bool G_ParseSelectClickPoint(uint32_t argc, cstring_t argv[], vec2_t *point, uint32_t *entity_argc) {
    if (entity_argc) *entity_argc = argc;
    for (uint32_t i = 2; i + 2 < argc; i++) {
        if (strcmp(argv[i], "at")) continue;
        if (entity_argc) *entity_argc = i;
        if (point) *point = (vec2_t){ (float)atoi(argv[i + 1]), (float)atoi(argv[i + 2]) };
        return true;
    }
    return false;
}
