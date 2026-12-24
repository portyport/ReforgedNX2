/*
 * mapsite.c — epicwar.com's pages, the browser's addresses, and where a download is stored (docs/map-browser.md).
 *
 * Pure functions: tests/test_mapsite.c runs them on pages recorded from the site (tests/resources/mapsite/), so no
 * test reaches the network. The pages are HTML written by a Next.js server; the reader looks only for the markup
 * around each value, as listed in the field tables below, and decodes the few HTML entities the site writes.
 */
#include "mapsite.h"
#include "update.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* How a field's text is stored. */
typedef enum {
    MS_TEXT,  /* one line of text */
    MS_LINES, /* text that keeps its line breaks (a description) */
    MS_UINT,  /* a number, thousands separators skipped ("4,120") */
    MS_CHAR,  /* the first character (a tileset letter) */
    MS_AREA,  /* "120x124" into two consecutive uint32_t */
} msFieldType_t;

/* A value between two pieces of markup. tag: the start marker ends inside a tag, so the value begins after it. */
typedef struct {
    cstring_t before, after;
    size_t offset, size;
    msFieldType_t type;
    bool tag;
} msField_t;

#define MS_FIELD(b, a, field, type, tag) { b, a, offsetof(mapSiteMap_t, field), sizeof(((mapSiteMap_t *)0)->field), type, tag }
/* The info box on a map's page: "<label>:" then its value. */
#define MS_INFO(label, field, type) MS_FIELD("nowrap\">" label "<!-- -->:</div><div class=\"ml-1\">", "</div>", field, type, false)

/* The hosts the browser may reach: the site's pages, and the storage its download links redirect to. */
static cstring_t const ms_hosts[] = {
    MS_HOST,
    MS_STORAGE_HOST,
};

/* A search row (one map in the list). */
static msField_t const ms_row_fields[] = {
    MS_FIELD("title=\"", " player slot", players, MS_UINT, false),
    MS_FIELD("font-bold\" href=\"/maps/", "</a>", name, MS_TEXT, true),
    MS_FIELD("by <span class=\"font-bold\">", "</span>", author, MS_TEXT, false),
    MS_FIELD("Category: </span>", "</div>", category, MS_TEXT, false),
    MS_FIELD("Date: </span>", "</div>", date, MS_TEXT, false),
    MS_FIELD("Downloads: </span>", "</div>", downloads, MS_UINT, false),
};

/* A map's own page. */
static msField_t const ms_map_fields[] = {
    MS_FIELD("title=\"", " player slot", players, MS_UINT, false),
    MS_FIELD("<h1", "</h1>", name, MS_TEXT, true),
    MS_FIELD("by <span class=\"font-bold\">", "</span>", author, MS_TEXT, false),
    MS_FIELD("</span></div><div class=\"mt-1\">", "</div>", desc, MS_LINES, false),
    MS_FIELD(">Download <!-- -->", "</a>", file, MS_TEXT, false),
    MS_INFO("Category", category, MS_TEXT),
    MS_INFO("Game Version", version, MS_TEXT),
    MS_INFO("Tileset", tileset, MS_CHAR),
    MS_INFO("Playable Area", width, MS_AREA),
    MS_INFO("Recommended Players", suggested, MS_TEXT),
    MS_INFO("Size", size, MS_TEXT),
    MS_INFO("Submitted", date, MS_TEXT),
    MS_INFO("Downloads", downloads, MS_UINT),
};

/* The HTML entities the site writes. */
static struct { cstring_t name; char c; } const ms_entities[] = {
    { "amp;", '&' },
    { "lt;", '<' },
    { "gt;", '>' },
    { "quot;", '"' },
    { "apos;", '\'' },
    { "nbsp;", ' ' },
};

/* Typographic characters the site's text brings, as an entity or in UTF-8, in the ASCII Warcraft III's font has:
 * the font draws a box for each of them ("Don't" read "Don[]t"), and an entity of them used to become a space. */
