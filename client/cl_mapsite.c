/*
 * cl_mapsite.c — the map browser's network side (docs/map-browser.md).
 *
 * The glue screen (games/warcraft-3/menu/screens/map_browser.c) runs console commands; one thread does what they
 * ask: a search page of epicwar.com, a map's own page once its row has been selected for a moment, a download.
 * Every request names the project in its User-Agent, waits at least MS_GAP_MS after the one before, and is only
 * ever one the player asked for: nothing is fetched ahead or in bulk. Pages are kept for MS_CACHE_S.
 *
 * The site finds whole words only, every one of them (docs/map-browser.md#a-misspelled-name-on-the-site). So a
 * search may name corrected words (-near) and fewer ones (-part), and a search that finds little is followed by one
 * for those: at most two more requests.
 *
 * A download is stored below the user folder as Maps\epicwar\<map name>\<file> (common/mapsite.c names them) and
 * recorded in Maps\epicwar\index.txt with its SHA-256. A map whose site id is in the index is not downloaded again;
 * a download whose content is already on disk, in any Maps folder under any name, is dropped for the file that is
 * there. OWW_MAPSITE_FEED=<folder> answers from files instead of the site, for tests (docs/map-browser.md).
 */
#include "client.h"
#include "client/cl_http.h"
#include "client/cl_mapsite.h"
#include "client/cl_webp.h"

#include <SDL2/SDL.h>
#include <sys/stat.h>
#ifdef BZ_FFMPEG
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#endif
#ifdef _WIN32
#include <direct.h>
#define ms_mkdir(path) _mkdir(path)
#define ms_rmdir(path) _rmdir(path)
#else
#include <unistd.h>
#define ms_mkdir(path) mkdir(path, 0755)
#define ms_rmdir(path) rmdir(path)
#endif

#define MS_GAP_MS 1000 // milliseconds between two requests to the site: one player's clicks, never a crawl
#define MS_DETAIL_WAIT_MS 400 // milliseconds a selection rests before its page is asked for: scrolling asks nothing
#define MS_CACHE_S 600 // seconds a search or map page answers again without asking the site
#define MS_TOKEN_S 300 // seconds a map page's download link is used; older, the page is read again first
#define MS_CONNECT_S 10 // seconds to reach the site
#define MS_PAGE_S 20 // seconds for a whole page, so a hanging site frees the browser
#define MS_STALL_S 30 // seconds without a byte before a download gives up
#define MS_ROWS_MAX 200 // rows; ten search pages, then the player narrows the search
#define MS_FEW 5 // maps; a search that finds fewer also asks for its corrected words (-near)
#define MS_CACHED 8 // pages kept for MS_CACHE_S
#define MS_SCAN_DEPTH 8 // folder levels below Maps the duplicate check looks into; a link loop ends there
#define MS_SHUTDOWN_WAIT_MS 2000 // milliseconds the game waits at exit for a request to stop
#define MS_SAY(...) (CON_printf(__VA_ARGS__), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))

/* A row as the browser keeps it: the site's map and where it is on disk. */
typedef struct {
    mapSiteMap_t map;
    uint32_t fetched;          /* SDL ticks when its page was read; 0 before */
    bool on_disk;
    PATHSTR path;
    PATHSTR preview;           /* the preview's path for the renderer once it is in the cache, else empty */
    bool no_preview;           /* the site has none, or it could not be fetched or decoded: not asked for again */
} clMapSiteRow_t;

/* What one mapsite_search may ask the site, in this order: the words as typed, corrected ones when fewer than MS_FEW
 * maps have those, and fewer words when there is still no map. One without words is not asked, but for the typed. */
enum { MS_ASK_TYPED, MS_ASK_NEAR, MS_ASK_PART, MS_ASK_COUNT };

/* A page kept for MS_CACHE_S: the worker thread's alone. */
typedef struct {
    char url[MS_URL_MAX];
    char *html;
    size_t len;
    uint32_t at;
} clMapSitePage_t;

/* The browser's state: the main thread asks (want_*), the worker answers (rows, status). Under lock unless noted. */
typedef struct {
    SDL_mutex *lock;
    SDL_cond *wake;
    SDL_atomic_t running, cancel;  /* the thread runs; the game is ending */
    SDL_atomic_t abort_get, too_big; /* stop the running download (the game ends, or it passed BZ_MAPXFER_MAX_SIZE) */
    bool started, available, loading;
    uint32_t serial;
    mapSiteQuery_t ask[MS_ASK_COUNT]; /* the search: the same sort and players, each with its own words */
    uint32_t asked;            /* the ask whose pages page and pages count and mapsite_more continues */
    uint32_t typed;            /* rows the typed words found; those after them are another ask's */
    uint32_t search;           /* bumped by each new search: a page of an older one is dropped */
    uint32_t want_page;        /* the search page to load, 0 for none */
    uint32_t want_detail, detail_at; /* the selected id and when it was selected */
    uint32_t want_get;         /* the id to download */
    clMapSiteRow_t *rows;
    uint32_t count, page, pages;
    uint32_t getting, percent, stored;
    char status[160];
    char *index;               /* MS_INDEX's text */
    /* set before the thread starts, then read-only */
    PATHSTR roots[16];
    uint32_t nroots;
    char feed[MAX_PATHLEN];
    /* the worker's alone */
    uint32_t last_request;
    clMapSitePage_t cache[MS_CACHED];
} clMapSite_t;

static clMapSite_t ms;

/* Under lock: a new status line, and a new serial so the screen redraws. */
static void CL_MapSiteSay(cstring_t fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(ms.status, sizeof(ms.status), fmt, args);
    va_end(args);
    ms.serial++;
    fprintf(stderr, "mapsite: %s\n", ms.status);
}

