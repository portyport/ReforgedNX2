#include "languages.h"
#include "common.h"
#include "online.h"

#include "mpq.h"
#include "replay.h"
#include "sys_lock.h"
#include "test.h"
#include <SDL2/SDL_timer.h>
#include <errno.h>
#include <stdlib.h>
#include <fcntl.h>
#include <zlib.h>
#ifndef _WIN32
#include <sys/file.h>
#endif
#if defined(__linux__)
#include <sys/ioctl.h>
#include <linux/fs.h>
#endif
#include <time.h>
#include <ctype.h>
#ifdef _WIN32
#include <winsock2.h> /* winsock2.h before windows.h, as everywhere in this unity build */
#include <windows.h>
#endif

/* Share one monotonic clock across engine and game diagnostics without wall-clock jumps. */
double Com_MonotonicMilliseconds(void) {
#ifdef _WIN32
    LARGE_INTEGER counter, frequency;
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&counter) || !frequency.QuadPart)
        return 0.0;
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0.0;
    return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1000000.0;
#endif
}

#ifdef _WIN32
#include <io.h>
#include <direct.h>
#else
#include <dirent.h>
#include <strings.h>
#endif

#include <sys/stat.h>
#if !defined(_WIN32) && !defined(__SWITCH__) /* Horizon maps no files */
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

extern void Key_Init(void);
extern void Key_BeginConfigs(void);
extern void Key_KeepDefaults(void);
extern void Key_DropRetired(void);

#define MAX_FS_MAPS 4096
#define MAX_ARG_CHARS 1024

static int com_argc;
static cstring_t com_argv[MAX_NUM_ARGVS + 1];

const cstring_t WarcraftSheets[] = {
    "Units\\unitUI.slk",
    "Units\\AbilityData.slk",
    "Units\\UnitWeapons.slk",
    "Units\\ItemData.slk",
    "Units\\UnitMetaData.slk",
    "Units\\UnitData.slk",
    "Units\\UnitBalance.slk",
    "Units\\UnitAbilities.slk",
    "Units\\UpgradeData.slk",
    "Units\\DestructableData.slk",

    "Doodads\\Doodads.slk",

    "TerrainArt\\Weather.slk",
    "TerrainArt\\CliffTypes.slk",
    "TerrainArt\\Water.slk",
    "TerrainArt\\Terrain.slk",

    "Splats\\UberSplatData.slk",
    "Splats\\LightningData.slk",
    "Splats\\T_SpawnData.slk",
    "Splats\\SplatData.slk",
    "Splats\\T_SplatData.slk",
    "Splats\\SpawnData.slk",

    "UI\\SoundInfo\\MIDISounds.slk",
    "UI\\SoundInfo\\AnimLookups.slk",
    "UI\\SoundInfo\\EnvironmentSounds.slk",
    "UI\\SoundInfo\\PortraitAnims.slk",
    "UI\\SoundInfo\\AbilitySounds.slk",
    "UI\\SoundInfo\\UnitCombatSounds.slk",
    "UI\\SoundInfo\\EAXDefs.slk",
    "UI\\SoundInfo\\DialogSounds.slk",
    "UI\\SoundInfo\\AnimSounds.slk",
    "UI\\SoundInfo\\AmbienceSounds.slk",
    "UI\\SoundInfo\\UISounds.slk",
    "UI\\SoundInfo\\UnitAckSounds.slk",
    /* Music.slk is intentionally absent: retail never shipped it in either MPQ (Warsmash loads it optionally). */

    NULL
};

#define MAX_ARCHIVES 64
#define MAX_GAME_DIRS 16
#define MAX_MAP_ARCHIVE_SOURCES 32

static handle_t archives[MAX_ARCHIVES] = { 0 };
static PATHSTR archiveNames[MAX_ARCHIVES];
static PATHSTR gameDirs[MAX_GAME_DIRS]; /* set at start-up and by the setup screen, before any server thread runs */
static handle_t priority_archive; /* optional session overlay; searched before archives[] */
/* FS_SetOverlay's: files a program holds in memory, read before everything mounted (the map editor's open map) */
static struct {
    fsOverlay_t read;
    void *user;
} fs_overlay;
/* The archive file the current map is stored in (Campaigns\\X.w3n\\Map.w3x): searched after the map and before
 * archives[], so the map sees what the file shares with its other maps (FS_SetMapContainer). */
static handle_t container_archive;
static char container_name[MAX_PATHLEN * 2]; /* as long as FS_SplitNestedArchivePath's outer path */

#define MAX_NESTED_OUTERS 4 // archives; a game reads one map's own file, room for a map change and a remote session's
/* A loose archive file FS_OpenNestedLooseFile opened for nested paths such as Maps\\X.w3x\\<member>, which is how the
 * renderer's map-asset scope (R_AssetCandidates) asks the map for every model and texture first. Each lookup read the
 * whole outer file before: 7 MB for every model DotA 6.83c's creeps drew first, 0.46 s of CPU in one frame (#1268).
 * The bytes are held in memory, so no file stays open; time and size key the entry, so a rewritten file (a new
 * download) opens anew. FS_SetMapContainer frees them, when no other thread holds a file of them. */
typedef struct {
    char name[MAX_PATHLEN * 2]; /* the outer path as asked, FS_SplitNestedArchivePath's `outer` */
    time_t mtime;
    int64_t size;
    uint8_t *data; /* the file's bytes, which `archive` reads from */
    handle_t archive;
} fsNestedOuter_t;
static fsNestedOuter_t nested_outers[MAX_NESTED_OUTERS];
/* Map archives that the mounted archives hold, and tilesets (A.mpq), which no game folder has. The renderer asks the map
 * and its tileset for every texture and model first, and each time all folders were searched again for both: 87,000
 * looks at the disk as one mission loads. Only names that no download can bring; forgotten when a map starts. */
static char outers_nowhere[MAX_NESTED_OUTERS][MAX_PATHLEN * 2];
static uint32_t num_outers_nowhere; /* counts on; the oldest gives way */

typedef struct {
    PATHSTR archive;
    PATHSTR manifest;
    PATHSTR virtual_prefix;
    PATHSTR archive_prefix;
} fsMapArchiveSource_t;

static fsMapArchiveSource_t map_archive_sources[MAX_MAP_ARCHIVE_SOURCES];
static uint32_t num_map_archive_sources;

/* Guards the search path above (archives[], priority_archive, the map sources) for the local server thread and the
 * client thread. Lookups hold it; reading an opened file only takes that archive's own lock (common/mpq.c). Lock
 * order is fs_lock, then an archive lock. */
static sysMutex_t fs_lock = SYS_MUTEX_INIT;

/* Caller holds fs_lock. */
static void FS_ForgetOutersNowhere(void) { memset(outers_nowhere, 0, sizeof(outers_nowhere)), num_outers_nowhere = 0; }

/* Whether `outer` is known to be on no disk. Caller holds fs_lock. */
static bool FS_OuterNowhere(cstring_t outer) {
    FOR_LOOP(i, MAX_NESTED_OUTERS) if (outers_nowhere[i][0] && !strcmp(outers_nowhere[i], outer)) return true;
    return false;
}

static cstring_t FS_BaseName(cstring_t path);
static void FS_NormalizePath(cstring_t in, string_t out, uint32_t out_size);
static bool FS_PathHasExtension(cstring_t filename, cstring_t extension);
static bool FS_IsMapPath(cstring_t filename);
static bool FS_MapListHas(PATHSTR *maps, uint32_t count, cstring_t path);


static void FS_NormalizePath(cstring_t in, string_t out, uint32_t out_size) {
    uint32_t i;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!in) {
        return;
    }
    if (snprintf(out, out_size, "%s", in) >= (int)out_size)
        fprintf(stderr, "FS_NormalizePath: path truncated to %u bytes: %s\n", out_size - 1, in);
    for (i = 0; out[i]; i++) {
        if (out[i] == '/') {
            out[i] = '\\';
        }
    }
}

static bool FS_PathHasExtension(cstring_t filename, cstring_t extension) {
    size_t filenameLen;
    size_t extensionLen;

    if (!filename || !extension) {
        return false;
    }
    filenameLen = strlen(filename);
    extensionLen = strlen(extension);
    if (filenameLen < extensionLen) {
        return false;
    }
    return !strcasecmp(filename + filenameLen - extensionLen, extension);
}

static bool FS_IsMapPath(cstring_t filename) {
    return FS_PathHasExtension(filename, ".w3m") || FS_PathHasExtension(filename, ".w3x");
}

static size_t FS_MapExtensionLength(cstring_t filename) {
    if (FS_PathHasExtension(filename, ".w3m")) return strlen(".w3m");
    if (FS_PathHasExtension(filename, ".w3x")) return strlen(".w3x");
    return 0;
}

static bool FS_IsExplicitMapPath(cstring_t name) {
    return name &&
           (strchr(name, '/') ||
            strchr(name, '\\') ||
            FS_IsMapPath(name));
}

