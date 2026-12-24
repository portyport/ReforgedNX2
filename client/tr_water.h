#ifndef tr_water_h
#define tr_water_h

#include "common/shared.h"

/* The settings of a game's water surface for the programs that draw it over a copy of the scene. `valid`: the game gave
 * them; without it the renderer has its own. */
typedef struct {
    bool valid;
    vec4_t tint;  /* a colour of its own, 0..1; alpha: it replaces the picture's */
    vec4_t shape; /* least and most opacity, share of the mirrored sky, glow */
    vec4_t waves; /* softness of the edge, relief, strength of the mirrored sky, rise in world units */
} waterSurface_t;

#endif
