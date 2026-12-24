#ifndef cl_ground_h
#define cl_ground_h

#include "client.h"

/* cl_ground.c: the ground a map's script paints while the game runs (svc_ground), handed to the renderer. */
void CL_ParseGround(sizeBuf_t *msg);
void CL_GroundMap(bool registered); /* the renderer has the map, and takes the ground painted so far, or has lost it */
void CL_ClearGround(void);          /* a new game */

#endif