static cstring_t FS_BaseName(cstring_t path) {
    cstring_t base;

    if (!path) {
        return "";
    }
    base = path;
    for (cstring_t p = path; *p; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

void FS_RegisterArchiveMapSource(cstring_t archive, cstring_t manifest,
                                 cstring_t virtual_prefix, cstring_t archive_prefix) {
    PATHSTR normalized_virtual, normalized_archive;
    fsMapArchiveSource_t *source = NULL;
    if (!archive || !*archive || !manifest || !*manifest || !virtual_prefix || !archive_prefix) return;
    if (strlen(FS_BaseName(archive)) >= sizeof(map_archive_sources[0].archive) ||
        strlen(manifest) >= sizeof(map_archive_sources[0].manifest) ||
        strlen(virtual_prefix) >= sizeof(map_archive_sources[0].virtual_prefix) ||
        strlen(archive_prefix) >= sizeof(map_archive_sources[0].archive_prefix)) return;
    FS_NormalizePath(virtual_prefix, normalized_virtual, sizeof(normalized_virtual));
    FS_NormalizePath(archive_prefix, normalized_archive, sizeof(normalized_archive));
    Sys_MutexLock(&fs_lock);
    FOR_LOOP(i, num_map_archive_sources) {
        fsMapArchiveSource_t *candidate = map_archive_sources + i;
        if (!strcasecmp(candidate->archive, FS_BaseName(archive)) &&
            !strcasecmp(candidate->manifest, manifest)) { source = candidate; break; }
    }
    if (!source && num_map_archive_sources < MAX_MAP_ARCHIVE_SOURCES)
        source = map_archive_sources + num_map_archive_sources++;
    if (source) {
        strlcpy(source->archive, FS_BaseName(archive), sizeof(source->archive));
        strlcpy(source->manifest, manifest, sizeof(source->manifest));
        strlcpy(source->virtual_prefix, normalized_virtual, sizeof(source->virtual_prefix));
        strlcpy(source->archive_prefix, normalized_archive, sizeof(source->archive_prefix));
    }
    Sys_MutexUnlock(&fs_lock);
}

static handle_t FS_FindMountedArchive(cstring_t archive_name) {
    if (!archive_name || !*archive_name) return NULL;
    for (int i = MAX_ARCHIVES - 1; i >= 0; i--) {
        if (archives[i] && !strcasecmp(FS_BaseName(archiveNames[i]), archive_name)) return archives[i];
    }
    return NULL;
}

static bool FS_OpenMapSourceMember(fsMapArchiveSource_t const *source, cstring_t filename,
                                  handle_t *out_file) {
    PATHSTR normalized;
    PATHSTR member;
    handle_t archive;
    size_t prefix_size;
    if (!source || !filename || !out_file) return false;
    FS_NormalizePath(filename, normalized, sizeof(normalized));
    prefix_size = strlen(source->virtual_prefix);
    if (!prefix_size || strncasecmp(normalized, source->virtual_prefix, prefix_size) ||
        !normalized[prefix_size]) return false;
    archive = FS_FindMountedArchive(source->archive);
    if (!archive || snprintf(member, sizeof(member), "%s%s", source->archive_prefix,
                             normalized + prefix_size) >= (int)sizeof(member)) return false;
    return SFileOpenFileEx(archive, member, SFILE_OPEN_FROM_MPQ, out_file);
}

static void FS_ListArchiveMapSource(fsMapArchiveSource_t const *source, PATHSTR *maps, uint32_t *count) {
    handle_t archive = source ? FS_FindMountedArchive(source->archive) : NULL;
    handle_t file = NULL;
    uint32_t size, bytes_read = 0;
    char *contents;
    if (!archive || !SFileOpenFileEx(archive, source->manifest, SFILE_OPEN_FROM_MPQ, &file)) return;
    size = SFileGetFileSize(file, NULL);
    if (!size || size > 65536) { SFileCloseFile(file); return; }
    contents = malloc((size_t)size + 1);
    if (!contents) { SFileCloseFile(file); return; }
    if (!SFileReadFile(file, contents, size, &bytes_read, NULL) || bytes_read != size) {
        free(contents); SFileCloseFile(file); return;
    }
    SFileCloseFile(file);
    contents[size] = '\0';
    for (char *line = contents; *line && *count < MAX_FS_MAPS; ) {
        char *end = strpbrk(line, "\r\n");
        char *name = line;
        char *quote;
        PATHSTR game_path;
        handle_t probe = NULL;
        if (end) { *end = '\0'; line = end + 1; while (*line == '\r' || *line == '\n') line++; }
        else line += strlen(line);
        while (*name == ' ' || *name == '\t') name++;
        if (*name == '"' && (quote = strrchr(name + 1, '"')) != NULL) { *quote = '\0'; name++; }
        if (!*name || strchr(name, '\\') || strchr(name, '/') || !FS_IsMapPath(name)) continue;
        if (snprintf(game_path, sizeof(game_path), "%s%s", source->virtual_prefix, name) >= (int)sizeof(game_path)) continue;
        if (!FS_OpenMapSourceMember(source, game_path, &probe)) continue;
        SFileCloseFile(probe);
        if (FS_MapListHas(maps, *count, game_path)) continue;
        strlcpy(maps[(*count)++], game_path, sizeof(maps[0]));
    }
    free(contents);
}

static bool FS_MapBaseEquals(cstring_t path, cstring_t name) {
    cstring_t base = FS_BaseName(path);
    size_t nameLen = strlen(name ? name : "");
    size_t baseLen = strlen(base);
    size_t extLen = FS_MapExtensionLength(base);

    if (!name || !*name || extLen == 0 || baseLen <= extLen) {
        return false;
    }
    baseLen -= extLen;
    return nameLen == baseLen && !strncasecmp(base, name, baseLen);
}

static int FS_CompareMapPaths(void const *a, void const *b) {
    PATHSTR const *pa = a;
    PATHSTR const *pb = b;

    return strcasecmp(*pa, *pb);
}

static bool FS_MapListHas(PATHSTR *maps, uint32_t count, cstring_t path) {
    FOR_LOOP(i, count) {
        if (!strcasecmp(maps[i], path)) {
            return true;
        }
    }
    return false;
}


static handle_t FS_AddArchiveLocked(cstring_t filename) {
    FOR_LOOP(i, MAX_ARCHIVES) {
        if (archives[i] && !strcasecmp(archiveNames[i], filename)) {
            return archives[i];
        }
    }
    FOR_LOOP(i, MAX_ARCHIVES) {
        handle_t archive = NULL;
        if (archives[i])
            continue;
        /* Opened first and published complete: a lookup on the other thread never sees a half-made slot. */
        if (!SFileOpenArchive(filename, 0, 0, &archive) || !archive) {
            fprintf(stderr, "Can't add archive %s\n", filename);
            return NULL;
        }
        snprintf(archiveNames[i], sizeof(archiveNames[i]), "%s", filename);
        archives[i] = archive;
        fprintf(stderr, "Added archive '%s'.\n", filename);
        return archive;
    }
    return NULL;
}

handle_t FS_AddArchive(cstring_t filename) {
    handle_t archive;
    if (!filename || !*filename) {
        return NULL;
    }
    Sys_MutexLock(&fs_lock);
    archive = FS_AddArchiveLocked(filename);
    Sys_MutexUnlock(&fs_lock);
    return archive;
}

/* Closing an archive is safe only while no other thread holds a file opened from it: archives are removed at map
 * changes and in the setup screen, when the server runs on the main thread (common/main.c). */
void FS_RemoveArchive(handle_t archive) {
    if (!archive) return;
    Sys_MutexLock(&fs_lock);
    if (priority_archive == archive) priority_archive = NULL;
    FOR_LOOP(i, MAX_ARCHIVES) {
        if (archives[i] != archive) continue;
        SFileCloseArchive(archives[i]);
        archives[i] = NULL;
        archiveNames[i][0] = '\0';
        break;
    }
    Sys_MutexUnlock(&fs_lock);
}

bool FS_IsArchiveMounted(cstring_t archive_name) {
    bool mounted = false;
    if (!archive_name || !*archive_name) return false;
    Sys_MutexLock(&fs_lock);
    FOR_LOOP(i, MAX_ARCHIVES) {
        /* A Reforged storage holds what every classic archive of both editions did. */
        if (archives[i] && (SFileIsStorage(archives[i]) || !strcasecmp(FS_BaseName(archiveNames[i]), FS_BaseName(archive_name)))) {
            mounted = true;
            break;
        }
    }
    Sys_MutexUnlock(&fs_lock);
    return mounted;
}

void FS_SetPriorityArchive(handle_t archive) {
    Sys_MutexLock(&fs_lock);
    priority_archive = archive;
    FS_ForgetOutersNowhere();
    Sys_MutexUnlock(&fs_lock);
}

handle_t FS_GetPriorityArchive(void) {
    return priority_archive;
}

static bool FS_SplitNestedArchivePath(cstring_t filename, string_t outer, uint32_t outer_size, cstring_t *inner);

/* Under FS_SetMapContainer's rule: no other thread holds a file opened from them. */
static void FS_FreeNestedOuters(void) {
    fsNestedOuter_t old[MAX_NESTED_OUTERS];
    Sys_MutexLock(&fs_lock);
    memcpy(old, nested_outers, sizeof(old)), memset(nested_outers, 0, sizeof(nested_outers));
    FS_ForgetOutersNowhere();
    Sys_MutexUnlock(&fs_lock);
    FOR_LOOP(i, MAX_NESTED_OUTERS) {
        if (old[i].archive) SFileCloseArchive(old[i].archive);
        SAFE_DELETE(old[i].data, MemFree);
    }
}

/* Called by SV_Map (and with NULL when the session ends) on the main thread, after the server worker joined, so no
 * other thread holds a file of the container it closes, nor of the nested outer archives it frees. A map outside
 * every archive file closes it again. */
void FS_SetMapContainer(cstring_t map) {
    char outer[MAX_PATHLEN * 2], disk[MAX_PATHLEN * 2];
    cstring_t inner;
    handle_t archive = NULL, old;
    bool const nested = map && FS_SplitNestedArchivePath(map, outer, sizeof(outer), &inner);
    FS_FreeNestedOuters();
    if (nested && container_archive && !strcasecmp(outer, container_name)) return;
    if (nested && (!FS_ResolveLoosePath(outer, disk, sizeof(disk)) || !SFileOpenArchive(disk, 0, 0, &archive)))
        fprintf(stderr, "FS_SetMapContainer: cannot open %s; its other files stay hidden\n", outer), archive = NULL;
    Sys_MutexLock(&fs_lock);
    old = container_archive, container_archive = archive;
    snprintf(container_name, sizeof(container_name), "%s", archive ? outer : "");
    Sys_MutexUnlock(&fs_lock);
    if (old) SFileCloseArchive(old);
    if (archive) fprintf(stderr, "Added map container '%s'.\n", outer);
}

handle_t FS_GetMapContainer(cstring_t map) {
    char outer[MAX_PATHLEN * 2];
    cstring_t inner;
    bool const inside = map && FS_SplitNestedArchivePath(map, outer, sizeof(outer), &inner);
    return inside && container_archive && !strcasecmp(outer, container_name) ? container_archive : NULL;
}

static bool FS_StatPath(cstring_t filename, bool *isDirectory, bool *isFile) {
#ifdef _WIN32
    struct _stat st;

    if (!filename || !*filename) {
        return false;
    }
    if (_stat(filename, &st) != 0) {
        return false;
    }
#else
    struct stat st;

    if (!filename || !*filename) {
        return false;
    }
    if (stat(filename, &st) != 0) {
        return false;
    }
#endif
    if (isDirectory) {
#ifdef _WIN32
        *isDirectory = (st.st_mode & _S_IFDIR) != 0;
#else
        *isDirectory = S_ISDIR(st.st_mode);
#endif
    }
    if (isFile) {
#ifdef _WIN32
        *isFile = (st.st_mode & _S_IFREG) != 0;
#else
        *isFile = S_ISREG(st.st_mode);
#endif
    }
    return true;
}

/* `size`, when given, takes the file's length: with the time it tells a rewritten file from the one read before. */
static bool FS_FileModifiedTime(cstring_t filename, time_t *modified, int64_t *size) {
#ifdef _WIN32
    struct _stat st;

    if (!filename || !*filename || !modified || _stat(filename, &st) != 0)
        return false;
#else
    struct stat st;

    if (!filename || !*filename || !modified || stat(filename, &st) != 0)
        return false;
#endif
    *modified = st.st_mtime;
    if (size) *size = (int64_t)st.st_size;
    return true;
}

static bool FS_DirectoryExists(cstring_t filename) {
    bool isDirectory = false;

    return FS_StatPath(filename, &isDirectory, NULL) && isDirectory;
}

static bool FS_FileOnDiskExists(cstring_t filename) {
    bool isFile = false;

    return FS_StatPath(filename, NULL, &isFile) && isFile;
}

/* Read-only base share/ directory (engine fonts + per-game <game>/ defaults).
 * Resolved by main() to the executable's location; falls back to a CWD-relative
 * "share" for in-tree dev builds, where make already runs from the repo root. */
static PATHSTR fs_share_dir = { 0 };

/* Writable per-user game-data directory. Empty when the platform data root is
 * absent or not writable, in which case FS_UserPath falls back to share/<game>/. */
static PATHSTR fs_home_dir = { 0 };
static PATHSTR fs_save_dir = { 0 };
static char fs_script_session[33]; // 32 hex digits plus NUL for the session's random 128-bit token.

/* Create every component of a user path because ~/.local/share/<game> may not exist on first launch. */
bool FS_CreateDirectoryPath(cstring_t dir) {
    PATHSTR path;
    string_t p;

    if (!dir || !*dir || strlen(dir) >= sizeof(path)) {
        return false;
    }
    snprintf(path, sizeof(path), "%s", dir);
    for (p = path + 1; *p; p++) {
#ifdef _WIN32
        if (*p != '/' && *p != '\\') {
            continue;
        }
        char const sep = *p;
        *p = '\0';
        _mkdir(path);
        *p = sep;
#else
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        mkdir(path, 0755);
        *p = '/';
#endif
    }
#ifdef _WIN32
    _mkdir(path);
    return _access(path, 2) == 0;
#else
    mkdir(path, 0755);
    return access(path, W_OK) == 0;
#endif
}

void FS_SetShareDirectory(cstring_t dir) {
    /* First-match-wins: main() probes candidates in priority order (flat exe
     * dir, then the FHS build tree, then CWD); once resolved, later fallbacks
     * must not clobber a better absolute path. */
    if (fs_share_dir[0] || !dir || !*dir || !FS_DirectoryExists(dir)) {
        return;
    }
    snprintf(fs_share_dir, sizeof(fs_share_dir), "%s", dir);
}

/* Create and adopt the per-user directory only if it ends up writable, so a
 * read-only $HOME (handheld/SD-card deploy) transparently falls back to the
 * base share dir instead of failing every config write. */
void FS_SetHomeDirectory(cstring_t dir) {
    if (!dir || !*dir) {
        return;
    }
    if (!FS_CreateDirectoryPath(dir)) {
        return;
    }
    /* Clean the old playthrough while its original save root is valid. */
    FS_ResetScriptSaveScope();
    snprintf(fs_home_dir, sizeof(fs_home_dir), "%s", dir);
    /* Save paths are cached after first use. */
    fs_save_dir[0] = '\0';
}

cstring_t FS_BasePath(void) {
    return fs_share_dir[0] ? fs_share_dir : "share";
}

cstring_t FS_HomePath(void) {
    return fs_home_dir;
}

/* Resolve a writable per-game file that is not assigned to a dedicated subdirectory. */
void FS_UserPath(cstring_t rel, string_t out, uint32_t out_size) {
    if (fs_home_dir[0]) {
        snprintf(out, out_size, "%s/%s", fs_home_dir, rel);
    } else {
        snprintf(out, out_size, "%s/%s/%s", FS_BasePath(), BZ_GAME, rel);
    }
}

/* <user folder>/CustomMapData/<name> with its folders created: where a map's script writes files (PreloadGenEnd), as
 * Warcraft III writes them below Documents\Warcraft III\CustomMapData, subfolders included. A name that would leave that
 * folder (absolute, a drive, "..") or holds a character no file name may is refused. */
bool FS_MapDataPath(cstring_t name, string_t out, uint32_t out_size) {
    PATHSTR rel, root;
    string_t slash;
    if (!name || !*name || strstr(name, "..") || strchr("/\\", name[0])) return false;
    for (cstring_t p = name; *p; p++)
        if ((unsigned char)*p < 32 || strchr(":*?\"<>|", *p)) return false;
    if (snprintf(rel, sizeof(rel), "CustomMapData/%s", name) >= (int)sizeof(rel)) return false;
    for (string_t p = rel; *p; p++)
        if (*p == '\\') *p = '/';
    FS_UserPath(rel, out, out_size);
    if (!out[0] || strlen(out) + 1 >= out_size || snprintf(root, sizeof(root), "%s", out) >= (int)sizeof(root)) return false;
    if ((slash = strrchr(root, '/'))) *slash = '\0';
    return FS_CreateDirectoryPath(root);
}

/* Resolve a writable per-game configuration file beside autoexec.cfg. */
void FS_ConfigPath(cstring_t rel, string_t out, uint32_t out_size) {
    if (fs_home_dir[0]) {
        snprintf(out, out_size, "%s/%s", fs_home_dir, rel);
    } else {
        snprintf(out, out_size, "%s/%s/%s", FS_BasePath(), BZ_GAME, rel);
    }
}

static bool FS_EnsureSaveDirectory(void) {
    PATHSTR game_dir;

    if (fs_save_dir[0]) return true;
    if (fs_home_dir[0]) {
        snprintf(game_dir, sizeof(game_dir), "%s", fs_home_dir);
#ifdef _WIN32
        strlcpy(fs_save_dir, game_dir, sizeof(fs_save_dir));
        strlcat(fs_save_dir, "/saves", sizeof(fs_save_dir));
        _mkdir(fs_save_dir);
        if (_access(fs_save_dir, 2) != 0) fs_save_dir[0] = '\0';
#else
        strlcpy(fs_save_dir, game_dir, sizeof(fs_save_dir));
        strlcat(fs_save_dir, "/saves", sizeof(fs_save_dir));
        mkdir(fs_save_dir, 0755);
        if (access(fs_save_dir, W_OK) != 0) fs_save_dir[0] = '\0';
#endif
    }
    if (!fs_save_dir[0]) {
        /* HACK: Portable builds lack a configured per-user directory; keep saves writable beside the data tree. */
        fprintf(stderr, "FS_EnsureSaveDirectory: no writable home path, using the portable game directory\n");
        if (snprintf(fs_save_dir, sizeof(fs_save_dir), "%s/%s/saves", FS_BasePath(), BZ_GAME) >= (int)sizeof(fs_save_dir))
            fprintf(stderr, "FS_EnsureSaveDirectory: portable save path is too long\n");
#ifdef _WIN32
        _mkdir(fs_save_dir);
#else
        mkdir(fs_save_dir, 0755);
#endif
    }
    return fs_save_dir[0] != '\0';
}

/* Resolve a writable save file under the platform's per-user data directory;
 * this keeps gameplay saves separate from configuration files. */
void FS_SavePath(cstring_t rel, string_t out, uint32_t out_size) {
    cstring_t extension;

    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!rel || !FS_EnsureSaveDirectory()) return;
    extension = FS_PathHasExtension(rel, ".sav") ? "" : ".sav";
    snprintf(out, out_size, "%s/%s%s", fs_save_dir, rel, extension);
}

/* A multiplayer game's saves keep a folder of their own below the save directory, as 1.29.2 kept
 * Saved Games\Warcraft III\Multiplayer apart: a single-player Load never lists them, nor the reverse. */
static bool FS_MultiplayerSaveDirectory(string_t out, uint32_t out_size) {
    if (!FS_EnsureSaveDirectory() || snprintf(out, out_size, "%s/multiplayer", fs_save_dir) >= (int)out_size) return false;
    if (FS_CreateDirectoryPath(out)) return true;
    fprintf(stderr, "FS_MultiplayerSavePath: cannot create %s\n", out);
    return false;
}

void FS_MultiplayerSavePath(cstring_t rel, string_t out, uint32_t out_size) {
    PATHSTR dir;
    if (!out || !out_size) return;
    out[0] = '\0';
    if (!rel || !FS_MultiplayerSaveDirectory(dir, sizeof(dir))) return;
    /* a cut path would name another file: none is given (MinGW's -Werror build refused the unchecked call) */
    if (snprintf(out, out_size, "%s/%s%s", dir, rel, FS_PathHasExtension(rel, ".sav") ? "" : ".sav") >= (int)out_size) {
        fprintf(stderr, "FS_MultiplayerSavePath: the path of %s is too long\n", rel);
        out[0] = '\0';
    }
}

/* Existing chooser entries must be plain files or directories. A link could redirect Save or Delete outside home. */
static bool FS_PlainEntry(cstring_t path, bool directory) {
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return !directory && GetLastError() == ERROR_FILE_NOT_FOUND;
    return !(attr & FILE_ATTRIBUTE_REPARSE_POINT) && !!(attr & FILE_ATTRIBUTE_DIRECTORY) == directory;
#else
    struct stat st;
    if (lstat(path, &st)) return !directory && errno == ENOENT;
    return directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode) && st.st_nlink == 1;
#endif
}

