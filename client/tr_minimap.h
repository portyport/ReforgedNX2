#ifndef tr_minimap_h
#define tr_minimap_h

/*
 * Minimap drawing parameters of the public renderer API (tr_public.h): what re.DrawMinimapPing takes.
 */

#include "../common/common.h"

/* A minimap ping for re.DrawMinimapPing (cl_minimap.c): the server's model (CS_MINIMAP), colour and MINIMAP_PING_*
 * flags, where it is on screen, and when it began and when its duration ends on the HUD's clock (CL_HudTime), which
 * is also the renderer's for it (viewDef_t.hud_ahead). The game's renderer picks the model's sequences from the flags
 * and the ping's age, and draws its end past end_time for as long as the model says. */
typedef struct {
    model_t const *model;
    float x, y;
    color32_t tint;
    uint32_t flags, start_time, end_time;
    void const *id; /* The ping's slot: its own animation and particle state. */
} drawMinimapPing_t;

#endif
