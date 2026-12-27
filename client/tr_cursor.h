/* The cursor as the renderer draws it, and as the system shows it. */
#ifndef tr_cursor_h
#define tr_cursor_h

#include "../common/common.h"

typedef struct {
    model_t const *model; /* Server-selected asset; NULL uses the menu default. */
    texture_t const *skin;
    uint16_t interaction; /* Opaque game-owned interaction state, resolved by its renderer. */
    bool hostile; /* Recipient-relative hostility of the hovered entity. */
    bool friendly; /* The game authored neither EF_HOSTILE nor EF_NEUTRAL: the viewer's own or shared-control unit. */
    bool game; /* Active world presentation requires a server-selected model. */
    vec2_t origin, scroll; /* UI hotspot; scroll components are -1/0/1, positive Y up. */
    color32_t tint;
    uint32_t time; /* Presentation milliseconds; continues while simulation is paused. */
    bool hover; /* A live, selectable world target is under the pointer. */
    bool peer; /* Another player's pointer, in its colour (tint), drawn beside this client's own. */
} drawCursor_t;

/* Captured straight-alpha RGBA image (top-to-bottom) of the game's default cursor for a hardware OS cursor
 * (SDL_CreateColorCursor). Caller supplies ref_height (window height in cursor-API units, e.g. 720 * scale),
 * max_size (square canvas side in pixels), and pixels (max_size * max_size * 4 bytes); on true return, width,
 * height, hot_x and hot_y describe the cropped cursor packed row-major into pixels (stride width * 4). */
typedef struct {
    uint32_t ref_height;
    uint32_t max_size;
    uint8_t *pixels;
    uint32_t width, height;
    int32_t hot_x, hot_y;
} cursorImage_t;

#endif
