/* The id 1.29.2 sorts a group's units of one type by: their place in its table of game objects. The table hands out the
 * place freed last, or a new one at its end (0x99FC40, 0x99FCF0). Only the order of the ids of units is kept here. */
#include "../g_local.h"
#include "group_id.h"

/* A unit's id, then the gap a creep can leave behind it. */
#define GROUP_ID_STEP 2

static void group_id_free(uint32_t id) {
    groupIds_t *ids = &level.group_ids;
    if (ids->num_free < GROUP_IDS_FREE_MAX) ids->free[ids->num_free++] = id;
}

void G_GiveGroupId(edict_t *unit) {
    groupIds_t *ids = &level.group_ids;
    if (unit->group_id) return;
    unit->group_id = ids->num_free ? ids->free[--ids->num_free] : (ids->last += GROUP_ID_STEP);
}

void G_ReleaseGroupId(edict_t *unit) {
    if (unit->group_id) group_id_free(unit->group_id);
    unit->group_id = 0;
}

/* Each creep main() makes leaves free places right behind it once the game runs, room for about two more units to three
 * creeps: 26 Footmen after 36 creeps, 32 after 48, 66 after 100, 72 after 102 on four stock maps. Units made next fill
 * them from the last creep backwards, so a map's first trained or timed units come out newest first. */
void G_LeaveCreepGroupIds(void) {
    uint32_t creeps = 0;
    FILTER_EDICTS(ent, ent->group_id && ent->s.player == PLAYER_NEUTRAL_AGGRESSIVE)
        if (creeps++ % 3 != 2) group_id_free(ent->group_id + 1);
}
