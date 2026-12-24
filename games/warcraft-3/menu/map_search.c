/*
 * map_search.c — the search all lists of maps and games share, and the local map lists' filter and sort
 * (map_search.h).
 *
 * A player looking for a map remembers scraps: a word of its name, the author, that it was a tower defense, the
 * tileset, a line of its description. Every search word must be found somewhere in the map (all words, any order),
 * ignoring case and colour codes. In the name, folders, file and author a word is found anywhere, across the gaps
 * between words too, so "lost temple", "losttemple" and "LostTemple" find the same map; in the longer fields
 * (description, suggested players, tileset, size) it must start a word there, or "td" would find "light dims".
 * A word of four letters or more that is found nowhere may still match a word of the name, folders, file or author
 * with one typo (two from eight letters on). The list shows maps found by their name first, then maps found
 * elsewhere, then maps found only with a typo, each group below a note that says so; the chosen sort orders maps
 * within each of these groups.
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include "map_search.h"

#define MAP_SEARCH_FIELD 1200 // bytes of one normalised field; a description is at most 512, split words add spaces
#define MAP_SEARCH_TIER_SHIFT 29 // bit; MapSearch_Order keeps an id's mapMatch_t in the three bits from it while sorting
#define MAP_SEARCH_FUZZY_MIN 4 // letters; a shorter word with a typo matches too much ("tag" would find "tank")
#define MAP_SEARCH_FUZZY_TWO 8 // letters; from this length two typos are allowed, below it one
#define MAP_SEARCH_NOTE_QUERY 18 // bytes of the search a note repeats; with more the custom game's narrow list cuts the note

/* A field of a map in the two forms the search reads: its words, lower case and split where a name's case or a digit
 * starts one ("LostTemple2" -> "lost temple 2"), and the same letters with nothing between them, for a word typed
 * without its gaps ("losttemple"). */
typedef struct {
    char words[MAP_SEARCH_FIELD];
    char squash[MAP_SEARCH_FIELD];
    uint16_t from[MAP_SEARCH_FIELD]; /* the byte of the text each letter of squash is, for marking what matched */
} mapSearchField_t;

/* What MapSearch_Reason calls the parts, in MSF_* order; a name needs no reason. */
static cstring_t const map_search_parts[MSF_COUNT] = {
    "", "file", "author", "category", "suggested players", "tileset", "size", "description",
};

/* qsort has no argument for its comparison: MapSearch_Order sets this for the one sort it runs (menu thread). */
static struct {
    mapCatalogEntry_t const *entries;
    mapSort_t sort;
} map_search_sorting;

static bool MapSearch_WordChar(unsigned char c) { return isalnum(c) || c >= 0x80; }

/* text into field: Warcraft's colour codes (|cAARRGGBB, |r) and line breaks (|n) dropped, every other character that
 * is no letter or digit a gap. Letters outside ASCII are kept as they are, so a name in UTF-8 is found as typed. */
static void MapSearch_Normalize(cstring_t text, mapSearchField_t *field) {
    unsigned char const *const start = (unsigned char const *)(text ? text : "");
    size_t w = 0, s = 0;
    unsigned char prev = ' ';
    for (unsigned char const *p = start; *p; p++) {
        unsigned char c = *p;
        if (c == '|' && (p[1] == 'c' || p[1] == 'C') && strspn((char const *)p + 2, "0123456789abcdefABCDEF") >= 8) {
            p += 9;
            continue;
        }
        if (c == '|' && p[1] && strchr("rRnN", p[1])) c = ' ', p++;
        if (!MapSearch_WordChar(c)) c = ' ';
        bool const split = c != ' ' && prev != ' ' &&
                           ((islower(prev) && isupper(c)) || (isalpha(prev) && isdigit(c)) || (isdigit(prev) && isalpha(c)));
        if (w + 3 >= sizeof(field->words)) break;
        if ((split || c == ' ') && w && field->words[w - 1] != ' ') field->words[w++] = ' ';
        if (c != ' ') field->from[s] = (uint16_t)(p - start), field->words[w++] = (char)tolower(c), field->squash[s++] = (char)tolower(c);
        prev = c;
    }
    while (w && field->words[w - 1] == ' ') w--;
    field->words[w] = '\0', field->squash[s] = '\0';
}

/* text's words as a person reads them, lower case with one space between: "DotA Allstars" stays two words, where the
 * matcher's own split (above) reads "dot a allstars". These are the words epicwar.com's search knows. */
