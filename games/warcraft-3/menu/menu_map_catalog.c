/*
 * menu_map_catalog.c — every map the local map lists can show, read once (map_search.h).
 *
 * The Custom Game and LAN Create Game lists used to read every map file whole on each scan, and a scan runs on
 * each visit and each time the window gets the focus back: a few hundred downloads made that gigabytes. The catalog
 * keeps what each map's W3I says in the user folder's MAP_CATALOG_CACHE, keyed by its path and modification time,
 * and reads only the maps that are new or changed. The listing is no longer cut at 32 KB of paths (about 300 maps
 * in deep download folders) or 1024 maps: up to MAP_CATALOG_MAX are kept, past that the rest is logged.
 */
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <strings.h>
#endif

#include "map_search.h"
#include "menu_screen.h"
#include "common/difficulty.h"

#define MAP_CATALOG_MAX 8192 // maps; about 10 MB of entries, far past any collection; more are left out and logged
#define MAP_CATALOG_LIST_BYTES (1024 * 1024) // bytes; the Maps listing at ~120 bytes a path holds MAP_CATALOG_MAX
#define MAP_CATALOG_VERSION 1 // the cache's format; bump it when MapCatalog_ReadMap reads any field differently
#define MAP_CATALOG_LINE 3072 // bytes; one cache line: the numbers and the escaped text fields at worst doubled
#define MAP_CATALOG_TEXTS 5 // text fields ending a cache line: path, name, author, suggested players, description
#define MAP_CATALOG_TEXT 1100 // bytes; one escaped text field: a 512-byte description at worst doubled

/* The catalog: entries sorted by path (ignoring case), so a scan finds a map's previous entry by bsearch. */
static struct {
    mapCatalogEntry_t *entries;
    uint32_t count;
    uint32_t read;  /* maps whose file the last scan read; the others came from the cache */
    bool loaded;    /* the cache file was read since the start (or MapCatalog_Reset) */
    bool dirty;     /* the last scan read a file the cache keeps */
} cat;

static bool MapCatalog_HasExtension(cstring_t path) {
    cstring_t dot = strrchr(path, '.');
    return dot && (!strcasecmp(dot, ".w3m") || !strcasecmp(dot, ".w3x"));
}

/* The campaigns' maps are played from the campaign screen, not listed. */
static bool MapCatalog_IsCampaignMap(cstring_t path) {
    return WC3_IsCampaignMap(path);
}

/* AppleDouble sidecars (`._map.w3m`) carry macOS metadata, not map data. They fail W3I parsing, so their zero player
 * count sorted them above every playable map and selecting one left Start Game on an unreadable path. */
static bool MapCatalog_IsSidecar(cstring_t path) {
    cstring_t const slash = strrchr(path, '\\');
    return (slash ? slash[1] : path[0]) == '.';
}

static int MapCatalog_ComparePath(void const *a, void const *b) {
    return strcasecmp(((mapCatalogEntry_t const *)a)->item.path, ((mapCatalogEntry_t const *)b)->item.path);
}

static int MapCatalog_CompareString(void const *a, void const *b) {
    return strcasecmp(*(cstring_t const *)a, *(cstring_t const *)b);
}

/* The localised size and tileset labels, from the entry's cells and ground letter: the cache keeps those, so a
 * client in another language names them in its own. */
static void MapCatalog_Labels(mapCatalogEntry_t *e) {
    cstring_t const tileset = e->read ? UI_MapTilesetName(e->tileset) : NULL;
    snprintf(e->item.mapSize, sizeof(e->item.mapSize), "%s", e->read ? UI_MapSizeName(e->width, e->height) : UI_GetString("UNKNOWNMAP_MAPSIZE"));
    snprintf(e->item.tileset, sizeof(e->item.tileset), "%s", tileset ? tileset : UI_GetString("UNKNOWNMAP_TILESET"));
}

/* The list's name for a map: its W3I name; Blizzard's campaign-folder maps named after their file take their
 * loading screen's title and subtitle, or their description, as the original client lists them. */
