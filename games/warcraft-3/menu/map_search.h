/*
 * map_search.h — how a player finds a map or a game by scraps of its name, spelled right or nearly so
 * (docs/map-browser.md#how-a-search-matches). One matcher serves the three lists with a search box: the maps on disk
 * (screens/lan_join.c), Online Maps (screens/map_browser.c) and the Internet games (online_list.c). It says how close
 * each row is, the note above each group of rows and which letters of a name matched. The rest is the maps on disk:
 * the catalog's entries, which menu_map_catalog.c fills, the players filter and the sort. Pure functions of their
 * arguments, so tests check them without a screen.
 */
#ifndef MAP_SEARCH_H
#define MAP_SEARCH_H

#include "menu_local.h"

#define MAP_SEARCH_QUERY 40 // characters of a search; the search box's MaxChars
#define MAP_SEARCH_WORD 32 // characters of one normalised word; longer words are cut, still matched as substrings

/* The order a list's maps take; folders always come first, by name. */
typedef enum {
    MAP_SORT_PLAYERS, /* fewest players first, then the name ordinally: the original client's order and the default */
    MAP_SORT_NAME,    /* the name, ignoring case */
    MAP_SORT_NEWEST,  /* the newest file first: the map downloaded or copied last */
    MAP_SORT_COUNT
} mapSort_t;

/* How well a map or game matches the search, best last: the lists show the better groups first. */
typedef enum {
    MAP_MATCH_NONE,  /* no word found; only Online Maps lists these two, as the site answered with them */
    MAP_MATCH_PART,  /* some words found, others nowhere */
    MAP_MATCH_FUZZY, /* every word found, some only with a typo's difference ("tempel" for "Temple") */
    MAP_MATCH_TEXT,  /* every word found as typed in its name, author, folders, file name, details or description */
    MAP_MATCH_NAME,  /* every word found as typed in its name */
} mapMatch_t;

/* The parts of a map or game a search reads. The first MSF_FUZZY_COUNT find a word anywhere and with typos; the
 * others have too many words for either to mean anything there. */
enum { MSF_NAME, MSF_PATH, MSF_AUTHOR, MSF_CATEGORY, MSF_SUGGESTED, MSF_TILESET, MSF_SIZE, MSF_DESC, MSF_COUNT };
#define MSF_FUZZY_COUNT 4 // parts; the name, the path (folders and file name), the author (a game's host), the site's category

/* What a list knows of one row, by part; NULL for what it does not know. */
typedef struct {
    cstring_t part[MSF_COUNT];
} mapSearchText_t;

/* How a row matched, and where the words were found that its name does not have (a bit 1 << MSF_* each). */
typedef struct {
    mapMatch_t match;
    uint32_t parts;
} mapSearchHit_t;

/* The grey notes of one list of results, kept while its rows are added in order (MapSearch_Note). */
typedef struct {
    cstring_t query;
    cstring_t what;   /* what the list holds: "map" or "game" */
    cstring_t places; /* the note above MAP_MATCH_TEXT's rows: where this list looks besides the name */
    mapMatch_t above; /* the group of the last row, once there is one */
    bool started;     /* a row was added */
} mapSearchNotes_t;

/* The player's choices, owned by lan_join.c (the lists share one). */
typedef struct {
    char query[MAP_SEARCH_QUERY + 1]; /* "" lists the browsed folder; words list matching maps from every folder */
    mapSort_t sort;
    uint32_t players;                 /* at least this many player slots; 0 for any */
} mapSearchView_t;

/* One map on disk as the catalog keeps it (menu_map_catalog.c): the row the lists show, plus what only the search,
 * the sort and the catalog's cache need. */
typedef struct {
    uiMapListItem_t item;   /* path, name, description, players... as LAN_ParseMapInfo read them */
    char author[64];        /* the W3I's author, resolved */
    int64_t mtime;          /* the file's modification time: keys the cache, MAP_SORT_NEWEST sorts by it */
    uint32_t width, height; /* the playable area in cells, for item.mapSize */
    uint8_t tileset;        /* the W3I's main ground letter, for item.tileset */
    bool read;              /* its W3I was read; false: an unreadable map, listed by its file name */
} mapCatalogEntry_t;

/* Catalog entries by index, which MapSearch_Order filters and orders in place. */
typedef struct {
    mapCatalogEntry_t const *entries;
    uint32_t *ids;  /* indices into entries */
    uint32_t count; /* of ids */
} mapSearchList_t;

bool MapSearch_Active(cstring_t query);
mapSearchHit_t MapSearch_Text(cstring_t query, mapSearchText_t const *text);
bool MapSearch_Note(mapSearchNotes_t *notes, mapMatch_t match, uiMapListItem_t *item);
cstring_t MapSearch_Reason(uint32_t parts);
void MapSearch_Mark(cstring_t query, uiMapListItem_t *item, uint32_t cell);
void MapSearch_Words(cstring_t text, string_t out, size_t size);
cstring_t MapSearch_NextWord(cstring_t at, char word[MAP_SEARCH_WORD]);
uint32_t MapSearch_Typos(size_t len);

mapSearchHit_t MapSearch_Entry(cstring_t query, mapCatalogEntry_t const *entry);
mapMatch_t MapSearch_Match(cstring_t query, mapCatalogEntry_t const *entry);
bool MapSearch_Passes(mapSearchView_t const *view, mapCatalogEntry_t const *entry);
int MapSearch_Compare(mapSort_t sort, mapCatalogEntry_t const *a, mapCatalogEntry_t const *b);
uint32_t MapSearch_Order(mapSearchView_t const *view, mapSearchList_t *list);
uint32_t MapSearch_Distance(cstring_t a, cstring_t b, uint32_t limit);

mapSearchView_t const *LAN_MapView(void); /* screens/lan_join.c: the view both map lists share */

/* menu_map_catalog.c: every map below the Maps folders the game reads, each file's W3I read once and kept in the
 * user folder's MAP_CATALOG_CACHE until the file changes. */
#define MAP_CATALOG_CACHE "cache/maplist.txt" // below the user folder; one line per map (MapCatalog_FormatLine)

void MapCatalog_Scan(void);
uint32_t MapCatalog_Count(void);
mapCatalogEntry_t const *MapCatalog_Entries(void);
int32_t MapCatalog_Find(cstring_t path);
uint32_t MapCatalog_ReadCount(void);
bool MapCatalog_ReadMap(mapCatalogEntry_t *entry);
void MapCatalog_FormatLine(mapCatalogEntry_t const *entry, string_t out, size_t size);
bool MapCatalog_ParseLine(cstring_t line, mapCatalogEntry_t *out);
void MapCatalog_Reset(void);

#endif