/* A chooser directory is empty or a sequence of child names ending in '/'. Check every ancestor before use. */
bool FS_ReplayDirectory(cstring_t dir, string_t rel, uint32_t size) {
    PATHSTR path;
    cstring_t end;
    if (strlcpy(rel, BZ_REPLAY_DIR, size) >= size || strpbrk(dir, "\\:")) return false;
    for (;;) {
        FS_UserPath(rel, path, sizeof(path));
        if (strlen(path) + 1 >= sizeof(path) || !FS_PlainEntry(path, true)) return false;
        if (!*dir) return true;
        end = strchr(dir, '/');
        if (!end || end == dir || *dir == '.' || end[-1] == '.' || end[-1] == ' ') return false;
        size_t used = strlen(rel);
        if (snprintf(rel + used, size - used, "/%.*s", (int)(end - dir), dir) >= (int)(size - used)) return false;
        dir = end + 1;
    }
}

/* Only create the root. A chooser can save in an existing child but cannot manufacture a path. */
void FS_ReplayPath(cstring_t name, bool create, string_t out, uint32_t out_size) {
    PATHSTR dir, rel, parent;
    cstring_t leaf = strrchr(name, '/');
    leaf = leaf ? leaf + 1 : name;
    cstring_t const ext = FS_PathHasExtension(name, BZ_REPLAY_EXTENSION) ? "" : BZ_REPLAY_EXTENSION;
    out[0] = '\0';
    if (!*leaf || !strcmp(leaf, ".") || !strcmp(leaf, "..") || strpbrk(leaf, "\\:") ||
        (size_t)(leaf - name) >= sizeof(parent)) return;
    snprintf(parent, sizeof(parent), "%.*s", (int)(leaf - name), name);
    FS_UserPath(BZ_REPLAY_DIR, dir, sizeof(dir));
    if (create && !FS_CreateDirectoryPath(dir)) return;
    if (!FS_ReplayDirectory(parent, rel, sizeof(rel))) return;
    if (snprintf(out, out_size, "%s/%s%s", dir, name, ext) >= (int)out_size) {
        fprintf(stderr, "FS_ReplayPath: the path of %s is too long\n", name);
        out[0] = '\0';
    } else if (!FS_PlainEntry(out, false)) out[0] = '\0';
}

#include "script_save_impl.inc"
#include "script_scope_checkpoint.inc"
#include "script_scope_binding.inc"

/* A multiplayer save sent to the player who made it leaves the host's folder (it has no companions). */
bool FS_DeleteMultiplayerSave(cstring_t rel) {
    PATHSTR path;
    if (!rel || !*rel || !strcmp(rel, ".") || !strcmp(rel, "..") || strpbrk(rel, "/\\")) {
        fprintf(stderr, "FS_DeleteMultiplayerSave: invalid save basename\n");
        return false;
    }
    FS_MultiplayerSavePath(rel, path, sizeof(path));
    if (path[0] && !remove(path)) return true;
    fprintf(stderr, "FS_DeleteMultiplayerSave: cannot remove %s: %s\n", path, strerror(errno));
    return false;
}

/* Delete one resolved save slot without exposing unrestricted filesystem removal to game modules. */
bool FS_DeleteSave(cstring_t rel) {
    PATHSTR path;

    if (!rel || !*rel || !strcmp(rel, ".") || !strcmp(rel, "..") || strpbrk(rel, "/\\")) {
        fprintf(stderr, "FS_DeleteSave: invalid save basename\n");
        return false;
    }
    FS_SavePath(rel, path, sizeof(path));
    if (!path[0]) return false;
    if (remove(path) == 0) {
        PATHSTR groups;
        size_t path_length = strlen(path);
        /* A manual save owns its local-control companion. */
        if (path_length + sizeof(".groups") <= sizeof(groups)) {
            memcpy(groups, path, path_length);
            memcpy(groups + path_length, ".groups", sizeof(".groups"));
            remove(groups);
        }
        FS_UnbindScriptSaveScope(rel);
        return true;
    }
    fprintf(stderr, "FS_DeleteSave: cannot remove %s: %s\n", path, strerror(errno));
    return false;
}

static bool FS_HasExtension(cstring_t filename, cstring_t extension) {
    size_t filenameLen;
    size_t extensionLen;

    if (!filename || !extension) {
        return false;
    }
    filenameLen = strlen(filename);
    extensionLen = strlen(extension);
    if (filenameLen < extensionLen) {
        return false;
    }
    return !strcasecmp(filename + filenameLen - extensionLen, extension);
}

static bool FS_IsArchiveExtensionAt(cstring_t path, size_t dot) {
    static cstring_t const extensions[] = { ".mpq", ".w3m", ".w3x", ".w3n", NULL };

    if (!path || path[dot] != '.') {
        return false;
    }
    for (uint32_t i = 0; extensions[i]; i++) {
        size_t len = strlen(extensions[i]);

        if (strncasecmp(path + dot, extensions[i], len)) {
            continue;
        }
        return path[dot + len] == '/' || path[dot + len] == '\\';
    }
    return false;
}

static bool FS_SplitNestedArchivePath(cstring_t filename,
                                      string_t outer,
                                      uint32_t outer_size,
                                      cstring_t *inner) {
    if (!filename || !outer || outer_size == 0 || !inner) {
        return false;
    }
    for (size_t i = 0; filename[i]; i++) {
        size_t outerLen;
        size_t extLen;

        if (!FS_IsArchiveExtensionAt(filename, i)) {
            continue;
        }
        extLen = strcspn(filename + i, "/\\");
        outerLen = i + extLen;
        if (outerLen >= outer_size) {
            return false;
        }
        memcpy(outer, filename, outerLen);
        outer[outerLen] = '\0';
        *inner = filename + outerLen + 1;
        while (**inner == '/' || **inner == '\\') {
            (*inner)++;
        }
        return **inner != '\0';
    }
    return false;
}

static void FS_MakeDiskPath(cstring_t root, cstring_t filename, string_t out, uint32_t out_size) {
    uint32_t len;

    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!root || !filename) {
        return;
    }
    snprintf(out, out_size, "%s/%s", root, filename);
    len = (uint32_t)strlen(root);
    for (string_t p = out + len; *p; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
}

/* Each entry of one folder on disk, not below it; false when dirname opens as no folder. Also the map browser's duplicate check (client/cl_mapsite.c),
 * which walks the Maps folders on its own thread: nothing here touches the file system's state. */
bool FS_ForEachDiskEntry(cstring_t dirname, fsDiskEntryFunc_t func, void *userData) {
    if (!dirname || !*dirname || !func) {
        return false;
    }

#ifdef _WIN32
    char pattern[MAX_PATHLEN * 2];
    struct _finddata_t entry;
    intptr_t handle;

    snprintf(pattern, sizeof(pattern), "%s/*", dirname);
    handle = _findfirst(pattern, &entry);
    if (handle == -1) {
        return false;
    }
    do {
        char path[MAX_PATHLEN * 2];
        bool isDirectory;

        if (!strcmp(entry.name, ".") || !strcmp(entry.name, "..")) {
            continue;
        }
        FS_MakeDiskPath(dirname, entry.name, path, sizeof(path));
        isDirectory = (entry.attrib & _A_SUBDIR) != 0;
        func(entry.name, path, isDirectory, !isDirectory, userData);
    } while (_findnext(handle, &entry) == 0);
    _findclose(handle);
    return true;
#else
    DIR *dir = opendir(dirname);
    struct dirent *entry;

    if (!dir) {
        return false;
    }
    while ((entry = readdir(dir)) != NULL) {
        char path[MAX_PATHLEN * 2];
        bool isDirectory = false;
        bool isFile = false;

        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        FS_MakeDiskPath(dirname, entry->d_name, path, sizeof(path));
        if (!FS_StatPath(path, &isDirectory, &isFile)) {
            continue;
        }
        func(entry->d_name, path, isDirectory, isFile, userData);
    }
    closedir(dir);
    return true;
#endif
}

typedef struct {
    PATHSTR name;
    time_t modified;
    bool folder; /* a subfolder, listed first by name with a trailing '/' */
} fsSaveListEntry_t;

typedef struct {
    fsSaveListEntry_t *entries;
    uint32_t count;
    cstring_t ext; /* the files collected: ".sav" for saves, ".owr" for replays */
    bool folders;  /* also the subfolders, as View Replay lists Autosaved */
} fsSaveListCollect_t;

static fsSaveListCollect_t const fs_save_files = { .ext = ".sav" }; /* a saves folder's list: its saves only */

/* FS_EnumerateDiskDirectory owns this five-argument callback ABI, so it cannot use a local parameter struct. */
static void FS_CollectSaveEntry(cstring_t name, cstring_t path, bool isDirectory, bool isFile, void *userData) {
    fsSaveListCollect_t *collect = userData;
    fsSaveListEntry_t *next;
    size_t len, cut;
    bool folder;

    if (!collect || !name || !path) return;
    folder = collect->folders && isDirectory && name[0] != '.'; /* a hidden folder stays hidden */
    if (!folder && (!isFile || !FS_HasExtension(name, collect->ext))) return;
    len = strlen(name), cut = folder ? 0 : strlen(collect->ext);
    if (len <= cut) return;
    next = realloc(collect->entries, (collect->count + 1) * sizeof(*next));
    if (!next) {
        fprintf(stderr, "FS_ListSaves: cannot grow save-entry list for %s\n", name);
        return;
    }
    collect->entries = next;
    snprintf(collect->entries[collect->count].name, sizeof(PATHSTR), "%.*s%s", (int)(len - cut), name, folder ? "/" : "");
    collect->entries[collect->count].folder = folder;
    collect->entries[collect->count].modified = 0;
    FS_FileModifiedTime(path, &collect->entries[collect->count].modified, NULL);
    collect->count++;
}

static int FS_CompareSaveEntries(void const *a, void const *b) {
    fsSaveListEntry_t const *left = a;
    fsSaveListEntry_t const *right = b;

    if (left->folder != right->folder) return left->folder ? -1 : 1;
    if (left->folder) return strcasecmp(left->name, right->name);
    if (left->modified > right->modified) return -1;
    if (left->modified < right->modified) return 1;
    return strcasecmp(left->name, right->name);
}

/* The names of a folder's files with collect.ext, without it, newest first (equal mtimes in a deterministic
 * case-insensitive order); with collect.folders its subfolders before them, by name. */
static uint32_t FS_VisitDiskNames(cstring_t dir, fsSaveListCollect_t collect, fsMapListFunc_t visit, void *context) {
    FS_ForEachDiskEntry(dir, FS_CollectSaveEntry, &collect);
    if (collect.count > 1)
        qsort(collect.entries, collect.count, sizeof(*collect.entries), FS_CompareSaveEntries);
    if (visit) {
        FOR_LOOP(i, collect.count) visit(collect.entries[i].name, context);
    }
    free(collect.entries);
    return collect.count;
}

uint32_t FS_VisitSaveNames(fsMapListFunc_t visit, void *context) {
    return FS_EnsureSaveDirectory() ? FS_VisitDiskNames(fs_save_dir, fs_save_files, visit, context) : 0;
}

uint32_t FS_VisitMultiplayerSaveNames(fsMapListFunc_t visit, void *context) {
    PATHSTR dir;
    return FS_MultiplayerSaveDirectory(dir, sizeof(dir)) ? FS_VisitDiskNames(dir, fs_save_files, visit, context) : 0;
}

typedef struct {
    string_t out;
    uint32_t size, used, written;
    bool full;
} fsSaveNameBuffer_t;

static void FS_AppendSaveName(cstring_t name, void *context) {
    fsSaveNameBuffer_t *buffer = context;
    uint32_t len = (uint32_t)strlen(name) + 1;
    if (buffer->full || len >= buffer->size - buffer->used) {
        buffer->full = true;
        return;
    }
    memcpy(buffer->out + buffer->used, name, len);
    buffer->used += len;
    buffer->written++;
    buffer->out[buffer->used] = '\0';
}

/* The menu's legacy buffer adapter is separate from the game import API. */
uint32_t FS_ListSaves(string_t out, uint32_t out_size) {
    if (!out || !out_size) return 0;
    out[0] = '\0';
    fsSaveNameBuffer_t buffer = { .out = out, .size = out_size };
    FS_VisitSaveNames(FS_AppendSaveName, &buffer);
    return buffer.written;
}

/* The multiplayer saves the LAN screen's Load Game lists, as FS_ListSaves the single-player ones. */
uint32_t FS_ListMultiplayerSaves(string_t out, uint32_t out_size) {
    if (!out || !out_size) return 0;
    out[0] = '\0';
    fsSaveNameBuffer_t buffer = { .out = out, .size = out_size };
    FS_VisitMultiplayerSaveNames(FS_AppendSaveName, &buffer);
    return buffer.written;
}

/* The same list of a folder below the user's home, its subfolders first: the replays and folders View Replay offers
 * in <home>/replays. */
uint32_t FS_ListUserFiles(cstring_t rel, cstring_t ext, string_t out, uint32_t out_size) {
    PATHSTR dir;
    if (!out || !out_size) return 0;
    out[0] = '\0';
    fsSaveNameBuffer_t buffer = { .out = out, .size = out_size };
    FS_UserPath(rel, dir, sizeof(dir));
    FS_VisitDiskNames(dir, (fsSaveListCollect_t){ .ext = ext, .folders = true }, FS_AppendSaveName, &buffer);
    return buffer.written;
}