void MapSearch_Words(cstring_t text, string_t out, size_t size) {
    mapSearchField_t field;
    size_t n = 0;
    MapSearch_Normalize(text, &field);
    for (size_t i = 0; field.squash[i] && n + 2 < size; i++) {
        if (i && field.from[i] != field.from[i - 1] + 1) out[n++] = ' ';
        out[n++] = field.squash[i];
    }
    out[n] = '\0';
}

/* The word at `at` of a text in words with single spaces, cut to fit; returns where the next starts, NULL at the end. */
cstring_t MapSearch_NextWord(cstring_t at, char word[MAP_SEARCH_WORD]) {
    size_t const n = strcspn(at, " ");
    if (!n) return NULL;
    snprintf(word, MAP_SEARCH_WORD, "%.*s", (int)MIN(n, (size_t)MAP_SEARCH_WORD - 1), at);
    return at + n + (at[n] == ' ');
}

/* How many typos a word of len letters may have and still be meant. */
uint32_t MapSearch_Typos(size_t len) { return len < MAP_SEARCH_FUZZY_MIN ? 0 : len < MAP_SEARCH_FUZZY_TWO ? 1 : 2; }

/* The optimal string alignment distance of a and b (insertions, deletions, changes and swaps of two neighbours, one
 * edit each), or limit + 1 once it is sure to exceed limit. Words are cut to MAP_SEARCH_WORD - 1 letters. */
uint32_t MapSearch_Distance(cstring_t a, cstring_t b, uint32_t limit) {
    uint32_t d[MAP_SEARCH_WORD][MAP_SEARCH_WORD];
    size_t const n = MIN(strlen(a), (size_t)MAP_SEARCH_WORD - 1), m = MIN(strlen(b), (size_t)MAP_SEARCH_WORD - 1);
    if ((n > m ? n - m : m - n) > limit) return limit + 1;
    FOR_LOOP(i, n + 1) d[i][0] = (uint32_t)i;
    FOR_LOOP(j, m + 1) d[0][j] = (uint32_t)j;
    for (size_t i = 1; i <= n; i++) {
        uint32_t best = UINT32_MAX;
        for (size_t j = 1; j <= m; j++) {
            uint32_t const cost = a[i - 1] != b[j - 1];
            uint32_t v = MIN(MIN(d[i - 1][j] + 1, d[i][j - 1] + 1), d[i - 1][j - 1] + cost);
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) v = MIN(v, d[i - 2][j - 2] + 1);
            d[i][j] = v, best = MIN(best, v);
        }
        if (best > limit) return limit + 1;
    }
    return MIN(d[n][m], limit + 1);
}

/* Where field has word with a typo: a whole word ("footman" for "footmen"), a word's start as long as the typed word
 * ("tempe" for "temple" is found as typed; "tmeple" for "temples" is a typo of its start), or two words typed as one
 * ("dotta" for "DotA", which the case split reads as "dot a"). Returns how many letters of field->squash these are,
 * *first the first of them; 0 when there is none. */
static size_t MapSearch_Typo(mapSearchField_t const *field, cstring_t word, size_t *first) {
    size_t const len = strlen(word);
    uint32_t const limit = MapSearch_Typos(len);
    char cand[MAP_SEARCH_WORD];
    *first = 0;
    for (cstring_t p = field->words; limit && *p;) {
        size_t const n = strcspn(p, " "), next = p[n] ? strcspn(p + n + 1, " ") : 0;
        size_t const spans[] = { n, n > len ? len : 0, next ? n + next : 0 };
        FOR_LOOP(i, sizeof(spans) / sizeof(*spans)) {
            if (!spans[i]) continue;
            snprintf(cand, sizeof(cand), "%.*s", (int)MIN(spans[i], sizeof(cand) - 1), field->squash + *first);
            if (MapSearch_Distance(word, cand, limit) <= limit) return spans[i];
        }
        *first += n, p += n, p += *p == ' ';
    }
    return 0;
}

/* Whether word is in field: anywhere in a name-like field, at the start of one of its words in the others. */
static bool MapSearch_Found(mapSearchField_t const *field, uint32_t index, cstring_t word) {
    if (index < MSF_FUZZY_COUNT) return strstr(field->squash, word) != NULL;
    for (cstring_t p = field->words; (p = strstr(p, word)) != NULL; p++)
        if (p == field->words || p[-1] == ' ') return true;
    return false;
}

/* Whether the search has a word: spaces and punctuation alone search nothing, and the list shows its folder. */
bool MapSearch_Active(cstring_t query) {
    for (unsigned char const *p = (unsigned char const *)(query ? query : ""); *p; p++)
        if (MapSearch_WordChar(*p)) return true;
    return false;
}