static bool CL_MapSiteHomePath(string_t out, cstring_t rel) {
    PATHSTR fixed;
    snprintf(fixed, sizeof(fixed), "%s", rel);
    for (char *p = fixed; *p; p++)
        if (*p == '\\') *p = '/';
    return FS_HomePath()[0] && snprintf(out, MAX_PATHLEN, "%s/%s", FS_HomePath(), fixed) < MAX_PATHLEN;
}

/* Every folder of a disk path's directory part, as the user folder has none of them yet. */
static void CL_MapSiteMakeDirs(cstring_t file) {
    PATHSTR dir;
    snprintf(dir, sizeof(dir), "%s", file);
    for (char *p = dir + 1; *p; p++)
        if (*p == '/') *p = '\0', ms_mkdir(dir), *p = '/';
}

/* The folder made for a download that was not kept, when nothing else is in it. */
static void CL_MapSiteRemoveEmptyDir(cstring_t file) {
    PATHSTR dir;
    char *slash;
    snprintf(dir, sizeof(dir), "%s", file);
    if ((slash = strrchr(dir, '/'))) *slash = '\0', ms_rmdir(dir); /* rmdir leaves a folder that holds anything */
}

/* Under lock: whether the index's file for this id is still on disk, in any folder the game reads. */
static bool CL_MapSiteOnDisk(uint32_t id, string_t path) {
    mapSiteIndexEntry_t e;
    struct stat st;
    PATHSTR rel, disk;
    if (!ms.index || !MS_IndexLookup(ms.index, id, NULL, &e)) return false;
    snprintf(rel, sizeof(rel), "%s", e.path);
    for (char *p = rel; *p; p++)
        if (*p == '\\') *p = '/';
    FOR_LOOP(i, ms.nroots)
        if (snprintf(disk, sizeof(disk), "%s/%s", ms.roots[i], rel) < (int)sizeof(disk) && !stat(disk, &st) &&
            (uint64_t)st.st_size == e.size)
            return snprintf(path, MAX_PATHLEN, "%s", e.path), true;
    return false;
}

/* Under lock: the rows of one id after its file was stored or found. */
static void CL_MapSiteMarkRows(uint32_t id) {
    FOR_LOOP(i, ms.count)
        if (ms.rows[i].map.id == id) ms.rows[i].on_disk = CL_MapSiteOnDisk(id, ms.rows[i].path);
}

static void CL_MapSiteLoadIndex(void) {
    PATHSTR path;
    FILE *f;
    free(ms.index), ms.index = NULL;
    if (!CL_MapSiteHomePath(path, MS_INDEX) || !(f = fopen(path, "rb"))) return;
    fseek(f, 0, SEEK_END);
    long const size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0 && size < (16 << 20) && (ms.index = malloc((size_t)size + 1)))
        ms.index[fread(ms.index, 1, (size_t)size, f)] = '\0';
    fclose(f);
}

/* Record a stored or found file, on disk and in memory. */
static void CL_MapSiteRecord(mapSiteIndexEntry_t const *e) {
    PATHSTR path;
    char line[MAX_PATHLEN + 128];
    struct stat st;
    FILE *f;
    MS_IndexFormatLine(e, line, sizeof(line));
    if (CL_MapSiteHomePath(path, MS_INDEX)) {
        bool const fresh = stat(path, &st) != 0;
        CL_MapSiteMakeDirs(path);
        if ((f = fopen(path, "ab"))) {
            if (fresh) fputs("# Maps the map browser downloaded from epicwar.com: id, SHA-256, bytes, map path\n", f);
            fputs(line, f), fclose(f);
        } else {
            fprintf(stderr, "mapsite: cannot write %s\n", path);
        }
    }
    SDL_LockMutex(ms.lock);
    size_t const have = ms.index ? strlen(ms.index) : 0;
    char *grown = realloc(ms.index, have + strlen(line) + 1);
    if (grown) ms.index = grown, strcpy(ms.index + have, line);
    CL_MapSiteMarkRows(e->id);
    SDL_UnlockMutex(ms.lock);
}

/* Wait out MS_GAP_MS since the last request; false when the game is ending. */
static bool CL_MapSitePace(void) {
    if (ms.feed[0]) return !SDL_AtomicGet(&ms.cancel);
    while (ms.last_request && SDL_GetTicks() - ms.last_request < MS_GAP_MS && !SDL_AtomicGet(&ms.cancel)) SDL_Delay(20);
    ms.last_request = SDL_GetTicks();
    return !SDL_AtomicGet(&ms.cancel);
}

/* A page from the cache, the feed folder (as feedname) or the site; NULL with err set when there is none. The
 * buffer belongs to the cache. */
static char const *CL_MapSitePage(cstring_t url, cstring_t feedname, size_t *len, string_t err, size_t errsz) {
    clMapSitePage_t *slot = &ms.cache[0];
    FOR_LOOP(i, MS_CACHED) {
        clMapSitePage_t *c = &ms.cache[i];
        if (c->html && !strcmp(c->url, url) && SDL_GetTicks() - c->at < MS_CACHE_S * 1000u) return *len = c->len, c->html;
        if (!c->html || c->at < slot->at) slot = c;
    }
    char *html = malloc(MS_PAGE_MAX);
    httpRequest_t req = { .buf = html, .cap = MS_PAGE_MAX, .connect_s = MS_CONNECT_S, .total_s = MS_PAGE_S,
                          .stall_s = MS_PAGE_S, .cancel = &ms.cancel, .allowed = MS_UrlAllowed };
    if (!html) return snprintf(err, errsz, "out of memory"), NULL;
    if (ms.feed[0]) {
        PATHSTR path;
        FILE *f = snprintf(path, sizeof(path), "%s/%s", ms.feed, feedname) < (int)sizeof(path) ? fopen(path, "rb") : NULL;
        if (!f) return free(html), snprintf(err, errsz, "no %s in the feed folder", feedname), NULL;
        req.len = fread(html, 1, MS_PAGE_MAX - 1, f), html[req.len] = '\0';
        fclose(f);
    } else if (!CL_MapSitePace() || !HTTP_Get(url, &req, err, errsz)) {
        return free(html), NULL;
    }
    free(slot->html);
    *slot = (clMapSitePage_t){ .html = html, .len = req.len, .at = SDL_GetTicks() };
    snprintf(slot->url, sizeof(slot->url), "%s", url);
    return *len = req.len, html;
}

