/*
 * cl_update.c — the game's own updates (docs/updates.md).
 *
 * A release build looks once at the start, on a thread, for the newest release's update.json (cached for an hour,
 * silent when offline). The launcher (client/cl_launcher.c) reads CL_UpdateStatus and offers a newer version: Update
 * downloads this platform's file, checks its size and SHA-256 and unpacks it into the install's .oww-update/staged
 * folder; the next start (or Restart) puts it in place before anything is loaded (common/main.c). update.json's news
 * (CL_UpdateNews) is the launcher's What's New. Off in a dedicated server, in scripted runs, and with
 * cl_update_check 0; a dev build looks only at OWW_UPDATE_FEED, for the news.
 *
 * OWW_UPDATE_FEED=<folder> reads update.json and the release file from a local folder instead of GitHub: the
 * end-to-end test in docs/updates.md uses it to play a release through without publishing one.
 */
#include "client.h"
#include "client/cl_http.h"
#include "client/cl_update.h"

#include <SDL2/SDL.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h> /* CreateProcessW; winsock2.h before windows.h, as everywhere in this unity build */
#include <direct.h>
#include <io.h>
#undef DrawText
#undef PlaySound
#define upd_writable(path) (_access(path, 2) == 0)
#else
#include <unistd.h>
#define upd_writable(path) (access(path, W_OK) == 0)
#endif

#define UPD_CHECK_CONNECT_S 5 // seconds to reach GitHub before the start's look gives up
#define UPD_CHECK_TOTAL_S 10 // seconds for the whole update.json request, so an odd network never hangs it
#define UPD_DOWNLOAD_CONNECT_S 10 // seconds to reach GitHub for the release file
#define UPD_DOWNLOAD_STALL_S 30 // seconds without a byte before a download gives up; it has no total limit
#define UPD_CACHE_S 3600 // seconds a fetched update.json answers later starts without asking GitHub again
#define UPD_SHUTDOWN_WAIT_MS 2000 // milliseconds the game waits at exit for the update thread to stop
/* A command's answer, in the console and in the log scripted runs read. */
#define UPD_SAY(...) (CON_printf(__VA_ARGS__), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))

/* The updater's state, shared by the main thread (commands, the launcher) and the one update thread at a time. Set
 * before any thread starts and then read-only: root, feed, why_not, release. The rest is under lock. */
typedef struct {
    SDL_mutex *lock;
    SDL_atomic_t busy, cancel;
    updateState_t state;
    uint32_t percent;
    bool known;                /* manifest holds a newer release */
    bool answered;             /* a look read update.json */
    updManifest_t manifest;
    uint32_t news_id;          /* zero until bundled or fetched notes are published */
    updNews_t news;
    char error[160];
    char skipped[96];          /* why the start's look did not run, until a player's update_check runs */
    PATHSTR root;              /* the install's root folder */
    char why_not[96];          /* why this copy cannot update itself; empty when it can */
    char feed[MAX_PATHLEN];    /* OWW_UPDATE_FEED */
    bool release;              /* BZ_VERSION is a release's X.Y.Z */
    bool auto_pending;         /* launcher deferred the start-up check until after frame 1 and post-init */
    bool install_checked;      /* CL_UpdateCheckInstall ran (on the worker thread, off the main thread) */
} clUpdate_t;

/* The command line and the install's root, kept for a start again, and whether the player asked for one. The root
 * is found once at the start: once an update has moved the running executable aside, the system names that moved
 * file as the running one. appimage is the AppImage file this copy runs from, else empty: such a copy replaces that
 * one file instead of its read-only root, and starts it again. */
typedef struct {
    string_t *argv;
    PATHSTR root;
    PATHSTR appimage;
    bool restart;
    bool launcher; /* that start shows the launcher, whatever cl_launcher says */
} clUpdateLaunch_t;

static clUpdate_t upd = { .why_not = "the updater has not started" };
static clUpdateLaunch_t upd_launch;
static char upd_startup_error[160]; /* this start's failed install (CL_UpdateStartup), shown in the launcher */

/* Under lock: a new state. */
static void CL_UpdateSet(updateState_t state, cstring_t error) {
    upd.state = state;
    strlcpy(upd.error, error ? error : "", sizeof(upd.error));
}

