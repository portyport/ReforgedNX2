#ifndef SCRIPT_CONSTRUCTION_EVENTS_H
#define SCRIPT_CONSTRUCTION_EVENTS_H

#include "server/game.h"

void G_RunConstructionFinishEvents(edict_t *building);
void G_RunConstructionExitEvents(edict_t *worker, uint32_t order_id, edict_t *mine);

#endif
