#ifndef WC3_FRAME_TEXT_H
#define WC3_FRAME_TEXT_H

#include "../g_jass_frame.h"

/* The font file and the letters' height in UI units, scale aside, that a script's text frame is written in. */
cstring_t G_JassFrameFont(jassFrame_t const *frame, float *em);
/* The space its text takes, scale aside, with lines no wider than `width` (0: as long as they are). */
vec2_t G_JassFrameTextSize(jassFrame_t const *frame, float width);
/* BlzFrameGetWidth and BlzFrameGetHeight: what the script gave, or a text's own size as it is scaled. */
vec2_t G_JassFrameSize(jassFrame_t const *frame);
/* The fonts of the last map: another one may have its own of the same name. */
void G_ForgetFrameFonts(void);

#endif