static void MapCatalog_DisplayName(uiMapListItem_t *item, mapInfo_t const *info) {
    char name[128], desc[128], title[64], subtitle[96];
    UI_ResolveMapInfoString(info, info->mapName, name, sizeof(name));
    UI_SanitizeMapListField(name);
    if (name[0]) snprintf(item->name, sizeof(item->name), "%s", name);
    if (strncasecmp(item->path, "Maps\\Campaign\\", 14) || !UI_MapNameMatchesFile(item->name, item->path)) return;
    UI_ResolveMapInfoString(info, info->mapDescription, desc, sizeof(desc));
    UI_ResolveMapInfoString(info, info->loadingScreenTitle, title, sizeof(title));
    UI_ResolveMapInfoString(info, info->loadingScreenSubtitle, subtitle, sizeof(subtitle));
    UI_SanitizeMapListField(desc), UI_SanitizeMapListField(title), UI_SanitizeMapListField(subtitle);
    /* the subtitle is cut to what is left after the title (shorter than the name), as the original list does */
    if (title[0] && subtitle[0]) snprintf(item->name, sizeof(item->name), "%s: %.*s", title, (int)(sizeof(item->name) - 3 - strlen(title)), subtitle);
    else if (desc[0] || title[0] || subtitle[0]) snprintf(item->name, sizeof(item->name), "%s", desc[0] ? desc : title[0] ? title : subtitle);
}

/* Read the entry's map file (item.path): its name, description, suggested players, size, tileset, seal, player slots
 * and author. False, the entry unchanged, for a file whose W3I cannot be read. */
bool MapCatalog_ReadMap(mapCatalogEntry_t *e) {
    mapInfo_t info;
    if (!UI_ReadMapInfo(e->item.path, &info, false)) return false;
    MapCatalog_DisplayName(&e->item, &info);
    UI_ResolveMapInfoString(&info, info.mapDescription, e->item.description, sizeof(e->item.description));
    UI_ResolveMapInfoString(&info, info.playersRecommended, e->item.suggestedPlayers, sizeof(e->item.suggestedPlayers));
    UI_ResolveMapInfoString(&info, info.mapAuthor, e->author, sizeof(e->author));
    UI_SanitizeMapInfoText(e->item.description), UI_SanitizeMapInfoText(e->item.suggestedPlayers);
    UI_SanitizeMapListField(e->author);
    e->width = info.playableArea.width, e->height = info.playableArea.height;
    e->tileset = (uint8_t)info.mainGroundType, e->read = true;
    e->item.flags = info.flags, e->item.strongSigned = info.strongSigned;
    e->item.players = LAN_CountMapPlayers(&info); /* a 1.29 map lists up to 24 */
    MapCatalog_Labels(e);
    UI_FreeMapInfo(&info);
    return true;
}

/* A map list row's name, description, suggested players, size, tileset, seal and player count from its W3I; the
 * Internet browser, the replay screen and the LAN load screen read one map with it. */
bool LAN_ParseMapInfo(uiMapListItem_t *item) {
    mapCatalogEntry_t e = { .item = *item };
    bool const ok = MapCatalog_ReadMap(&e);
    if (ok) *item = e.item;
    return ok;
}

/* text with \, tab and line breaks escaped, so a cache field stays on its line and between its tabs. */
static void MapCatalog_Escape(cstring_t text, string_t out, size_t size) {
    size_t n = 0;
    for (cstring_t p = text; *p && n + 3 < size; p++) {
        char const *esc = *p == '\\' ? "\\\\" : *p == '\t' ? "\\t" : *p == '\n' ? "\\n" : *p == '\r' ? "\\r" : NULL;
        if (esc) out[n++] = esc[0], out[n++] = esc[1];
        else out[n++] = *p;
    }
    out[n] = '\0';
}