static void FS_AddGameDirectory(cstring_t dirname) {
    if (!dirname || !*dirname) {
        return;
    }
    FOR_LOOP(i, MAX_GAME_DIRS) {
        if (gameDirs[i][0] && !strcasecmp(gameDirs[i], dirname)) {
            return;
        }
    }
    FOR_LOOP(i, MAX_GAME_DIRS) {
        if (gameDirs[i][0]) {
            continue;
        }
        snprintf(gameDirs[i], sizeof(gameDirs[i]), "%s", dirname);
        Sys_MutexLock(&fs_lock);
        FS_ForgetOutersNowhere();
        Sys_MutexUnlock(&fs_lock);
        fprintf(stderr, "Added game directory '%s'.\n", dirname);
        return;
    }
}

static int FS_ComparePaths(void const *a, void const *b) {
    PATHSTR const *pa = a;
    PATHSTR const *pb = b;
    cstring_t abase = FS_BaseName(*pa);
    cstring_t bbase = FS_BaseName(*pb);
    int cmp = strcasecmp(abase, bbase);

    return cmp ? cmp : strcasecmp(*pa, *pb);
}

typedef struct {
    PATHSTR *paths;
    uint32_t maxPaths;
    uint32_t count;
} fsArchiveScan_t;

static void FS_AddArchiveScanDirectoryEntry(cstring_t name,
                                            cstring_t path,
                                            bool isDirectory,
                                            bool isFile,
                                            void *userData);

static void FS_AddArchiveScanEntry(cstring_t name, cstring_t path, bool isDirectory, bool isFile, void *userData) {
    fsArchiveScan_t *scan = userData;

    if (!scan) {
        return;
    }
    (void)isDirectory;
    if (isFile && scan->count < scan->maxPaths &&
        FS_HasExtension(name, ".mpq")
        ) {
        snprintf(scan->paths[scan->count++], sizeof(PATHSTR), "%s", path);
    }
}

static void FS_AddArchiveScanDirectory(cstring_t dirname, fsArchiveScan_t *scan) {
    if (!dirname || !scan || scan->count >= scan->maxPaths) {
        return;
    }
    FS_ForEachDiskEntry(dirname, FS_AddArchiveScanEntry, scan);
    FS_ForEachDiskEntry(dirname, FS_AddArchiveScanDirectoryEntry, scan);
}

static void FS_AddArchiveScanDirectoryEntry(cstring_t name,
                                            cstring_t path,
                                            bool isDirectory,
                                            bool isFile,
                                            void *userData) {
    (void)name;
    (void)isFile;
    if (isDirectory) {
        FS_AddArchiveScanDirectory(path, userData);
    }
}

/* The Quenching Mod's folder: the one fs_quenching_path names, else the player's beside the settings and saves, else the
 * one that came with the program. */
static void FS_AskQuenching(void) {
    PATHSTR folder, list;
    cstring_t const own = Cvar_String("fs_quenching_path", "");
    snprintf(folder, sizeof(folder), "%s%s", *own ? own : *FS_HomePath() ? FS_HomePath() : FS_BasePath(), *own ? "" : "/quenching");
    snprintf(list, sizeof(list), "%.*s/files.txt", (int)sizeof(list) - 11, folder);
    if (!*own && !FS_StatPath(list, NULL, NULL)) snprintf(folder, sizeof(folder), "%.*s/quenching", (int)sizeof(folder) - 11, FS_BasePath());
    int const look = Cvar_Integer("r_quenching_look", QUENCHING_STANDARD);
    SFileSetQuenching(folder, Cvar_Integer("r_quenching", 0) ? look : QUENCHING_OFF, Cvar_Integer("r_quenching_light", 0) != 0);
}

/* fs_quenching is the look the mounted files show, 0 without the mod; the others say what could be. */
static void FS_TellQuenching(void) {
    handle_t storage = NULL;
    FOR_LOOP(i, MAX_ARCHIVES) if (archives[i] && SFileIsStorage(archives[i])) storage = archives[i];
    Cvar_SetValue("fs_quenching", (float)SFileQuenching(storage));
    Cvar_Set("fs_quenching_version", SFileQuenchingVersion(storage));
    Cvar_SetValue("fs_quenching_definitive", (float)SFileQuenchingIn(storage, GRAPHICS_DEFINITIVE));
}

/* The storage shows the art the options ask for from here on. Nobody else reads files: at start, or when a map starts and
 * the server's worker has joined. fs_graphics and fs_reduced_violence tell the
 * renderer. */
void FS_UseGraphics(int forced) {
    int const mode = forced < 0 ? Cvar_Integer("r_graphics", 0) : forced;
    SFileSetGraphics(mode, Cvar_Integer("r_reduced_violence", 0) != 0);
    uint32_t const classic = (Cvar_Integer("cl_classic_cursor", 0) ? CLASSIC_ART_CURSOR : 0u) |
                             (Cvar_Integer("s_classic_sound", 0) ? CLASSIC_ART_SOUND : 0u);
    SFileSetClassicArt(classic);
    uint32_t const text = (uint32_t)Cvar_Integer("cl_text_language", 0);
    uint32_t const speech = (uint32_t)Cvar_Integer("cl_speech_language", 0);
    SFileSetLanguages(text && text <= BZ_LANGUAGE_COUNT ? bz_languages[text - 1].code : "",
                      speech && speech <= BZ_LANGUAGE_COUNT ? bz_languages[speech - 1].code : "");
    FS_AskQuenching();
    FOR_LOOP(i, MAX_ARCHIVES) if (archives[i]) SFileUseGraphics(archives[i]);
    FS_TellQuenching();
    Cvar_SetValue("fs_graphics", (float)mode);
    /* What is remembered of files already read (sounds) is forgotten when this changes. */
    Cvar_SetValue("fs_classic_art", (float)(classic + 4 * speech + 64 * text));
    Cvar_SetValue("fs_reduced_violence", (float)(Cvar_Integer("r_reduced_violence", 0) != 0));
}

bool FS_AddDataDirectory(cstring_t dirname) {
    PATHSTR archivePaths[MAX_ARCHIVES];
    fsArchiveScan_t scan = { archivePaths, MAX_ARCHIVES, 0 };
    uint32_t mountedCount = 0;

    if (!FS_DirectoryExists(dirname)) {
        return false;
    }

    FS_AddGameDirectory(dirname);
    /* A Reforged install keeps everything in one CASC storage, which mounts as an archive (common/casc_reader.inc). */
    if (SFileIsStorageFolder(dirname)) {
        /* Both editions are in this one storage: each map chooses its own (sv_init.c), and the menu reads The
         * Frozen Throne's data unless -roc/-tft said which. Its look is the Theme option's (menu_look.c). */
        Cvar_Set("fs_single_storage", "1");
        if (!*Cvar_String("fs_expansion_forced", "")) Cvar_Set("fs_expansion", "1");
        FS_UseGraphics(-1);
        handle_t const storage = FS_AddArchive(dirname);
        FS_TellQuenching();
        if (storage) { /* for the Language settings, which list what is installed */
            Cvar_Set("fs_text_languages", SFileInstalledLanguages(storage, false));
            Cvar_Set("fs_speech_languages", SFileInstalledLanguages(storage, true));
        }
        return storage != NULL;
    }
    FS_AddArchiveScanDirectory(dirname, &scan);

    qsort(archivePaths, scan.count, sizeof(archivePaths[0]), FS_ComparePaths);
    FOR_LOOP(i, scan.count) {
        if (FS_AddArchive(archivePaths[i])) {
            mountedCount++;
        }
    }
    (void)mountedCount;
    return true;
}

static bool FS_IsFontPath(cstring_t filename) {
    filename += strspn(filename, "/\\");
    return !strncasecmp(filename, "Fonts", 5) &&
           (filename[5] == '\\' || filename[5] == '/');
}

static bool FS_IsLocalizedExpansionArchive(cstring_t archive) {
    return !strcasecmp(FS_BaseName(archive), "War3xLocal.mpq");
}

/* Optional expansion archive families remain mounted so front ends can switch
 * editions without closing archives underneath live renderer/UI resources. */
/* War3Local from patched installs can carry TFT race AI; ROC must use the matching scripts from War3.mpq. */
bool FS_ArchiveFileVisible(cstring_t archive, cstring_t filename) {
    cstring_t base;
    cstring_t expansion_prefix;

    if (!archive || !filename)
        return true;
    base = FS_BaseName(archive);
    if (!Cvar_Integer("fs_expansion", 0)) {
        expansion_prefix = Cvar_String("fs_expansion_archive_prefix", "");
        if (expansion_prefix && *expansion_prefix &&
            !strncasecmp(base, expansion_prefix, strlen(expansion_prefix))) {
            /* Polish 1.29 RoC needs the localized font shipped in War3xLocal. */
            return FS_IsLocalizedExpansionArchive(archive) && FS_IsFontPath(filename);
        }
    } else {
        return true;
    }
    return strcasecmp(base, "War3Local.mpq") || strncasecmp(filename, "Scripts\\", 8) ||
           !FS_HasExtension(filename, ".ai");
}

typedef struct fsFind_s {
    uint32_t archiveIndex;
    handle_t current;
    PATHSTR mask;
    PATHSTR *looseFiles;
    uint32_t looseCount;
    uint32_t looseIndex;
} fsFind_t;

static bool FS_FindFilenameMatches(cstring_t filename, cstring_t mask) {
    PATHSTR normalizedFilename;
    PATHSTR normalizedMask;
    size_t mask_len;

    if (!mask || !mask[0] || !strcmp(mask, "*")) {
        return true;
    }
    FS_NormalizePath(filename, normalizedFilename, sizeof(normalizedFilename));
    FS_NormalizePath(mask, normalizedMask, sizeof(normalizedMask));
    mask_len = strlen(normalizedMask);
    if (mask_len > 0 && normalizedMask[mask_len - 1] == '*') {
        return !strncasecmp(normalizedFilename, normalizedMask, mask_len - 1);
    }
    return !strcasecmp(normalizedFilename, normalizedMask);
}

static bool FS_FindAppendLoose(fsFind_t *find, cstring_t name) {
    PATHSTR *next;

    if (!find || !name || !*name) {
        return false;
    }
    next = realloc(find->looseFiles, (find->looseCount + 1) * sizeof(*next));
    if (!next) {
        return false;
    }
    find->looseFiles = next;
    snprintf(find->looseFiles[find->looseCount++], sizeof(PATHSTR), "%s", name);
    return true;
}

typedef struct {
    fsFind_t *find;
    cstring_t root;
    cstring_t rel;
} fsLooseCollect_t;

static void FS_FindCollectLooseDir(fsFind_t *find, cstring_t root, cstring_t rel);

static void FS_FindCollectLooseEntry(cstring_t name, cstring_t path, bool isDirectory, bool isFile, void *userData) {
    fsLooseCollect_t *collect = userData;
    char childRel[MAX_PATHLEN * 2];

    (void)path;
    if (!collect || !collect->find || !name || !*name) {
        return;
    }
    snprintf(childRel,
             sizeof(childRel),
             "%s%s%s",
             collect->rel,
             *collect->rel ? "\\" : "",
             name);
    if (isDirectory) {
        if (FS_IsMapPath(childRel)) {
            FS_FindAppendLoose(collect->find, childRel);
        }
        FS_FindCollectLooseDir(collect->find, collect->root, childRel);
    } else if (isFile && FS_FindFilenameMatches(childRel, collect->find->mask)) {
        FS_FindAppendLoose(collect->find, childRel);
    }
}

static void FS_FindCollectLooseDir(fsFind_t *find, cstring_t root, cstring_t rel) {
    char path[MAX_PATHLEN * 2];
    fsLooseCollect_t collect = { find, root, rel };

    if (!find || !root || !rel) {
        return;
    }
    FS_MakeDiskPath(root, rel, path, sizeof(path));
    FS_ForEachDiskEntry(path, FS_FindCollectLooseEntry, &collect);
}

static handle_t FS_OpenNestedLooseFile(cstring_t filename);

/* Search order: the map overlay (unless `overlay` is false), the mounted archives newest first, the map sources, then
 * an archive nested in a loose file. Caller holds fs_lock. */
static handle_t FS_OpenFileLayered(cstring_t fileName, bool overlay) {
    if (!fileName || !*fileName) {
        return NULL;
    }
    if (overlay && priority_archive) {
        handle_t file;
        if (SFileOpenFileEx(priority_archive, fileName, SFILE_OPEN_FROM_MPQ, &file))
            return file;
    }
    if (container_archive) {
        handle_t file;
        if (SFileOpenFileEx(container_archive, fileName, SFILE_OPEN_FROM_MPQ, &file))
            return file;
    }
    for (int i = MAX_ARCHIVES - 1; i >= 0; i--) {
        handle_t file;
        if (!archives[i]) {
            continue;
        }
        if (!FS_ArchiveFileVisible(archiveNames[i], fileName))
            continue;
        if (SFileOpenFileEx(archives[i], fileName, SFILE_OPEN_FROM_MPQ, &file)) {
            if (FS_IsFontPath(fileName) && FS_IsLocalizedExpansionArchive(archiveNames[i]) &&
                !Cvar_Integer("fs_expansion", 0)) {
                /* Keep patched fonts ahead of the RoC localization exception. */
                handle_t patch = FS_FindMountedArchive("War3Patch.mpq");
                handle_t patchedFont;
                if (patch && SFileOpenFileEx(patch, fileName, SFILE_OPEN_FROM_MPQ, &patchedFont)) {
                    SFileCloseFile(file);
                    return patchedFont;
                }
            }
            return file;
        }
    }
    /* The edition filter exists for data and scripts. Maps also name icons that only the expansion
     * archive ships, so a texture missing from the active edition may still come from there. Only the archives passed
     * over above are left to ask. */
    if (FS_HasExtension(fileName, ".blp")) {
        for (int i = MAX_ARCHIVES - 1; i >= 0; i--) {
            handle_t file;
            if (archives[i] && !FS_ArchiveFileVisible(archiveNames[i], fileName) &&
                SFileOpenFileEx(archives[i], fileName, SFILE_OPEN_FROM_MPQ, &file)) {
                return file;
            }
        }
    }
    FOR_LOOP(i, num_map_archive_sources) {
        handle_t file;
        if (FS_OpenMapSourceMember(map_archive_sources + i, fileName, &file)) return file;
    }
    return FS_OpenNestedLooseFile(fileName);
}

/* The handle is the caller's alone; FS_CloseFile releases it on any thread. */
handle_t FS_OpenFile(cstring_t fileName) {
    handle_t file;
    Sys_MutexLock(&fs_lock);
    file = FS_OpenFileLayered(fileName, true);
    Sys_MutexUnlock(&fs_lock);
    return file;
}