/* The install's root: the folder holding UPD_EXE_REL, found from the running executable. */
static bool CL_UpdateRoot(string_t out, size_t size) {
#ifdef UPD_EXE_REL
    string_t base = SDL_GetBasePath(); /* ends with a separator */
    PATHSTR exe;
    struct stat st;
    bool ok = false;
    if (!base) return false;
    size_t const n = strlen(base), dirs = strchr(UPD_EXE_REL, '/') ? 4 : 0; /* "bin/" above the Linux executable */
    if (n > dirs && (!dirs || !strncmp(base + n - dirs, "bin", 3))) {
        snprintf(out, size, "%.*s", (int)(n - dirs - 1), base);
        ok = snprintf(exe, sizeof(exe), "%s/%s", out, UPD_EXE_REL) < (int)sizeof(exe) && !stat(exe, &st);
    }
    SDL_free(base);
    return ok;
#else
    (void)out, (void)size;
    return false;
#endif
}

/* The AppImage this copy runs from, or "": the AppImage runtime names its file in APPIMAGE and its mount in APPDIR.
 * Only when this executable lies in that mount, so a game started from another AppImage's shell is not taken for
 * one. */
static void CL_UpdateAppImage(string_t out, size_t size) {
    cstring_t file = getenv("APPIMAGE"), mount = getenv("APPDIR");
    string_t base = SDL_GetBasePath();
    out[0] = '\0';
    if (file && *file && mount && *mount && base && !strncmp(base, mount, strlen(mount))) strlcpy(out, file, size);
    SDL_free(base);
}

/* Whether this copy may replace its own files; why_not says why not. Runs on the worker thread so directory
 * creation and writability probes never stall the launcher's main thread on Windows AV/disk hooks. */
static void CL_UpdateCheckInstall(void) {
    PATHSTR dir, root = "";
    char why[sizeof(upd.why_not)] = "";
    string_t slash;
    if (UPD_LauncherManaged()) strlcpy(why, "RecompLauncher updates it", sizeof(why));
#ifndef _WIN32
    else if (!stat("/.flatpak-info", &(struct stat){ 0 }) || getenv("FLATPAK_ID")) strlcpy(why, "Flatpak updates it", sizeof(why));
#endif
    else if (!FS_HomePath()[0]) strlcpy(why, "it keeps its settings beside the game", sizeof(why));
    else if (upd_launch.appimage[0]) {
        /* the new AppImage is downloaded beside the old one, to take its place with one rename */
        strlcpy(dir, upd_launch.appimage, sizeof(dir));
        if ((slash = strrchr(dir, '/'))) slash[slash == dir] = '\0'; /* its folder; "/" keeps its slash */
        if (!upd_writable(slash ? dir : ".")) strlcpy(why, "its AppImage's folder is read-only", sizeof(why));
    }
    else if (upd_launch.root[0] ? (strlcpy(root, upd_launch.root, sizeof(root)), false) : !CL_UpdateRoot(root, sizeof(root)))
        strlcpy(why, "its folders are not a release's", sizeof(why));
    else if (snprintf(dir, sizeof(dir), "%s/" UPD_DIR, root) >= (int)sizeof(dir))
        strlcpy(why, "its folder's path is too long", sizeof(why));
    else {
#ifdef _WIN32
        _mkdir(dir);
#else
        mkdir(dir, 0755);
#endif
        if (!upd_writable(dir)) strlcpy(why, "its folder is read-only", sizeof(why));
    }
    SDL_LockMutex(upd.lock);
    strlcpy(upd.root, root, sizeof(upd.root));
    strlcpy(upd.why_not, why, sizeof(upd.why_not));
    upd.install_checked = true;
    SDL_UnlockMutex(upd.lock);
    if (why[0] && upd.release) fprintf(stderr, "update: this copy cannot update itself: %s\n", why);
}

/* Probe install writability once before touching the cache or installing (no-op for dev builds). */
static void CL_UpdateEnsureInstallChecked(void) {
    bool checked;
    SDL_LockMutex(upd.lock);
    checked = upd.install_checked;
    SDL_UnlockMutex(upd.lock);
    if (!checked && upd.release) CL_UpdateCheckInstall();
}

