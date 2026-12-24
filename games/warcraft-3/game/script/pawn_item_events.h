#ifndef SCRIPT_PAWN_ITEM_EVENTS_H
#define SCRIPT_PAWN_ITEM_EVENTS_H

#include "g_local.h"

static inline bool G_IsPawnItemEvent(EVENTTYPE type) {
    return type == EVENT_PLAYER_UNIT_PAWN_ITEM || type == EVENT_UNIT_PAWN_ITEM;
}

static inline bool G_IsDropItemEvent(EVENTTYPE type) {
    return type == EVENT_PLAYER_UNIT_DROP_ITEM || type == EVENT_UNIT_DROP_ITEM;
}

void G_RunPawnItemEventsNow(edict_t *carrier, edict_t *item, edict_t *shop);

#endif
