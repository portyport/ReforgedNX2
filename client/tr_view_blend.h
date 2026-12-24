#ifndef tr_view_blend_h
#define tr_view_blend_h

/*
 * The overlay a view draws over its world and below the 2D UI (tr_public.h's viewDef_t.blend): the client fills it
 * from server-authored state (SCR_SetupViewBlend), the renderer draws it (R_DrawViewBlend). docs/games/warcraft-3/
 * cine-filter.md has the Warcraft III filter it carries.
 */

#include "../common/common.h"

/* Alpha 0 disables the overlay; a NULL texture draws the tint untextured. */
typedef struct viewBlend_s {
    texture_t const *texture;
    color32_t color;
    BLEND_MODE mode;
    rect_t uv;          /* texture coordinates across the rectangle */
    TEXMAP_FLAGS wrap;  /* which UV axes repeat instead of clamping */
    rect_t rect;        /* UI units it covers; an empty one covers the whole UI scene */
} viewBlend_t;

#endif