/* dir/name into a path; false when it does not fit. */
static bool CL_UpdatePath(string_t out, cstring_t dir, cstring_t name) {
    return snprintf(out, MAX_PATHLEN, "%s/%s", dir, name) < MAX_PATHLEN;
}

static bool CL_UpdateReadFile(cstring_t path, char *buf, size_t cap, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    *len = fread(buf, 1, cap - 1, f);
    bool const ok = !ferror(f) && feof(f);
    fclose(f);
    buf[*len] = '\0';
    return ok;
}

/* update.json from the feed folder, a cache younger than UPD_CACHE_S, or GitHub (then cached). */
static bool CL_UpdateFetchManifest(char *buf, size_t cap, size_t *len, bool fresh, string_t err, size_t errsz) {
    PATHSTR cache;
    struct stat st;
    httpRequest_t req = { .buf = buf, .cap = cap, .connect_s = UPD_CHECK_CONNECT_S, .total_s = UPD_CHECK_TOTAL_S,
                          .stall_s = UPD_CHECK_TOTAL_S, .cancel = &upd.cancel };
    FILE *f;
    if (upd.feed[0]) {
        bool const ok = CL_UpdatePath(cache, upd.feed, "update.json") && CL_UpdateReadFile(cache, buf, cap, len);
        return ok || (snprintf(err, errsz, "no update.json in %.100s", upd.feed), false);
    }
    /* no cache for an AppImage: its root is a read-only mount, and its folder is the player's, not ours */
    bool const cached = !upd.why_not[0] && upd.root[0] && CL_UpdatePath(cache, upd.root, UPD_DIR "/update.json");
    if (cached && !fresh && !stat(cache, &st) && time(NULL) - st.st_mtime < UPD_CACHE_S &&
        CL_UpdateReadFile(cache, buf, cap, len))
        return true;
    if (!HTTP_Get(UPD_MANIFEST_URL, &req, err, errsz)) return false;
    *len = req.len;
    if (cached && (f = fopen(cache, "wb"))) fwrite(buf, 1, req.len, f), fclose(f);
    return true;
}

/* The update thread's look: newer than this build means AVAILABLE. The release's news is read whether or not it is
 * newer, and whether or not it has a file for this platform. */
static int SDLCALL CL_UpdateCheckThread(void *data) {
    static char json[UPD_MANIFEST_MAX];
    static updNews_t news;
    char err[160] = "";
    size_t len = 0;
    updManifest_t m;
    updVersion_t have;
    bool const asked = data != NULL;
    CL_UpdateEnsureInstallChecked();
    bool const fetched = CL_UpdateFetchManifest(json, sizeof(json), &len, asked, err, sizeof(err));
    bool const ok = fetched && UPD_ParseManifest(json, len, UPD_PlatformKey(upd_launch.appimage), &m, err, sizeof(err));
    bool const has_news = fetched && UPD_ParseNews(json, len, &news);
    bool const release = UPD_ParseVersion(BZ_VERSION, &have);
    bool const newer = ok && release && UPD_CompareVersions(m.version, have) > 0;
    if (!ok) fprintf(stderr, "update: no answer from the release (%s)\n", err);
    else if (newer) fprintf(stderr, "update: %s is out, this is %s\n", m.tag, BZ_VERSION);
    else if (!release) fprintf(stderr, "update: %s is the newest release, this is a dev build\n", m.tag);
    else fprintf(stderr, "update: %s is the newest release\n", BZ_VERSION);
    if (fetched && !has_news) fprintf(stderr, "update: update.json's news cannot be read\n");
    SDL_LockMutex(upd.lock);
    /* A check for this same tag used to overwrite the installed notes with the headings-only feed.
     * Only the installed bundle owns picture slots, never an update.json for another release. */
    if (has_news && (!upd.news_id || strcmp(upd.news.tag, news.tag) || !upd.news.pictures)) {
        news.pictures = 0;
        if (!upd.news_id || memcmp(&upd.news, &news, sizeof(news))) upd.news = news, upd.news_id++;
    }
    upd.answered |= ok;
    if (newer) {
        upd.manifest = m, upd.known = true;
        /* a failed install from the start stays on screen, now with Try again; a staged one stays ready */
        if (upd.state == UPDATE_FAILED) CL_UpdateSet(UPDATE_FAILED, upd.error);
        else if (upd.state != UPDATE_READY) CL_UpdateSet(UPDATE_AVAILABLE, NULL);
    } else if (asked && upd.state != UPDATE_FAILED) {
        CL_UpdateSet(UPDATE_NONE, NULL);
    }
    /* Clear busy under upd.lock alongside the published result so callers cannot observe updated news/state
     * while st.looking is still true and drop an immediate F5 or Try Again request. */
    SDL_AtomicSet(&upd.busy, 0);
    SDL_UnlockMutex(upd.lock);
    return 0;
}