bool FS_ResolveLoosePath(cstring_t fileName, string_t out, uint32_t out_size) {
    if (out && out_size) out[0] = '\0';
    if (!fileName || !*fileName || !out || !out_size) return false;
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];

        if (!gameDirs[i][0]) continue;
        FS_MakeDiskPath(gameDirs[i], fileName, path, sizeof(path));
        if (!FS_FileOnDiskExists(path)) continue;
        snprintf(out, out_size, "%s", path);
        return true;
    }
    /* ISO 9660 discs commonly store media basenames in uppercase. */
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];
        if (!gameDirs[i][0]) continue;
        FS_MakeDiskPath(gameDirs[i], fileName, path, sizeof(path));
        char *base = strrchr(path, '/');
        if (!base) continue;
        for (char *p = base + 1; *p; ++p) *p = (char)toupper((unsigned char)*p);
        if (!FS_FileOnDiskExists(path)) continue;
        snprintf(out, out_size, "%s", path);
        return true;
    }
    return false;
}

/* The modification time of the loose file behind `fileName`, found as FS_ResolveLoosePath finds it, else the path as
 * given (the menu reads a map by its disk path too). False when no file is on disk: a member of a mounted archive,
 * whose bytes do not change while it is mounted, or a missing file. Keys caches of what was read from a file. */
bool FS_LooseFileTime(cstring_t fileName, int64_t *mtime) {
    char path[MAX_PATHLEN * 2];
    time_t modified;

    if (!FS_FileModifiedTime(FS_ResolveLoosePath(fileName, path, sizeof(path)) ? path : fileName, &modified, NULL))
        return false;
    *mtime = (int64_t)modified;
    return true;
}

bool FS_FileExists(cstring_t fileName) {
    void const *data;
    uint32_t size;
    if (fs_overlay.read && fs_overlay.read(fileName, &data, &size, fs_overlay.user)) return true;
    handle_t file = FS_OpenFile(fileName);
    if (file) {
        FS_CloseFile(file);
        return true;
    }
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];

        if (!gameDirs[i][0]) {
            continue;
        }
        FS_MakeDiskPath(gameDirs[i], fileName, path, sizeof(path));
        if (FS_FileOnDiskExists(path)) {
            return true;
        }
    }
    return false;
}

handle_t FS_ReadLooseFile(cstring_t filename, uint32_t *size, uint32_t extraBytes) {
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];
        FILE *file;
        long fileSize;
        uint8_t *buffer;

        if (!gameDirs[i][0]) {
            continue;
        }
        FS_MakeDiskPath(gameDirs[i], filename, path, sizeof(path));
        file = fopen(path, "rb");
        if (!file) {
            continue;
        }
        if (fseek(file, 0, SEEK_END) != 0) {
            fclose(file);
            continue;
        }
        fileSize = ftell(file);
        /* A folder opens as well, on some systems with a size of LONG_MAX. */
        if (fileSize < 0 || (uint64_t)fileSize > UINT32_MAX - extraBytes || fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            continue;
        }
        buffer = MemAlloc(fileSize + extraBytes);
        if (!buffer) {
            fclose(file);
            return NULL;
        }
        if (fileSize > 0 && fread(buffer, 1, fileSize, file) != (size_t)fileSize) {
            MemFree(buffer);
            fclose(file);
            return NULL;
        }
        fclose(file);
        if (extraBytes > 0) {
            memset(buffer + fileSize, 0, extraBytes);
        }
        if (size) {
            *size = (uint32_t)fileSize;
        }
        return buffer;
    }
    return NULL;
}

/* The archive of the loose file `outer`, opened once and kept (fsNestedOuter_t); NULL when it is not on disk or not an
 * archive, and when every slot holds another file, where the caller reads the whole file as it did before. Caller
 * holds fs_lock. */
static handle_t FS_NestedOuterArchive(cstring_t outer) {
    static bool warned;
    char path[MAX_PATHLEN * 2];
    fsNestedOuter_t *slot = NULL;
    time_t mtime;
    int64_t size;
    uint32_t got = 0;

    if (!FS_ResolveLoosePath(outer, path, sizeof(path)) || !FS_FileModifiedTime(path, &mtime, &size)) return NULL;
    FOR_LOOP(i, MAX_NESTED_OUTERS) {
        fsNestedOuter_t *it = nested_outers + i;
        if (it->archive && it->mtime == mtime && it->size == size && !strcmp(it->name, outer)) return it->archive;
        if (!slot && !it->archive) slot = it;
    }
    if (!slot) {
        if (!warned) fprintf(stderr, "FS: %d nested archive files open; %s is read whole for each lookup\n", MAX_NESTED_OUTERS, outer);
        warned = true;
        return NULL;
    }
    if (strlen(outer) >= sizeof(slot->name) || !(slot->data = FS_ReadLooseFile(outer, &got, 0))) return NULL;
    if (!got || (int64_t)got != size || !SFileOpenArchiveFromMemory(slot->data, got, 0, &slot->archive)) {
        SAFE_DELETE(slot->data, MemFree);
        slot->archive = NULL;
        return NULL;
    }
    snprintf(slot->name, sizeof(slot->name), "%s", outer), slot->mtime = mtime, slot->size = size;
    return slot->archive;
}

/* Looks for `outer` on the disk, as a file or a folder (an unpacked map), and keeps it in mind when nothing is there and
 * nothing can come. Caller holds fs_lock. */
static bool FS_OuterOnDisk(cstring_t outer) {
    char path[MAX_PATHLEN * 2];
    bool held = strlen(outer) == 5 && !strcasecmp(outer + 1, ".mpq");
    FOR_LOOP(i, MAX_GAME_DIRS) {
        if (!gameDirs[i][0]) continue;
        FS_MakeDiskPath(gameDirs[i], outer, path, sizeof(path));
        if (FS_StatPath(path, NULL, NULL)) return true;
    }
    if (FS_ResolveLoosePath(outer, path, sizeof(path))) return true;
    for (int i = 0; i < MAX_ARCHIVES && !held; i++) {
        handle_t file;
        if (archives[i] && SFileOpenFileEx(archives[i], outer, SFILE_OPEN_FROM_MPQ, &file)) held = true, SFileCloseFile(file);
    }
    if (held) snprintf(outers_nowhere[num_outers_nowhere++ % MAX_NESTED_OUTERS], sizeof(outers_nowhere[0]), "%s", outer);
    return false;
}

static handle_t FS_OpenNestedLooseFile(cstring_t filename) {
    char outer[MAX_PATHLEN * 2];
    cstring_t inner;
    uint32_t outerSize = 0;
    uint8_t *outerData;
    handle_t file, cached;

    if (!FS_SplitNestedArchivePath(filename, outer, sizeof(outer), &inner)) {
        return NULL;
    }
    /* The mounted container is open already: reading the whole outer file again for each of its maps is waste. */
    if (container_archive && !strcasecmp(outer, container_name))
        return SFileOpenFileEx(container_archive, inner, SFILE_OPEN_FROM_MPQ, &file) ? file : NULL;
    if (FS_OuterNowhere(outer)) return NULL;
    if ((cached = FS_NestedOuterArchive(outer)) != NULL)
        return SFileOpenFileEx(cached, inner, SFILE_OPEN_FROM_MPQ, &file) ? file : NULL;
    if (!FS_OuterOnDisk(outer)) return NULL;

    outerData = FS_ReadLooseFile(outer, &outerSize, 0);
    if (!outerData || outerSize == 0) {
        SAFE_DELETE(outerData, MemFree);
        return NULL;
    }

    if (SFileOpenFileFromArchiveMemory(outerData, outerSize, inner, SFILE_OPEN_FROM_MPQ, &file)) {
        return file;
    }

    MemFree(outerData);
    return NULL;
}

void FS_CloseFile(handle_t file) {
    SFileCloseFile(file);
}

// Quake 3-style FS_ReadFile: returns size, allocates buffer via buf pointer
int FS_ReadFileQ3(cstring_t filename, void **buf) {
    if (!buf) {
        return -1;
    }
    uint32_t size = 0;
    *buf = FS_ReadFile(filename, &size);
    if (!*buf) {
        return -1;
    }
    return (int)size;
}

/* Read a file only from the mounted map archive. Empty entries (protectors leave them as
 * placeholders) count as absent. */
handle_t FS_ReadPriorityFile(cstring_t filename, uint32_t *size) {
    handle_t fp = NULL, overlay;
    uint32_t read_size = 0;
    string_t buffer;
    Sys_MutexLock(&fs_lock);
    overlay = priority_archive;
    if (!overlay || !SFileOpenFileEx(overlay, filename, SFILE_OPEN_FROM_MPQ, &fp)) fp = NULL;
    Sys_MutexUnlock(&fs_lock);
    if (!fp) return NULL;
    *size = SFileGetFileSize(fp, NULL);
    if (!*size) { SFileCloseFile(fp); return NULL; }
    buffer = MemAlloc(*size + 1);
    if (!SFileReadFile(fp, buffer, *size, &read_size, NULL) || read_size != *size) {
        MemFree(buffer); SFileCloseFile(fp); *size = 0;
        return NULL;
    }
    buffer[*size] = '\0';
    SFileCloseFile(fp);
    return buffer;
}

static handle_t FS_ReadFileLayered(cstring_t filename, uint32_t *size, bool overlay) {
    char outer[MAX_PATHLEN * 2];
    cstring_t inner;
    handle_t fp;
    uint32_t read_size = 0;
    Sys_MutexLock(&fs_lock);
    fp = FS_OpenFileLayered(filename, overlay);
    overlay = overlay && priority_archive;
    bool const nowhere = !fp && FS_SplitNestedArchivePath(filename, outer, sizeof(outer), &inner) && FS_OuterNowhere(outer);
    Sys_MutexUnlock(&fs_lock);
    if (nowhere) return NULL;
    if (!fp) {
        return FS_ReadLooseFile(filename, size, 0);
    }
    *size = SFileGetFileSize(fp, NULL);
    if (!*size && overlay) {
        /* An empty map placeholder must not hide the stock file underneath it. This used to clear priority_archive
         * for the nested read, which the other thread could see mid-lookup; the search now skips it by argument. */
        FS_CloseFile(fp);
        return FS_ReadFileLayered(filename, size, false);
    }
    string_t buffer = MemAlloc(*size + 1);
    if (!SFileReadFile(fp, buffer, *size, &read_size, NULL) || read_size != *size) {
        fprintf(stderr, "FS_ReadFile: incomplete MPQ read for %s (%u/%u bytes)\n", filename, read_size, *size);
        MemFree(buffer); FS_CloseFile(fp); *size = 0;
        return NULL;
    }
    buffer[*size] = '\0';
    FS_CloseFile(fp);
    return buffer;
}

void FS_SetOverlay(fsOverlay_t read, void *user) { fs_overlay.read = read, fs_overlay.user = user; }

/* What each thread read since it last asked: a file read by the one that draws is a frame's hitch. */
static _Thread_local struct {
    uint32_t count;
    uint64_t ticks;
    char last[96];
} fs_reads;

uint32_t FS_TakeReads(char last[96], double *ms) {
    uint32_t const count = fs_reads.count;
    if (ms) *ms = (double)fs_reads.ticks * 1000.0 / (double)SDL_GetPerformanceFrequency();
    fs_reads.ticks = 0;
    memcpy(last, fs_reads.last, sizeof(fs_reads.last));
    fs_reads.count = 0;
    return count;
}

/* The overlay's bytes are the caller's to keep: they are copied, with the terminator every read buffer has, so the
 * buffer goes back through FS_FreeFile as any other. */
handle_t FS_ReadFile(cstring_t filename, uint32_t *size) {
    void const *data;
    if (!fs_overlay.read || !fs_overlay.read(filename, &data, size, fs_overlay.user)) {
        fs_reads.count++;
        snprintf(fs_reads.last, sizeof(fs_reads.last), "%s", filename);
        uint64_t const start = SDL_GetPerformanceCounter();
        handle_t const file = FS_ReadFileLayered(filename, size, true);
        fs_reads.ticks += SDL_GetPerformanceCounter() - start;
        return file;
    }
    string_t buffer = MemAlloc(*size + 1);
    if (!buffer) return fprintf(stderr, "FS_ReadFile: out of memory for %s (%u bytes)\n", filename, *size), NULL;
    memcpy(buffer, data, *size), buffer[*size] = '\0';
    return buffer;
}

/* The first max bytes of what FS_ReadFile would answer (the overlay, then FS_OpenStream's search), without reading
 * or inflating the rest: the server needs only the chunks at the front of a model (#2167). *size is what came, less
 * than max only at the end of the file. */
handle_t FS_ReadFileHead(cstring_t filename, uint32_t max, uint32_t *size) {
    void const *data;
    fsStream_t file;
    string_t buffer;
    if (fs_overlay.read && fs_overlay.read(filename, &data, size, fs_overlay.user)) {
        *size = MIN(max, *size);
        if ((buffer = MemAlloc(*size + 1))) memcpy(buffer, data, *size), buffer[*size] = '\0';
        return buffer;
    }
    if (!FS_OpenStream(filename, &file)) return *size = 0, NULL;
    *size = MIN(max, file.size);
    if ((buffer = MemAlloc(*size + 1)) && FS_ReadStream(&file, 0, buffer, *size)) {
        buffer[*size] = '\0';
    } else {
        fprintf(stderr, "FS_ReadFileHead: cannot read the first %u bytes of %s\n", *size, filename);
        if (buffer) MemFree(buffer);
        buffer = NULL, *size = 0;
    }
    FS_CloseStream(&file);
    return buffer;
}

void FS_FreeFile(void *buf) {
    MemFree(buf);
}

/* FS_MmapFile: map a loose disk file read-only. Falls back to FS_ReadLooseFile
 * if mmap is unavailable (Windows) or the file only exists in an MPQ archive.
 * The returned pointer must be released with FS_MunmapFile, NOT FS_FreeFile.
 * Header layout: [size:uint32_t][fd:int][flags:uint32_t][padding][data...] so that
 * FS_MunmapFile can munmap/close without a side-channel. */
#if !defined(_WIN32) && !defined(__SWITCH__)
#define MMAP_HDR_SIZE  16   /* must be >= 4+4+4 and page-aligned-friendly */
void *FS_MmapFile(cstring_t filename, uint32_t *out_size) {
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];
        int fd;
        struct stat st;
        void *base;
        uint8_t *hdr;

        if (!gameDirs[i][0]) continue;
        FS_MakeDiskPath(gameDirs[i], filename, path, sizeof(path));
        fd = open(path, O_RDONLY);
        if (fd < 0) continue;
        if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); continue; }

        base = mmap(NULL, (size_t)st.st_size + MMAP_HDR_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base == MAP_FAILED) { close(fd); continue; }

        /* mmap the actual file data into the region just after the header */
        hdr = (uint8_t *)base;
        if (mmap(hdr + MMAP_HDR_SIZE, (size_t)st.st_size, PROT_READ, MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED) {
            munmap(base, (size_t)st.st_size + MMAP_HDR_SIZE);
            close(fd);
            continue;
        }
        close(fd);
        *(uint32_t *)(hdr + 0) = (uint32_t)st.st_size;
        *(int *)  (hdr + 4) = -1;   /* fd already closed */
        *(uint32_t *)(hdr + 8) = 1;    /* mmap flag */
        if (out_size) *out_size = (uint32_t)st.st_size;
        return hdr + MMAP_HDR_SIZE;
    }
    /* File not found loose — fall back to heap read (e.g. from MPQ) */
    return FS_ReadLooseFile(filename, out_size, 0);
}

