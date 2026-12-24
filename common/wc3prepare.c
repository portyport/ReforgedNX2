/*
 * wc3prepare.c - headless RecompLauncher setup step (`-prepare -data <folder>`, docs/recomplauncher.md).
 *
 * RecompLauncher's own folder check only tests that War3.mpq exists. This step runs without a window before first Play
 * (and after updates), verifies every present classic MPQ archive end-to-end (header, length, hash/block tables, and
 * decompressed core game files), creates <data>/Maps and <data>/saves, and writes <data>/prepared.txt so unchanged
 * copies finish immediately on updates. A bad copy prints `wrong-input game <reason>` and exits 1 so Easy Setup
 * reopens the folder picker with a clear explanation.
 */

#include "common/common.h"
#include "common/mpq.h"
#include "common/wc3data.h"
#include "common/wc3prepare.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define PREPARE_FORMAT_VERSION 1u // stamp schema version; bump when verification checks change
#define PREPARE_STAMP_CAP 2048 // bytes; holds format header, data path, edition line and up to 5 archive stat lines
#define PREPARE_READ_CHUNK 16384 // bytes; scratch buffer for reading MPQ probe entries to EOF
#define PREPARE_PATH_CAP (MAX_PATHLEN + 64) // bytes; room for a home/data path plus an archive or subfolder suffix

/* Indices into prepare_archives; order matches the progress milestones shown in Easy Setup. */
typedef enum {
    PREP_WAR3,
    PREP_WAR3_LOCAL,
    PREP_WAR3X,
    PREP_WAR3X_LOCAL,
    PREP_WAR3_PATCH,
    PREP_ARCHIVE_COUNT
} wc3PrepareSlot_t;

/* One classic Warcraft III archive checked during setup. */
typedef struct {
    cstring_t name;     /* canonical filename, matched case-insensitively in data_dir */
    float progress;     /* progress fraction (0..1) reported before opening this archive */
    bool required;      /* must be present for any playable install */
    cstring_t probe[3]; /* first present internal file read to EOF; NULL-only checks SFileCountFiles */
} wc3PrepareArchive_t;

/* Shared state passed across per-archive verification helpers. */
typedef struct {
    cstring_t data_dir;
    FILE *out;
    bool has_strings; /* true once UI\FrameDef\GlobalStrings.fdf is verified readable */
} wc3PrepareCtx_t;

static wc3PrepareArchive_t const prepare_archives[PREP_ARCHIVE_COUNT] = {
    [PREP_WAR3] = { "War3.mpq", 0.15f, true, { "UI\\war3skins.txt", "Scripts\\common.j", NULL } },
    [PREP_WAR3_LOCAL] = { "War3Local.mpq", 0.35f, false, { "UI\\FrameDef\\GlobalStrings.fdf", NULL, NULL } },
    [PREP_WAR3X] = { "War3x.mpq", 0.55f, false, { "Melee_V0\\Units\\UnitBalance.slk", "Custom_V1\\Units\\UnitBalance.slk", "UI\\war3skins.txt" } },
    [PREP_WAR3X_LOCAL] = { "War3xLocal.mpq", 0.75f, false, { "UI\\FrameDef\\GlobalStrings.fdf", "Maps\\FrozenThrone\\Campaign\\HumanX01.w3x", NULL } },
    [PREP_WAR3_PATCH] = { "War3Patch.mpq", 0.85f, false, { NULL, NULL, NULL } },
};

/* Emit one line and flush immediately so RecompLauncher sees live progress over pipes on Windows and Linux. */
static void prepare_emit(FILE *out, cstring_t fmt, ...) {
    va_list args;
    if (!out) return;
    va_start(args, fmt);
    vfprintf(out, fmt, args);
    va_end(args);
    fputc('\n', out);
    fflush(out);
}

static bool prepare_stat_file(cstring_t path, uint64_t *size, int64_t *mtime) {
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st) != 0) return false;
#else
    struct stat st;
    if (stat(path, &st) != 0) return false;
#endif
    *size = (uint64_t)st.st_size;
    *mtime = (int64_t)st.st_mtime;
    return true;
}