static void CL_UpdateProgress(uint64_t got, uint64_t total, void *user) {
    (void)total, (void)user; /* the release's own size: a server's length is not trusted */
    SDL_LockMutex(upd.lock);
    upd.percent = upd.manifest.size ? (uint32_t)(got * 100 / upd.manifest.size) : 0;
    if (upd.percent > 100) upd.percent = 100;
    SDL_UnlockMutex(upd.lock);
}

/* The release file into part: from the feed folder by copying, else from GitHub. */
static bool CL_UpdateDownload(updManifest_t const *m, FILE *part, string_t err, size_t errsz) {
    char url[UPD_URL_MAX];
    httpRequest_t req = { .file = part, .connect_s = UPD_DOWNLOAD_CONNECT_S, .stall_s = UPD_DOWNLOAD_STALL_S,
                          .cancel = &upd.cancel, .progress = CL_UpdateProgress };
    if (upd.feed[0]) {
        static uint8_t buf[65536];
        uint64_t got = 0;
        size_t n;
        snprintf(url, sizeof(url), "%s/%s", upd.feed, m->name);
        FILE *in = fopen(url, "rb");
        if (!in) return snprintf(err, errsz, "no %.100s", url), false;
        while ((n = fread(buf, 1, sizeof(buf), in)) > 0 && fwrite(buf, 1, n, part) == n) CL_UpdateProgress(got += n, 0, NULL);
        bool const ok = !ferror(in) && !ferror(part);
        fclose(in);
        return ok || (snprintf(err, errsz, "cannot copy %.100s", url), false);
    }
    UPD_AssetUrl(m, url, sizeof(url));
    return HTTP_Get(url, &req, err, errsz);
}

/* The update thread's install: download, check against update.json, unpack into staged/ for the next start. An
 * AppImage's download is the next AppImage: it goes beside the old one and takes its place at once. */
static int SDLCALL CL_UpdateInstallThread(void *data) {
    updManifest_t m;
    PATHSTR dir, part, file;
    char err[160] = "", name[sizeof(m.name) + 8];
    cstring_t const appimage = upd_launch.appimage;
    FILE *f = NULL;
    bool ok;
    (void)data;
    SDL_LockMutex(upd.lock);
    m = upd.manifest;
    SDL_UnlockMutex(upd.lock);
    snprintf(name, sizeof(name), "%.*s.part", (int)sizeof(m.name) - 1, m.name);
    fprintf(stderr, "update: downloading %s\n", m.name);
    ok = CL_UpdatePath(dir, upd.root, UPD_DIR) && CL_UpdatePath(part, dir, name) && CL_UpdatePath(file, dir, m.name);
    if (appimage[0]) ok = snprintf(part, sizeof(part), "%s.part", appimage) < (int)sizeof(part); /* beside it */
    if (!ok || !(f = fopen(part, "wb"))) ok = (snprintf(err, sizeof(err), "cannot write %.100s", ok ? part : m.name), false);
    else {
        ok = CL_UpdateDownload(&m, f, err, sizeof(err));
        ok = !fclose(f) && ok;
    }
    ok = ok && UPD_VerifyFile(part, &m, err, sizeof(err));
    if (appimage[0]) ok = ok && UPD_ReplaceFile(part, appimage, err, sizeof(err));
    else {
        remove(file);
        if (ok && rename(part, file)) ok = (snprintf(err, sizeof(err), "cannot rename %.100s", part), false);
        ok = ok && UPD_Stage(upd.root, file, m.tag + 1, err, sizeof(err));
        remove(file);
    }
    remove(part);
    fprintf(stderr, ok ? "update: %s is ready, it starts with the next start\n" : "update: %s failed: %s\n", m.tag, err);
    SDL_LockMutex(upd.lock);
    CL_UpdateSet(ok ? UPDATE_READY : UPDATE_FAILED, ok ? NULL : err);
    SDL_AtomicSet(&upd.busy, 0);
    SDL_UnlockMutex(upd.lock);
    return 0;
}