/* The cached preview of a map, as the renderer reads it below the user folder; false when it is not there. */
static bool CL_MapSitePreviewPath(uint32_t id, string_t out) {
    PATHSTR rel, file;
    struct stat st;
    snprintf(rel, sizeof(rel), MS_PREVIEW_DIR "/%u.tga", id);
    if (!CL_MapSiteHomePath(file, rel) || stat(file, &st)) return out[0] = '\0', false;
    snprintf(out, MAX_PATHLEN, "%s", rel);
    for (char *p = out; *p; p++)
        if (*p == '/') *p = '\\';
    return true;
}

/* The feed folder's file for a search page: search-<words>-<page>.html, the words in lower case with a '-' for
 * anything else between them; search-<page>.html for the site's list without words. */
static void CL_MapSiteFeedName(cstring_t words, uint32_t page, string_t out, size_t size) {
    size_t n = (size_t)snprintf(out, size, "search-");
    for (unsigned char const *p = (unsigned char const *)words; *p && n + 16 < size; p++)
        if (isalnum(*p)) out[n++] = (char)tolower(*p);
        else if (out[n - 1] != '-') out[n++] = '-';
    snprintf(out + n, size - n, "%s%u.html", out[n - 1] == '-' ? "" : "-", page);
}

/* Under lock: a page's maps below the rows. A map that is listed already is not listed twice: two searches can both
 * find it, and an upload moves the site's list along between two pages. */
static void CL_MapSiteAddRows(mapSitePage_t const *got) {
    FOR_LOOP(i, got->count) {
        uint32_t at = 0;
        while (at < ms.count && ms.rows[at].map.id != got->rows[i].id) at++;
        if (at < ms.count || at >= MS_ROWS_MAX) continue;
        clMapSiteRow_t *r = &ms.rows[ms.count++];
        *r = (clMapSiteRow_t){ .map = got->rows[i] };
        r->on_disk = CL_MapSiteOnDisk(r->map.id, r->path);
        CL_MapSitePreviewPath(r->map.id, r->preview);
    }
}

/* The worker's search page: one request, its maps added to the rows. False when the site did not answer, which the
 * status then says, or when the player has started another search. */
static bool CL_MapSiteRunPage(mapSiteQuery_t const *query, uint32_t asked, uint32_t page, uint32_t search) {
    char url[MS_URL_MAX], err[160] = "", feedname[96];
    mapSitePage_t *got = calloc(1, sizeof(*got));
    size_t len = 0;
    char const *html;
    MS_SearchUrl(query, page, url, sizeof(url));
    CL_MapSiteFeedName(query->text, page, feedname, sizeof(feedname));
    bool const ok = got && (html = CL_MapSitePage(url, feedname, &len, err, sizeof(err))) &&
                    (MS_ParseSearch(html, len, got) || (snprintf(err, sizeof(err), "the answer was no map list"), false));
    SDL_LockMutex(ms.lock);
    bool const current = search == ms.search;
    if (current && !ok) CL_MapSiteSay("epicwar.com did not answer: %s", err);
    else if (current && (got->count || page > 1)) {
        CL_MapSiteAddRows(got);
        ms.asked = asked, ms.page = page, ms.pages = MAX(got->pages, page);
        if (asked == MS_ASK_TYPED) ms.typed = ms.count;
    }
    SDL_UnlockMutex(ms.lock);
    free(got);
    return ok && current;
}

/* Under lock: how many maps are listed, and for which words when these are not the typed ones. */
static void CL_MapSiteSayRows(void) {
    char with[96] = "";
    cstring_t const s = ms.count == 1 ? "" : "s";
    if (ms.asked != MS_ASK_TYPED && ms.typed) snprintf(with, sizeof(with), ", %u with \"%s\"", ms.count - ms.typed, ms.ask[ms.asked].text);
    else if (ms.asked != MS_ASK_TYPED) snprintf(with, sizeof(with), " with \"%s\"", ms.ask[ms.asked].text);
    if (ms.count) CL_MapSiteSay("%u map%s%s, page %u of %u", ms.count, s, with, ms.page, ms.pages);
    else CL_MapSiteSay("No maps found");
}

/* The worker's search: a page of one ask, and after a first page that found little the next asks' first pages. */
static void CL_MapSiteRunSearch(mapSiteQuery_t const ask[MS_ASK_COUNT], uint32_t asked, uint32_t page, uint32_t search) {
    bool ok = CL_MapSiteRunPage(&ask[asked], asked, page, search);
    for (uint32_t next = MS_ASK_NEAR; ok && page == 1 && next < MS_ASK_COUNT; next++) {
        SDL_LockMutex(ms.lock);
        bool const more = search == ms.search && ask[next].text[0] && ms.count < (next == MS_ASK_NEAR ? MS_FEW : 1);
        if (more) CL_MapSiteSay("Searching epicwar.com for \"%s\"", ask[next].text);
        SDL_UnlockMutex(ms.lock);
        if (more) ok = CL_MapSiteRunPage(&ask[next], next, 1, search);
    }
    SDL_LockMutex(ms.lock);
    ms.loading = false;
    if (ok && search == ms.search) CL_MapSiteSayRows();
    SDL_UnlockMutex(ms.lock);
}