/* The field of length len at text, unescaped, cut to size. */
static void MapCatalog_Unescape(cstring_t text, size_t len, string_t out, size_t size) {
    size_t n = 0;
    for (size_t i = 0; i < len && n + 1 < size; i++) {
        char c = text[i];
        if (c == '\\' && i + 1 < len) c = text[++i], c = c == 't' ? '\t' : c == 'n' ? '\n' : c == 'r' ? '\r' : c;
        out[n++] = c;
    }
    out[n] = '\0';
}

/* "<mtime>\t<read>\t<players>\t<flags>\t<sealed>\t<tileset>\t<width>\t<height>\t<path>\t<name>\t<author>\t<suggested>
 * \t<description>\n", the text fields escaped; tileset is the ground letter's code. */
void MapCatalog_FormatLine(mapCatalogEntry_t const *e, string_t out, size_t size) {
    char text[MAP_CATALOG_TEXTS][MAP_CATALOG_TEXT];
    cstring_t const src[MAP_CATALOG_TEXTS] = { e->item.path, e->item.name, e->author, e->item.suggestedPlayers, e->item.description };
    FOR_LOOP(i, MAP_CATALOG_TEXTS) MapCatalog_Escape(src[i], text[i], sizeof(text[i]));
    snprintf(out, size, "%lld\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%s\t%s\t%s\t%s\t%s\n", (long long)e->mtime, e->read ? 1u : 0u,
             e->item.players, e->item.flags, e->item.strongSigned ? 1u : 0u, (unsigned)e->tileset, e->width, e->height,
             text[0], text[1], text[2], text[3], text[4]);
}

/* A cache line back into an entry (labels left to MapCatalog_Labels); false for a comment or a malformed line. */
bool MapCatalog_ParseLine(cstring_t line, mapCatalogEntry_t *out) {
    long long mtime;
    unsigned read, players, flags, sealed, tileset, width, height;
    int used = 0;
    struct { string_t dst; size_t size; } const text[MAP_CATALOG_TEXTS] = {
        { out->item.path, sizeof(out->item.path) },
        { out->item.name, sizeof(out->item.name) },
        { out->author, sizeof(out->author) },
        { out->item.suggestedPlayers, sizeof(out->item.suggestedPlayers) },
        { out->item.description, sizeof(out->item.description) },
    };
    memset(out, 0, sizeof(*out));
    if (!line || *line == '#' || sscanf(line, "%lld\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%n", &mtime, &read, &players, &flags, &sealed,
                                        &tileset, &width, &height, &used) != 8 || !used)
        return false;
    line += used;
    FOR_LOOP(i, MAP_CATALOG_TEXTS) {
        size_t const len = strcspn(line, "\t\r\n");
        if (i + 1 < MAP_CATALOG_TEXTS && line[len] != '\t') return false;
        MapCatalog_Unescape(line, len, text[i].dst, text[i].size);
        line += len + (line[len] == '\t');
    }
    out->mtime = mtime, out->read = read != 0, out->item.players = players, out->item.flags = flags;
    out->item.strongSigned = sealed != 0, out->tileset = (uint8_t)tileset, out->width = width, out->height = height;
    return out->item.path[0] != '\0';
}

/* The cache file's first line: its format and the game's version, so a release that reads maps differently reads
 * them again. */
static void MapCatalog_Header(string_t out, size_t size) {
    snprintf(out, size, "# Open Work Work map catalog %d %s\n", MAP_CATALOG_VERSION, mi.version ? mi.version : "dev");
}