/* The update thread; false while one runs. Fix (#3284): an install said it was downloading only after its thread had
 * started. A thread that failed before that had its answer overwritten: the launcher showed a download that never ended,
 * without Try Again. It says so first now, and the thread has the last word. */
static bool CL_UpdateStart(SDL_ThreadFunction fn, cstring_t name, void *data) {
    SDL_Thread *thread;
    if (!SDL_AtomicCAS(&upd.busy, 0, 1)) return false;
    SDL_AtomicSet(&upd.cancel, 0);
    SDL_LockMutex(upd.lock);
    upd.auto_pending = false;
    if (fn == CL_UpdateInstallThread) upd.percent = 0, CL_UpdateSet(UPDATE_DOWNLOADING, NULL);
    SDL_UnlockMutex(upd.lock);
    if (!(thread = SDL_CreateThread(fn, name, data))) {
        fprintf(stderr, "update: cannot start a thread: %s\n", SDL_GetError());
        SDL_LockMutex(upd.lock);
        if (fn == CL_UpdateInstallThread) CL_UpdateSet(UPDATE_FAILED, "cannot start a thread");
        SDL_AtomicSet(&upd.busy, 0);
        SDL_UnlockMutex(upd.lock);
        return false;
    }
    SDL_DetachThread(thread);
    return true;
}

/* Why the start-up look is skipped, or NULL to look. A player's update_check skips only the hard limits. A dev build
 * looks only at a local feed: it has no version to compare, but the launcher shows the feed's news. */
static cstring_t CL_UpdateSkipReason(bool asked) {
    if (UPD_LauncherManaged()) return "a copy RecompLauncher keeps up to date"; /* not even a player's update_check */
    if (!upd.release && !upd.feed[0]) return "a dev build";
#ifndef UPD_PLATFORM
    if (!upd.feed[0]) return "no release file for this platform";
#endif
    if (Cvar_Integer("dedicated", 0)) return "a dedicated server";
    if (!upd.feed[0] && !HTTP_Available()) return "no libcurl on this system";
    if (asked) return NULL;
    if (!Cvar_Integer("cl_update_check", 1)) return "cl_update_check is 0";
    if (!upd.feed[0] && Cvar_Integer("com_frame_limit", 0) > 0) return "a scripted run";
    return NULL;
}

static void CL_UpdateCheck_f(void) {
    cstring_t why = CL_UpdateSkipReason(true);
    if (why) UPD_SAY("update: no update check in %s", why);
    else if (!CL_UpdateStart(CL_UpdateCheckThread, "update-check", (void *)1)) UPD_SAY("update: busy");
    else SDL_LockMutex(upd.lock), upd.skipped[0] = '\0', SDL_UnlockMutex(upd.lock); /* the player's look runs */
}

static void CL_UpdateInstall_f(void) {
    bool known, checked;
    char why[sizeof(upd.why_not)];
    SDL_LockMutex(upd.lock);
    known = upd.known, checked = upd.install_checked;
    strlcpy(why, upd.why_not, sizeof(why));
    SDL_UnlockMutex(upd.lock);
    if (!known) { UPD_SAY("update: no newer release known (update_check looks)"); return; }
    if (!checked) {
        CL_UpdateEnsureInstallChecked();
        SDL_LockMutex(upd.lock);
        strlcpy(why, upd.why_not, sizeof(why));
        SDL_UnlockMutex(upd.lock);
    }
    if (why[0]) UPD_SAY("update: this copy cannot update itself: %s", why);
    else if (!CL_UpdateStart(CL_UpdateInstallThread, "update-install", NULL)) UPD_SAY("update: busy");
}