/* The worker's map page for one id: its details and a fresh download link, into every row of that id. */
static bool CL_MapSiteRunDetail(uint32_t id, mapSiteMap_t *out, string_t err, size_t errsz) {
    char url[MS_URL_MAX], feedname[64];
    size_t len = 0;
    char const *html;
    MS_MapUrl(id, url, sizeof(url));
    snprintf(feedname, sizeof(feedname), "map-%u.html", id);
    if (!(html = CL_MapSitePage(url, feedname, &len, err, errsz))) return false;
    if (!MS_ParseMap(html, len, out)) return snprintf(err, errsz, "the map's page could not be read"), false;
    SDL_LockMutex(ms.lock);
    FOR_LOOP(i, ms.count)
        if (ms.rows[i].map.id == id) ms.rows[i].map = *out, ms.rows[i].fetched = SDL_GetTicks();
    ms.serial++;
    SDL_UnlockMutex(ms.lock);
    return true;
}

/* A picture (the site's WebP, or a JPEG) as rows of BGRA from the top, in memory the caller frees: FFmpeg's own
 * decoders, as the movies use them; NULL in a build without FFmpeg. */
static uint8_t *CL_MapSiteDecodeFFmpeg(uint8_t const *data, size_t len, int *w, int *h) {
#ifdef BZ_FFMPEG
    enum AVCodecID const id = data[0] == 0xff && data[1] == 0xd8 ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_WEBP;
    AVCodec const *codec = avcodec_find_decoder(id);
    AVCodecContext *ctx = codec ? avcodec_alloc_context3(codec) : NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    uint8_t *padded = av_mallocz(len + AV_INPUT_BUFFER_PADDING_SIZE), *bgra = NULL;
    struct SwsContext *sws = NULL;
    bool ok = false;
    if (ctx && pkt && frame && padded && avcodec_open2(ctx, codec, NULL) >= 0) {
        memcpy(padded, data, len);
        pkt->data = padded, pkt->size = (int)len;
        ok = avcodec_send_packet(ctx, pkt) >= 0 && (avcodec_receive_frame(ctx, frame) >= 0 ||
             (avcodec_send_packet(ctx, NULL) >= 0 && avcodec_receive_frame(ctx, frame) >= 0));
    }
    *w = ok ? frame->width : 0, *h = ok ? frame->height : 0;
    ok = ok && *w > 0 && *h > 0 && *w <= MS_PREVIEW_SIDE && *h <= MS_PREVIEW_SIDE && (bgra = malloc((size_t)*w * *h * 4)) &&
         (sws = sws_getContext(*w, *h, (enum AVPixelFormat)frame->format, *w, *h, AV_PIX_FMT_BGRA, SWS_BILINEAR, NULL, NULL, NULL));
    if (ok) {
        uint8_t *dst[4] = { bgra };
        int stride[4] = { *w * 4 };
        sws_scale(sws, (uint8_t const *const *)frame->data, frame->linesize, 0, *h, dst, stride);
    } else {
        free(bgra), bgra = NULL;
    }
    sws_freeContext(sws), av_free(padded), av_frame_free(&frame), av_packet_free(&pkt), avcodec_free_context(&ctx);
    return bgra;
#else
    (void)data, (void)len, (void)w, (void)h;
    return NULL;
#endif
}

/* A picture as a 32-bit TGA, which the renderer reads. FFmpeg decodes it when the build has it; otherwise, or when
 * FFmpeg could not, the system's libwebp (client/cl_webp.c). A build without FFmpeg, the Linux debug build's
 * default, used to leave every site preview's box empty. */
static bool CL_MapSiteWriteTga(uint8_t const *data, size_t len, cstring_t path) {
    int w = 0, h = 0;
    uint8_t *bgra = CL_MapSiteDecodeFFmpeg(data, len, &w, &h);
    bool ok;
    FILE *f;
    if (!bgra) bgra = WEBP_DecodeBGRA(data, len, &w, &h);
    if ((ok = bgra && w <= MS_PREVIEW_SIDE && h <= MS_PREVIEW_SIDE)) {
        /* uncompressed true colour, 32 bits with 8 of alpha, rows from the top */
        uint8_t const header[18] = { 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h,
                                     (uint8_t)(h >> 8), 32, 0x28 };
        ok = (f = fopen(path, "wb")) && fwrite(header, 1, sizeof(header), f) == sizeof(header) &&
             fwrite(bgra, 4, (size_t)w * h, f) == (size_t)w * h;
        ok = f && !fclose(f) && ok;
        if (!ok) remove(path);
    }
    free(bgra);
    return ok;
}

/* The selected map's preview picture into the cache, once: one more request, made only for a selection that
 * rested, never for the whole list. */
