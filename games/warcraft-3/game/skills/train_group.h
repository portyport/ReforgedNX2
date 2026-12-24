/* skills/train_group.h - multi-selected building training and research dispatch. */
#ifndef SKILLS_TRAIN_GROUP_H
#define SKILLS_TRAIN_GROUP_H

#include "g_local.h"

void ai_train_build(edict_t *ent); // the think of a producer at work, and one step of its queue
bool SP_TrainUnitEx(edict_t *townhall, uint32_t class_id, bool report_errors);
bool G_QueueResearchEx(edict_t *producer, uint32_t upgrade_id, bool report_errors);
bool G_TrainSelectedGroup(edict_t *clent, edict_t *producer, uint32_t class_id);
bool G_ResearchSelectedGroup(edict_t *clent, edict_t *producer, uint32_t upgrade_id);

#endif
