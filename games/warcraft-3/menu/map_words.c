/*
 * map_words.c — corrected and fewer words for a search the site finds little for (map_words.h).
 */
#include <string.h>

#include "map_words.h"

#define MAP_WORD_UNKNOWN UINT32_MAX // rank; no known word is close enough to the typed one
#define MAP_WORD_START 3 // letters; from this length a typed word may be the start of a known one ("foot", "Footmen")

/* How close a known word is to a typed one, best first: 0 the same, 1 the typed word starts it, then one more for
 * each typo, as many as the lists allow a word of its length. */
static uint32_t MapWords_Rank(cstring_t typed, cstring_t known) {
    size_t const len = strlen(typed);
    uint32_t const limit = MapSearch_Typos(len);
    if (!strcmp(typed, known)) return 0;
    if (len >= MAP_WORD_START && !strncmp(typed, known, len)) return 1;
    uint32_t const typos = limit ? MapSearch_Distance(typed, known, limit) : 1;
    return typos <= limit ? 1 + typos : MAP_WORD_UNKNOWN;
}

/* Versions are left out: the site has "8.75" as one word and the lists rank the maps by it anyway. */
static bool MapWords_IsNumber(cstring_t word) { return strpbrk(word, "0123456789") != NULL; }

void MapWords_Begin(mapWords_t *words, cstring_t query) {
    char text[2 * MAP_SEARCH_QUERY], word[MAP_SEARCH_WORD];
    memset(words, 0, sizeof(*words));
    MapSearch_Words(query, text, sizeof(text));
    for (cstring_t at = text; (at = MapSearch_NextWord(at, word));) {
        if (words->count >= MAP_WORDS_MAX || MapWords_IsNumber(word)) {
            words->dropped = true;
            continue;
        }
        mapTypedWord_t *t = &words->words[words->count++];
        snprintf(t->typed, sizeof(t->typed), "%s", word);
        t->rank = MAP_WORD_UNKNOWN;
    }
}

/* Looks every typed word up in one more known name, keeping the known words that are closest. */
void MapWords_Learn(mapWords_t *words, cstring_t name) {
    char text[512], word[MAP_SEARCH_WORD];
    if (!words->count) return;
    MapSearch_Words(name, text, sizeof(text));
    for (cstring_t at = text; (at = MapSearch_NextWord(at, word));) {
        FOR_LOOP(i, MapWords_IsNumber(word) ? 0 : words->count) {
            mapTypedWord_t *t = &words->words[i];
            uint32_t const rank = MapWords_Rank(t->typed, word);
            uint32_t k = 0;
            if (rank == MAP_WORD_UNKNOWN || rank > t->rank) continue;
            if (rank < t->rank) t->rank = rank, t->count = 0;
            while (k < t->count && strcmp(t->known[k].word, word)) k++;
            if (k == MAP_WORDS_KNOWN) continue;
            if (k == t->count) t->known[t->count++] = (mapKnownWord_t){ .names = 0 }, snprintf(t->known[k].word, sizeof(t->known[k].word), "%s", word);
            t->known[k].names++;
        }
    }
}

/* Of the known words equally close to a typed one, the one in most names; NULL for a word nothing known is near. */
static mapKnownWord_t const *MapWords_Best(mapTypedWord_t const *t) {
    mapKnownWord_t const *best = NULL;
    FOR_LOOP(i, t->count)
        if (!best || t->known[i].names > best->names) best = &t->known[i];
    return best;
}

/* The search with each word in its known spelling, joined by '+' as a command's option takes them, without the words
 * nothing known is near: the site needs every word it is asked for. "" when that is the search as typed. */
void MapWords_Near(mapWords_t const *words, string_t out, size_t size) {
    bool changed = words->dropped;
    size_t n = 0;
    out[0] = '\0';
    FOR_LOOP(i, words->count) {
        mapKnownWord_t const *best = MapWords_Best(&words->words[i]);
        changed |= !best || strcmp(best->word, words->words[i].typed) != 0;
        if (!best || n + strlen(best->word) + 2 > size) continue;
        n += (size_t)snprintf(out + n, size - n, "%s%s", n ? "+" : "", best->word);
    }
    if (!changed) out[0] = '\0';
}

/* One word to ask for when all of them together find nothing: the known word in the fewest names, as it tells maps
 * apart best, else the longest typed. "" when the search has no second word to leave out. */
void MapWords_Part(mapWords_t const *words, string_t out, size_t size) {
    mapKnownWord_t const *rare = NULL;
    cstring_t longest = "";
    uint32_t known = 0;
    out[0] = '\0';
    FOR_LOOP(i, words->count) {
        mapKnownWord_t const *best = MapWords_Best(&words->words[i]);
        if (strlen(words->words[i].typed) > strlen(longest)) longest = words->words[i].typed;
        if (!best) continue;
        known++;
        if (!rare || best->names < rare->names || (best->names == rare->names && strlen(best->word) > strlen(rare->word))) rare = best;
    }
    if (known > 1) snprintf(out, size, "%s", rare->word);
    else if (!known && words->count > 1) snprintf(out, size, "%s", longest);
}