static struct { uint32_t code; cstring_t ascii; } const ms_typography[] = {
    { 0x00a0, " " },   /* no-break space */
    { 0x2013, "-" },   /* en dash */
    { 0x2014, "-" },   /* em dash */
    { 0x2018, "'" },   /* left single quote */
    { 0x2019, "'" },   /* right single quote, the apostrophe of "don't" */
    { 0x201c, "\"" },  /* left double quote */
    { 0x201d, "\"" },  /* right double quote */
    { 0x2022, "*" },   /* bullet */
    { 0x2026, "..." }, /* ellipsis */
};

/* Units of a stated size. */
static struct { cstring_t unit; uint64_t scale; } const ms_units[] = {
    { "GB", 1024ull * 1024 * 1024 },
    { "MB", 1024ull * 1024 },
    { "KB", 1024 },
    { "B", 1 },
};

/* Windows refuses these as file or folder names, with any extension. */
static cstring_t const ms_reserved[] = { "CON", "PRN", "AUX", "NUL", "COM", "LPT" };

static char const *ms_find(char const *s, char const *e, cstring_t needle) {
    size_t const n = strlen(needle);
    for (; s && s + n <= e; s++)
        if (*s == *needle && !memcmp(s, needle, n)) return s;
    return NULL;
}

/* One character of ms_text's output: a run of spaces is one, a line has none at its ends, and with lines at most
 * one empty line parts two (the site keeps every blank line its authors typed, which pushed the text out of view). */
static void ms_put(char *out, size_t *n, size_t size, char c, bool lines) {
    if (c == '\r' || c == '\t' || (c == '\n' && !lines)) c = ' ';
    if (*n + 1 >= size || (c == ' ' && (!*n || out[*n - 1] == ' ' || out[*n - 1] == '\n'))) return;
    if (c == '\n' && *n && out[*n - 1] == ' ') (*n)--;
    if (c == '\n' && (!*n || (*n >= 2 && out[*n - 1] == '\n' && out[*n - 2] == '\n'))) return;
    out[(*n)++] = c;
}

/* The code point of the UTF-8 sequence at p and its length; 0 when p starts none. */
static int ms_utf8(char const *p, char const *e, uint32_t *code) {
    uint8_t const *u = (uint8_t const *)p;
    int const len = u[0] >= 0xf0 ? 4 : u[0] >= 0xe0 ? 3 : u[0] >= 0xc0 ? 2 : 0;
    if (!len || p + len > e) return 0;
    *code = u[0] & (0x7fu >> len);
    for (int i = 1; i < len; i++)
        if ((u[i] & 0xc0) != 0x80) return 0;
        else *code = *code << 6 | (u[i] & 0x3fu);
    return len;
}

static cstring_t ms_ascii(uint32_t code) {
    FOR_LOOP(i, sizeof(ms_typography) / sizeof(*ms_typography))
        if (ms_typography[i].code == code) return ms_typography[i].ascii;
    return NULL;
}

/* The text of s..e: tags and comments dropped, entities decoded, typography in ASCII, spaces collapsed, line breaks
 * kept with lines. */
