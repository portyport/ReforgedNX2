/*
 * map_words.h — the words of map names a player may have meant (docs/map-browser.md#a-misspelled-name-on-the-site).
 * epicwar.com finds whole words only, so Online Maps (screens/map_browser.c) looks each typed word up among names the
 * game knows and hands the site the closest ones for a search that finds little. Pure functions of their arguments.
 */
#ifndef MAP_WORDS_H
#define MAP_WORDS_H

#include "map_search.h"

#define MAP_WORDS_MAX 8 // words of a search that are looked up; a 40 letter search rarely holds more
#define MAP_WORDS_KNOWN 16 // known words kept per typed word, all equally close to it; further ones are not counted

/* A known word and how many of the known names have it. */
typedef struct {
    char word[MAP_SEARCH_WORD];
    uint32_t names;
} mapKnownWord_t;

/* A typed word and the known words closest to it so far: rank says how close (MapWords_Rank). */
typedef struct {
    char typed[MAP_SEARCH_WORD];
    uint32_t rank, count;
    mapKnownWord_t known[MAP_WORDS_KNOWN];
} mapTypedWord_t;

/* One search's words, between MapWords_Begin and the two questions. */
typedef struct {
    mapTypedWord_t words[MAP_WORDS_MAX];
    uint32_t count;
    bool dropped; /* the search has more than these: numbers, or too many words */
} mapWords_t;

void MapWords_Begin(mapWords_t *words, cstring_t query);
void MapWords_Learn(mapWords_t *words, cstring_t name);
void MapWords_Near(mapWords_t const *words, string_t out, size_t size);
void MapWords_Part(mapWords_t const *words, string_t out, size_t size);

#endif
