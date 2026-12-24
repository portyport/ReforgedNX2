#ifndef __r_alpha_h__
#define __r_alpha_h__

#include "common/shared.h"

#ifndef BZ_MSAA_SAMPLES
#define BZ_MSAA_SAMPLES 0 // samples/pixel; bandwidth-safe default; selected by make MSAA=0/2/4/8
#endif

/* The alpha from which 1.29.2 draws a texel, the product of the texture's, the vertex's and the layer's
 * (tools/parity/probes/alpha-cuts.py, #3162). Half a step under it, so that a byte that went through floats still counts. */
#define ALPHA_CUT_KEY (191.5f / 255.0f) // alpha: an alpha-key texel shows from 192 on
#define ALPHA_FULL (254.0f / 255.0f) // alpha: from here on nothing behind a texel shows through it
#define ALPHA_CUT_BLEND (3.5f / 255.0f) // alpha: a blended, added or modulating one from 4 on

/* The least alpha a texel of this filter mode is drawn with: None draws them all. */
static inline float R_AlphaCutoff(BLEND_MODE mode) {
    return mode == BLEND_MODE_NONE ? 0.0f : mode == BLEND_MODE_ALPHAKEY ? ALPHA_CUT_KEY : ALPHA_CUT_BLEND;
}

/* SAMPLE_BUFFERS is authoritative; GL_SAMPLES alone may retain an irrelevant implementation value. */
static inline int R_MsaaActiveSamples(int buffers, int samples) { return buffers > 0 && samples > 1 ? samples : 0; }

#endif
