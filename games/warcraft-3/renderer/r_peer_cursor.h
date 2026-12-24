#ifndef wc3_r_peer_cursor_h
#define wc3_r_peer_cursor_h

#include "renderer/r_local.h"

/* Draws another player's cursor in the pose `anim` (r_peer_cursor.c); false when there is none to draw. */
bool R_DrawPeerCursor(drawCursor_t const *cursor, cstring_t anim);

/* Where a cursor's tip goes, for the own cursor and the others' alike (r_game.c). */
vec2_t R_CursorHotspot(vec2_t origin);

#endif
