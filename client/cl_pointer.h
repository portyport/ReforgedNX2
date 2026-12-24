#ifndef cl_pointer_h
#define cl_pointer_h

#include "common/shared.h"

/* The gameplay pointer: where it is, what it is over, and the structure held under it (client/cl_input.c, and
 * client/cl_view.c for the world under it). Included by client.h. */
typedef struct {
    vec2_t world; /* where the pointer last was over the world, on the screen */
    bool waits;   /* a structure taken from the HUD still waits there */
} worldPointer_t;

vec2_t CL_MouseScroll(void);
bool CL_GameplayInputReady(void);
bool CL_MouseOverGameplayUI(void);
bool CL_PlacementPoint(float x, float y, vec3_t *point);
bool CL_PlacementPointer(vec2_t *at);
bool CL_MouseCaptured(void);

#endif