/* How a row's texts match the search's words (map_search.c's header says how). An empty search matches every row by
 * name, so a list without one keeps the sort's order alone. */
mapSearchHit_t MapSearch_Text(cstring_t query, mapSearchText_t const *text) {
    static mapSearchField_t fields[MSF_COUNT]; /* 38 KB: kept off the stack; menu thread only */
    mapSearchField_t words;
    mapSearchHit_t hit = { .match = MAP_MATCH_NAME };
    uint32_t found = 0, missed = 0;
    bool typo = false;
    char word[MAP_SEARCH_WORD];
    size_t first;
    MapSearch_Normalize(query, &words);
    if (words.words[0]) FOR_LOOP(i, MSF_COUNT) MapSearch_Normalize(text->part[i], &fields[i]);
    for (cstring_t w = words.words; (w = MapSearch_NextWord(w, word));) {
        uint32_t part = 0;
        while (part < MSF_COUNT && !MapSearch_Found(&fields[part], part, word)) part++;
        if (part == MSF_COUNT) {
            for (part = 0; part < MSF_FUZZY_COUNT && !MapSearch_Typo(&fields[part], word, &first);) part++;
            if (part == MSF_FUZZY_COUNT) {
                missed++;
                continue;
            }
            typo = true;
        }
        found++;
        if (part != MSF_NAME) hit.parts |= 1u << part;
    }
    if (missed) hit.match = found ? MAP_MATCH_PART : MAP_MATCH_NONE;
    else if (typo) hit.match = MAP_MATCH_FUZZY;
    else if (hit.parts) hit.match = MAP_MATCH_TEXT;
    return hit;
}

/* How a map on disk matches: by its name, the path below Maps without the extension (folders such as epicwar's
 * category, and the file name), author, suggested players, tileset, size and description. */
mapSearchHit_t MapSearch_Entry(cstring_t query, mapCatalogEntry_t const *e) {
    cstring_t const path = !strncasecmp(e->item.path, "Maps\\", 5) ? e->item.path + 5 : e->item.path;
    cstring_t const dot = strrchr(path, '.');
    char stem[sizeof(e->item.path)];
    mapSearchText_t const text = { .part = {
        [MSF_NAME] = e->item.name,
        [MSF_PATH] = stem,
        [MSF_AUTHOR] = e->author,
        [MSF_SUGGESTED] = e->item.suggestedPlayers,
        [MSF_TILESET] = e->item.tileset,
        [MSF_SIZE] = e->item.mapSize,
        [MSF_DESC] = e->item.description,
    } };
    snprintf(stem, sizeof(stem), "%.*s", (int)(dot ? (size_t)(dot - path) : strlen(path)), path);
    return MapSearch_Text(query, &text);
}

/* The same for the list of maps on disk, which leaves out a map that lacks one of the words. */
mapMatch_t MapSearch_Match(cstring_t query, mapCatalogEntry_t const *entry) {
    mapMatch_t const match = MapSearch_Entry(query, entry).match;
    return match == MAP_MATCH_PART ? MAP_MATCH_NONE : match;
}

/* What to call the first of the parts a word was found in, "" for none: why a map is listed whose name lacks it. */
cstring_t MapSearch_Reason(uint32_t parts) {
    FOR_LOOP(i, MSF_COUNT)
        if (parts & 1u << i) return map_search_parts[i];
    return "";
}

/* Whether a row of this closeness starts a new group that needs a note above it; item is then that note. Rows with
 * the words in their name need none. The first group says when no name has them, so near matches cannot pass for what
 * was searched. */
bool MapSearch_Note(mapSearchNotes_t *notes, mapMatch_t match, uiMapListItem_t *item) {
    bool const first = !notes->started;
    cstring_t const text = match == MAP_MATCH_TEXT ? notes->places : match == MAP_MATCH_PART ? "With some of the words:"
                         : match == MAP_MATCH_NONE ? "Other results:" : first ? "Closest matches:" : "Close matches:";
    size_t cut = strlen(notes->query);
    if (!first && match == notes->above) return false;
    notes->started = true, notes->above = match;
    if (match == MAP_MATCH_NAME) return false;
    memset(item, 0, sizeof(*item));
    item->kind = UI_MAP_ITEM_NOTE;
    if (cut > MAP_SEARCH_NOTE_QUERY)
        for (cut = MAP_SEARCH_NOTE_QUERY; cut && ((unsigned char)notes->query[cut] & 0xc0) == 0x80;) cut--; /* whole UTF-8 letters */
    if (first) snprintf(item->name, sizeof(item->name), "No %s named \"%.*s%s\". %s", notes->what, (int)cut, notes->query, notes->query[cut] ? "..." : "", text);
    else snprintf(item->name, sizeof(item->name), "%s", text);
    for (char *p = item->name; *p; p++)
        if (*p == '|') *p = ' '; /* a typed '|' would start a colour code */
    return true;
}

