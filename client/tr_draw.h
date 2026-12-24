#ifndef tr_draw_h
#define tr_draw_h

/*
 * The 2D draw calls' parameters (tr_public.h's refExport_t DrawImage, DrawBackdrop, DrawCinematicFrame) and the flags
 * they and drawText_t (tr_text.h) share: the client fills them from server-authored layouts, the renderer draws them.
 */

#include "../common/common.h"

/* Shader types for different rendering paths */
typedef enum {
    SHADER_DEFAULT,
    SHADER_UI,
    SHADER_SPLAT,
    SHADER_SHADOWSPLAT,
    SHADER_COMMANDBUTTON,
    SHADER_MINIMAP,
    SHADER_MINIMAP_FOG,
    SHADER_UNLIT,
    SHADER_COUNT,
} SHADERTYPE;

/* Shared flags for draw structs */
enum {
    DRAW_CLIP      = 1 << 0,
    DRAW_WORD_WRAP = 1 << 1,
    DRAW_TILE      = 1 << 2,
    DRAW_MIRRORED  = 1 << 3,
    DRAW_CUT_AT_WRAP = 1 << 4, /* with DRAW_WORD_WRAP: where a line would wrap, the rest of it up to its |n is dropped */
    DRAW_BG_OPAQUE = 1 << 5, /* FDF backdrop without BackdropBlendAll ignores texture alpha */
    DRAW_REFERENCE_STEPS = 1 << 6, /* text: glyph steps scale from the game's reference size (SetTextStepReference) */
    DRAW_OWN_SPACING = 1 << 7, /* text: the font's own advances, bearings and kerns, not the game's ink-box steps */
};

/* Image drawing parameters */
typedef struct drawImage_s {
    texture_t const *texture;
    SHADERTYPE shader;
    BLEND_MODE alphamode;
    rect_t screen;
    rect_t uv;
    color32_t color;
    float angle;
    float uRadialShade; /* generic clockwise remaining-fraction shade, 0 disables it */
    uint8_t flags;
    rect_t clip;
} drawImage_t;

/* Backdrop drawing parameters (9-slice border + tiled background) */
typedef struct drawBackdrop_s {
    rect_t screen;
    struct { texture_t const *texture; color32_t color; } bg, edge;
    float backgroundSize; /* side of one square background tile, counted over the whole frame; 0 takes corner.size */
    struct { int16_t flags; float size; } corner; /* size: also the length of one repeat of the border */
    struct { float right, top, bottom, left; } insets;
    float span; /* the width whose repeats are counted, border and background; 0 for screen.w */
    uint8_t flags;
} drawBackdrop_t;

/* Decoded full-screen cinematic frame. The renderer owns the persistent upload texture. */
typedef struct drawCinematicFrame_s {
    uint32_t width;
    uint32_t height;
    void const *pixels;
    rect_t screen;
} drawCinematicFrame_t;

#endif