static void CL_MapSiteRunPreview(uint32_t id, cstring_t image) {
    PATHSTR rel, file, shown;
    char err[160] = "", *buf;
    httpRequest_t req = { .cap = MS_PREVIEW_MAX, .connect_s = MS_CONNECT_S, .total_s = MS_PAGE_S, .stall_s = MS_PAGE_S,
                          .cancel = &ms.cancel, .allowed = MS_UrlAllowed };
    FILE *f;
    snprintf(rel, sizeof(rel), MS_PREVIEW_DIR "/%u.tga", id);
    if (CL_MapSitePreviewPath(id, shown) || !image[0] || !CL_MapSiteHomePath(file, rel) || !(buf = req.buf = malloc(MS_PREVIEW_MAX)))
        goto publish;
    if (ms.feed[0]) {
        PATHSTR from;
        if (snprintf(from, sizeof(from), "%s/map-%u.webp", ms.feed, id) < (int)sizeof(from) && (f = fopen(from, "rb"))) req.len = fread(buf, 1, MS_PREVIEW_MAX - 1, f), fclose(f);
    } else if (CL_MapSitePace() && !HTTP_Get(image, &req, err, sizeof(err))) {
        fprintf(stderr, "mapsite: no preview for map %u: %s\n", id, err);
    }
    /* a WebP (RIFF....WEBP) or a JPEG (FF D8 FF); anything else, such as an error page, is not decoded */
    uint32_t tag[3] = { 0 };
    if (req.len > sizeof(tag)) memcpy(tag, buf, sizeof(tag));
    if (req.len > sizeof(tag) && (tag[0] == (uint32_t)MAKEFOURCC('R', 'I', 'F', 'F') ? tag[2] == (uint32_t)MAKEFOURCC('W', 'E', 'B', 'P')
                                                                                   : (uint8_t)buf[0] == 0xff && (uint8_t)buf[1] == 0xd8)) {
        CL_MapSiteMakeDirs(file);
        if (!CL_MapSiteWriteTga((uint8_t const *)buf, req.len, file)) fprintf(stderr, "mapsite: the preview of map %u could not be decoded\n", id);
        CL_MapSitePreviewPath(id, shown);
    } else if (req.len) {
        fprintf(stderr, "mapsite: the preview of map %u is no picture\n", id);
    }
    free(buf);
publish:
    SDL_LockMutex(ms.lock);
    FOR_LOOP(i, ms.count)
        if (ms.rows[i].map.id == id)
            snprintf(ms.rows[i].preview, sizeof(ms.rows[i].preview), "%s", shown), ms.rows[i].no_preview = !shown[0];
    ms.serial++;
    SDL_UnlockMutex(ms.lock);
}

/* A download stops once it, or the length the server announces, passes BZ_MAPXFER_MAX_SIZE: no map is that large,
 * so such an answer is garbage, not a map. The percent follows the size the map's page stated. */
static void CL_MapSiteProgress(uint64_t got, uint64_t total, void *user) {
    uint64_t const want = *(uint64_t const *)user;
    if (MAX(got, total) > BZ_MAPXFER_MAX_SIZE) SDL_AtomicSet(&ms.too_big, 1), SDL_AtomicSet(&ms.abort_get, 1);
    SDL_LockMutex(ms.lock);
    ms.percent = want ? (uint32_t)MIN(got * 100 / want, 99) : 0;
    SDL_UnlockMutex(ms.lock);
}

/* A Warcraft III map starts with its HM3W header, or, without one, with the MPQ archive itself. */
static bool CL_MapSiteIsMap(cstring_t path) {
    uint32_t magic = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    bool const ok = fread(&magic, 1, 4, f) == 4;
    fclose(f);
    return ok && (magic == (uint32_t)MAKEFOURCC('H', 'M', '3', 'W') || magic == (uint32_t)MAKEFOURCC('M', 'P', 'Q', 0x1a));
}

/* What the duplicate check looks for, and where it found it. */
typedef struct {
    uint64_t size;
    uint8_t const *sha256;
    cstring_t root;
    uint32_t depth;
    PATHSTR found;             /* the map path of an equal file */
} clMapSiteScan_t;

/* FS_ForEachDiskEntry's callback: maps of the download's size are hashed; folders are entered. */
static void CL_MapSiteScanEntry(cstring_t name, cstring_t path, bool isDirectory, bool isFile, void *user) {
    clMapSiteScan_t *scan = user;
    cstring_t const dot = strrchr(name, '.');
    if (scan->found[0]) return;
    if (isDirectory && scan->depth < MS_SCAN_DEPTH) {
        scan->depth++, FS_ForEachDiskEntry(path, CL_MapSiteScanEntry, scan), scan->depth--;
    } else if (isFile && dot && (!strcasecmp(dot, ".w3x") || !strcasecmp(dot, ".w3m")) &&
               MS_SameFile(path, scan->size, scan->sha256)) {
        snprintf(scan->found, sizeof(scan->found), "%s", path + strlen(scan->root) + 1);
        for (char *p = scan->found; *p; p++)
            if (*p == '/') *p = '\\';
    }
}

/* The map path of a file on disk with this content, in any folder the game reads maps from. */
static bool CL_MapSiteFindCopy(uint64_t size, uint8_t const sha256[32], string_t found) {
    FOR_LOOP(i, ms.nroots) {
        PATHSTR maps;
        clMapSiteScan_t scan = { .size = size, .sha256 = sha256, .root = ms.roots[i] };
        if (snprintf(maps, sizeof(maps), "%s/Maps", ms.roots[i]) >= (int)sizeof(maps)) continue;
        FS_ForEachDiskEntry(maps, CL_MapSiteScanEntry, &scan);
        if (scan.found[0]) return snprintf(found, MAX_PATHLEN, "%s", scan.found), true;
    }
    return false;
}

/* The download into part: from the feed folder by copying, else from the site's link (once more with a fresh
 * link when the first answers with an error, as the link's token may have run out). */
static bool CL_MapSiteFetchFile(mapSiteMap_t *m, cstring_t part, string_t err, size_t errsz) {
    httpRequest_t req = { .connect_s = MS_CONNECT_S, .stall_s = MS_STALL_S, .cancel = &ms.abort_get,
                          .progress = CL_MapSiteProgress, .user = &m->bytes, .allowed = MS_UrlAllowed };
    bool ok = false;
    if (ms.feed[0]) {
        PATHSTR from;
        FILE *in, *out;
        uint8_t buf[16384];
        uint64_t got = 0;
        size_t n;
        if (snprintf(from, sizeof(from), "%s/%s", ms.feed, m->file) >= (int)sizeof(from) || !(in = fopen(from, "rb")))
            return snprintf(err, errsz, "no %s in the feed folder", m->file), false;
        /* progress and stopping as a download from the site has them, so the feed stands in for the site in tests */
        if ((out = fopen(part, "wb"))) {
            while (!SDL_AtomicGet(&ms.abort_get) && (n = fread(buf, 1, sizeof(buf), in)) > 0 &&
                   fwrite(buf, 1, n, out) == n)
                CL_MapSiteProgress(got += n, 0, &m->bytes);
            ok = !ferror(in) && !SDL_AtomicGet(&ms.abort_get);
            ok = !fclose(out) && ok;
        }
        fclose(in);
        return ok || (snprintf(err, errsz, "cannot copy %s", m->file), false);
    }
    FOR_LOOP(attempt, 2) {
        if (attempt && !CL_MapSiteRunDetail(m->id, m, err, errsz)) return false;
        if (!(req.file = fopen(part, "wb"))) return snprintf(err, errsz, "cannot write %.120s", part), false;
        ok = CL_MapSitePace() && HTTP_Get(m->url, &req, err, errsz);
        ok = !fclose(req.file) && ok;
        if (ok || SDL_AtomicGet(&ms.abort_get)) break;
        fprintf(stderr, "mapsite: %s failed (%s), reading its page again\n", m->file, err);
    }
    return ok;
}