static void ms_text(char const *s, char const *e, char *out, size_t size, bool lines) {
    size_t n = 0;
    for (char const *p = s; p < e && n + 1 < size; p++) {
        char c = *p;
        uint32_t code = 0;
        int used = 0;
        cstring_t ascii = NULL;
        if (c == '<') {
            char const *close = ms_find(p, e, ">");
            if (!close) break;
            c = strncasecmp(p, "<br", 3) ? '\0' : '\n', p = close;
        } else if (c == '&') {
            if ((sscanf(p, "&#x%x;%n", &code, &used) == 1 || sscanf(p, "&#%u;%n", &code, &used) == 1) && used)
                ascii = ms_ascii(code), c = code >= 32 && code < 127 ? (char)code : code == 10 ? '\n' : ' ', p += used - 1;
            FOR_LOOP(i, sizeof(ms_entities) / sizeof(*ms_entities))
                if (!used && !strncmp(p + 1, ms_entities[i].name, strlen(ms_entities[i].name))) {
                    c = ms_entities[i].c, p += strlen(ms_entities[i].name);
                    break;
                }
        } else if ((used = ms_utf8(p, e, &code)) && (ascii = ms_ascii(code))) {
            p += used - 1;
        }
        if (ascii)
            for (; *ascii; ascii++) ms_put(out, &n, size, *ascii, lines);
        else if (c)
            ms_put(out, &n, size, c, lines);
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\n')) n--;
    out[n] = '\0';
}

/* One field of fields[] from the markup s..e into map; false when its markers are not there. */
static bool ms_field(msField_t const *f, char const *s, char const *e, mapSiteMap_t *map) {
    char text[sizeof(map->desc)];
    char *dst = (char *)map + f->offset;
    char const *at = ms_find(s, e, f->before), *end;
    if (!at) return false;
    at += strlen(f->before);
    if (f->tag && (at = ms_find(at, e, ">"))) at++;
    if (!at || !(end = ms_find(at, e, f->after))) return false;
    ms_text(at, end, text, sizeof(text), f->type == MS_LINES);
    switch (f->type) {
    case MS_TEXT:
    case MS_LINES:
        snprintf(dst, f->size, "%s", text);
        break;
    case MS_UINT: {
        uint32_t v = 0;
        for (char const *p = text; *p; p++)
            if (isdigit((unsigned char)*p)) v = v * 10 + (uint32_t)(*p - '0');
            else if (*p != ',') break;
        memcpy(dst, &v, sizeof(v));
        break;
    }
    case MS_CHAR:
        *dst = text[0];
        break;
    case MS_AREA: {
        uint32_t wh[2] = { 0, 0 };
        sscanf(text, "%ux%u", &wh[0], &wh[1]);
        memcpy(dst, wh, sizeof(wh));
        break;
    }
    }
    return true;
}

/* The first download link in s..e, with its file name and stated size when the link text holds them. */
static bool ms_download(char const *s, char const *e, mapSiteMap_t *map) {
    char const *at = ms_find(s, e, "href=\"" MS_ORIGIN "/maps/"), *end, *text;
    char raw[MS_URL_MAX], size[64];
    uint32_t id = 0;
    for (; at; at = ms_find(at + 1, e, "href=\"" MS_ORIGIN "/maps/")) {
        at += 6;
        if (!(end = ms_find(at, e, "\"")) || (size_t)(end - at) >= sizeof(raw)) return false;
        memcpy(raw, at, (size_t)(end - at)), raw[end - at] = '\0';
        if (sscanf(raw, MS_ORIGIN "/maps/%u/download/", &id) == 1 && strstr(raw, "/download/?")) break;
    }
    if (!at) return false;
    ms_text(raw, raw + strlen(raw), map->url, sizeof(map->url), false); /* &amp; between the query's parts */
    if (!map->id) map->id = id;
    if ((text = ms_find(end, e, ">")) && (end = ms_find(text, e, "</a>")) && !map->file[0]) {
        ms_text(text + 1, end, map->file, sizeof(map->file), false);
        char const *close = ms_find(end, e, "</div>");
        ms_text(end + 4, close ? close : end + 4, size, sizeof(size), false);
        if (sscanf(size, " (%23[^)])", map->size) == 1) map->bytes = MS_ParseSize(map->size);
    }
    return true;
}

/* The preview picture: the first image on the site's storage. */
static void ms_image(char const *s, char const *e, mapSiteMap_t *map) {
    char const *at = ms_find(s, e, "src=\"https://" MS_STORAGE_HOST "/epicwar/mapimages/"), *end;
    if (at && (end = ms_find(at + 5, e, "\"")) && (size_t)(end - at - 5) < sizeof(map->image))
        ms_text(at + 5, end, map->image, sizeof(map->image), false); /* &amp; between the query's parts */
}

bool MS_UrlAllowed(cstring_t url) { return UPD_UrlHostIn(url, ms_hosts, sizeof(ms_hosts) / sizeof(*ms_hosts)); }

/* The search page for a query: the site's own form fields (n name, sort and order, pf=1 "at least" p players), its
 * pages numbered from 1. */
void MS_SearchUrl(mapSiteQuery_t const *query, uint32_t page, string_t out, size_t size) {
    static cstring_t const sorts[MS_SORT_COUNT] = { "", "sort=downloads&order=desc", "sort=rating&order=desc" };
    size_t n = (size_t)snprintf(out, size, MS_ORIGIN "/maps/");
    char sep = '?';
#define MS_PARAM(...) (n += (size_t)snprintf(out + MIN(n, size - 1), size - MIN(n, size - 1), "%c", sep), sep = '&', \
                       n += (size_t)snprintf(out + MIN(n, size - 1), size - MIN(n, size - 1), __VA_ARGS__))
    if (query && query->text[0]) {
        MS_PARAM("n=");
        for (unsigned char const *q = (unsigned char const *)query->text; *q && n + 4 < size; q++)
            if (isalnum(*q) || strchr("-_.~", *q)) out[n++] = (char)*q;
            else if (*q == ' ') out[n++] = '+';
            else n += (size_t)snprintf(out + n, size - n, "%%%02X", *q);
        out[MIN(n, size - 1)] = '\0';
    }
    if (query && query->sort > MS_SORT_NEWEST && query->sort < MS_SORT_COUNT) MS_PARAM("%s", sorts[query->sort]);
    if (query && query->players) MS_PARAM("pf=1&p=%u", query->players);
    if (page > 1) MS_PARAM("page=%u", page);
#undef MS_PARAM
}