/* The cache file into the catalog, once: the first scan after the start finds most maps there. */
static void MapCatalog_LoadCache(void) {
    char header[96], *text = NULL;
    PATHSTR path;
    uint32_t lines = 0;
    int size;
    cat.loaded = true;
    mi.UserPath(MAP_CATALOG_CACHE, path, sizeof(path));
    if ((size = mi.FS_ReadFile(path, (void **)&text)) <= 0 || !text) return;
    MapCatalog_Header(header, sizeof(header));
    if (strncmp(text, header, strlen(header))) {
        mi.Printf("map catalog: %s is from another version; every map is read again\n", path);
        mi.FS_FreeFile(text);
        return;
    }
    for (cstring_t p = text; p < text + size; p += strcspn(p, "\n"), p += *p == '\n') lines++;
    cat.entries = mi.MemAlloc((long)(sizeof(*cat.entries) * MIN(lines, MAP_CATALOG_MAX)));
    for (cstring_t p = text; p < text + size && cat.count < MIN(lines, MAP_CATALOG_MAX); p += strcspn(p, "\n"), p += *p == '\n') {
        mapCatalogEntry_t *e = &cat.entries[cat.count];
        if (MapCatalog_ParseLine(p, e)) MapCatalog_Labels(e), cat.count++;
    }
    mi.FS_FreeFile(text);
    qsort(cat.entries, cat.count, sizeof(*cat.entries), MapCatalog_ComparePath);
}

/* The catalog into the cache file, the maps the engine knows a time for (files on disk); logged when it fails. */
static void MapCatalog_SaveCache(void) {
    char line[MAP_CATALOG_LINE];
    size_t total, used;
    PATHSTR path;
    string_t text;
    MapCatalog_Header(line, sizeof(line));
    total = strlen(line) + 1;
    FOR_LOOP(i, cat.count) if (cat.entries[i].mtime) MapCatalog_FormatLine(&cat.entries[i], line, sizeof(line)), total += strlen(line);
    if (!(text = mi.MemAlloc((long)total))) return;
    MapCatalog_Header(text, total), used = strlen(text);
    FOR_LOOP(i, cat.count) {
        if (!cat.entries[i].mtime) continue;
        MapCatalog_FormatLine(&cat.entries[i], line, sizeof(line));
        memcpy(text + used, line, strlen(line) + 1), used += strlen(line);
    }
    mi.UserPath(MAP_CATALOG_CACHE, path, sizeof(path));
    if (!mi.FS_WriteFile(path, text, (int)used)) mi.Printf("map catalog: cannot write %s; maps are read again next time\n", path);
    mi.MemFree(text);
}

/* The map paths below the Maps folders, slashes turned to backslashes, sorted, each once, filtered as the lists
 * show them; returns how many. buf holds the strings paths points into. */
static uint32_t MapCatalog_List(char *buf, cstring_t *paths) {
    static cstring_t const extensions[] = { ".w3m", ".w3x" };
    uint32_t count = 0, kept = 0, used = 0;
    FOR_LOOP(e, sizeof(extensions) / sizeof(*extensions)) {
        int const listed = mi.FS_GetFileList("Maps", extensions[e], buf + used, (int)(MAP_CATALOG_LIST_BYTES - used));
        char *p = buf + used;
        int stored = 0;
        for (; stored < listed && *p && count < MAP_CATALOG_MAX; stored++, p += strlen(p) + 1) paths[count++] = p;
        if (stored < listed)
            fprintf(stderr, "map catalog: %d of %d %s maps are not listed: more than %d maps, or %d bytes of paths\n",
                    listed - stored, listed, extensions[e], MAP_CATALOG_MAX, MAP_CATALOG_LIST_BYTES);
        used = (uint32_t)(p - buf) + 1;
        if (used >= MAP_CATALOG_LIST_BYTES) break;
    }
    FOR_LOOP(i, count) for (char *c = (char *)paths[i]; *c; c++) if (*c == '/') *c = '\\';
    qsort(paths, count, sizeof(*paths), MapCatalog_CompareString);
    FOR_LOOP(i, count) {
        cstring_t const p = paths[i];
        if ((kept && !strcasecmp(paths[kept - 1], p)) || !MapCatalog_HasExtension(p) || MapCatalog_IsCampaignMap(p) ||
            MapCatalog_IsSidecar(p))
            continue;
        if (strlen(p) >= sizeof(((uiMapListItem_t *)0)->path)) {
            fprintf(stderr, "map catalog: %s is too long for the map list, left out\n", p); /* a cut path names another map */
            continue;
        }
        paths[kept++] = p;
    }
    return kept;
}