static bool prepare_dir_exists(cstring_t path) {
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static void prepare_clear_done(cstring_t home_dir) {
    char path[PREPARE_PATH_CAP];
    if (home_dir && *home_dir && snprintf(path, sizeof(path), "%s/prepared.txt", home_dir) < (int)sizeof(path))
        remove(path);
}

/* Open and read an MPQ entry to EOF to prove hash/block tables, sector encryption and decompression all succeed. */
static bool prepare_read_entry(handle_t archive, cstring_t name) {
    handle_t file = NULL;
    uint8_t buf[PREPARE_READ_CHUNK];
    uint32_t size, got = 0, step = 0;

    if (!SFileOpenFileEx(archive, name, SFILE_OPEN_FROM_MPQ, &file) || !file) return false;
    size = SFileGetFileSize(file, NULL);
    while (got < size) {
        if (!SFileReadFile(file, buf, sizeof(buf), &step, NULL) || !step) break;
        got += step;
    }
    SFileCloseFile(file);
    return size > 0 && got == size;
}

/* Deterministic stamp describing the verified copy; compared against <home>/prepared.txt on update re-runs. */
static bool prepare_build_stamp(cstring_t data_dir, cstring_t desc, char out[PREPARE_STAMP_CAP]) {
    char path[PREPARE_PATH_CAP];
    int len = snprintf(out, PREPARE_STAMP_CAP, "format=%u\ndata=%s\nedition=%s\n", PREPARE_FORMAT_VERSION, data_dir, desc);
    if (len < 0 || len >= PREPARE_STAMP_CAP) return false;
    FOR_LOOP(i, PREP_ARCHIVE_COUNT) {
        uint64_t size = 0;
        int64_t mtime = 0;
        if (!WC3Data_ArchivePath(data_dir, prepare_archives[i].name, path, sizeof(path))) continue;
        if (!prepare_stat_file(path, &size, &mtime)) return false;
        int n = snprintf(out + len, (size_t)(PREPARE_STAMP_CAP - len), "%s=%llu:%lld\n", prepare_archives[i].name, (unsigned long long)size, (long long)mtime);
        if (n < 0 || len + n >= PREPARE_STAMP_CAP) return false;
        len += n;
    }
    return true;
}

static bool prepare_stamp_matches(cstring_t home_dir, cstring_t stamp) {
    char path[PREPARE_PATH_CAP], maps[PREPARE_PATH_CAP], saves[PREPARE_PATH_CAP], cur[PREPARE_STAMP_CAP];
    FILE *f;
    size_t want = strlen(stamp), got;

    if (!home_dir || !*home_dir) return false;
    if (snprintf(path, sizeof(path), "%s/prepared.txt", home_dir) >= (int)sizeof(path)) return false;
    if (snprintf(maps, sizeof(maps), "%s/Maps", home_dir) >= (int)sizeof(maps)) return false;
    if (snprintf(saves, sizeof(saves), "%s/saves", home_dir) >= (int)sizeof(saves)) return false;
    if (!prepare_dir_exists(maps) || !prepare_dir_exists(saves) || !(f = fopen(path, "rb"))) return false;
    got = fread(cur, 1, sizeof(cur) - 1, f);
    fclose(f);
    cur[got] = '\0';
    return got == want && memcmp(cur, stamp, want) == 0;
}

static bool prepare_write_home(cstring_t home_dir, cstring_t stamp, FILE *out) {
    char maps[PREPARE_PATH_CAP], saves[PREPARE_PATH_CAP], path[PREPARE_PATH_CAP];
    FILE *f;
    size_t want = strlen(stamp);

    if (!home_dir || !*home_dir) return true;
    if (snprintf(maps, sizeof(maps), "%s/Maps/Download", home_dir) >= (int)sizeof(maps) ||
        snprintf(saves, sizeof(saves), "%s/saves", home_dir) >= (int)sizeof(saves) ||
        snprintf(path, sizeof(path), "%s/prepared.txt", home_dir) >= (int)sizeof(path)) {
        prepare_emit(out, "Data folder path is too long: %s", home_dir);
        return false;
    }
    if (!FS_CreateDirectoryPath(maps) || !FS_CreateDirectoryPath(saves)) {
        prepare_emit(out, "Cannot create Maps and saves folders in %s", home_dir);
        return false;
    }
    if (!(f = fopen(path, "wb"))) {
        prepare_emit(out, "Cannot write %s", path);
        return false;
    }
    bool const ok = fwrite(stamp, 1, want, f) == want;
    if (fclose(f) != 0 || !ok) {
        remove(path);
        prepare_emit(out, "Cannot finish writing %s", path);
        return false;
    }
    return true;
}

/* Verify one archive's header, length, MPQ tables, and core readable content; sets *present. */
static bool prepare_check_archive(wc3PrepareCtx_t *ctx, wc3PrepareArchive_t const *arch, bool *present) {
    char path[PREPARE_PATH_CAP];
    uint32_t have = 0, want = 0;
    wc3MpqState_t state = WC3Data_CheckMpq(ctx->data_dir, arch->name, &have, &want);
    handle_t mpq = NULL;

    *present = state != WC3_MPQ_MISSING;
    if (state == WC3_MPQ_MISSING) return !arch->required;
    prepare_emit(ctx->out, "progress %.2f Checking %s", arch->progress, arch->name);
    if (state == WC3_MPQ_TRUNCATED) {
        prepare_emit(ctx->out, "wrong-input game %s is incomplete (%u of %u MB): copy the folder again.", arch->name, (unsigned)have, (unsigned)want);
        return false;
    }
    if (state == WC3_MPQ_NOT_MPQ) {
        prepare_emit(ctx->out, "wrong-input game %s is damaged (no MPQ header): copy the folder again.", arch->name);
        return false;
    }
    if (!WC3Data_ArchivePath(ctx->data_dir, arch->name, path, sizeof(path)) || !SFileOpenArchive(path, 0, 0, &mpq) || !mpq) {
        prepare_emit(ctx->out, "wrong-input game %s cannot be opened (corrupt or unreadable MPQ archive): copy the folder again.", arch->name);
        return false;
    }
    bool ok = false;
    if (!arch->probe[0]) {
        ok = SFileCountFiles(mpq) > 0;
    } else {
        FOR_LOOP(p, 3)
            if (arch->probe[p] && prepare_read_entry(mpq, arch->probe[p])) { ok = true; break; }
    }
    if (ok && !ctx->has_strings && arch == &prepare_archives[PREP_WAR3])
        ctx->has_strings = prepare_read_entry(mpq, "UI\\FrameDef\\GlobalStrings.fdf");
    SFileCloseArchive(mpq);
    if (!ok)
        prepare_emit(ctx->out, "wrong-input game %s is missing core Warcraft III files or failed decompression: copy the folder again.", arch->name);
    return ok;
}

bool WC3Prepare_ParseArgs(int argc, cstring_t const *argv, cstring_t *data_out) {
    bool found = false;
    cstring_t data = NULL;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-prepare")) found = true;
        else if (!strcmp(argv[i], "-data") && i + 1 < argc) data = argv[++i];
        else if (!strncmp(argv[i], "-data=", 6)) data = argv[i] + 6;
    }
    if (data_out) *data_out = data;
    return found;
}