/* Start again at the next quit (Sys_Quit calls CL_UpdateRelaunchIfAsked): the new process puts the staged release in
 * place first. The launcher's Restart asks for it and quits by itself; with "Start the game directly" on it asks for
 * the launcher again, since a second game beside one still running is not what Restart says. */
void CL_UpdateRestart(bool launcher) { upd_launch.restart = true, upd_launch.launcher = launcher; }

static void CL_UpdateRestart_f(void) {
    CL_UpdateRestart(false);
    Cbuf_AddText("quit\n");
}

static void CL_UpdateStatus_f(void) {
    updateStatus_t s;
    static cstring_t const names[] = { "none", "available", "downloading", "ready", "failed" };
    CL_UpdateStatus(&s);
    UPD_SAY("update: %s, this %s, release %s, %u%%%s%s%s%s", names[s.state], s.current, s.version[0] ? s.version : "-",
               s.percent, s.error[0] ? ", " : "", s.error, s.can_install ? "" : ", cannot install: ", s.why_not);
}

/* The launcher's view (client/cl_launcher.c). */
void CL_UpdateStatus(updateStatus_t *out) {
    *out = (updateStatus_t){ 0 };
    strlcpy(out->current, BZ_VERSION, sizeof(out->current));
    if (!upd.lock) return;
    out->can_look = !CL_UpdateSkipReason(true);
    SDL_LockMutex(upd.lock);
    out->state = upd.state;
    out->percent = upd.percent;
    out->can_install = !upd.why_not[0];
    out->can_retry = upd.known && !upd.why_not[0];
    out->looking = (SDL_AtomicGet(&upd.busy) || upd.auto_pending) && upd.state != UPDATE_DOWNLOADING;
    out->answered = upd.answered;
    out->lan_differs = upd.known && upd.manifest.protocol != BZ_PROTOCOL_VERSION;
    if (upd.known) strlcpy(out->version, upd.manifest.tag + 1, sizeof(out->version));
    strlcpy(out->error, upd.error, sizeof(out->error));
    strlcpy(out->skipped, upd.skipped, sizeof(out->skipped));
    strlcpy(out->why_not, upd.why_not, sizeof(out->why_not));
    SDL_UnlockMutex(upd.lock);
}

#ifdef BZ_TESTS
/* A release found (newer than this build, same protocol), its file to go into root, in state; UPDATE_NONE puts back
 * what CL_UpdateInitInternal leaves a dev build: nothing known, "a dev build" as why it cannot install, no Restart.
 * The manifest names no file, so an Update fails at once without writing when root has no .oww-update folder. */
void CL_UpdateTestState(updateState_t state, cstring_t version, cstring_t root) {
    bool const found = state != UPDATE_NONE;
    SDL_LockMutex(upd.lock);
    upd.known = found, upd.manifest = (updManifest_t){ .protocol = BZ_PROTOCOL_VERSION };
    snprintf(upd.manifest.tag, sizeof(upd.manifest.tag), "v%s", version);
    strlcpy(upd.root, found ? root : "", sizeof(upd.root));
    strlcpy(upd.why_not, found || upd.release ? "" : "a dev build", sizeof(upd.why_not));
    CL_UpdateSet(state, NULL);
    SDL_UnlockMutex(upd.lock);
    if (!found) upd_launch.restart = upd_launch.launcher = false;
}

bool CL_UpdateTestRestart(void) { return upd_launch.restart; }
#endif

/* Shipped notes for the installed build (<base>/<game>/release-notes.json): What's New shows them immediately,
 * even offline or with cl_update_check 0, until a fetched update.json replaces them. */
bool CL_UpdateReadBundledNews(cstring_t base, updNews_t *out) {
    char *json;
    PATHSTR path;
    size_t len = 0;
    if (!base || !*base || snprintf(path, sizeof(path), "%s/%s/release-notes.json", base, BZ_GAME) >= (int)sizeof(path))
        return false;
    if (!(json = malloc(UPD_MANIFEST_MAX))) return false;
    bool const read = CL_UpdateReadFile(path, json, UPD_MANIFEST_MAX, &len);
    bool const ok = read && UPD_ParseNews(json, len, out);
    free(json);
    if (read && !ok) fprintf(stderr, "update: bundled %s cannot be read\n", path);
    return ok;
}

