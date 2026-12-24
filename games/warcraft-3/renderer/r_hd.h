#ifndef r_hd_h
#define r_hd_h

#include "renderer/r_local.h"

/* The three pictures the Reforged graphics have where the classic ones have one: "<name>_diffuse", "_normal", "_orm". */
typedef struct { texture_t const *color, *normal, *orm; } hdTextures_t;

/* What stands beside a classic picture; false when the storage has no such set, or draws classic. */
bool R_HdTextures(texture_t const *classic, hdTextures_t *out);
void R_HdRegisterMap(uint8_t tileset); /* the surroundings of a tileset, and nothing known of the last map's pictures */
/* The environment cubes of this view on their units; the levels they have and how much of the night's shows. */
void R_HdBindEnvironment(bool water, float *levels, float *night);
void R_HdBeginWater(void);
void R_HdBeginGround(bool water); /* before a run of the ground's layers, or the water's */
void R_HdBindGround(texture_t const *classic); /* a layer's pictures; the classic one where there is no set */
bool R_HdView(void); /* this view is drawn with the Reforged graphics */

#endif
