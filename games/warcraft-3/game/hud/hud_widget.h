#ifndef HUD_WIDGET_H
#define HUD_WIDGET_H

#include "g_local.h"

/* The panel and the portrait of a selected item or destructable (hud/hud_widget.c, #3068). */
void HUD_WriteWidgetInfo(edict_t const *widget);
void HUD_WriteWidgetPortrait(edict_t const *widget);

#endif