/* Marks what the search's words matched in one tab-separated cell of item's name, for the list to draw highlighted:
 * the letters as typed, else the word that is a typo away. */
void MapSearch_Mark(cstring_t query, uiMapListItem_t *item, uint32_t cell) {
    mapSearchField_t words, field;
    char text[sizeof(item->name)], word[MAP_SEARCH_WORD];
    size_t start = 0;
    while (cell && item->name[start]) cell -= item->name[start++] == '\t';
    if (cell) return;
    snprintf(text, sizeof(text), "%.*s", (int)strcspn(item->name + start, "\t"), item->name + start);
    MapSearch_Normalize(query, &words), MapSearch_Normalize(text, &field);
    for (cstring_t w = words.words; (w = MapSearch_NextWord(w, word));) {
        char const *found = strstr(field.squash, word);
        size_t first = found ? (size_t)(found - field.squash) : 0;
        size_t const len = found ? strlen(word) : MapSearch_Typo(&field, word, &first);
        FOR_LOOP(i, len) {
            size_t const at = start + field.from[first + i];
            item->marks[at / 64] |= 1ull << at % 64;
        }
    }
}

/* The players filter: at least the chosen number of player slots. */
bool MapSearch_Passes(mapSearchView_t const *view, mapCatalogEntry_t const *entry) {
    return !view->players || entry->item.players >= view->players;
}

/* a before b (negative) in the sort's order; the path last, so equal maps keep one order between rebuilds. */
int MapSearch_Compare(mapSort_t sort, mapCatalogEntry_t const *a, mapCatalogEntry_t const *b) {
    int order = 0;
    switch (sort) {
        case MAP_SORT_PLAYERS: order = a->item.players == b->item.players ? 0 : a->item.players < b->item.players ? -1 : 1; break;
        case MAP_SORT_NAME: order = strcasecmp(a->item.name, b->item.name); break;
        case MAP_SORT_NEWEST: order = a->mtime == b->mtime ? 0 : a->mtime > b->mtime ? -1 : 1; break;
        case MAP_SORT_COUNT: break;
    }
    if (!order) order = strcmp(a->item.name, b->item.name); /* the original client orders names ordinally */
    return order ? order : strcmp(a->item.path, b->item.path);
}

static int MapSearch_CompareIds(void const *pa, void const *pb) {
    uint32_t const a = *(uint32_t const *)pa, b = *(uint32_t const *)pb;
    uint32_t const mask = (1u << MAP_SEARCH_TIER_SHIFT) - 1;
    if (a >> MAP_SEARCH_TIER_SHIFT != b >> MAP_SEARCH_TIER_SHIFT) return (b >> MAP_SEARCH_TIER_SHIFT) > (a >> MAP_SEARCH_TIER_SHIFT) ? 1 : -1;
    return MapSearch_Compare(map_search_sorting.sort, &map_search_sorting.entries[a & mask], &map_search_sorting.entries[b & mask]);
}

/* The list's maps that pass the filter and the search, better tiers first and the sort's order within a tier;
 * returns how many are left (also list->count). Each id carries its tier above MAP_SEARCH_TIER_SHIFT while sorting. */
uint32_t MapSearch_Order(mapSearchView_t const *view, mapSearchList_t *list) {
    uint32_t kept = 0;
    FOR_LOOP(i, list->count) {
        uint32_t const id = list->ids[i];
        mapCatalogEntry_t const *e = &list->entries[id];
        mapMatch_t const match = MapSearch_Passes(view, e) ? MapSearch_Match(view->query, e) : MAP_MATCH_NONE;
        if (match != MAP_MATCH_NONE && id < (1u << MAP_SEARCH_TIER_SHIFT))
            list->ids[kept++] = id | (uint32_t)match << MAP_SEARCH_TIER_SHIFT;
    }
    map_search_sorting.entries = list->entries, map_search_sorting.sort = view->sort;
    if (kept) /* an empty list's ids may be NULL, and qsort(NULL, 0, ...) is undefined (UBSan, #1463) */
        qsort(list->ids, kept, sizeof(*list->ids), MapSearch_CompareIds);
    FOR_LOOP(i, kept) list->ids[i] &= (1u << MAP_SEARCH_TIER_SHIFT) - 1;
    return list->count = kept;
}
