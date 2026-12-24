#ifndef WC3_SELECTION_CIRCLE_H
#define WC3_SELECTION_CIRCLE_H

#include "common/stb_slk.h"
#include <stdio.h>

#define WC3_HOVER_RING_ALPHA 0x80 // 0..255; 1.29.2's ring under the pointer (0x665000) overwrites the relation colour's alpha with 0x80

/* The relation a selection ring shows, in the order of the game's selectionRelation_t and of the renderer's ring
 * palette (RING_FRIEND, RING_NEUTRAL, RING_HOSTILE): friend is the player's own or a shared-control unit, neutral a
 * passive ally's, a neutral one's, an item or a tree. */
typedef enum { WC3_RING_FRIEND, WC3_RING_NEUTRAL, WC3_RING_ENEMY, WC3_RING_RELATIONS } wc3RingRelation_t;

/* UI\MiscData.txt stores colours as A,R,G,B. HACK: data without the key (the test fixtures) gets stock, 1.29.2's
 * value, and the gap is logged. */
static inline color32_t WC3_MiscColor(stbIniCache_t const *misc, cstring_t section, cstring_t key, color32_t stock) {
    cstring_t const value = Stb_IniCacheFind(misc, section, key);
    unsigned a, r, g, b;
    if (value && sscanf(value, "%u,%u,%u,%u", &a, &r, &g, &b) == 4 && a <= 255 && r <= 255 && g <= 255 && b <= 255)
        return (color32_t){ .r = (uint8_t)r, .g = (uint8_t)g, .b = (uint8_t)b, .a = (uint8_t)a };
    fprintf(stderr, "WC3: invalid or missing %s.%s; using stock color\n", section, key);
    return stock;
}

/* [SelectionCircle] ColorFriend, ColorNeutral and ColorEnemy: the game's Smart-target ring (g_indicator.c) and the
 * renderer's selected and hover rings (r_game.c) read the same three. */
static inline color32_t WC3_RingColor(stbIniCache_t const *misc, wc3RingRelation_t relation) {
    static cstring_t const keys[WC3_RING_RELATIONS] = { "ColorFriend", "ColorNeutral", "ColorEnemy" };
    static color32_t const stock[WC3_RING_RELATIONS] = {
        { .r = 0, .g = 255, .b = 0, .a = 255 },
        { .r = 255, .g = 255, .b = 0, .a = 255 },
        { .r = 255, .g = 0, .b = 0, .a = 255 },
    };
    return WC3_MiscColor(misc, "SelectionCircle", keys[relation], stock[relation]);
}

#endif