/* Download a map, keep it only if no file with its content is on disk, and record where it is. */
static void CL_MapSiteRunGet(uint32_t id) {
    mapSiteMap_t m = { 0 };
    mapSiteIndexEntry_t e = { .id = id };
    PATHSTR part, file, path, copy;
    char err[160] = "";
    struct stat st;
    bool fresh = false, ok;
    SDL_LockMutex(ms.lock);
    FOR_LOOP(i, ms.count)
        if (ms.rows[i].map.id == id) m = ms.rows[i].map, fresh = ms.rows[i].fetched && SDL_GetTicks() - ms.rows[i].fetched < MS_TOKEN_S * 1000u;
    SDL_UnlockMutex(ms.lock);
    if (!m.id) snprintf(err, sizeof(err), "the map is no longer in the list");
    ok = m.id && (fresh || CL_MapSiteRunDetail(id, &m, err, sizeof(err)));
    if (ok && m.bytes > BZ_MAPXFER_MAX_SIZE) ok = (snprintf(err, sizeof(err), "the site states %s, more than any map", m.size), false);
    if (ok && (!MS_MapPath(&m, false, path, sizeof(path)) || !CL_MapSiteHomePath(file, path)))
        ok = (snprintf(err, sizeof(err), "%s is no .w3m or .w3x map", m.file), false);
    if (ok && snprintf(part, sizeof(part), "%s.part", file) >= (int)sizeof(part)) ok = (snprintf(err, sizeof(err), "the path is too long"), false);
    if (ok) {
        fprintf(stderr, "mapsite: downloading %s (%u) to %s\n", m.file, id, path);
        CL_MapSiteMakeDirs(file);
        ok = CL_MapSiteFetchFile(&m, part, err, sizeof(err));
        if (SDL_AtomicGet(&ms.too_big)) ok = (snprintf(err, sizeof(err), "the server sends more than any map (%u MB)", BZ_MAPXFER_MAX_SIZE >> 20), false);
        if (ok && !CL_MapSiteIsMap(part)) ok = (snprintf(err, sizeof(err), "the file is not a Warcraft III map"), false);
        if (ok && !UPD_Sha256File(part, e.sha256, &e.size)) ok = (snprintf(err, sizeof(err), "cannot read %.120s", part), false);
        if (ok && CL_MapSiteFindCopy(e.size, e.sha256, copy)) {
            remove(part);
            snprintf(e.path, sizeof(e.path), "%s", copy);
            fprintf(stderr, "mapsite: %s is already on disk as %s, the download is dropped\n", m.file, copy);
        } else if (ok) {
            /* a different file under the same name keeps its place: this one gets the id in its name */
            if (!stat(file, &st) && (!MS_MapPath(&m, true, path, sizeof(path)) || !CL_MapSiteHomePath(file, path)))
                ok = (snprintf(err, sizeof(err), "the path is too long"), false);
            remove(file); /* rename does not replace a file on Windows; only an older download of this id is here */
            if (ok && rename(part, file)) ok = (snprintf(err, sizeof(err), "cannot rename %.120s", part), false);
            snprintf(e.path, sizeof(e.path), "%s", path);
        }
        if (!ok || strcmp(e.path, path)) remove(part), CL_MapSiteRemoveEmptyDir(file);
    }
    if (ok) CL_MapSiteRecord(&e);
    SDL_LockMutex(ms.lock);
    ms.getting = 0, ms.percent = 0;
    if (ok) ms.stored = id, CL_MapSiteSay(strcmp(e.path, path) ? "Already on disk: %s" : "Stored as %s", e.path);
    else CL_MapSiteSay("The download failed: %s", err);
    SDL_UnlockMutex(ms.lock);
    SDL_AtomicSet(&ms.too_big, 0);
    if (!SDL_AtomicGet(&ms.cancel)) SDL_AtomicSet(&ms.abort_get, 0);
}

/* The worker: a download first, then a search page, then the page of a selection that has rested. */
static int SDLCALL CL_MapSiteThread(void *data) {
    (void)data;
    SDL_LockMutex(ms.lock);
    while (!SDL_AtomicGet(&ms.cancel)) {
        uint32_t const now = SDL_GetTicks(), get = ms.want_get, page = ms.want_page, search = ms.search, id = ms.want_detail;
        uint32_t const asked = page > 1 ? ms.asked : MS_ASK_TYPED;
        mapSiteQuery_t ask[MS_ASK_COUNT];
        mapSiteMap_t m = { .id = id };
        char err[160];
        if (!get && !page && (!id || now - ms.detail_at < MS_DETAIL_WAIT_MS)) {
            SDL_CondWaitTimeout(ms.wake, ms.lock, id ? MS_DETAIL_WAIT_MS : 1000);
            continue;
        }
        if (get) ms.want_get = 0;
        else if (page) ms.want_page = 0, ms.loading = true;
        else ms.want_detail = 0;
        memcpy(ask, ms.ask, sizeof(ask));
        FOR_LOOP(i, ms.count)
            if (ms.rows[i].map.id == id) m = ms.rows[i].map;
        SDL_UnlockMutex(ms.lock);
        if (get) CL_MapSiteRunGet(get);
        else if (page) CL_MapSiteRunSearch(ask, asked, page, search);
        else if (!m.detailed && !CL_MapSiteRunDetail(id, &m, err, sizeof(err))) fprintf(stderr, "mapsite: map %u: %s\n", id, err);
        else CL_MapSiteRunPreview(id, m.image);
        SDL_LockMutex(ms.lock);
        ms.serial++;
    }
    SDL_UnlockMutex(ms.lock);
    SDL_AtomicSet(&ms.running, 0);
    return 0;
}

