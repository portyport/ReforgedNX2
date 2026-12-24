#ifndef UNITS_GROUP_ID_H
#define UNITS_GROUP_ID_H

#include <stdint.h>

typedef struct edict_s edict_t;

#define GROUP_IDS_FREE_MAX 32768 // ids; MAX_ENTITIES, so every unit on the map can be gone at once

/* The ids unit groups sort by (docs/games/warcraft-3/group-member-order.md). An id that comes free is the next one
 * given out, the last freed first; with none free the ids count up. */
typedef struct {
    uint32_t last;
    uint32_t num_free;
    uint32_t free[GROUP_IDS_FREE_MAX];
} groupIds_t;

void G_GiveGroupId(edict_t *unit);
void G_ReleaseGroupId(edict_t *unit);
void G_LeaveCreepGroupIds(void);

#endif
