#ifndef CL_OCCLUDERS_H
#define CL_OCCLUDERS_H

#include "client.h"

/* Fade Occluding Objects (cl_occluders.c): half fades what stands between the camera and a selected unit. */
void CL_FadeOccluders(renderEntity_t *entities, uint32_t count, vec3_t const *eye);

#endif