/* The first command starts the thread: no request is made before the player opens the browser. */
static bool CL_MapSiteStart(void) {
    SDL_Thread *thread;
    if (ms.started) return ms.available;
    ms.started = true;
    ms.available = ms.feed[0] || HTTP_Available();
    if (!ms.available) {
        snprintf(ms.status, sizeof(ms.status), "Online maps need libcurl, which this system lacks");
        return false;
    }
    ms.nroots = FS_GameDirectories(ms.roots, sizeof(ms.roots) / sizeof(*ms.roots));
    CL_MapSiteLoadIndex();
    SDL_AtomicSet(&ms.running, 1);
    if (!(thread = SDL_CreateThread(CL_MapSiteThread, "mapsite", NULL))) {
        fprintf(stderr, "mapsite: cannot start a thread: %s\n", SDL_GetError());
        SDL_AtomicSet(&ms.running, 0);
        return ms.available = false;
    }
    SDL_DetachThread(thread);
    return true;
}

/* mapsite_search [-sort newest|downloads|rating] [-players N] [-near a+b] [-part a+b] [words]: the site's maps in
 * that order, with at least N player slots, whose name has the words; with few of those also the maps that have
 * -near's words, and with none at all -part's. */
static void CL_MapSiteSearch_f(void) {
    static cstring_t const sorts[MS_SORT_COUNT] = { "newest", "downloads", "rating" };
    static cstring_t const others[MS_ASK_COUNT] = { [MS_ASK_NEAR] = "-near", [MS_ASK_PART] = "-part" };
    mapSiteQuery_t q = { 0 }, ask[MS_ASK_COUNT] = { 0 };
    int i = 1;
    if (!CL_MapSiteStart()) {
        MS_SAY("mapsite: %s", ms.status);
        return;
    }
    /* only these four are options: a map name may start with '-' ("-=Hero Siege=-") */
    for (; i + 1 < Cmd_Argc(); i += 2) {
        cstring_t const option = Cmd_Argv(i), value = Cmd_Argv(i + 1);
        uint32_t other = MS_ASK_NEAR;
        while (other < MS_ASK_COUNT && strcmp(option, others[other])) other++;
        if (other < MS_ASK_COUNT) {
            snprintf(ask[other].text, sizeof(ask[other].text), "%s", value);
            for (char *p = ask[other].text; *p; p++)
                if (*p == '+') *p = ' ';
        } else if (!strcmp(option, "-players")) q.players = (uint32_t)MIN(atoi(value) > 0 ? atoi(value) : 0, 24);
        else if (strcmp(option, "-sort")) break;
        else FOR_LOOP(s, MS_SORT_COUNT)
            if (!strcmp(value, sorts[s])) q.sort = (mapSiteSort_t)s;
    }
    snprintf(ask[MS_ASK_TYPED].text, sizeof(ask[MS_ASK_TYPED].text), "%s", i < Cmd_Argc() ? Cmd_ArgsFrom(i) : "");
    FOR_LOOP(n, MS_ASK_COUNT) ask[n].sort = q.sort, ask[n].players = q.players;
    SDL_LockMutex(ms.lock);
    memcpy(ms.ask, ask, sizeof(ms.ask));
    ms.search++, ms.want_page = 1, ms.want_detail = 0, ms.count = ms.page = ms.pages = ms.asked = ms.typed = 0;
    CL_MapSiteSay(ask->text[0] ? "Searching epicwar.com for \"%s\"" : "Loading epicwar.com's maps", ask->text);
    SDL_CondSignal(ms.wake);
    SDL_UnlockMutex(ms.lock);
}

/* mapsite_more: the search's next page, added below the rows. */
static void CL_MapSiteMore_f(void) {
    if (!CL_MapSiteStart()) return;
    SDL_LockMutex(ms.lock);
    if (ms.page && ms.page < ms.pages && ms.count < MS_ROWS_MAX && !ms.want_page && !ms.loading)
        ms.want_page = ms.page + 1, CL_MapSiteSay("Loading page %u of %u", ms.page + 1, ms.pages);
    SDL_CondSignal(ms.wake);
    SDL_UnlockMutex(ms.lock);
}

/* mapsite_select <row>: its page is read once the selection has rested for MS_DETAIL_WAIT_MS. */
static void CL_MapSiteSelect_f(void) {
    uint32_t const row = (uint32_t)atoi(Cmd_Argv(1));
    if (!CL_MapSiteStart()) return;
    SDL_LockMutex(ms.lock);
    if (row < ms.count && (!ms.rows[row].map.detailed || (!ms.rows[row].preview[0] && !ms.rows[row].no_preview)))
        ms.want_detail = ms.rows[row].map.id, ms.detail_at = SDL_GetTicks(), SDL_CondSignal(ms.wake);
    SDL_UnlockMutex(ms.lock);
}

