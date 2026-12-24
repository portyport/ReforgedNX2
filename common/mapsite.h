/*
 * mapsite.h — the map browser's parts without network or UI (docs/map-browser.md).
 *
 * common/mapsite.c reads epicwar.com's search and map pages, builds their addresses, says which hosts the browser
 * may reach, names the folder and file a download is stored as, and reads and writes the index of what was
 * downloaded. client/cl_mapsite.c drives it on a thread through client/cl_http.c; the glue screen is
 * games/warcraft-3/menu/screens/map_browser.c.
 */
#ifndef mapsite_h
#define mapsite_h

#include "shared.h"

#define MS_SITE "epicwar" /* the folder below Maps that downloads go to, and the site's key in its index */
#define MS_HOST "www.epicwar.com"
#define MS_ORIGIN "https://" MS_HOST
#define MS_STORAGE_HOST "fr-par-1.linodeobjects.com" /* the site's file storage: its download links redirect there */
#define MS_INDEX "Maps/" MS_SITE "/index.txt" /* below the user folder: one line per downloaded map */
#define MS_PAGE_ROWS 20 // maps; epicwar.com lists 20 maps on each search page
#define MS_PAGE_MAX (1024 * 1024) // bytes; a search page is about 140 KB, a map page 35 KB
#define MS_URL_MAX 1024 // bytes; a signed preview link from the storage is about 520 characters
#define MS_PREVIEW_DIR "cache/mapsite" /* below the user folder: one <id>.tga per previewed map */
#define MS_PREVIEW_MAX (1024 * 1024) // bytes; the site's previews are 256x256 WebP pictures (named .jpg) of ~15 KB
#define MS_PREVIEW_SIDE 512 // pixels; a larger picture is not a preview and is not decoded
#define MS_FOLDER_MAX 48 // characters of a map's folder name, so deep folders stay below the map path limit
#define MS_FILE_MAX 80 // characters of a stored file name, its extension included
#define MS_CATEGORY_MAX 32 // characters of a category folder; the site's are a word or two ("Tower Defense")

/* One map as the site describes it: a search row fills the first block, its own page the rest (detailed). */
typedef struct {
    uint32_t id;               /* the site's map id: epicwar.com/maps/<id>/ */
    uint32_t players;          /* player slots */
    uint32_t downloads;
    uint64_t bytes;            /* the size the site states, rounded as it writes it ("82.92 MB") */
    char name[128];
    char author[64];
    char file[128];            /* the file name the site serves */
    char size[24];             /* the size as the site writes it */
    char category[48];
    char date[24];             /* submitted, as the site writes it */
    char url[MS_URL_MAX];      /* the download link, with the token the page handed out */
    char image[MS_URL_MAX];    /* the preview picture's signed link on the site's storage */
    /* from the map's own page */
    bool detailed;
    bool newer;                /* the site has a more recent version of this map */
    char version[32];          /* the game versions it runs on, e.g. "1.19 - 1.21b" */
    char suggested[48];        /* recommended players */
    char tileset;              /* the tileset letter, as in war3map.w3i ('L' Lordaeron Summer) */
    uint32_t width, height;    /* playable area in cells */
    char desc[1024];
} mapSiteMap_t;

/* The order the site lists a search in (its sort and order parameters). */
typedef enum {
    MS_SORT_NEWEST,    /* the site's default: newest upload first */
    MS_SORT_DOWNLOADS, /* most downloaded first */
    MS_SORT_RATING,    /* best rated first */
    MS_SORT_COUNT
} mapSiteSort_t;

/* A search as the site's form takes it: name words, order, and at least this many player slots (0: any). */
typedef struct {
    char text[64];
    mapSiteSort_t sort;
    uint32_t players;
} mapSiteQuery_t;

/* A search page: its rows and where it stands among the pages. */
typedef struct {
    mapSiteMap_t rows[MS_PAGE_ROWS];
    uint32_t count;
    uint32_t page, pages;      /* 1-based; pages is 0 when the site found nothing */
} mapSitePage_t;

/* One line of the download index (MS_INDEX): a site id, the file's content and where it is. */
typedef struct {
    uint32_t id;
    uint64_t size;
    uint8_t sha256[32];
    PATHSTR path;              /* the map path, "Maps\epicwar\<folder>\<file>"; another folder when the same file was there */
} mapSiteIndexEntry_t;

bool MS_UrlAllowed(cstring_t url);
void MS_SearchUrl(mapSiteQuery_t const *query, uint32_t page, string_t out, size_t size);
void MS_MapUrl(uint32_t id, string_t out, size_t size);
bool MS_ParseSearch(char const *html, size_t len, mapSitePage_t *out);
bool MS_ParseMap(char const *html, size_t len, mapSiteMap_t *map);
uint64_t MS_ParseSize(cstring_t text);
void MS_FolderName(cstring_t name, uint32_t id, string_t out, size_t size);
void MS_CategoryName(cstring_t category, string_t out, size_t size);
bool MS_FileName(cstring_t file, uint32_t id, bool with_id, string_t out, size_t size);
bool MS_MapPath(mapSiteMap_t const *map, bool with_id, string_t out, size_t size);
bool MS_IndexParseLine(cstring_t line, mapSiteIndexEntry_t *out);
void MS_IndexFormatLine(mapSiteIndexEntry_t const *entry, string_t out, size_t size);
bool MS_IndexLookup(char const *text, uint32_t id, uint8_t const *sha256, mapSiteIndexEntry_t *out);
bool MS_SameFile(cstring_t disk_path, uint64_t size, uint8_t const sha256[32]);

#endif