/* Copy the complete reader snapshot under the lock only when it changed, not on every frame. */
bool CL_UpdateNews(updNews_t *out, uint32_t *id) {
    if (!upd.lock) return false;
    SDL_LockMutex(upd.lock);
    bool const changed = *id != upd.news_id;
    if (changed) *out = upd.news, *id = upd.news_id;
    SDL_UnlockMutex(upd.lock);
    return changed;
}

/* Once per process: the launcher registers cvars/commands and reads bundled notes immediately (defer=true), then
 * starts the check thread after frame 1 and post-init so WinHTTP/TLS DLL loads never contend with startup on the
 * Windows loader lock. CL_Init calls CL_UpdateInit (defer=false) when the launcher was skipped. */
static void CL_UpdateInitInternal(bool defer) {
    updVersion_t v;
    cstring_t feed = getenv("OWW_UPDATE_FEED"), why;
    if (upd.lock) return;
    upd.release = UPD_ParseVersion(BZ_VERSION, &v);
    /* on by default; a dev build without OWW_UPDATE_FEED never looks whatever it says (CL_UpdateSkipReason) */
    Cvar_GetD("cl_update_check", "1", CVAR_ARCHIVE, "look for a newer release at the start (docs/updates.md): 0=off, 1=on");
    Cmd_AddCommand("update_check", CL_UpdateCheck_f);
    Cmd_AddCommand("update_install", CL_UpdateInstall_f);
    Cmd_AddCommand("update_restart", CL_UpdateRestart_f);
    Cmd_AddCommand("update_status", CL_UpdateStatus_f);
    upd.lock = SDL_CreateMutex();
    if (CL_UpdateReadBundledNews(FS_BasePath(), &upd.news)) upd.news_id++;
    if (feed && *feed) strlcpy(upd.feed, feed, sizeof(upd.feed)), fprintf(stderr, "update: reading releases from %s\n", feed);
    if (upd.release) upd.why_not[0] = '\0'; /* install writability is probed on the worker thread */
    else strlcpy(upd.why_not, "a dev build", sizeof(upd.why_not)), upd.install_checked = true;
    if (upd_startup_error[0]) CL_UpdateSet(UPDATE_FAILED, upd_startup_error);
    if ((why = CL_UpdateSkipReason(false))) {
        strlcpy(upd.skipped, why, sizeof(upd.skipped));
        fprintf(stderr, "update: no update check in %s\n", why);
    } else if (defer) {
        upd.auto_pending = true;
    } else {
        CL_UpdateStart(CL_UpdateCheckThread, "update-check", NULL);
    }
}

void CL_UpdateInit(void) { CL_UpdateInitInternal(false); }
void CL_UpdateInitDeferred(void) { CL_UpdateInitInternal(true); }

/* Launch the deferred startup check once the launcher has finished its post-init (controllers and audio). */
void CL_UpdateStartPending(void) {
    bool start = false;
    if (!upd.lock) return;
    SDL_LockMutex(upd.lock);
    if (upd.auto_pending) upd.auto_pending = false, start = true;
    SDL_UnlockMutex(upd.lock);
    if (start) CL_UpdateStart(CL_UpdateCheckThread, "update-check", NULL);
}

/* Signal any pending or running update request to stop immediately without waiting (CL_LauncherEnd, CL_Shutdown). */
void CL_UpdateCancel(void) {
    if (upd.lock) SDL_LockMutex(upd.lock), upd.auto_pending = false, SDL_UnlockMutex(upd.lock);
    SDL_AtomicSet(&upd.cancel, 1);
}

/* At exit: stop a running request (async WinHTTP checks every 25 ms, libcurl every second), waiting at most
 * UPD_SHUTDOWN_WAIT_MS. */