void FS_MunmapFile(void *ptr) {
    uint8_t *hdr;
    uint32_t sz;
    uint32_t flags;

    if (!ptr) return;
    hdr = (uint8_t *)ptr - MMAP_HDR_SIZE;
    sz    = *(uint32_t *)(hdr + 0);
    flags = *(uint32_t *)(hdr + 8);
    if (flags & 1)
        munmap(hdr, (size_t)sz + MMAP_HDR_SIZE);
    else
        MemFree(ptr);
}
#else
/* Windows and Horizon: a heap read. */
void *FS_MmapFile(cstring_t filename, uint32_t *out_size) {
    return FS_ReadLooseFile(filename, out_size, 0);
}
void FS_MunmapFile(void *ptr) { MemFree(ptr); }
#endif

/* Read every copy of 'filename' across all loaded archives, lowest priority
 * first (so later calls override earlier ones when merging key=value data).
 * The optional priority archive is invoked last. callback receives a
 * NUL-terminated buffer + its byte length; it must NOT free the buffer — the
 * caller owns it and frees after the callback returns. */
void FS_ReadFileAll(cstring_t filename, void (*callback)(handle_t buf, uint32_t size, void *ud), void *ud) {
    handle_t layers[MAX_ARCHIVES + 2];
    uint32_t count = 0;
    if (!filename || !*filename || !callback) return;
    /* Pick the layers under fs_lock, read them without it: a callback may take other locks (sheet pools) that are
     * taken before fs_lock elsewhere. */
    Sys_MutexLock(&fs_lock);
    for (int i = 0; i < MAX_ARCHIVES; i++) {
        if (archives[i] && FS_ArchiveFileVisible(archiveNames[i], filename)) layers[count++] = archives[i];
    }
    if (container_archive) layers[count++] = container_archive;
    if (priority_archive) layers[count++] = priority_archive;
    Sys_MutexUnlock(&fs_lock);
    FOR_LOOP(i, count) {
        handle_t file;
        if (!SFileOpenFileEx(layers[i], filename, SFILE_OPEN_FROM_MPQ, &file)) continue;
        uint32_t sz = SFileGetFileSize(file, NULL);
        string_t buf = MemAlloc(sz + 1);
        SFileReadFile(file, buf, sz, NULL, NULL);
        buf[sz] = '\0';
        SFileCloseFile(file);
        callback(buf, sz, ud);
        MemFree(buf);
    }
}

static bool FS_FindAdvance(fsFind_t *find, sfileFindData_t *findData) {
    if (find && findData && find->looseIndex < find->looseCount) {
        cstring_t name = find->looseFiles[find->looseIndex++];

        memset(findData, 0, sizeof(*findData));
        snprintf(findData->cFileName, sizeof(findData->cFileName), "%s", name);
        findData->szPlainName = findData->cFileName;
        return true;
    }
    while (find && find->archiveIndex < MAX_ARCHIVES) {
        while (find->current && SFileFindNextFile(find->current, findData)) {
            if (FS_ArchiveFileVisible(archiveNames[find->archiveIndex], findData->cFileName)) {
                return true;
            }
        }
        if (find->current) {
            SFileFindClose(find->current);
            find->current = NULL;
        }
        find->archiveIndex++;
        while (find->archiveIndex < MAX_ARCHIVES && !archives[find->archiveIndex]) {
            find->archiveIndex++;
        }
        if (find->archiveIndex < MAX_ARCHIVES) {
            find->current = SFileFindFirstFile(archives[find->archiveIndex], find->mask, findData, NULL);
            if (find->current &&
                FS_ArchiveFileVisible(archiveNames[find->archiveIndex], findData->cFileName)) {
                return true;
            }
        }
    }
    return false;
}

/* Each call takes fs_lock for itself; the search path only changes while the server runs on the main thread. */
static handle_t FS_FindFirstFileLocked(cstring_t mask, sfileFindData_t *findData) {
    fsFind_t *find;

    if (!mask || !*mask || !findData) {
        return NULL;
    }

    find = calloc(1, sizeof(*find));
    if (!find) {
        return NULL;
    }
    snprintf(find->mask, sizeof(find->mask), "%s", mask);
    cstring_t looseRoot = (!strncasecmp(mask, "Maps\\", 5) || !strncasecmp(mask, "Maps/", 5)) ? "Maps" : "";
    FOR_LOOP(i, MAX_GAME_DIRS) {
        if (gameDirs[i][0]) {
            FS_FindCollectLooseDir(find, gameDirs[i], looseRoot);
        }
    }
    find->archiveIndex = 0;
    while (find->archiveIndex < MAX_ARCHIVES && !archives[find->archiveIndex]) {
        find->archiveIndex++;
    }
    if (find->archiveIndex < MAX_ARCHIVES) {
        find->current = SFileFindFirstFile(archives[find->archiveIndex], find->mask, findData, NULL);
        if (find->current &&
            FS_ArchiveFileVisible(archiveNames[find->archiveIndex], findData->cFileName)) {
            return find;
        }
    }
    if (FS_FindAdvance(find, findData)) {
        return find;
    }
    free(find->looseFiles);
    free(find);
    return NULL;
}

handle_t FS_FindFirstFile(cstring_t mask, sfileFindData_t *findData) {
    handle_t find;
    Sys_MutexLock(&fs_lock);
    find = FS_FindFirstFileLocked(mask, findData);
    Sys_MutexUnlock(&fs_lock);
    return find;
}

bool FS_FindNextFile(handle_t handle, sfileFindData_t *findData) {
    bool found;
    Sys_MutexLock(&fs_lock);
    found = FS_FindAdvance(handle, findData);
    Sys_MutexUnlock(&fs_lock);
    return found;
}

bool FS_FindClose(handle_t handle) {
    fsFind_t *find = handle;

    if (find) {
        if (find->current) {
            SFileFindClose(find->current);
        }
        free(find->looseFiles);
        free(find);
    }
    return true;
}

/* The folders loose files are read from (data folders, then <home>), into out; returns how many. */
uint32_t FS_GameDirectories(PATHSTR *out, uint32_t max) {
    uint32_t n = 0;
    FOR_LOOP(i, MAX_GAME_DIRS)
        if (gameDirs[i][0] && n < max) strlcpy(out[n++], gameDirs[i], sizeof(PATHSTR));
    return n;
}

/* The user's Maps folder (<home>/Maps, with Maps/Download for maps received from a LAN host) is searched after the
 * data folders, like Warcraft III's Documents\Warcraft III\Maps. */
void FS_AddUserMapsDirectory(void) {
    PATHSTR dir;

    if (!fs_home_dir[0]) return;
    if (snprintf(dir, sizeof(dir), "%s/Maps/Download", fs_home_dir) >= (int)sizeof(dir)) return;
    FS_CreateDirectoryPath(dir);
    FS_AddGameDirectory(fs_home_dir);
}

/* A received map keeps the host's relative path ("Maps\Download\x.w3x"); only plain map names below Maps qualify. */
bool FS_UserMapPathValid(cstring_t path) {
    if (!path || strncasecmp(path, "Maps", 4) || (path[4] != '\\' && path[4] != '/')) return false;
    if (strlen(path) >= MAX_PATHLEN - 32 || strstr(path, "..") || !FS_IsMapPath(path)) return false;
    for (cstring_t p = path; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || strchr(":*?\"<>|", c)) return false;
    }
    return true;
}

/* A received map's disk paths, <home>/<path> and its .part file; false for a path FS_UserMapPathValid refuses. */
static bool FS_UserMapFiles(cstring_t path, string_t file, string_t part) {
    PATHSTR rel;
    if (!fs_home_dir[0] || !FS_UserMapPathValid(path)) return false;
    snprintf(rel, sizeof(rel), "%s", path);
    for (string_t p = rel; *p; p++)
        if (*p == '\\') *p = '/';
    return snprintf(file, MAX_PATHLEN, "%s/%s", fs_home_dir, rel) < MAX_PATHLEN &&
           snprintf(part, MAX_PATHLEN, "%s.part", file) < MAX_PATHLEN;
}

/* Normalize an optional subfolder relative to Maps (stripping leading "Maps/" and edge slashes); false on traversal or invalid chars. */
static bool FS_CleanMapsSubdir(cstring_t subdir, string_t out, uint32_t out_size) {
    PATHSTR tmp;
    string_t s = tmp;
    if (!out || !out_size) return false;
    out[0] = '\0';
    if (!subdir || !subdir[0]) return true;
    if (snprintf(tmp, sizeof(tmp), "%s", subdir) >= (int)sizeof(tmp)) return false;
    for (string_t p = tmp; *p; p++)
        if (*p == '\\') *p = '/';
    while (*s == '/') s++;
    if (!strncasecmp(s, "Maps", 4) && (s[4] == '/' || s[4] == '\0')) {
        s += 4;
        while (*s == '/') s++;
    }
    size_t len = strlen(s);
    while (len && s[len - 1] == '/') s[--len] = '\0';
    if (!len) return true;
    if (strstr(s, "..")) return false;
    for (cstring_t p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || strchr(":*?\"<>|", c)) return false;
    }
    return snprintf(out, out_size, "%s", s) < (int)out_size;
}

bool FS_UserMapsFolder(cstring_t subdir, string_t out, uint32_t out_size) {
    PATHSTR clean;
    if (!fs_home_dir[0] || !out || !out_size || !FS_CleanMapsSubdir(subdir, clean, sizeof(clean))) return false;
    int const n = clean[0]
        ? snprintf(out, out_size, "%s/Maps/%s", fs_home_dir, clean)
        : snprintf(out, out_size, "%s/Maps", fs_home_dir);
    return n > 0 && n < (int)out_size && FS_CreateDirectoryPath(out);
}

bool FS_PathToFileURL(cstring_t path, string_t out, uint32_t out_size) {
    static char const hex[] = "0123456789ABCDEF";
    if (!path || !path[0] || !out || out_size < 9) return false;
    uint32_t n = (uint32_t)snprintf(out, out_size, "file://");
    if (path[0] != '/' && path[0] != '\\') {
        if (n + 1 >= out_size) return false;
        out[n++] = '/';
    }
    for (size_t i = 0; path[i]; i++) {
        unsigned char c = (unsigned char)(path[i] == '\\' ? '/' : path[i]);
        bool const drive = i == 1 && c == ':' && isalpha((unsigned char)path[0]);
        bool const plain = isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || c == '/' || drive;
        if (plain) {
            if (n + 1 >= out_size) return false;
            out[n++] = (char)c;
        } else {
            if (n + 3 >= out_size) return false;
            out[n++] = '%', out[n++] = hex[c >> 4], out[n++] = hex[c & 15];
        }
    }
    out[n] = '\0';
    return true;
}

#define FS_MAP_HEADER_BYTES 512 // bytes; the HM3W header before a map's or campaign's MPQ: 'HM3W', 4 unused, the name
#define FS_MAP_HEADER_NAME 8 // bytes; where the header's NUL-terminated name starts

bool FS_MapHeaderName(cstring_t name, string_t out, uint32_t out_size) {
    char head[FS_MAP_HEADER_BYTES + 1] = { 0 };
    fsStream_t stream;
    uint32_t magic;
    bool ok;

    out[0] = '\0';
    if (!FS_OpenStream(name, &stream)) return false;
    ok = stream.size > FS_MAP_HEADER_NAME && FS_ReadStream(&stream, 0, head, MIN(stream.size, FS_MAP_HEADER_BYTES));
    FS_CloseStream(&stream);
    memcpy(&magic, head, sizeof(magic));
    if (!ok || magic != (uint32_t)MAKEFOURCC('H', 'M', '3', 'W')) return false;
    snprintf(out, out_size, "%s", head + FS_MAP_HEADER_NAME); /* a longer name is cut to the list's row */
    return true;
}

bool FS_IsMapHeader(cstring_t disk_path) {
    uint32_t magic = 0;
    FILE *f = disk_path ? fopen(disk_path, "rb") : NULL;
    if (!f) return false;
    bool const ok = fread(&magic, 1, sizeof(magic), f) == sizeof(magic);
    fclose(f);
    return ok && (magic == (uint32_t)MAKEFOURCC('H', 'M', '3', 'W') || magic == (uint32_t)MAKEFOURCC('M', 'P', 'Q', 0x1a));
}

/* Streaming byte-for-byte comparison for map deduplication without loading large maps into RAM. */
static bool FS_FilesEqual(cstring_t a, cstring_t b) {
    enum { FS_EQ_CHUNK = 16384 };
    struct stat sa, sb;
    if (stat(a, &sa) || stat(b, &sb) || !S_ISREG(sa.st_mode) || !S_ISREG(sb.st_mode) || sa.st_size != sb.st_size) return false;
    FILE *fa = fopen(a, "rb"), *fb = fa ? fopen(b, "rb") : NULL;
    if (!fa || !fb) {
        if (fa) fclose(fa);
        if (fb) fclose(fb);
        return false;
    }
    uint8_t ba[FS_EQ_CHUNK], bb[FS_EQ_CHUNK];
    bool eq = true;
    for (size_t na, nb; (na = fread(ba, 1, sizeof(ba), fa)) > 0;) {
        nb = fread(bb, 1, sizeof(bb), fb);
        if (na != nb || memcmp(ba, bb, na)) {
            eq = false;
            break;
        }
    }
    eq = eq && !ferror(fa) && !ferror(fb) && fread(bb, 1, 1, fb) == 0;
    fclose(fa), fclose(fb);
    return eq;
}

