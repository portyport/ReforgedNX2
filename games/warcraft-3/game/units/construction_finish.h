#ifndef UNITS_CONSTRUCTION_FINISH_H
#define UNITS_CONSTRUCTION_FINISH_H

#include "server/game.h"

/* Finish callbacks run on the completion stack. A Move for its hidden worker enters the normal order FIFO there. */
typedef struct constructionFinish_s {
    struct constructionFinish_s *outer;
    edict_t *worker, *building;
    uint32_t worker_serial;
    uint32_t building_serial;
    bool hold_move;
    bool move_held;
} constructionFinish_t;

bool G_ConstructionEntityCurrent(edict_t const *ent, uint32_t serial);
bool G_ConstructionUnitCurrent(edict_t const *unit, uint32_t serial);
void G_PushConstructionFinish(constructionFinish_t *finish);
void G_PopConstructionFinish(constructionFinish_t const *finish);
bool G_HoldConstructionMove(edict_t *unit, vec2_t const *point, bool *accepted);
bool G_UnitIsBuildingInside(edict_t const *worker);
void G_ResumeConstructionWorker(constructionFinish_t const *finish, bool auto_gold);
void G_PublishConstructionExitOrder(edict_t *worker, edict_t *mine);

#endif