/* A new entry for path: the previous one while the file's time is unchanged (true), else the file read anew. */
static bool MapCatalog_Entry(mapCatalogEntry_t *e, cstring_t path) {
    mapCatalogEntry_t key;
    mapCatalogEntry_t const *old;
    int64_t mtime = 0;
    bool const timed = mi.FS_FileTime(path, &mtime) && mtime;
    snprintf(key.item.path, sizeof(key.item.path), "%s", path);
    old = cat.count ? bsearch(&key, cat.entries, cat.count, sizeof(*cat.entries), MapCatalog_ComparePath) : NULL;
    if (timed && old && old->mtime == mtime) {
        *e = *old;
        return true;
    }
    memset(e, 0, sizeof(*e));
    snprintf(e->item.path, sizeof(e->item.path), "%s", path);
    UI_DefaultMapName(path, e->item.name, sizeof(e->item.name));
    snprintf(e->item.description, sizeof(e->item.description), "%s", UI_GetString("UNKNOWNMAP_DESCRIPTION"));
    snprintf(e->item.suggestedPlayers, sizeof(e->item.suggestedPlayers), "%s", UI_GetString("UNKNOWNMAP_SUGGESTEDPLAYERS"));
    MapCatalog_Labels(e);
    if (!MapCatalog_ReadMap(e)) fprintf(stderr, "map catalog: cannot read %s; listed by its file name\n", path);
    e->mtime = timed ? mtime : 0;
    cat.read++, cat.dirty |= timed; /* a map inside an archive has no time to key it: read each scan, never cached */
    return false;
}

/* Every map below the Maps folders into the catalog: unchanged files from the previous scan or the cache, new and
 * changed ones read; the cache is written again when anything was read or a map is gone. */
void MapCatalog_Scan(void) {
    char *buf = mi.MemAlloc(MAP_CATALOG_LIST_BYTES);
    cstring_t *paths = mi.MemAlloc((long)(sizeof(*paths) * MAP_CATALOG_MAX));
    mapCatalogEntry_t *next;
    uint32_t count, kept = 0, cached = 0;
    if (!cat.loaded) MapCatalog_LoadCache();
    count = buf && paths ? MapCatalog_List(buf, paths) : 0;
    next = count ? mi.MemAlloc((long)(sizeof(*next) * count)) : NULL;
    cat.read = 0, cat.dirty = false;
    FOR_LOOP(i, next ? count : 0) kept += MapCatalog_Entry(&next[i], paths[i]);
    FOR_LOOP(i, cat.count) cached += cat.entries[i].mtime != 0;
    bool const gone = cached > kept; /* a cached map was not kept: deleted (a changed one also sets dirty) */
    if (cat.entries) mi.MemFree(cat.entries);
    cat.entries = next, cat.count = next ? count : 0;
    if (cat.dirty || gone) MapCatalog_SaveCache();
    if (buf) mi.MemFree(buf);
    if (paths) mi.MemFree(paths);
    mi.Printf("map catalog: %u maps, %u read from their files\n", cat.count, cat.read);
}

uint32_t MapCatalog_Count(void) { return cat.count; }
mapCatalogEntry_t const *MapCatalog_Entries(void) { return cat.entries; }
uint32_t MapCatalog_ReadCount(void) { return cat.read; }

/* The entry of path (ignoring case), -1 when the catalog has none. */
int32_t MapCatalog_Find(cstring_t path) {
    mapCatalogEntry_t key;
    mapCatalogEntry_t const *e;
    snprintf(key.item.path, sizeof(key.item.path), "%s", path ? path : "");
    e = cat.count ? bsearch(&key, cat.entries, cat.count, sizeof(*cat.entries), MapCatalog_ComparePath) : NULL;
    return e ? (int32_t)(e - cat.entries) : -1;
}

/* Forget the catalog and read the cache again on the next scan (tests, and a menu shut down for a game). */
void MapCatalog_Reset(void) {
    if (cat.entries) mi.MemFree(cat.entries);
    memset(&cat, 0, sizeof(cat));
}
