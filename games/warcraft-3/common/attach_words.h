#ifndef WC3_ATTACH_WORDS_H
#define WC3_ATTACH_WORDS_H

#include "common/shared.h"
#include <strings.h>

/* The words 1.29.2 knows in the name of a model's attachment point ("Hand Left Ref") and in what the data, a unit type
 * or a script asks for ("hand,left"). It compares their first four letters (Warcraft III.exe, table at 0x6db670). The
 * game module writes the asked name with them (units/effect_socket.c), the game's renderer finds the point
 * (renderer/r_socket.c). A new one must keep the four letters unique. */
#define WC3_ATTACH_KEY 4 // letters of a word that count
#define WC3_ATTACH_EXACT '=' // first letter of an asked name that only a point with these words and no others answers
#define WC3_ATTACH_UNKNOWN "?" // an asked first word 1.29.2 does not know, which no point answers

static cstring_t const wc3_attach_words[] = {
    "chest", "feet", "foot", "hand", "head", "origin", "overhead", "sprite", "weapon", "alternate", "left", "right",
    "mount", "rear", "smart", "first", "second", "third", "fourth", "fifth", "sixth", "small", "medium", "large", "gold",
    "rallypoint", "eattree",
};
#define WC3_ATTACH_WORDS (sizeof(wc3_attach_words) / sizeof(*wc3_attach_words)) // 27; each is a bit in the renderer

/* Index of the word that text begins with, -1 for none. Models spell theirs in any case, the asked ones count in lower
 * case only. */
static inline int WC3_AttachWord(cstring_t text, bool any_case) {
    FOR_LOOP(i, WC3_ATTACH_WORDS) {
        cstring_t const word = wc3_attach_words[i];
        if (!(any_case ? strncasecmp(text, word, WC3_ATTACH_KEY) : strncmp(text, word, WC3_ATTACH_KEY))) return (int)i;
    }
    return -1;
}

#endif
