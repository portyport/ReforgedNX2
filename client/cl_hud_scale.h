#ifndef CL_HUD_SCALE_H
#define CL_HUD_SCALE_H

#include "client.h"

/* HUD Scale (cl_hud_scale.inc): the factor the console is drawn at, and the minimap's pick under it. */
float SCR_HudScale(void);
bool CL_TraceMinimap(float x, float y, vec2_t *world);

#endif