void CL_UpdateShutdown(void) {
    CL_UpdateCancel();
    uint32_t const start = SDL_GetTicks();
    while (SDL_AtomicGet(&upd.busy) && (uint32_t)(SDL_GetTicks() - start) < UPD_SHUTDOWN_WAIT_MS) SDL_Delay(10);
}

/* Start the install's executable again with the same arguments, replacing this process where the system can (on
 * Linux the process stays, so Steam's Game Mode keeps the game). Returns only when it could not. */
static void CL_UpdateRelaunch(void) {
#ifdef UPD_EXE_REL
    PATHSTR exe;
    /* an AppImage starts its file again, which now holds the new release */
    bool const found = upd_launch.appimage[0] ? strlcpy(exe, upd_launch.appimage, sizeof(exe)) < sizeof(exe) :
        upd_launch.root[0] && snprintf(exe, sizeof(exe), "%s/%s", upd_launch.root, UPD_EXE_REL) < (int)sizeof(exe);
    if (!found) {
        fprintf(stderr, "update: the game's own executable was not found\n");
        return;
    }
    fprintf(stderr, "update: starting %s\n", exe);
    fflush(NULL);
#ifdef _WIN32
    static wchar_t wide[MAX_PATHLEN], line[32768]; /* CreateProcessW's longest command line */
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi;
    if (MultiByteToWideChar(CP_UTF8, 0, exe, -1, wide, MAX_PATHLEN) &&
        _snwprintf(line, sizeof(line) / sizeof(*line) - 1, L"%ls%ls", GetCommandLineW(),
                   upd_launch.launcher ? L" -launcher" : L"") >= 0 &&
        CreateProcessW(wide, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
        Sys_Exit(0);
    }
    fprintf(stderr, "update: cannot start %s (error %lu)\n", exe, GetLastError());
#else
    static string_t argv[MAX_NUM_ARGVS + 2];
    int argc = 0;
    while (upd_launch.argv[argc] && argc < MAX_NUM_ARGVS) argv[argc] = upd_launch.argv[argc], argc++;
    if (upd_launch.launcher) argv[argc++] = "-launcher";
    SDL_Quit();
    execv(exe, argv);
    fprintf(stderr, "update: cannot start %s: %s\n", exe, strerror(errno));
#endif
#endif
}

void CL_UpdateRelaunchIfAsked(void) {
    if (upd_launch.restart) CL_UpdateRelaunch();
}

/* common/main.c, before anything is loaded: put a release the updater staged last time in place and start it. A
 * failure leaves this version running and is shown in the launcher. */
void CL_UpdateStartup(string_t *argv) {
    PATHSTR old;
    char err[160] = "";
    updVersion_t v;
    upd_launch.argv = argv;
    CL_UpdateAppImage(upd_launch.appimage, sizeof(upd_launch.appimage));
    if (!CL_UpdateRoot(upd_launch.root, sizeof(upd_launch.root))) upd_launch.root[0] = '\0';
    /* an AppImage stages nothing: its update already replaced the file this start runs from. Under RecompLauncher a
     * release staged before is left alone: the launcher owns the install's files. */
    if (!UPD_ParseVersion(BZ_VERSION, &v) || !upd_launch.root[0] || upd_launch.appimage[0] || UPD_LauncherManaged()) return;
    if (CL_UpdatePath(old, upd_launch.root, UPD_DIR "/old")) UPD_RemoveTree(old); /* the last update's replaced files */
    switch (UPD_ApplyStaged(upd_launch.root, BZ_VERSION, err, sizeof(err))) {
    case UPD_APPLY_DONE:
        fprintf(stderr, "update: installed the downloaded release, starting it\n");
        CL_UpdateRelaunch();
        fprintf(stderr, "update: start the game again to run the new version\n");
        Sys_Exit(1);
        break;
    case UPD_APPLY_FAILED:
        fprintf(stderr, "update: the downloaded release could not be installed: %s\n", err);
        strlcpy(upd_startup_error, err, sizeof(upd_startup_error));
        break;
    case UPD_APPLY_DISCARDED:
        fprintf(stderr, "update: removed a downloaded release no newer than %s\n", BZ_VERSION);
        break;
    case UPD_APPLY_NONE:
        break;
    }
}