int WC3Prepare_Run(cstring_t data_dir, cstring_t home_dir, FILE *out) {
    wc3Data_t probe;
    char desc[128], stamp[PREPARE_STAMP_CAP];
    bool present[PREP_ARCHIVE_COUNT] = { 0 };
    wc3PrepareCtx_t ctx = { .data_dir = data_dir, .out = out };

    if (!data_dir || !*data_dir) {
        prepare_clear_done(home_dir);
        prepare_emit(out, "wrong-input game Choose the folder that contains War3.mpq.");
        return 1;
    }
    prepare_emit(out, "progress 0.05 Checking Warcraft III folder");
    if (!WC3Data_Probe(data_dir, &probe)) {
        prepare_clear_done(home_dir);
        if (probe.reforged)
            prepare_emit(out, "wrong-input game The Warcraft III: Reforged data in that folder is missing or from another version than 3.0.1. In Battle.net, choose Scan and Repair.");
        else if (probe.problem[0])
            prepare_emit(out, "wrong-input game %s", probe.problem);
        else
            prepare_emit(out, "wrong-input game There is no War3.mpq in that folder. Choose the classic Warcraft III folder that contains War3.mpq.");
        return 1;
    }
    WC3Data_Describe(&probe, desc, sizeof(desc));
    if (!prepare_build_stamp(data_dir, desc, stamp)) {
        prepare_clear_done(home_dir);
        prepare_emit(out, "Cannot inspect Warcraft III archive metadata in %s", data_dir);
        return 1;
    }
    if (prepare_stamp_matches(home_dir, stamp)) {
        prepare_emit(out, "progress 1 Already built");
        return 0;
    }
    /* Remove any old completion marker before verifying so a cancelled or failed run never looks finished. */
    prepare_clear_done(home_dir);
    FOR_LOOP(i, PREP_ARCHIVE_COUNT) {
        if (!prepare_check_archive(&ctx, &prepare_archives[i], &present[i])) return 1;
    }
    if (!present[PREP_WAR3_LOCAL] && !ctx.has_strings) {
        prepare_emit(out, "wrong-input game War3Local.mpq is missing: copy your whole Warcraft III folder (menus need War3Local.mpq for text).");
        return 1;
    }
    if (present[PREP_WAR3X] && !present[PREP_WAR3X_LOCAL]) {
        prepare_emit(out, "wrong-input game War3xLocal.mpq is missing (needed alongside War3x.mpq for The Frozen Throne): copy the folder again.");
        return 1;
    }
    prepare_emit(out, "progress 0.90 Preparing Maps and saves folders");
    if (!prepare_write_home(home_dir, stamp, out)) return 1;
    prepare_emit(out, "progress 1 Ready (%s)", desc);
    return 0;
}
