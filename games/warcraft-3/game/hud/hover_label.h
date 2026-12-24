#ifndef HOVER_LABEL_H
#define HOVER_LABEL_H

#include "g_local.h"

/* The label over a unit under the cursor, as one viewer reads it (hud/hover_label.c). */
void UI_PublishHoverLabel(uint32_t viewer, edict_t const *ent, entityState_t *state);
void UI_ResetHoverLabels(void);

#endif
