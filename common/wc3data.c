/*
 * wc3data.c - find and check the player's Warcraft III files for the first-run setup (docs/first-run-setup.md).
 *
 * Only places where installers, Wine front ends and removable media put the game are probed, a few directory
 * levels deep each, so finding candidates is instant and never walks whole disks.
 */

#include "common/common.h"
#include "common/wc3data.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#if !defined(__ANDROID__) && !defined(__SWITCH__)
#include <glob.h> /* Bionic added glob(3) in API 28; Android uses WARCRAFT_III_PATH and app storage */
#endif
#include <limits.h>
#include <sys/stat.h>
#endif

#define WC3DATA_EXE_CHUNK 65536 // bytes; one read of Warcraft III.exe while looking for its version block
#define WC3DATA_MIN_MAJOR 1     // the oldest version that plays is 1.29 (issue #460): its major ...
#define WC3DATA_MIN_MINOR 29    // ... and minor number; 1.27 half-started in issue #460

/* Case-insensitive lookup inside one folder: CD and Wine installs use WAR3.MPQ, war3.mpq and War3.mpq alike.
 * Writes the full path of the match to `found` (when given). */
static bool WC3Data_FindEntry(cstring_t dir, cstring_t name, bool want_dir, string_t found, size_t found_size) {
#ifdef _WIN32
    char pattern[MAX_PATHLEN + 8];
    WIN32_FIND_DATAA find;
    HANDLE handle;
    bool ok;

    if (snprintf(pattern, sizeof(pattern), "%s\\%s", dir, name) >= (int)sizeof(pattern)) return false;
    handle = FindFirstFileA(pattern, &find);
    if (handle == INVALID_HANDLE_VALUE) return false;
    ok = want_dir == ((find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    if (ok && found) snprintf(found, found_size, "%s\\%s", dir, find.cFileName);
    FindClose(handle);
    return ok;
#else
    DIR *d = opendir(dir);
    struct dirent *entry;
    bool ok = false;

    if (!d) return false;
    while (!ok && (entry = readdir(d))) {
        char full[MAX_PATHLEN + 260];
        struct stat st;
        if (strcasecmp(entry->d_name, name)) continue;
        if (snprintf(full, sizeof(full), "%s/%s", dir, entry->d_name) >= (int)sizeof(full)) continue;
        ok = stat(full, &st) == 0 && (want_dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode));
        if (ok && found) snprintf(found, found_size, "%s", full);
    }
    closedir(d);
    return ok;
#endif
}

bool WC3Data_ArchivePath(cstring_t dir, cstring_t name, string_t out, size_t out_size) {
    return dir && name && WC3Data_FindEntry(dir, name, false, out, out_size);
}

static bool WC3Data_HasEntry(cstring_t dir, cstring_t name, bool want_dir) {
    return WC3Data_FindEntry(dir, name, want_dir, NULL, 0);
}

/* An MPQ header ("MPQ\x1A") at offset 0 or a 512-byte boundary, and a file at least as long as the archive the
 * header describes: a copy that stopped early is caught here, before the game fails halfway through loading. */
wc3MpqState_t WC3Data_CheckMpq(cstring_t dir, cstring_t name, uint32_t *have_mb, uint32_t *want_mb) {
    char path[MAX_PATHLEN + 260];
    uint8_t header[16];
    FILE *file;
    long size;
    wc3MpqState_t state = WC3_MPQ_NOT_MPQ;

    if (!WC3Data_FindEntry(dir, name, false, path, sizeof(path))) return WC3_MPQ_MISSING;
    if (!(file = fopen(path, "rb"))) return WC3_MPQ_NOT_MPQ;
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    for (long offset = 0; offset <= 8192 && offset + 16 <= size; offset += 512) {
        fseek(file, offset, SEEK_SET);
        if (fread(header, 1, sizeof(header), file) != sizeof(header) || memcmp(header, "MPQ\x1a", 4)) continue;
        uint32_t archive = (uint32_t)header[8] | ((uint32_t)header[9] << 8) | ((uint32_t)header[10] << 16) |
                           ((uint32_t)header[11] << 24);
        state = archive && (uint64_t)offset + archive > (uint64_t)size ? WC3_MPQ_TRUNCATED : WC3_MPQ_OK;
        if (have_mb) *have_mb = (uint32_t)(size >> 20);
        if (want_mb) *want_mb = (uint32_t)(((uint64_t)offset + archive) >> 20);
        break;
    }
    fclose(file);
    return state;
}

/* Battle.net writes .build.info: a "Name!TYPE:n|..." header, then one row per region; take the active row's Version. */
static void WC3Data_ReadVersion(cstring_t dir, string_t out, size_t out_size) {
    char path[MAX_PATHLEN + 16], header[1024], row[1024];
    int version_column = -1, column = 0;
    FILE *file;

    out[0] = '\0';
    if (snprintf(path, sizeof(path), "%s/.build.info", dir) >= (int)sizeof(path) || !(file = fopen(path, "r"))) return;
    if (fgets(header, sizeof(header), file)) {
        for (char *field = strtok(header, "|\r\n"); field; field = strtok(NULL, "|\r\n"), column++) {
            if (!strncmp(field, "Version!", 8)) version_column = column;
        }
    }
    while (version_column >= 0 && fgets(row, sizeof(row), file)) {
        char *cursor = row;
        for (column = 0; cursor && column < version_column; column++) {
            cursor = strchr(cursor, '|');
            if (cursor) cursor++;
        }
        if (!cursor) continue;
        size_t length = strcspn(cursor, "|\r\n");
        if (!length) continue;
        snprintf(out, out_size, "%.*s", (int)MIN(length, out_size - 1), cursor);
        break;
    }
    fclose(file);
}

static uint32_t WC3Data_U32(uint8_t const *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }

/* A copied folder has no .build.info, but every Warcraft III.exe since 1.28 carries its version in its resources:
 * a VS_FIXEDFILEINFO, found by its signature and struct version, then the file version as four 16-bit numbers
 * ("1.29.2.9231"). The 1.29.2 exe is 14 MB with the block near its end; it is read only when nothing else says. */
static void WC3Data_ReadExeVersion(cstring_t dir, string_t out, size_t out_size) {
    uint8_t buf[WC3DATA_EXE_CHUNK + 15];
    size_t have = 0, got;
    PATHSTR path;
    FILE *file;

    if (!WC3Data_FindEntry(dir, "Warcraft III.exe", false, path, sizeof(path)) || !(file = fopen(path, "rb"))) return;
    while ((got = fread(buf + have, 1, sizeof(buf) - have, file)) > 0) {
        have += got;
        for (size_t i = 0; i + 16 <= have; i++) {
            if (WC3Data_U32(buf + i) != 0xFEEF04BD || WC3Data_U32(buf + i + 4) != 0x00010000) continue;
            uint32_t const ms = WC3Data_U32(buf + i + 8), ls = WC3Data_U32(buf + i + 12);
            snprintf(out, out_size, "%u.%u.%u.%u", ms >> 16, ms & 0xffff, ls >> 16, ls & 0xffff);
            fclose(file);
            return;
        }
        memmove(buf, buf + have - MIN(have, 15), MIN(have, 15)); /* a block may straddle two reads */
        have = MIN(have, 15);
    }
    fclose(file);
}

/* "1.29.2.9232-legacy-tft" reads better as "1.29.2"; "1.27 or older" stays as it is. */
static void WC3Data_ShortVersion(cstring_t version, string_t out, size_t out_size) {
    char const *third_dot = version;
    for (int dots = 0; third_dot && dots < 3; dots++) third_dot = strchr(third_dot + (dots ? 1 : 0), '.');
    if (strchr(version, ' ') || !third_dot) snprintf(out, out_size, "%s", version);
    else snprintf(out, out_size, "%.*s", (int)(third_dot - version), version);
}

/* Open Work Work is built and checked against 1.29.2's data only: from a 1.27 folder (issue #460) Reign of Chaos
 * played only its campaign and The Frozen Throne did not start. An unknown version (bare archives) is let through. */
static bool WC3Data_TooOld(cstring_t version) {
    int major, minor;
    return sscanf(version, "%d.%d", &major, &minor) == 2 && (major < WC3DATA_MIN_MAJOR ||
                                                              (major == WC3DATA_MIN_MAJOR && minor < WC3DATA_MIN_MINOR));
}

bool WC3Data_Probe(cstring_t dir, wc3Data_t *out) {
    uint32_t have = 0, want = 0;
    wc3MpqState_t main_state, tft_state;

    memset(out, 0, sizeof(*out));
    if (!dir || !*dir) return false;
    snprintf(out->path, sizeof(out->path), "%s", dir);
    main_state = WC3Data_CheckMpq(dir, "War3.mpq", &have, &want);
    out->roc = main_state == WC3_MPQ_OK;
    if (main_state == WC3_MPQ_TRUNCATED)
        snprintf(out->problem, sizeof(out->problem), "War3.mpq is incomplete (%u of %u MB): copy the folder again.",
                 (unsigned)have, (unsigned)want);
    else if (main_state == WC3_MPQ_NOT_MPQ)
        snprintf(out->problem, sizeof(out->problem), "War3.mpq is damaged (no MPQ header): copy the folder again.");
    if (out->roc) {
        tft_state = WC3Data_CheckMpq(dir, "War3x.mpq", &have, &want);
        out->tft = tft_state == WC3_MPQ_OK && WC3Data_HasEntry(dir, "War3xLocal.mpq", false);
        if (tft_state == WC3_MPQ_TRUNCATED)
            snprintf(out->problem, sizeof(out->problem), "War3x.mpq is incomplete (%u of %u MB), so The Frozen "
                     "Throne is off.", (unsigned)have, (unsigned)want);
        else if (tft_state == WC3_MPQ_OK && !out->tft)
            snprintf(out->problem, sizeof(out->problem), "War3xLocal.mpq is missing, so The Frozen Throne is off.");
        out->localized = WC3Data_HasEntry(dir, "War3Local.mpq", false);
        if (!out->localized && !out->problem[0])
            snprintf(out->problem, sizeof(out->problem), "War3Local.mpq is missing: menus may show no text.");
    }
    out->old_patch = WC3Data_HasEntry(dir, "War3Patch.mpq", false);
    /* Reforged keeps CASC storage in Data/ (and _retail_/) instead of the classic MPQs this engine reads. */
    out->reforged = !out->roc && main_state == WC3_MPQ_MISSING &&
                    (WC3Data_HasEntry(dir, "_retail_", true) ||
                     (WC3Data_HasEntry(dir, ".build.info", false) && WC3Data_HasEntry(dir, "Data", true)));
    /* Battle.net's record first, then the exe's own; War3Patch.mpq only when neither says, since a 1.29.2 copied over
     * an old folder can keep one. */
    WC3Data_ReadVersion(dir, out->version, sizeof(out->version));
    if (!out->version[0] && out->roc) WC3Data_ReadExeVersion(dir, out->version, sizeof(out->version));
    if (!out->version[0] && out->old_patch) snprintf(out->version, sizeof(out->version), "1.27 or older");
    /* A Reforged storage holds both editions and one language (common/casc_reader.inc reads it). */
    if (out->reforged && WC3Data_HasEntry(dir, ".build.info", false) && WC3Data_HasEntry(dir, "Data", true))
        out->roc = out->tft = out->localized = true;
    if (out->roc && (out->too_old = WC3Data_TooOld(out->version))) {
        char version[32];
        WC3Data_ShortVersion(out->version, version, sizeof(version));
        snprintf(out->problem, sizeof(out->problem), "Warcraft III %s is too old: Open Work Work needs 1.29.2. In "
                 "Battle.net, install Warcraft III (Legacy) and choose its folder.", version);
        out->roc = out->tft = false;
    }
    return out->roc;
}

void WC3Data_Describe(wc3Data_t const *data, string_t out, size_t out_size) {
    char version[48] = "", bare[32];

    WC3Data_ShortVersion(data->version, bare, sizeof(bare));
    if (bare[0]) snprintf(version, sizeof(version), " (%s)", bare);
    if (data->reforged && data->roc) snprintf(out, out_size, "Warcraft III: Reforged%s", version);
    else if (data->reforged) snprintf(out, out_size, "Incomplete Warcraft III: Reforged files%s", version);
    else if (data->too_old) snprintf(out, out_size, "Warcraft III %s: too old, 1.29.2 needed", bare);
    else if (!data->roc && data->problem[0]) snprintf(out, out_size, "Damaged Warcraft III files");
    else if (data->tft) snprintf(out, out_size, "Reign of Chaos + The Frozen Throne%s", version);
    else if (data->roc) snprintf(out, out_size, "Reign of Chaos%s", version);
    else snprintf(out, out_size, "No Warcraft III game files (War3.mpq) here");
}

/* What a launcher shares of an install (docs/launcher-lan-share.md, owner decision 2026-12-22): the files on their
 * own at the top, and every file under the folders. Letter case varies between CD, Wine and Battle.net installs. */
static cstring_t const wc3data_shared_files[] = { "War3.mpq", "War3x.mpq", "War3Local.mpq", "War3xLocal.mpq",
                                                  "Deprecated.mpq", ".build.info" };
static cstring_t const wc3data_shared_dirs[] = { "Maps", "Movies" };

bool WC3Data_IsShareable(cstring_t rel) {
    size_t const n = rel ? strcspn(rel, "/") : 0;
    if (!rel || !n) return false;
    if (!rel[n]) {
        FOR_LOOP(i, sizeof(wc3data_shared_files) / sizeof(*wc3data_shared_files))
            if (!strcasecmp(rel, wc3data_shared_files[i])) return true;
        return false;
    }
    FOR_LOOP(i, sizeof(wc3data_shared_dirs) / sizeof(*wc3data_shared_dirs))
        if (strlen(wc3data_shared_dirs[i]) == n && !strncasecmp(rel, wc3data_shared_dirs[i], n) && rel[n + 1]) return true;
    return false;
}

/* ------------------------------------------------------------------------------------------------ candidates */

typedef struct {
    wc3Data_t *out;
    uint32_t max, count;
} wc3DataList_t;

static bool WC3Data_SamePlace(cstring_t a, cstring_t b) {
#ifdef _WIN32
    return !strcasecmp(a, b);
#else
    char ra[PATH_MAX], rb[PATH_MAX];
    if (realpath(a, ra) && realpath(b, rb)) return !strcmp(ra, rb);
    return !strcmp(a, b);
#endif
}

static void WC3Data_Consider(wc3DataList_t *list, cstring_t dir, cstring_t where) {
    wc3Data_t probe;

    if (!dir || !*dir || list->count >= list->max) return;
    if (!WC3Data_Probe(dir, &probe) && !probe.reforged && !probe.problem[0]) return;
    for (uint32_t i = 0; i < list->count; i++) {
        if (WC3Data_SamePlace(list->out[i].path, dir)) return;
    }
    snprintf(probe.where, sizeof(probe.where), "%s", where);
    list->out[list->count++] = probe;
}

#if !defined(_WIN32) && !defined(__ANDROID__) && !defined(__SWITCH__)
/* Expand a shell pattern below $HOME (or an absolute pattern) and consider every match. */
static void WC3Data_Glob(wc3DataList_t *list, cstring_t home, cstring_t pattern, cstring_t where) {
    char full[MAX_PATHLEN * 2];
    glob_t matches;

    if (pattern[0] == '/') {
        if (getenv("OWW_HOME_ONLY")) return; /* a test's: the drives of its computer may hold a real install */
        snprintf(full, sizeof(full), "%s", pattern);
    }
    else if (!home || snprintf(full, sizeof(full), "%s/%s", home, pattern) >= (int)sizeof(full)) return;
    if (glob(full, GLOB_NOSORT, NULL, &matches) != 0) return;
    for (size_t i = 0; i < matches.gl_pathc; i++) WC3Data_Consider(list, matches.gl_pathv[i], where);
    globfree(&matches);
}
#endif

static int WC3Data_Rank(void const *a, void const *b) {
    wc3Data_t const *x = a, *y = b;
    int rx = x->tft ? 0 : x->roc ? 1 : 2, ry = y->tft ? 0 : y->roc ? 1 : 2;
    return rx - ry;
}

uint32_t WC3Data_Find(wc3Data_t *out, uint32_t max) {
    wc3DataList_t list = { out, max, 0 };
    cstring_t env = getenv("WARCRAFT_III_PATH");

    WC3Data_Consider(&list, env, "WARCRAFT_III_PATH");
#if !defined(_WIN32) && !defined(__ANDROID__) && !defined(__SWITCH__)
    if ((env = getenv("WINEPREFIX")) && *env) {
        char pattern[MAX_PATHLEN];
        snprintf(pattern, sizeof(pattern), "%s/drive_c/Program Files*/Warcraft*", env);
        if (pattern[0] == '/') WC3Data_Glob(&list, NULL, pattern, "Wine prefix");
    }
#endif
#ifdef _WIN32
    {
        /* Battle.net puts each game directly in the library folder the player chose, often a drive's root
         * (D:\Warcraft III (Legacy)) or a Games folder, so those count as much as Program Files. */
        static cstring_t const folders[] = {
            "Program Files (x86)\\Warcraft III (Legacy)", "Program Files\\Warcraft III (Legacy)",
            "Games\\Warcraft III (Legacy)", "Warcraft III (Legacy)",
            "Program Files (x86)\\Warcraft III", "Program Files\\Warcraft III", "Games\\Warcraft III",
            "Warcraft III", NULL
        };
        /* Classic installers record InstallPath. Battle.net records a product's folder only as its uninstall entry's
         * InstallLocation, wherever the library is: "Warcraft III Legacy" is the 1.29.2 download ("Warcraft III
         * (Archiv)" on German clients), "Warcraft III" is Reforged. A hint only: each folder is still probed. */
        static struct { cstring_t key, value; } const entries[] = {
            { "Blizzard Entertainment\\Warcraft III", "InstallPath" },
            { "Microsoft\\Windows\\CurrentVersion\\Uninstall\\Warcraft III Legacy", "InstallLocation" },
            { "Microsoft\\Windows\\CurrentVersion\\Uninstall\\Warcraft III", "InstallLocation" },
        };
        static cstring_t const views[] = { "Software\\", "Software\\WOW6432Node\\" }; /* 64- and 32-bit registry */
        HKEY const hives[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
        DWORD drives = GetLogicalDrives();
        char path[MAX_PATHLEN], value[MAX_PATHLEN];
        DWORD size;

        FOR_LOOP(h, 2) FOR_LOOP(v, 2) FOR_LOOP(e, sizeof(entries) / sizeof(entries[0])) {
            snprintf(path, sizeof(path), "%s%s", views[v], entries[e].key);
            size = sizeof(value);
            if (RegGetValueA(hives[h], path, entries[e].value, RRF_RT_REG_SZ, NULL, value, &size) == ERROR_SUCCESS)
                WC3Data_Consider(&list, value, "Installed");
        }
        for (int drive = 0; drive < 26; drive++) {
            if (!(drives & (1u << drive))) continue;
            for (cstring_t const *folder = folders; *folder; folder++) {
                snprintf(path, sizeof(path), "%c:\\%s", 'A' + drive, *folder);
                UINT const type = GetDriveTypeA((char[]){ (char)('A' + drive), ':', '\\', 0 });
                if (type == DRIVE_REMOTE || type == DRIVE_NO_ROOT_DIR) break; /* never wait on network shares */
                WC3Data_Consider(&list, path, type == DRIVE_CDROM ? "CD or disc image" :
                                              type == DRIVE_REMOVABLE ? "SD card or USB" : "Installed");
            }
        }
    }
#elif !defined(__ANDROID__) && !defined(__SWITCH__)
    {
        cstring_t home = getenv("HOME");
        static struct { cstring_t pattern, where; } const places[] = {
            /* Wine front ends: Lutris and Battle.net installs land in ~/Games/<name>/drive_c. */
            { "Games/*/drive_c/Program Files*/Warcraft*", "Wine prefix" },
            { "Games/*/drive_c/Games/Warcraft*", "Wine prefix" },
            { ".wine/drive_c/Program Files*/Warcraft*", "Wine prefix" },
            { "Games/Heroic/Prefixes/*/pfx/drive_c/Program Files*/Warcraft*", "Heroic" },
            { "Games/Heroic/Prefixes/*/*/pfx/drive_c/Program Files*/Warcraft*", "Heroic" },
            { ".var/app/com.usebottles.bottles/data/bottles/bottles/*/drive_c/Program Files*/Warcraft*", "Bottles" },
            { ".local/share/bottles/bottles/*/drive_c/Program Files*/Warcraft*", "Bottles" },
            { ".local/share/Steam/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*", "Steam (Proton)" },
            { ".steam/steam/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*", "Steam (Proton)" },
            { ".var/app/net.lutris.Lutris/data/lutris/*/drive_c/Program Files*/Warcraft*", "Lutris" },
            { ".var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*",
              "Steam (Proton)" },
            { "snap/steam/common/.local/share/Steam/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*",
              "Steam (Proton)" },
            /* Steam libraries on an SD card or second drive (the Deck's SD card library included). */
            { "/run/media/*/*/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*", "Steam (Proton)" },
            { "/run/media/*/*/SteamLibrary/steamapps/compatdata/*/pfx/drive_c/Program Files*/Warcraft*",
              "Steam (Proton)" },
            { "/mnt/*/Warcraft*", "Other drive" }, { "/mnt/*/Games/*", "Other drive" },
            /* Plain copies in the home folder: any folder directly in ~/Games counts, whatever its name. */
            { "Warcraft*", "Home folder" }, { "Games/*", "Home folder" }, { "Games/*/Warcraft*", "Home folder" },
            { "Documents/Warcraft*", "Home folder" }, { "Downloads/Warcraft*", "Home folder" },
            /* Removable media: a Steam Deck SD card, a USB stick, a mounted CD or ISO. */
            { "/run/media/*/*", "SD card or USB" }, { "/run/media/*/*/*", "SD card or USB" },
            { "/run/media/*/*/Games/*", "SD card or USB" }, { "/run/media/*/*/*/Warcraft*", "SD card or USB" },
            { "/media/*/*", "SD card or USB" }, { "/media/*/*/*", "SD card or USB" },
#ifdef __APPLE__
            { "/Applications/Warcraft*", "Applications" }, { "Applications/Warcraft*", "Applications" },
#endif
        };
        for (size_t i = 0; i < sizeof(places) / sizeof(*places); i++)
            WC3Data_Glob(&list, home, places[i].pattern, places[i].where);
    }
#endif
    /* Folders a portable build is often unpacked next to. */
    WC3Data_Consider(&list, ".", "Next to the game");
    WC3Data_Consider(&list, "data", "Next to the game");
    WC3Data_Consider(&list, "Warcraft III", "Next to the game");
    qsort(out, list.count, sizeof(*out), WC3Data_Rank);
    return list.count;
}