/* Recognize when a dropped disk path already resides inside one of the active game Maps directories. */
static bool FS_MatchExistingMapPath(cstring_t src_disk_path, string_t out_rel, uint32_t out_size) {
    PATHSTR norm_src;
    if (snprintf(norm_src, sizeof(norm_src), "%s", src_disk_path) >= (int)sizeof(norm_src)) return false;
    for (string_t p = norm_src; *p; p++)
        if (*p == '\\') *p = '/';
    FOR_LOOP(i, MAX_GAME_DIRS) {
        PATHSTR prefix;
        if (!gameDirs[i][0] || snprintf(prefix, sizeof(prefix), "%s/Maps/", gameDirs[i]) >= (int)sizeof(prefix)) continue;
        for (string_t p = prefix; *p; p++)
            if (*p == '\\') *p = '/';
        size_t const plen = strlen(prefix);
#ifdef _WIN32
        bool const match = !strncasecmp(norm_src, prefix, plen);
#else
        bool const match = !strncmp(norm_src, prefix, plen);
#endif
        if (!match) continue;
        PATHSTR rel;
        if (snprintf(rel, sizeof(rel), "Maps\\%s", norm_src + plen) >= (int)sizeof(rel)) continue;
        for (string_t p = rel; *p; p++)
            if (*p == '/') *p = '\\';
        if (FS_UserMapPathValid(rel) && snprintf(out_rel, out_size, "%s", rel) < (int)out_size) return true;
    }
    return false;
}

/* Sanitize a filename to a valid stem + .w3m/.w3x extension accepted by FS_UserMapPathValid. */
static bool FS_CleanMapBaseName(cstring_t base, string_t stem, uint32_t stem_size, string_t ext, uint32_t ext_size) {
    cstring_t const dot = base ? strrchr(base, '.') : NULL;
    if (!dot || (strcasecmp(dot, ".w3m") && strcasecmp(dot, ".w3x"))) return false;
    if (snprintf(ext, ext_size, "%s", dot) >= (int)ext_size) return false;
    uint32_t n = 0;
    for (cstring_t p = base; p < dot && n + 1 < stem_size; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 32 || strchr("\\/:*?\"<>|", c)) continue;
        stem[n++] = (char)c;
    }
    while (n && (stem[n - 1] == ' ' || stem[n - 1] == '.')) n--;
    stem[n] = '\0';
    if (!n || strstr(stem, "..")) return false;
    return true;
}

