#ifndef S_MOVE_BUDGET_H
#define S_MOVE_BUDGET_H

#include "s_skills.h"

void S_MoveRequestPath(edict_t *unit);
void S_MoveBeginPathService(edict_t **wait, uint32_t count, uint32_t now);
bool S_MovePathReady(edict_t const *unit, uint32_t now);
void S_MoveChargePath(edict_t *unit);
bool S_MoveColumnDirection(edict_t *unit, vec2_t const *goal, vec2_t *dir);
bool S_MoveSeparateColumns(edict_t const *a, edict_t const *b);

#endif