void MS_MapUrl(uint32_t id, string_t out, size_t size) { snprintf(out, size, MS_ORIGIN "/maps/%u/", id); }

/* A search page: each row starts with the map's picture link. "Page X of Y" says where the list stands. */
bool MS_ParseSearch(char const *html, size_t len, mapSitePage_t *out) {
    static cstring_t const row = "<div class=\"row-span-5\"><a href=\"/maps/";
    char const *e = html + len, *at = ms_find(html, e, row), *next, *pager;
    char pages[64];
    memset(out, 0, sizeof(*out));
    if (!html || !ms_find(html, e, MS_HOST)) return false;
    if ((pager = ms_find(html, e, ">Page <!-- -->")) && (next = ms_find(pager, e, "</div>"))) {
        ms_text(pager + 1, next, pages, sizeof(pages), false);
        sscanf(pages, "Page %u of %u", &out->page, &out->pages);
    }
    for (; at && out->count < MS_PAGE_ROWS; at = next) {
        mapSiteMap_t *map = &out->rows[out->count];
        next = ms_find(at + 1, e, row);
        memset(map, 0, sizeof(*map));
        if (sscanf(at + strlen(row), "%u/", &map->id) != 1 || !map->id) continue;
        FOR_LOOP(i, sizeof(ms_row_fields) / sizeof(*ms_row_fields))
            ms_field(&ms_row_fields[i], at, next ? next : e, map);
        ms_download(at, next ? next : e, map);
        ms_image(at, next ? next : e, map);
        if (map->name[0]) out->count++;
    }
    if (out->count && !out->page) out->page = out->pages = 1; /* a single page has no pager */
    return true;
}

/* A map's own page into map, keeping what a search row already filled when the page lacks it. */
bool MS_ParseMap(char const *html, size_t len, mapSiteMap_t *map) {
    char const *e = html + len, *body = html ? ms_find(html, e, "PlayerIcon_playerIcon") : NULL;
    bool any = false;
    if (!body && !(body = html ? ms_find(html, e, "<h1") : NULL)) return false;
    map->file[0] = '\0';
    FOR_LOOP(i, sizeof(ms_map_fields) / sizeof(*ms_map_fields))
        any = ms_field(&ms_map_fields[i], body, e, map) || any;
    ms_download(body, e, map);
    ms_image(html, e, map); /* the picture comes before the player badge */
    map->bytes = MS_ParseSize(map->size);
    map->newer = ms_find(html, e, "There is a more recent version of this map") != NULL;
    map->detailed = any && map->name[0];
    return map->detailed;
}

