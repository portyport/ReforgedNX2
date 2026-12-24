#ifndef HUD_PORTRAIT_H
#define HUD_PORTRAIT_H

#include "g_local.h"

edict_t *HUD_PortraitUnit(gameClient_t *client);
color32_t HUD_PortraitTint(edict_t *viewer, edict_t const *unit);
bool HUD_PortraitTintChanged(edict_t *viewer);

/* The portrait's rectangle in UI units from the top left. 1.29.2 with empty console art shows it at (265,620) to
 * (380,729) of 1024x768, and to the pixel there at 1600x1200 and 1920x1080 (#2895). It was smaller and 3 px lower. */
#define WC3_HUD_PORTRAIT_X        0.2070f // UI units; left edge, measured
#define WC3_HUD_PORTRAIT_Y        0.4840f // UI units; top edge, measured
#define WC3_HUD_PORTRAIT_WIDTH    0.0900f // UI units; measured, the console art covers its sides
#define WC3_HUD_PORTRAIT_HEIGHT   0.0855f // UI units; measured, ends above the hit point text

#endif