bool FS_ImportUserMap(cstring_t src_disk_path, cstring_t subdir, string_t out_rel_path, uint32_t out_size) {
    enum { FS_IMPORT_CHUNK = 16384, FS_IMPORT_MAX_SUFFIX = 99 };
    struct stat st;
    PATHSTR clean_sub, stem, rel, disk;
    char ext[8];
    if (!src_disk_path || !src_disk_path[0] || !out_rel_path || !out_size) return false;
    if (!FS_IsMapPath(src_disk_path) || stat(src_disk_path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    if (!FS_IsMapHeader(src_disk_path)) return false;
    if (FS_MatchExistingMapPath(src_disk_path, out_rel_path, out_size)) return true;
    if (!fs_home_dir[0] || !FS_CleanMapsSubdir(subdir, clean_sub, sizeof(clean_sub))) return false;
    for (string_t p = clean_sub; *p; p++)
        if (*p == '/') *p = '\\';
    if (!FS_CleanMapBaseName(FS_BaseName(src_disk_path), stem, sizeof(stem), ext, sizeof(ext))) return false;
    bool chosen = false;
    for (int suffix = 1; suffix <= FS_IMPORT_MAX_SUFFIX; suffix++) {
        int const n = suffix == 1
            ? (clean_sub[0] ? snprintf(rel, sizeof(rel), "Maps\\%s\\%s%s", clean_sub, stem, ext)
                            : snprintf(rel, sizeof(rel), "Maps\\%s%s", stem, ext))
            : (clean_sub[0] ? snprintf(rel, sizeof(rel), "Maps\\%s\\%s (%d)%s", clean_sub, stem, suffix, ext)
                            : snprintf(rel, sizeof(rel), "Maps\\%s (%d)%s", stem, suffix, ext));
        if (n <= 0 || n >= (int)sizeof(rel) || !FS_UserMapPathValid(rel)) return false;
        PATHSTR part;
        if (!FS_UserMapFiles(rel, disk, part)) return false;
        struct stat dst;
        if (stat(disk, &dst) != 0) {
            chosen = true;
            break;
        }
        if (FS_FilesEqual(src_disk_path, disk)) return snprintf(out_rel_path, out_size, "%s", rel) < (int)out_size;
    }
    if (!chosen) return false;
    FILE *in = fopen(src_disk_path, "rb"), *out = in ? FS_CreateUserMap(rel) : NULL;
    if (!in || !out) {
        if (in) fclose(in);
        if (out) FS_CloseUserMap(rel, out, false);
        return false;
    }
    uint8_t buf[FS_IMPORT_CHUNK];
    bool ok = true;
    for (size_t got; (got = fread(buf, 1, sizeof(buf), in)) > 0;)
        if (fwrite(buf, 1, got, out) != got) {
            ok = false;
            break;
        }
    ok = ok && !ferror(in);
    fclose(in);
    return FS_CloseUserMap(rel, out, ok) && snprintf(out_rel_path, out_size, "%s", rel) < (int)out_size;
}

/* <home>/<path> for a user map path, with its folders created: where the editor saves a map (docs/editor.md). */
bool FS_UserMapDiskPath(cstring_t path, string_t out, uint32_t out_size) {
    PATHSTR file, part;
    string_t slash;
    if (!FS_UserMapFiles(path, file, part) || snprintf(out, out_size, "%s", file) >= (int)out_size) return false;
    if ((slash = strrchr(file, '/'))) *slash = '\0', FS_CreateDirectoryPath(file);
    return true;
}

/* The LAN map transfer writes each piece as it arrives: a map of hundreds of MB is never held in memory. This used
 * to be FS_WriteUserMap, which took the whole map as one buffer. */
FILE *FS_CreatePartFile(cstring_t path) {
    PATHSTR part;
    if (snprintf(part, sizeof(part), "%s.part", path) >= (int)sizeof(part)) return NULL;
    /* Discard stale partial downloads without ever opening a link to a player's other files for writing. */
    if (!FS_PlainEntry(part, false) || (remove(part) && errno != ENOENT)) return NULL;
    /* The Windows CRT used by MINGW64 rejects "wbx". Create exclusively on the descriptor, then
     * wrap that same descriptor so a link inserted after remove cannot redirect the transfer. */
#ifdef _WIN32
    int fd = _open(part, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) return NULL;
    FILE *file = _fdopen(fd, "wb");
    if (!file) _close(fd);
#else
    int fd = open(part, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) return NULL;
    FILE *file = fdopen(fd, "wb");
    if (!file) close(fd);
#endif
    if (!file) remove(part);
    return file;
}

bool FS_ClosePartFile(cstring_t path, FILE *file, bool keep) {
    PATHSTR part;
    bool const named = snprintf(part, sizeof(part), "%s.part", path) < (int)sizeof(part);
    keep = fclose(file) == 0 && keep && named;
    if (keep) remove(path); /* rename does not replace an existing file on Windows */
    if (keep && !rename(part, path)) return true;
    if (named) remove(part);
    return false;
}

FILE *FS_CreateUserMap(cstring_t path) {
    PATHSTR file, part;
    string_t slash;
    if (!FS_UserMapFiles(path, file, part)) return NULL;
    if ((slash = strrchr(file, '/'))) *slash = '\0', FS_CreateDirectoryPath(file), *slash = '/';
    return FS_CreatePartFile(file);
}

bool FS_CloseUserMap(cstring_t path, FILE *part, bool keep) {
    PATHSTR file, name;
    if (FS_UserMapFiles(path, file, name)) return FS_ClosePartFile(file, part, keep);
    fclose(part);
    return false;
}

/* An empty archive member that a map archive placed over a real file counts as absent, as in FS_ReadFileLayered. */
bool FS_OpenStream(cstring_t name, fsStream_t *out) {
    *out = (fsStream_t){ 0 };
    Sys_MutexLock(&fs_lock);
    out->member = FS_OpenFileLayered(name, true);
    if (out->member && !SFileGetFileSize(out->member, NULL) && priority_archive)
        FS_CloseFile(out->member), out->member = FS_OpenFileLayered(name, false);
    Sys_MutexUnlock(&fs_lock);
    if (out->member) return out->size = SFileGetFileSize(out->member, NULL), true;
    FOR_LOOP(i, MAX_GAME_DIRS) {
        char path[MAX_PATHLEN * 2];
        long size;
        if (!gameDirs[i][0]) continue;
        FS_MakeDiskPath(gameDirs[i], name, path, sizeof(path));
        if (!(out->disk = fopen(path, "rb"))) continue;
        size = fseek(out->disk, 0, SEEK_END) ? -1 : ftell(out->disk);
        if (size >= 0 && (unsigned long)size <= UINT32_MAX) return out->size = (uint32_t)size, true;
        fprintf(stderr, "FS_OpenStream: cannot take the size of %s (%ld)\n", path, size);
        fclose(out->disk), out->disk = NULL;
    }
    return false;
}

bool FS_ReadStream(fsStream_t *stream, uint32_t offset, void *buf, uint32_t len) {
    uint32_t got = 0;
    if (offset > stream->size || len > stream->size - offset) return false;
    if (stream->member)
        return SFileSetFilePointer(stream->member, (int32_t)offset, NULL, FILE_BEGIN) == offset &&
               (!len || SFileReadFile(stream->member, buf, len, &got, NULL)) && got == len;
    return !fseek(stream->disk, (long)offset, SEEK_SET) && fread(buf, 1, len, stream->disk) == len;
}

bool FS_CrcStream(fsStream_t *stream, uint32_t *crc) {
    enum { FS_CRC_CHUNK = 65536 };
    uint8_t *buf = malloc(FS_CRC_CHUNK);
    uint32_t at = 0, len;
    *crc = (uint32_t)crc32(0, NULL, 0);
    for (; buf && at < stream->size; at += len) {
        len = MIN(FS_CRC_CHUNK, stream->size - at);
        if (!FS_ReadStream(stream, at, buf, len)) break;
        *crc = (uint32_t)crc32(*crc, buf, len);
    }
    bool const ok = buf && at == stream->size;
    free(buf);
    return ok;
}

void FS_CloseStream(fsStream_t *stream) {
    if (stream->member) FS_CloseFile(stream->member);
    if (stream->disk) fclose(stream->disk);
    *stream = (fsStream_t){ 0 };
}

uint32_t FS_ListMaps(fsMapListFunc_t func, void *userData) {
    PATHSTR *maps;
    sfileFindData_t findData;
    handle_t handle;
    uint32_t count = 0;

    maps = calloc(MAX_FS_MAPS, sizeof(*maps));
    if (!maps) {
        return 0;
    }
    handle = FS_FindFirstFile("Maps\\*", &findData);
    while (handle && count < MAX_FS_MAPS) {
        PATHSTR path;

        FS_NormalizePath(findData.cFileName, path, sizeof(path));
        if (FS_IsMapPath(path) && !FS_MapListHas(maps, count, path)) {
            snprintf(maps[count++], sizeof(maps[count]), "%s", path);
        }
        if (!FS_FindNextFile(handle, &findData)) {
            break;
        }
    }
    if (handle) {
        FS_FindClose(handle);
    }
    Sys_MutexLock(&fs_lock);
    FOR_LOOP(i, num_map_archive_sources) {
        if (count < MAX_FS_MAPS) FS_ListArchiveMapSource(map_archive_sources + i, maps, &count);
    }
    Sys_MutexUnlock(&fs_lock);
    qsort(maps, count, sizeof(maps[0]), FS_CompareMapPaths);
    if (func) {
        FOR_LOOP(i, count) {
            func(maps[i], userData);
        }
    }
    free(maps);
    return count;
}

typedef struct {
    cstring_t name;
    string_t out;
    uint32_t out_size;
    uint32_t matches;
} fsMapResolveState_t;

static void FS_ResolveMapPathCallback(cstring_t path, void *userData) {
    fsMapResolveState_t *resolve = userData;

    if (!resolve || !FS_MapBaseEquals(path, resolve->name)) {
        return;
    }
    if (resolve->matches == 0 && resolve->out && resolve->out_size > 0) {
        snprintf(resolve->out, resolve->out_size, "%s", path);
    }
    resolve->matches++;
}

fsMapResolve_t FS_ResolveMapPath(cstring_t name, string_t out, uint32_t out_size) {
    fsMapResolveState_t resolve;
    PATHSTR normalized;

    if (out && out_size > 0) {
        out[0] = '\0';
    }
    if (!name || !*name) {
        return FS_MAP_RESOLVE_NOT_FOUND;
    }
    if (FS_IsExplicitMapPath(name)) {
        FS_NormalizePath(name, normalized, sizeof(normalized));
        if (out && out_size > 0) {
            snprintf(out, out_size, "%s", normalized);
        }
        return FS_FileExists(normalized) ? FS_MAP_RESOLVE_OK : FS_MAP_RESOLVE_NOT_FOUND;
    }

    memset(&resolve, 0, sizeof(resolve));
    resolve.name = name;
    resolve.out = out;
    resolve.out_size = out_size;
    FS_ListMaps(FS_ResolveMapPathCallback, &resolve);
    if (resolve.matches == 1) {
        return FS_MAP_RESOLVE_OK;
    }
    if (resolve.matches > 1) {
        return FS_MAP_RESOLVE_AMBIGUOUS;
    }
    return FS_MAP_RESOLVE_NOT_FOUND;
}

bool FS_ExtractFile(cstring_t toExtract, cstring_t extracted) {
    bool found = false;
    Sys_MutexLock(&fs_lock);
    FOR_LOOP(i, MAX_ARCHIVES) {
        if ((found = SFileExtractFile(archives[i], toExtract, extracted, 0)))
            break;
    }
    Sys_MutexUnlock(&fs_lock);
    return found;
}

void FS_Init(void) {
    PATHSTR gameDir;

    /* Project-owned loose assets stay separate from authoritative game
     * archives.  Per-game defaults (share/<game>/) take precedence over the
     * engine-wide share/ root, mirroring ioquake3's fs_basepath/fs_game. */
    if (snprintf(gameDir, sizeof(gameDir), "%s/%s", FS_BasePath(), BZ_GAME) < (int)sizeof(gameDir))
        FS_AddGameDirectory(gameDir);
    else
        fprintf(stderr, "FS_Init: game directory path is too long: %s\n", FS_BasePath());
    FS_AddGameDirectory(FS_BasePath());
}

void FS_Shutdown(void) {
    FS_SetMapContainer(NULL);
    Sys_MutexLock(&fs_lock);
    priority_archive = NULL;
    memset(map_archive_sources, 0, sizeof(map_archive_sources));
    num_map_archive_sources = 0;
    FOR_LOOP(i, MAX_ARCHIVES) {
        SFileCloseArchive(archives[i]);
        archives[i] = NULL;
        archiveNames[i][0] = '\0';
    }
    Sys_MutexUnlock(&fs_lock);
    FOR_LOOP(i, MAX_GAME_DIRS) {
        gameDirs[i][0] = '\0';
    }
}

BOMStatus PF_TextRemoveBom(string_t buffer) {
    unsigned char utf8_bom[] = { 0xEF, 0xBB, 0xBF };
    unsigned char utf16le_bom[] = { 0xFF, 0xFE };
    unsigned char utf16be_bom[] = { 0xFE, 0xFF };

    if (!buffer) {
        return INVALID_BOM;
    }
    size_t len = strlen(buffer);
    if (len >= 3 && memcmp(buffer, utf8_bom, 3) == 0) {
        memmove(buffer, buffer + 3, len - 3 + 1);
        return UTF8_BOM_FOUND;
    } else if (len >= 2 && memcmp(buffer, utf16le_bom, 2) == 0) {
        memmove(buffer, buffer + 2, len - 2 + 1);
        return UTF16LE_BOM_FOUND;
    } else if (len >= 2 && memcmp(buffer, utf16be_bom, 2) == 0) {
        memmove(buffer, buffer + 2, len - 2 + 1);
        return UTF16BE_BOM_FOUND;
    }
    return NO_BOM;
}

handle_t MemAlloc(long size) {
    handle_t mem = calloc(1, size > 0 ? (size_t)size : 1);
    if (!mem) fprintf(stderr, "out of memory for %ld bytes\n", size); /* the log names it, whatever comes of it */
    return mem;
}

void MemFree(handle_t mem) {
//    printf("Free %llx\n", mem);
    free(mem);
}

/* What a quit and a fatal error both take down. A fatal error leaves the user's config as it is: the state it would
 * write is what just failed. */
static void Com_Shutdown(bool config) {
    Com_ServerWorkerShutdown();
    if (!Cvar_Integer("dedicated", 0)) {
        /* Frame-limited runs are diagnostics; writing them would persist command-line cvars into the user config. */
        if (config && Cvar_Integer("com_frame_limit", 0) <= 0)
            Cvar_WriteConfig(Cvar_String("config", ""));
        CL_Shutdown();
    }
    SV_Shutdown();
    NET_Shutdown();
    FS_Shutdown();
}

void Com_Quit(void) {
    Com_Shutdown(true);
    Sys_Quit();
}

/* Quake 2 ends a line over MAX_NUM_ARGVS with Com_Error(ERR_FATAL), which never returns there. This engine's
 * Com_Error prints and returns, so the check fell through and copied every argument past the 65th on beyond com_argv,
 * into the filesystem's archive table, and a scripted run crashed there a moment later. Refuse the line before
 * writing anything instead: false with the reason on stderr, and Com_Init exits with a failure status. */
bool COM_InitArgv(int argc, cstring_t *argv) {
    int i;

    if (argc > MAX_NUM_ARGVS) {
        fprintf(stderr, "too many arguments: %d, at most %d; +exec a config file for longer scripts\n", argc, MAX_NUM_ARGVS);
        return false;
    }
    com_argc = argc;
    for (i = 0; i < argc; i++) {
        if (!argv[i] || strlen(argv[i]) >= MAX_ARG_CHARS) {
            com_argv[i] = "";
        } else {
            com_argv[i] = argv[i];
        }
    }
    return true;
}

int COM_Argc(void) {
    return com_argc;
}

cstring_t COM_Argv(int arg) {
    if (arg < 0 || arg >= com_argc || !com_argv[arg]) {
        return "";
    }
    return com_argv[arg];
}

void COM_ClearArgv(int arg) {
    if (arg < 0 || arg >= com_argc || !com_argv[arg]) {
        return;
    }
    com_argv[arg] = "";
}

typedef struct {
    cstring_t name;
    uint32_t count;
} comMapMatchPrint_t;

static void Com_PrintMapCallback(cstring_t path, void *userData) {
    uint32_t *count = userData;

    fprintf(stderr, "%s\n", path);
    if (count) {
        (*count)++;
    }
}

static void Com_PrintMapMatchCallback(cstring_t path, void *userData) {
    comMapMatchPrint_t *matches = userData;

    if (!matches || !FS_MapBaseEquals(path, matches->name)) {
        return;
    }
    fprintf(stderr, "  %s\n", path);
    matches->count++;
}


bool Com_ResolveMapArgument(cstring_t arg, string_t out, uint32_t out_size) {
    fsMapResolve_t status;

    status = FS_ResolveMapPath(arg, out, out_size);
    if (status == FS_MAP_RESOLVE_OK) {
        return true;
    }
    if (status == FS_MAP_RESOLVE_AMBIGUOUS) {
        comMapMatchPrint_t matches = { arg, 0 };

        fprintf(stderr, "Map name \"%s\" is ambiguous:\n", arg);
        FS_ListMaps(Com_PrintMapMatchCallback, &matches);
        return false;
    }
    fprintf(stderr, "Can't find map %s\n", arg ? arg : "");
    fprintf(stderr, "Run \"maps\" to list available maps.\n");
    return false;
}


static void Com_Maps_f(void) {
    uint32_t count = 0;

    FS_ListMaps(Com_PrintMapCallback, &count);
    fprintf(stderr, "%u maps\n", count);
}

static void Com_Path_f(void) {
    fprintf(stderr, "Current search path:\n");
    FOR_LOOP(i, MAX_GAME_DIRS) {
        if (gameDirs[i][0]) {
            fprintf(stderr, "%s\n", gameDirs[i]);
        }
    }
    FOR_LOOP(i, MAX_ARCHIVES) {
        if (archives[i]) {
            fprintf(stderr, "%s\n", archiveNames[i]);
        }
    }
}

static bool Com_DirExtensionMatches(cstring_t path, cstring_t extension) {
    char dotted[64];

    if (!extension || !*extension) {
        return true;
    }
    if (*extension == '.') {
        return FS_PathHasExtension(path, extension);
    }
    if (snprintf(dotted, sizeof(dotted), ".%s", extension) >= (int)sizeof(dotted)) return false;
    return FS_PathHasExtension(path, dotted);
}

static void Com_Dir_f(void) {
    cstring_t path = Cmd_Argc() > 1 ? Cmd_Argv(1) : "*";
    cstring_t extension = Cmd_Argc() > 2 ? Cmd_Argv(2) : NULL;
    char mask[MAX_PATHLEN * 2];
    sfileFindData_t findData;
    handle_t handle;
    uint32_t count = 0;

    int written = strchr(path, '*') ? snprintf(mask, sizeof(mask), "%s", path)
                                    : snprintf(mask, sizeof(mask), "%s\\*", path);
    if (written < 0 || written >= (int)sizeof(mask)) {
        fprintf(stderr, "dir: path is too long\n");
        return;
    }
    handle = FS_FindFirstFile(mask, &findData);
    while (handle) {
        PATHSTR normalized;

        FS_NormalizePath(findData.cFileName, normalized, sizeof(normalized));
        if (Com_DirExtensionMatches(normalized, extension)) {
            fprintf(stderr, "%s\n", normalized);
            count++;
        }
        if (!FS_FindNextFile(handle, &findData)) {
            break;
        }
    }
    if (handle) {
        FS_FindClose(handle);
    }
    fprintf(stderr, "%u files\n", count);
}

static void Com_Map_f(void) {
    PATHSTR map;
    if (Cmd_Argc() < 2) { fprintf(stderr, "Usage: map <map>\n"); return; }
    if (!Com_ResolveMapArgument(Cmd_ArgsFrom(1), map, sizeof(map))) return;
    if (!Cvar_Integer("dedicated", 0)) {
        CL_SetGameplayBindings();
        CL_BeginLoadingMap(map);
    }
    SV_Map(map);
}

static void Com_LoadGame_f(void) {
    PATHSTR map, name;
    if (Cmd_Argc() != 2) { fprintf(stderr, "usage: load <name>\n"); return; }
    /* A copy: the loading screen lets go of held buttons, whose "-" commands take the arguments' place. */
    strlcpy(name, Cmd_Argv(1), sizeof(name));
    if (!SV_GetSaveMap(name, map, sizeof(map))) return;
    if (!Cvar_Integer("dedicated", 0)) {
        CL_SetGameplayBindings();
        /* Q2 CL_Changing_f: plaque + ca_connected. Do not CL_Connect; Q2 SV_Map
         * ends with reconnect, and an already-connected client only sends "new". */
        CL_BeginLoadingMap(map);
    }
    /* Q2: ReadServerFile/ReadGame, then SV_Map(..., loadgame) which SpawnEntities,
     * ClearWorld, ReadLevel, then reconnect. SV_LoadGame maps so JASS main()
     * rebuilds registries, then ReadGame immediately — before PrepRefresh/begin.
     * SV_Map already sent loopback client_connect (the reconnect). */
    if (SV_LoadGame(name, map) && !Cvar_Integer("dedicated", 0))
        CL_ControlGroupsLoad(name);
}

/* mpload <name>: a LAN lobby made from a multiplayer save starts it, at the countdown's last step (sv_lobby_load.c). */
static void Com_LoadMultiplayerGame_f(void) {
    saveLobby_t lobby;
    PATHSTR name;
    if (Cmd_Argc() != 2) { fprintf(stderr, "usage: mpload <name>\n"); return; }
    strlcpy(name, Cmd_Argv(1), sizeof(name)); /* a copy, as in Com_LoadGame_f */
    if (!SV_ReadMultiplayerSave(name, &lobby)) return;
    if (!Cvar_Integer("dedicated", 0)) {
        CL_SetGameplayBindings();
        CL_BeginLoadingMap(lobby.map);
    }
    if (!SV_LoadMultiplayerGame(name, lobby.map)) fprintf(stderr, "mpload: cannot load %s\n", name);
}

/* Run the in-engine test registry and exit with the failure count.  Tests are
 * compiled into the game module only when it is built with -DBZ_TESTS; in a
 * production build the registry is empty and this reports zero tests. */
static void Com_Test_f(void) {
    /* Tests execute commands too; Cmd_Argv storage changes while the registry is running. */
    static char pattern[1024];
    cstring_t arg = Cmd_Argc() > 1 ? Cmd_Argv(1) : "*";
    snprintf(pattern, sizeof(pattern), "%s", arg);
    int failures = Test_Run(pattern);
    Sys_Exit(failures ? 1 : 0);
}

/* The config files of a start, in the order of docs/architecture/runtime.md: the shipped defaults, the player's own
 * config.cfg, autoexec.cfg. */
void Com_ExecConfigs(void) {
    PATHSTR cfg;
    Key_BeginConfigs(), Cvar_BeginConfigs();
    /* Shipped game defaults (bindings, per-game cvars): share/<game>/config.cfg. */
    if (snprintf(cfg, sizeof(cfg), "%s/%s/config.cfg", FS_BasePath(), BZ_GAME) < (int)sizeof(cfg)) Cvar_LoadConfig(cfg);
    Cbuf_Execute();
    /* Writable user config (~/.local/share/<game>/config.cfg, or the
     * share/<game>/ copy when no writable home is available: that one is written whole, its defaults are not kept). */
    bool const own = strcmp(cfg, Cvar_String("config", "")) != 0;
    if (own) Key_KeepDefaults(), Cvar_KeepDefaults();
    Cvar_LoadConfig(Cvar_String("config", ""));
    Cbuf_Execute();
    if (own) Key_DropRetired(), Cvar_DropOldDefaults();
    FS_UserPath("autoexec.cfg", cfg, sizeof(cfg));
    Cvar_LoadConfig(cfg);
    Cbuf_Execute();
}

void Com_Init(int argc, cstring_t *argv) {
    if (!COM_InitArgv(argc, argv)) Sys_Exit(EXIT_FAILURE); /* before Cbuf, cvars or files start: none to shut down */
    Cbuf_Init();
    Cvar_Init();
    FS_SetSheetHost(&MAKE(sheetHost_t,
        .ReadFile = FS_ReadFile,
        .FreeFile = FS_FreeFile,
        .MemAlloc = MemAlloc,
        .MemFree = MemFree,
    ));
    Key_Init();
    Cmd_AddCommand("map", Com_Map_f);
    Cmd_AddCommand("load", Com_LoadGame_f);
    Cmd_AddCommand("mpload", Com_LoadMultiplayerGame_f);
    Cmd_AddCommand("maps", Com_Maps_f);
    Cmd_AddCommand("path", Com_Path_f);
    Cmd_AddCommand("dir", Com_Dir_f);
    Cmd_AddCommand("test", Com_Test_f);
#if defined(BZ_EOS) && defined(BZ_TESTS)
    Cmd_AddCommand("online_acceptance", Online_Acceptance_f);
#endif
#ifdef BZ_EOS
    /* the Internet list with canned rooms, for pictures and UI automation (OWW_UI_TEST, as click and type) */
    if (getenv("OWW_UI_TEST") && !strcmp(getenv("OWW_UI_TEST"), "1")) Cmd_AddCommand("online_fixture", Online_Fixture_f);
#endif
    Cvar_ApplyConfigCommandLine(argc, argv);
    Cbuf_AddEarlyCommands(false);
    Cbuf_Execute();
    FS_Init();
    Com_ExecConfigs();
    Cvar_Set("map", "");
    Cvar_Set("connect", "");
    Cvar_ApplyCommandLine(argc, argv);
    Cbuf_AddEarlyCommands(true);
    Cbuf_Execute();
    Cvar_EndConfig();
    /* Leave generic +commands queued until client/UI modules register commands. */
}

_Thread_local jmp_buf *com_abortframe;
_Thread_local char com_errormsg[MAXPRINTMSG];
_Thread_local bool com_fatalunwinds;

/* Quake 2's Com_Error: it never returns (common.h, docs/architecture/runtime.md#errors). It used to print and return
 * for every code, so callers ran on with the state they had just refused (SV_ClearWorld wrote through the NULL grid it
 * had reported), and its recursion guard stayed set after the first error, so every later one read as recursive. An
 * error while one is being handled here (the shutdown failing) ends the process at once, as Quake 2's does. */
void Com_Error(errorCode_t code, cstring_t fmt, ...) {
    static _Thread_local bool recursive;
    va_list argptr;

    if (recursive) {
        fprintf(stderr, "recursive error after: %s\n", com_errormsg);
        Sys_Exit(1);
    }
    recursive = true;
    va_start(argptr, fmt);
    vsnprintf(com_errormsg, sizeof(com_errormsg), fmt, argptr);
    va_end(argptr);
    fprintf(stderr, "********************\nERROR: %s\n********************\n", com_errormsg);
    if (com_abortframe && (code == ERR_DROP || com_fatalunwinds)) {
        recursive = false;
        longjmp(*com_abortframe, code + 1);
    }
    Com_Shutdown(false);
    Sys_Exit(1);
}