/* "82.92 MB" in bytes; 0 when it is not a size. */
uint64_t MS_ParseSize(cstring_t text) {
    double v = 0;
    char unit[8] = "";
    if (!text || sscanf(text, "%lf %7s", &v, unit) != 2 || v < 0) return 0;
    FOR_LOOP(i, sizeof(ms_units) / sizeof(*ms_units))
        if (!strcasecmp(unit, ms_units[i].unit)) return (uint64_t)(v * (double)ms_units[i].scale + 0.5);
    return 0;
}

/* A name as a file system takes it on every platform the game runs on: printable ASCII without \/:*?"<>|,
 * Warcraft's |c colour codes dropped, other characters left out, single spaces and dots, nothing at either end
 * that Windows trims, at most max characters. */
static void ms_clean(cstring_t in, char *out, size_t size, size_t max) {
    size_t n = 0;
    for (unsigned char const *p = (unsigned char const *)in; *p && n + 1 < size && n < max; p++) {
        unsigned char c = *p;
        if (c == '|' && (p[1] == 'c' || p[1] == 'C') && strspn((char const *)p + 2, "0123456789abcdefABCDEF") >= 8) {
            p += 9;
            continue;
        }
        if (c == '|' && strchr("rRnN", p[1]) && p[1]) c = p[1] == 'n' || p[1] == 'N' ? ' ' : 0, p++;
        if (!c || c >= 127) continue;
        if (c < 32 || strchr("\\/:*?\"<>|", c)) c = ' ';
        if ((c == ' ' || c == '.') && (!n || out[n - 1] == ' ' || out[n - 1] == '.')) continue;
        out[n++] = (char)c;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = '\0';
    FOR_LOOP(i, sizeof(ms_reserved) / sizeof(*ms_reserved)) {
        size_t const r = strlen(ms_reserved[i]);
        if (!strncasecmp(out, ms_reserved[i], r) && (!out[r] || out[r] == '.' || isdigit((unsigned char)out[r])) &&
            n + 1 < size)
            memmove(out + 1, out, n + 1), out[0] = '_'; /* "_NUL.w3x": the extension stays last */
    }
}

/* A trailing version, as map names on the site end: "7.18", "v1.14b", "-v2". A bare number is part of the name
 * ("Footmen Frenzy 2"). */
static bool ms_is_version(cstring_t t) {
    bool const v = *t == 'v' || *t == 'V';
    t += v;
    if (!isdigit((unsigned char)*t)) return false;
    for (cstring_t p = t; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.') return false;
    return v || strchr(t, '.');
}

/* The folder a map's versions share below Maps\epicwar: its name without the trailing version. */
void MS_FolderName(cstring_t name, uint32_t id, string_t out, size_t size) {
    char *cut;
    ms_clean(name, out, size, MS_FOLDER_MAX);
    if ((cut = strrchr(out, ' ')) && cut - out >= 3 && ms_is_version(cut + 1)) {
        *cut = '\0';
        while (cut > out && strchr(" -_.", cut[-1])) *--cut = '\0';
    }
    FOR_LOOP(i, strlen(out))
        if (isalnum((unsigned char)out[i])) return;
    snprintf(out, size, "Map %u", id);
}

/* The folder below Maps\epicwar a map's kind shares: the site's category ("Tower Defense"), cleaned like a name.
 * A map the site gives none is stored under "Uncategorized", a name that says so. */
void MS_CategoryName(cstring_t category, string_t out, size_t size) {
    ms_clean(category ? category : "", out, size, MS_CATEGORY_MAX);
    FOR_LOOP(i, strlen(out))
        if (isalnum((unsigned char)out[i])) return;
    snprintf(out, size, "Uncategorized");
}

/* The file as stored: the site's file name, cleaned, .w3m or .w3x only; with_id adds " (<id>)" before the
 * extension, for a different map that has the same file name. */
bool MS_FileName(cstring_t file, uint32_t id, bool with_id, string_t out, size_t size) {
    char stem[MS_FILE_MAX + 1], suffix[24] = "";
    cstring_t dot = file ? strrchr(file, '.') : NULL;
    if (!dot || (strcasecmp(dot, ".w3x") && strcasecmp(dot, ".w3m"))) return false;
    snprintf(stem, sizeof(stem), "%.*s", (int)MIN((size_t)(dot - file), sizeof(stem) - 1), file);
    ms_clean(stem, stem, sizeof(stem), sizeof(stem) - 1);
    if (with_id) snprintf(suffix, sizeof(suffix), " (%u)", id);
    int const keep = (int)MIN(strlen(stem), MS_FILE_MAX - strlen(dot) - strlen(suffix));
    if (!stem[0]) return snprintf(out, size, "Map %u%s%s", id, suffix, dot) < (int)size;
    return snprintf(out, size, "%.*s%s%s", keep, stem, suffix, dot) < (int)size;
}

/* Maps\epicwar\<category>\<folder>\<file>: the map path a download is stored at, below the user folder. Until the
 * category level came, every map's folder sat directly in Maps\epicwar, and a few hundred downloads made one folder
 * too long to browse; downloads stored then stay where the index says they are. */
bool MS_MapPath(mapSiteMap_t const *map, bool with_id, string_t out, size_t size) {
    char kind[MS_CATEGORY_MAX + 16], folder[MS_FOLDER_MAX + 16], file[MS_FILE_MAX + 1];
    MS_CategoryName(map->category, kind, sizeof(kind));
    MS_FolderName(map->name, map->id, folder, sizeof(folder));
    return MS_FileName(map->file, map->id, with_id, file, sizeof(file)) &&
           snprintf(out, size, "Maps\\" MS_SITE "\\%s\\%s\\%s", kind, folder, file) < (int)size && !strstr(out, "..");
}

/* "<id>\t<sha256 hex>\t<size>\t<map path>" */
bool MS_IndexParseLine(cstring_t line, mapSiteIndexEntry_t *out) {
    char hexsum[65];
    unsigned long long size = 0;
    int used = 0;
    memset(out, 0, sizeof(*out));
    if (!line || *line == '#' || sscanf(line, "%u\t%64[0-9a-f]\t%llu\t%n", &out->id, hexsum, &size, &used) != 3 ||
        !used || strlen(hexsum) != 64 || !out->id)
        return false;
    FOR_LOOP(i, 32) {
        unsigned b;
        sscanf(hexsum + 2 * i, "%2x", &b), out->sha256[i] = (uint8_t)b;
    }
    out->size = size;
    snprintf(out->path, sizeof(out->path), "%.*s", (int)strcspn(line + used, "\r\n"), line + used);
    return out->path[0] != '\0';
}

void MS_IndexFormatLine(mapSiteIndexEntry_t const *entry, string_t out, size_t size) {
    size_t n = (size_t)snprintf(out, size, "%u\t", entry->id);
    FOR_LOOP(i, 32)
        if (n + 3 < size) n += (size_t)snprintf(out + n, size - n, "%02x", entry->sha256[i]);
    snprintf(out + n, size - MIN(n, size), "\t%llu\t%s\n", (unsigned long long)entry->size, entry->path);
}

/* The index's last line for a site id (id != 0) or a file's content (sha256 != NULL): a map downloaded again, or
 * found to be a copy of one on disk, gets a new line, so the last one says where it is now. */
bool MS_IndexLookup(char const *text, uint32_t id, uint8_t const *sha256, mapSiteIndexEntry_t *out) {
    mapSiteIndexEntry_t e;
    bool found = false;
    for (char const *line = text; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : NULL)
        if (MS_IndexParseLine(line, &e) && (id ? e.id == id : sha256 && !memcmp(e.sha256, sha256, 32)))
            *out = e, found = true;
    return found;
}

/* Whether the file at disk_path holds exactly this content: its size first, so only a likely copy is read. */
bool MS_SameFile(cstring_t disk_path, uint64_t size, uint8_t const sha256[32]) {
    uint8_t sum[32];
    uint64_t got = 0;
    FILE *f = fopen(disk_path, "rb");
    if (!f) return false;
    bool const sized = !fseek(f, 0, SEEK_END) && (uint64_t)ftell(f) == size;
    fclose(f);
    return sized && UPD_Sha256File(disk_path, sum, &got) && got == size && !memcmp(sum, sha256, 32);
}