/* mapsite_get <row>: download it, unless this map and version is already on disk. */
static void CL_MapSiteGet_f(void) {
    uint32_t const row = (uint32_t)atoi(Cmd_Argv(1));
    if (!CL_MapSiteStart()) return;
    SDL_LockMutex(ms.lock);
    if (row >= ms.count) MS_SAY("mapsite: no row %u", row);
    else if (ms.getting) CL_MapSiteSay("Wait for the download that is running");
    else if ((ms.rows[row].on_disk = CL_MapSiteOnDisk(ms.rows[row].map.id, ms.rows[row].path)))
        ms.stored = ms.rows[row].map.id, CL_MapSiteSay("Already on disk: %s", ms.rows[row].path);
    else {
        ms.getting = ms.want_get = ms.rows[row].map.id, ms.percent = 0;
        CL_MapSiteSay("Downloading %s", ms.rows[row].map.file[0] ? ms.rows[row].map.file : ms.rows[row].map.name);
        SDL_CondSignal(ms.wake);
    }
    SDL_UnlockMutex(ms.lock);
}

/* mapsite_status: the state and the rows, for scripts and the console. */
static void CL_MapSiteStatus_f(void) {
    SDL_LockMutex(ms.lock);
    MS_SAY("mapsite: \"%s\" sort %u players %u, %u rows, page %u of %u, %s", ms.ask->text, ms.ask->sort, ms.ask->players,
           ms.count, ms.page, ms.pages, ms.status);
    FOR_LOOP(i, ms.count)
        MS_SAY("mapsite: %u. [%u] %s by %s, %u players, %s%s%s", (unsigned)i, ms.rows[i].map.id, ms.rows[i].map.name,
               ms.rows[i].map.author, ms.rows[i].map.players, ms.rows[i].map.size,
               ms.rows[i].on_disk ? ", on disk: " : "", ms.rows[i].on_disk ? ms.rows[i].path : "");
    SDL_UnlockMutex(ms.lock);
}

void CL_MapSiteStatus(menuMapSite_t *out) {
    *out = (menuMapSite_t){ .available = !ms.started || ms.available };
    if (!ms.lock) return;
    SDL_LockMutex(ms.lock);
    *out = (menuMapSite_t){ .serial = ms.serial, .count = ms.count, .page = ms.page, .pages = ms.pages,
                            .available = !ms.started || ms.available, .busy = ms.want_page != 0 || ms.loading,
                            .getting = ms.getting, .percent = ms.percent, .stored = ms.stored };
    snprintf(out->query, sizeof(out->query), "%s", ms.ask[MS_ASK_TYPED].text);
    snprintf(out->status, sizeof(out->status), "%s", ms.status);
    SDL_UnlockMutex(ms.lock);
}

bool CL_MapSiteRow(uint32_t index, menuMapSiteRow_t *out) {
    if (!ms.lock) return false;
    SDL_LockMutex(ms.lock);
    bool const ok = index < ms.count;
    if (ok) {
        mapSiteMap_t const *m = &ms.rows[index].map;
        *out = (menuMapSiteRow_t){ .id = m->id, .players = m->players, .downloads = m->downloads, .width = m->width,
                                   .height = m->height, .tileset = m->tileset, .detailed = m->detailed,
                                   .newer = m->newer, .on_disk = ms.rows[index].on_disk,
                                   .no_preview = ms.rows[index].no_preview,
                                   .too_big = m->bytes > BZ_MAPXFER_MAX_SIZE };
#define MS_COPY(field, from) snprintf(out->field, sizeof(out->field), "%.*s", (int)sizeof(out->field) - 1, from)
        MS_COPY(name, m->name), MS_COPY(author, m->author), MS_COPY(file, m->file), MS_COPY(size, m->size);
        MS_COPY(category, m->category), MS_COPY(date, m->date), MS_COPY(version, m->version);
        MS_COPY(suggested, m->suggested), MS_COPY(desc, m->desc), MS_COPY(path, ms.rows[index].path);
        MS_COPY(preview, ms.rows[index].preview);
#undef MS_COPY
    }
    SDL_UnlockMutex(ms.lock);
    return ok;
}

void CL_MapSiteInit(void) {
    cstring_t feed = getenv("OWW_MAPSITE_FEED");
    ms.lock = SDL_CreateMutex();
    ms.wake = SDL_CreateCond();
    ms.rows = calloc(MS_ROWS_MAX, sizeof(*ms.rows));
    if (feed && *feed) snprintf(ms.feed, sizeof(ms.feed), "%s", feed), fprintf(stderr, "mapsite: reading epicwar.com from %s\n", feed);
    Cmd_AddCommand("mapsite_search", CL_MapSiteSearch_f);
    Cmd_AddCommand("mapsite_more", CL_MapSiteMore_f);
    Cmd_AddCommand("mapsite_select", CL_MapSiteSelect_f);
    Cmd_AddCommand("mapsite_get", CL_MapSiteGet_f);
    Cmd_AddCommand("mapsite_status", CL_MapSiteStatus_f);
}

/* At exit: stop a running request (libcurl checks every second), waiting at most MS_SHUTDOWN_WAIT_MS. Once the thread
 * has ended, everything is freed and CL_MapSiteInit may start the browser afresh (each test does); a thread still in
 * a request keeps its state, which the process's end takes. */
void CL_MapSiteShutdown(void) {
    SDL_AtomicSet(&ms.cancel, 1), SDL_AtomicSet(&ms.abort_get, 1);
    if (ms.lock) SDL_LockMutex(ms.lock), SDL_CondSignal(ms.wake), SDL_UnlockMutex(ms.lock);
    uint32_t const start = SDL_GetTicks();
    while (SDL_AtomicGet(&ms.running) && (uint32_t)(SDL_GetTicks() - start) < MS_SHUTDOWN_WAIT_MS) SDL_Delay(10);
    if (SDL_AtomicGet(&ms.running)) return;
    FOR_LOOP(i, MS_CACHED) free(ms.cache[i].html);
    free(ms.rows), free(ms.index), SDL_DestroyCond(ms.wake), SDL_DestroyMutex(ms.lock);
    memset(&ms, 0, sizeof(ms));
}
