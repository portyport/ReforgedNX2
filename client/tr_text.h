#ifndef tr_text_h
#define tr_text_h

/*
 * Text drawing parameters of the public renderer API (tr_public.h): what re.DrawText and re.GetTextSize take.
 * A glyph the font lacks draws from the fallback fonts re.SetFontFallbacks named (docs/font-fallback.md).
 * re.SetKernPairs names the character pairs a game moves by whole pixels (docs/text-glyph-spacing.md).
 */

#include "../common/common.h"

/* Text drawing parameters */
typedef struct drawText_s {
    font_t const *font;
    cstring_t text;
    rect_t rect;
    color32_t color;
    float textWidth;
    float lineHeight;
    uint8_t flags;
    uint8_t maxLines; /* 0 = all; else lines past it, wrapped lines counted, are neither drawn nor measured */
    uiFontJustificationH_t halign;
    uiFontJustificationV_t valign;
    texture_t const * *icons;
    rect_t clip;
    float lineAdvance; /* UI units from one line to the next; 0 = the font's height times lineHeight */
    vec2_t shadowOffset; /* screen-space offset of the shadow copy (y down) */
    color32_t shadowColor; /* alpha 0 = no shadow; drawn under each glyph, its alpha scaled by the glyph's */
    float stepEm; /* DRAW_REFERENCE_STEPS: UI height of the em the steps scale to, in whole pixels; 0 = the font's */
} drawText_t;

/* A character pair a game sets apart by whole screen pixels beyond the font's own kern (re.SetKernPairs), whatever the
 * font: what a game's text engine adds by code point, not by glyph. Read by renderer/r_font.c's R_RunAdvance. */
typedef struct {
    uint32_t first, second; // code points, in text order
    int32_t pixels; // screen pixels added to the pair's step after its kern is truncated to whole pixels
} kernPair_t;

#endif
