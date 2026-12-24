#include "common/mpq.h"
#include "tool_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#endif

#ifndef PATHSTR
#define PATHSTR char[512]
#endif

typedef struct {
    char name[512];
    bool is_dir;
} entry_t;

typedef struct {
    entry_t *items;
    size_t count;
    size_t cap;
} entry_list_t;

static void usage(void) {
    fprintf(stderr,
        "Usage:\n"
        "  mpqtool -mpq <archive.mpq> ls [path]\n"
        "  mpqtool -mpq <archive.mpq> list\n"
        "  mpqtool -mpq <archive.mpq> size <file>\n"
        "  mpqtool -mpq <archive.mpq> cat <file>\n"
        "  mpqtool -mpq <archive.mpq> info <file>\n"
        "  mpqtool -mpq <archive.mpq> imginfo <file>\n"
        "  mpqtool -mpq <archive.mpq> grep <text> [path]\n"
        "  mpqtool -mpq <map.w3x> verify\n"
        "  mpqtool -data <dir> grep <text> [path]\n"
        "  mpqtool -data <dir> cat <file>\n"
        "  mpqtool -mpq <archive.mpq> create [max-files]\n"
        "  mpqtool -mpq <archive.mpq> pack <src> <archive-file> [<src> <archive-file> ...]\n"
        "\n"
        "Notes:\n"
        "  -mpq operates on a single archive.\n"
        "  -data loads all archives under a data directory (like the engine does),\n"
        "  then grep/cat search across every archive, reporting which archive each\n"
        "  match comes from.  Higher-priority archives are searched last so their\n"
        "  results appear at the bottom.\n"
        "  create and pack create new archives, overwriting existing targets.\n"
        "  grep searches text content of archive files (case-insensitive); skips binary files.\n"
        "  verify checks a map's strong signature against Blizzard's map key (the seal on the\n"
        "  map pane); exit status 2 when it does not verify.\n"
        "\n"
        "Examples:\n"
        "  mpqtool -mpq War3.mpq ls\n"
        "  mpqtool -mpq War3.mpq ls Units\n"
        "  mpqtool -mpq War3.mpq cat Units/UnitData.slk\n"
        "  mpqtool -mpq War3.mpq info Maps/Campaign/Human02.w3m\n"
        "  mpqtool -mpq tests.mpq pack ./basic.fdf TestUI/Frames/basic.fdf ./checker.blp TestUI/Textures/checker.blp\n"
        "  mpqtool -mpq War3.mpq imginfo UI/Widgets/Glues/GlueScreen-Button1-Border.blp\n"
        );
}

static unsigned short rd_u16le(const unsigned char *p) {
    return (unsigned short)(p[0] | (p[1] << 8));
}

static unsigned int rd_u32le(const unsigned char *p) {
    return (unsigned int)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

static char const *blp_content_name(unsigned int content) {
    switch (content) {
        case 0: return "JPEG";
        case 1: return "DIRECT_PALETTED";
        default: return "UNKNOWN";
    }
}

static char const *blp2_encoding_name(unsigned int encoding) {
    switch (encoding) {
        case 0: return "JPEG";
        case 1: return "PALETTIZED";
        case 2: return "DXT";
        case 3: return "BGRA";
        default: return "UNKNOWN";
    }
}

static int cmd_imginfo(handle_t archive, char const *file_path) {
    handle_t file;
    unsigned char header[512];
    uint32_t read_bytes = 0;
    uint32_t file_size = 0;

    if (!SFileOpenFileEx(archive, file_path, SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "Cannot open MPQ file: %s\n", file_path);
        return 1;
    }

    file_size = SFileGetFileSize(file, NULL);
    if (!SFileReadFile(file, header, sizeof(header), &read_bytes, NULL) || read_bytes < 16) {
        fprintf(stderr, "Failed reading file header: %s\n", file_path);
        SFileCloseFile(file);
        return 1;
    }

    printf("file=%s\n", file_path);
    printf("size=%u\n", (unsigned)file_size);

    if (read_bytes >= 4 && rd_u32le(header) == ID_BLP1) {
        unsigned int content;
        unsigned int alpha_bits;
        unsigned int width;
        unsigned int height;
        unsigned int extra;
        unsigned int has_mips;
        unsigned int mip_count = 0;

        if (read_bytes < 0x9C) {
            fprintf(stderr, "BLP1 header too small in %s\n", file_path);
            SFileCloseFile(file);
            return 1;
        }

        content = rd_u32le(header + 0x04);
        alpha_bits = rd_u32le(header + 0x08);
        width = rd_u32le(header + 0x0C);
        height = rd_u32le(header + 0x10);
        extra = rd_u32le(header + 0x14);
        has_mips = rd_u32le(header + 0x18);

        for (unsigned int i = 0; i < 16; i++) {
            unsigned int off = rd_u32le(header + 0x1C + i * 4);
            unsigned int sz = rd_u32le(header + 0x5C + i * 4);
            if (off != 0 && sz != 0) {
                mip_count++;
            }
        }

        printf("type=BLP1\n");
        printf("content=%u (%s)\n", content, blp_content_name(content));
        printf("alpha_bits=%u\n", alpha_bits);
        printf("width=%u\n", width);
        printf("height=%u\n", height);
        printf("extra=%u\n", extra);
        printf("has_mipmaps=%u\n", has_mips ? 1u : 0u);
        printf("mip_levels_present=%u\n", mip_count);

        for (unsigned int i = 0; i < 16; i++) {
            unsigned int off = rd_u32le(header + 0x1C + i * 4);
            unsigned int sz = rd_u32le(header + 0x5C + i * 4);
            if (off == 0 && sz == 0) {
                continue;
            }
            printf("mip[%u].offset=%u mip[%u].size=%u\n", i, off, i, sz);
        }
    } else if (read_bytes >= 4 && rd_u32le(header) == ID_BLP2) {
        unsigned int version;
        unsigned int encoding;
        unsigned int alpha_bits;
        unsigned int alpha_type;
        unsigned int has_mips;
        unsigned int width;
        unsigned int height;
        unsigned int mip_count = 0;

        if (read_bytes < 0x94) {
            fprintf(stderr, "BLP2 header too small in %s\n", file_path);
            SFileCloseFile(file);
            return 1;
        }

        version = rd_u32le(header + 0x04);
        encoding = header[0x08];
        alpha_bits = header[0x09];
        alpha_type = header[0x0A];
        has_mips = header[0x0B];
        width = rd_u32le(header + 0x0C);
        height = rd_u32le(header + 0x10);

        for (unsigned int i = 0; i < 16; i++) {
            unsigned int off = rd_u32le(header + 0x14 + i * 4);
            unsigned int sz = rd_u32le(header + 0x54 + i * 4);
            if (off != 0 && sz != 0) {
                mip_count++;
            }
        }

        printf("type=BLP2\n");
        printf("version=%u\n", version);
        printf("encoding=%u (%s)\n", encoding, blp2_encoding_name(encoding));
        printf("alpha_bits=%u\n", alpha_bits);
        printf("alpha_type=%u\n", alpha_type);
        printf("width=%u\n", width);
        printf("height=%u\n", height);
        printf("has_mipmaps=%u\n", has_mips ? 1u : 0u);
        printf("mip_levels_present=%u\n", mip_count);

        for (unsigned int i = 0; i < 16; i++) {
            unsigned int off = rd_u32le(header + 0x14 + i * 4);
            unsigned int sz = rd_u32le(header + 0x54 + i * 4);
            if (off == 0 && sz == 0) {
                continue;
            }
            printf("mip[%u].offset=%u mip[%u].size=%u\n", i, off, i, sz);
        }
    } else if (read_bytes >= 8 &&
               header[0] == 0x89 && header[1] == 'P' && header[2] == 'N' && header[3] == 'G') {
        printf("type=PNG\n");
        if (read_bytes >= 24) {
            unsigned int width = (header[16] << 24) | (header[17] << 16) | (header[18] << 8) | header[19];
            unsigned int height = (header[20] << 24) | (header[21] << 16) | (header[22] << 8) | header[23];
            printf("width=%u\n", width);
            printf("height=%u\n", height);
        }
    } else if (read_bytes >= 3 && header[0] == 0xFF && header[1] == 0xD8 && header[2] == 0xFF) {
        printf("type=JPEG\n");
    } else if (read_bytes >= 18) {
        unsigned int id_len = header[0];
        unsigned int image_type = header[2];
        unsigned int width = rd_u16le(header + 12);
        unsigned int height = rd_u16le(header + 14);
        unsigned int bpp = header[16];

        if (image_type != 0 && width > 0 && height > 0) {
            printf("type=TGA\n");
            printf("image_type=%u\n", image_type);
            printf("id_length=%u\n", id_len);
            printf("width=%u\n", width);
            printf("height=%u\n", height);
            printf("bits_per_pixel=%u\n", bpp);
        } else {
            printf("type=UNKNOWN\n");
        }
    } else {
        printf("type=UNKNOWN\n");
    }

    SFileCloseFile(file);
    return 0;
}

static bool starts_with_ci(char const *s, char const *prefix) {
#ifdef _WIN32
    return _strnicmp(s, prefix, strlen(prefix)) == 0;
#else
    return strncasecmp(s, prefix, strlen(prefix)) == 0;
#endif
}

static void entries_add_or_merge(entry_list_t *list, char const *name, bool is_dir) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].name, name) == 0) {
            list->items[i].is_dir = list->items[i].is_dir || is_dir;
            return;
        }
    }

    if (list->count == list->cap) {
        size_t next = (list->cap == 0) ? 64 : list->cap * 2;
        entry_t *tmp = (entry_t *)realloc(list->items, next * sizeof(*tmp));
        if (!tmp) {
            fprintf(stderr, "Out of memory\n");
            exit(1);
        }
        list->items = tmp;
        list->cap = next;
    }

    strncpy(list->items[list->count].name, name, sizeof(list->items[list->count].name) - 1);
    list->items[list->count].name[sizeof(list->items[list->count].name) - 1] = '\0';
    list->items[list->count].is_dir = is_dir;
    list->count++;
}

static int entry_cmp(void const *a, void const *b) {
    entry_t const *ea = (entry_t const *)a;
    entry_t const *eb = (entry_t const *)b;
#ifdef _WIN32
    return _stricmp(ea->name, eb->name);
#else
    return strcasecmp(ea->name, eb->name);
#endif
}

/* Every listed file's whole name, one a line: tools/oww.py data builds its merged view of the archives from it. */
static int cmd_list(handle_t archive) {
    sfileFindData_t fd;
    handle_t hfind = SFileFindFirstFile(archive, "*", &fd, NULL);

    if (!hfind) return 0;
    do printf("%s\n", fd.cFileName);
    while (SFileFindNextFile(hfind, &fd));
    SFileFindClose(hfind);
    return 0;
}

/* The file's size through the hash table, as the engine opens a file (a name the listfile lacks is found too);
 * exit 1 when the archive does not hold it. */
static int cmd_size(handle_t archive, char const *file_path) {
    handle_t file;

    if (!SFileOpenFileEx(archive, file_path, SFILE_OPEN_FROM_MPQ, &file)) return 1;
    printf("%u\n", (unsigned)SFileGetFileSize(file, NULL));
    SFileCloseFile(file);
    return 0;
}

static int cmd_cat(handle_t archive, char const *file_path) {
    handle_t file;
    unsigned char buf[64 * 1024];
    uint32_t read_bytes = 0;

    if (!SFileOpenFileEx(archive, file_path, SFILE_OPEN_FROM_MPQ, &file)) {
        fprintf(stderr, "Cannot open MPQ file: %s\n", file_path);
        return 1;
    }

    while (SFileReadFile(file, buf, sizeof(buf), &read_bytes, NULL) && read_bytes > 0) {
        size_t wrote = fwrite(buf, 1, read_bytes, stdout);
        if (wrote != read_bytes) {
            fprintf(stderr, "Failed writing output\n");
            SFileCloseFile(file);
            return 1;
        }
    }

    SFileCloseFile(file);
    return 0;
}

static int cmd_info(handle_t archive, char const *file_path) {
    sfileFindData_t fd;
    handle_t hfind;

    hfind = SFileFindFirstFile(archive, file_path, &fd, NULL);
    if (!hfind) {
        fprintf(stderr, "Cannot find MPQ file: %s\n", file_path);
        return 1;
    }
    SFileFindClose(hfind);

    printf("file=%s\n", fd.cFileName);
    printf("size=%u\n", (unsigned)fd.dwFileSize);
    printf("compressed_size=%u\n", (unsigned)fd.dwCompSize);
    printf("flags=0x%08x\n", (unsigned)fd.dwFileFlags);
    printf("compressed=%s\n", (fd.dwFileFlags & 0x00000200u) ? "yes" : "no");
    printf("imploded=%s\n", (fd.dwFileFlags & 0x00000100u) ? "yes" : "no");
    printf("encrypted=%s\n", (fd.dwFileFlags & 0x00010000u) ? "yes" : "no");
    printf("single_unit=%s\n", (fd.dwFileFlags & 0x01000000u) ? "yes" : "no");
    printf("exists=%s\n", (fd.dwFileFlags & 0x80000000u) ? "yes" : "no");
    return 0;
}

static char const *mpq_strcasestr(char const *hay, char const *needle) {
    size_t nlen = strlen(needle);
    if (!nlen) return hay;
    for (; *hay; hay++)
        if (strncasecmp(hay, needle, nlen) == 0)
            return hay;
    return NULL;
}

static bool is_binary_ext(char const *filename) {
    static char const *const exts[] = {
        ".dds", ".blp", ".wav", ".ogg", ".mp3", ".m3", ".m3a",
        ".png", ".jpg", ".jpeg", ".tga", ".bmp", NULL,
    };
    char const *ext = Tool_PathExt(filename);
    for (int i = 0; exts[i]; i++)
        if (strcasecmp(ext, exts[i] + 1) == 0)
            return true;
    return false;
}

static int cmd_grep(handle_t archive, char const *pattern, char const *path_prefix) {
    sfileFindData_t fd;
    handle_t hfind;
    char prefix[512] = {0};
    size_t prefix_len = 0;
    int matches = 0;

    if (path_prefix && *path_prefix) {
        strncpy(prefix, path_prefix, sizeof(prefix) - 1);
        Tool_NormalizeSlashes(prefix, '\\');
        Tool_TrimEdgeSlashes(prefix);
        prefix_len = strlen(prefix);
    }

    hfind = SFileFindFirstFile(archive, "*", &fd, NULL);
    if (!hfind) {
        fprintf(stderr, "Unable to enumerate archive contents\n");
        return 1;
    }

    do {
        char const *full = fd.cFileName;
        handle_t file;
        uint32_t file_size, read_bytes;
        char *buf;

        if (prefix_len && !starts_with_ci(full, prefix))
            continue;
        if (is_binary_ext(full))
            continue;

        if (!SFileOpenFileEx(archive, full, SFILE_OPEN_FROM_MPQ, &file))
            continue;

        file_size = SFileGetFileSize(file, NULL);
        if (file_size == 0 || file_size > 8 * 1024 * 1024) {
            SFileCloseFile(file);
            continue;
        }

        buf = malloc(file_size + 1);
        if (!buf) { SFileCloseFile(file); continue; }

        if (SFileReadFile(file, buf, file_size, &read_bytes, NULL) && read_bytes > 0) {
            buf[read_bytes] = '\0';
            char display[512];
            strncpy(display, full, sizeof(display) - 1);
            display[sizeof(display) - 1] = '\0';
            Tool_NormalizeSlashes(display, '/');

            char *line = buf;
            int line_num = 1;
            while (*line) {
                char *nl = strchr(line, '\n');
                size_t llen = nl ? (size_t)(nl - line) : strlen(line);
                char saved = line[llen];
                line[llen] = '\0';
                if (mpq_strcasestr(line, pattern)) {
                    printf("%s:%d:%s\n", display, line_num, line);
                    matches++;
                }
                line[llen] = saved;
                if (!nl) break;
                line = nl + 1;
                line_num++;
            }
        }

        free(buf);
        SFileCloseFile(file);
    } while (SFileFindNextFile(hfind, &fd));

    SFileFindClose(hfind);
    return matches > 0 ? 0 : 1;
}

static int cmd_ls(handle_t archive, char const *path) {
    sfileFindData_t fd;
    handle_t hfind;
    char prefix[512];
    size_t prefix_len;
    entry_list_t out = { 0 };

    prefix[0] = '\0';
    if (path && *path) {
        strncpy(prefix, path, sizeof(prefix) - 1);
        prefix[sizeof(prefix) - 1] = '\0';
        Tool_NormalizeSlashes(prefix, '\\');
        Tool_TrimEdgeSlashes(prefix);
    }

    prefix_len = strlen(prefix);
    hfind = SFileFindFirstFile(archive, "*", &fd, NULL);
    if (!hfind) {
        fprintf(stderr, "Unable to enumerate archive contents\n");
        return 1;
    }

    do {
        char const *full = fd.cFileName;
        char const *rest = full;

        if (prefix_len > 0) {
            if (!starts_with_ci(full, prefix)) {
                continue;
            }
            rest = full + prefix_len;
            if (*rest == '\\') {
                rest++;
            } else if (*rest != '\0') {
                continue;
            }
            if (*rest == '\0') {
                continue;
            }
        }

        {
            char const *slash = strchr(rest, '\\');
            char child[512];
            bool is_dir = (slash != NULL);
            size_t n = is_dir ? (size_t)(slash - rest) : strlen(rest);
            if (n == 0 || n >= sizeof(child)) {
                continue;
            }
            memcpy(child, rest, n);
            child[n] = '\0';
            entries_add_or_merge(&out, child, is_dir);
        }
    } while (SFileFindNextFile(hfind, &fd));

    SFileFindClose(hfind);

    qsort(out.items, out.count, sizeof(*out.items), entry_cmp);
    for (size_t i = 0; i < out.count; i++) {
        if (out.items[i].is_dir) {
            printf("%s/\n", out.items[i].name);
        } else {
            printf("%s\n", out.items[i].name);
        }
    }

    free(out.items);
    return 0;
}

static int cmd_create(char const *mpq_path, char const *arg)
{
    handle_t archive;
    uint32_t max_files = 16;

    if (arg && *arg) {
        char *end = NULL;
        unsigned long parsed = strtoul(arg, &end, 10);
        if (!end || *end != '\0' || parsed == 0 || parsed > 65535) {
            fprintf(stderr, "Invalid max-files value: %s\n", arg);
            return 1;
        }
        max_files = (uint32_t)parsed;
    }

    if (!SFileCreateArchive(mpq_path, 0, max_files, &archive)) {
        fprintf(stderr, "Cannot create archive: %s\n", mpq_path);
        return 1;
    }
    if (!SFileCloseArchive(archive)) {
        fprintf(stderr, "Cannot finalize archive: %s\n", mpq_path);
        return 1;
    }
    return 0;
}

static int cmd_pack(char const *mpq_path, int pair_count, char **pairs)
{
    handle_t archive;
    int i;

    if (pair_count <= 0 || (pair_count % 2) != 0) {
        fprintf(stderr, "pack requires <src> <archive-file> pairs\n");
        return 1;
    }

    if (!SFileCreateArchive(mpq_path, 0, (uint32_t)(pair_count / 2 + 1), &archive)) {
        fprintf(stderr, "Cannot create archive: %s\n", mpq_path);
        return 1;
    }

    for (i = 0; i < pair_count; i += 2) {
        char path[512];
        strncpy(path, pairs[i + 1], sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
        Tool_NormalizeSlashes(path, '\\');
        Tool_TrimEdgeSlashes(path);
        if (!SFileAddFile(archive, pairs[i], path)) {
            fprintf(stderr, "Cannot add file %s as %s\n", pairs[i], path);
            SFileCloseArchive(archive);
            return 1;
        }
    }

    if (!SFileCloseArchive(archive)) {
        fprintf(stderr, "Cannot finalize archive: %s\n", mpq_path);
        return 1;
    }

    return 0;
}

/* ------------------------------------------------------------------ */
/* -data mode: scan a game data directory for all archives (same order
 * as the engine), open them, then grep/cat across all of them.
 * Archives are searched lowest-priority first so results from
 * higher-priority archives appear later and are easiest to spot. */

#define DATA_MAX_ARCHIVES 64

static handle_t data_archives[DATA_MAX_ARCHIVES];
static char   data_archive_paths[DATA_MAX_ARCHIVES][512];
static int    data_archive_count;

static void data_collect_archive(cstring_t path, void *ud) {
    (void)ud;
    if (data_archive_count >= DATA_MAX_ARCHIVES) return;
    if (snprintf(data_archive_paths[data_archive_count], sizeof(data_archive_paths[0]), "%s", path) >=
        (int)sizeof(data_archive_paths[0])) {
        fprintf(stderr, "mpqtool: skipping archive with a path longer than %zu bytes: %s\n",
                sizeof(data_archive_paths[0]) - 1, path);
        return;
    }
    data_archive_count++;
}

/* FS_ComparePaths: by file name, then by path. This compared whole paths, so Movies\*.mpq sorted before War3.mpq by
 * the folder's name rather than by their own. */
static int data_path_cmp(void const *a, void const *b) {
    int cmp = strcasecmp(Tool_PathBasename((char const *)a), Tool_PathBasename((char const *)b));
    return cmp ? cmp : strcasecmp((char const *)a, (char const *)b);
}

static bool data_open_archives(char const *data_dir) {
    /* Collect all archive paths under data_dir. */
    Tool_ForEachArchive(data_dir, data_collect_archive, NULL);
    /* Sort so the engine's deterministic priority order is preserved. */
    qsort(data_archive_paths, (size_t)data_archive_count,
          sizeof(data_archive_paths[0]), data_path_cmp);
    /* Open them in sorted order (index 0 = lowest priority). */
    for (int i = 0; i < data_archive_count; i++) {
        if (!SFileOpenArchive(data_archive_paths[i], 0, 0, &data_archives[i])) {
            fprintf(stderr, "Cannot open archive: %s\n", data_archive_paths[i]);
            data_archives[i] = NULL;
        }
    }
    return data_archive_count > 0;
}

static void data_close_archives(void) {
    for (int i = 0; i < data_archive_count; i++) {
        if (data_archives[i]) {
            SFileCloseArchive(data_archives[i]);
            data_archives[i] = NULL;
        }
    }
}

/* grep one archive, tagging each match with the archive path. */
static int grep_one_archive(handle_t archive, char const *archive_label,
                             char const *pattern, char const *path_prefix) {
    sfileFindData_t fd;
    handle_t hfind;
    char prefix[512] = {0};
    size_t prefix_len = 0;
    int matches = 0;

    if (path_prefix && *path_prefix) {
        strncpy(prefix, path_prefix, sizeof(prefix) - 1);
        Tool_NormalizeSlashes(prefix, '\\');
        Tool_TrimEdgeSlashes(prefix);
        prefix_len = strlen(prefix);
    }

    hfind = SFileFindFirstFile(archive, "*", &fd, NULL);
    if (!hfind) return 0;

    do {
        char const *full = fd.cFileName;
        handle_t file;
        uint32_t file_size, read_bytes;
        char *buf;

        if (prefix_len && !starts_with_ci(full, prefix)) continue;
        if (is_binary_ext(full)) continue;
        if (!SFileOpenFileEx(archive, full, SFILE_OPEN_FROM_MPQ, &file)) continue;

        file_size = SFileGetFileSize(file, NULL);
        if (file_size == 0 || file_size > 8 * 1024 * 1024) {
            SFileCloseFile(file); continue;
        }
        buf = malloc(file_size + 1);
        if (!buf) { SFileCloseFile(file); continue; }

        if (SFileReadFile(file, buf, file_size, &read_bytes, NULL) && read_bytes > 0) {
            buf[read_bytes] = '\0';
            char display[512];
            strncpy(display, full, sizeof(display) - 1);
            display[sizeof(display) - 1] = '\0';
            Tool_NormalizeSlashes(display, '/');

            char *line = buf;
            int line_num = 1;
            while (*line) {
                char *nl = strchr(line, '\n');
                size_t llen = nl ? (size_t)(nl - line) : strlen(line);
                char saved = line[llen];
                line[llen] = '\0';
                if (mpq_strcasestr(line, pattern)) {
                    printf("[%s] %s:%d:%s\n", archive_label, display, line_num, line);
                    matches++;
                }
                line[llen] = saved;
                if (!nl) break;
                line = nl + 1;
                line_num++;
            }
        }
        free(buf);
        SFileCloseFile(file);
    } while (SFileFindNextFile(hfind, &fd));

    SFileFindClose(hfind);
    return matches;
}

static int cmd_grep_data(char const *pattern, char const *path_prefix) {
    int total = 0;
    for (int i = 0; i < data_archive_count; i++) {
        if (!data_archives[i]) continue;
        /* Label is the last two path components for readability. */
        char const *label = data_archive_paths[i];
        char const *slash = strrchr(label, '/');
        if (slash) {
            char const *prev = slash - 1;
            while (prev > label && *prev != '/') prev--;
            if (*prev == '/') label = prev + 1;
        }
        total += grep_one_archive(data_archives[i], label, pattern, path_prefix);
    }
    return total > 0 ? 0 : 1;
}

static int cmd_cat_data(char const *file_path) {
    char path[512];
    strncpy(path, file_path, sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    Tool_NormalizeSlashes(path, '\\');
    Tool_TrimEdgeSlashes(path);

    /* Read from every archive that has this file (lowest priority first). */
    int found = 0;
    for (int i = 0; i < data_archive_count; i++) {
        handle_t file;
        if (!data_archives[i]) continue;
        if (!SFileOpenFileEx(data_archives[i], path, SFILE_OPEN_FROM_MPQ, &file)) continue;
        uint32_t sz = SFileGetFileSize(file, NULL);
        char *buf = malloc(sz + 1);
        if (!buf) { SFileCloseFile(file); continue; }
        uint32_t rb = 0;
        SFileReadFile(file, buf, sz, &rb, NULL);
        SFileCloseFile(file);
        buf[rb] = '\0';
        fprintf(stderr, "--- %s ---\n", data_archive_paths[i]);
        fwrite(buf, 1, rb, stdout);
        free(buf);
        found++;
    }
    if (!found) {
        fprintf(stderr, "Cannot find file in any archive: %s\n", path);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    char const *mpq = NULL;
    char const *data = NULL;
    char const *cmd = NULL;
    char const *arg = NULL;
    char **extra = NULL;
    int extra_count = 0;
#ifdef _WIN32
    /* cat writes archive bytes: in the CRT's default text mode every 0x0a became 0x0d 0x0a (war3map.doo). */
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    handle_t archive;
    int rc;

    if (argc < 4) {
        usage();
        return 1;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-mpq") == 0) {
            if (i + 1 >= argc) { usage(); return 1; }
            mpq = argv[++i];
        } else if (strcmp(argv[i], "-data") == 0) {
            if (i + 1 >= argc) { usage(); return 1; }
            data = argv[++i];
        } else if (!cmd) {
            cmd = argv[i];
        } else if (!arg) {
            arg = argv[i];
        } else {
            extra = &argv[i];
            extra_count = argc - i;
            break;
        }
    }

    if ((!mpq && !data) || !cmd) {
        usage();
        return 1;
    }

    /* -data mode: scan data directory, open all archives, then dispatch. */
    if (data) {
        if (!data_open_archives(data)) {
            fprintf(stderr, "No archives found under: %s\n", data);
            return 1;
        }
        if (strcmp(cmd, "grep") == 0) {
            if (!arg) { usage(); data_close_archives(); return 1; }
            rc = cmd_grep_data(arg, extra && extra_count > 0 ? extra[0] : NULL);
        } else if (strcmp(cmd, "cat") == 0) {
            if (!arg) { usage(); data_close_archives(); return 1; }
            rc = cmd_cat_data(arg);
        } else {
            fprintf(stderr, "With -data only grep and cat are supported\n");
            rc = 1;
        }
        data_close_archives();
        return rc;
    }

    if (strcmp(cmd, "create") == 0) {
        return cmd_create(mpq, arg);
    } else if (strcmp(cmd, "pack") == 0) {
        if (!arg) {
            usage();
            return 1;
        }
        if (!extra) {
            fprintf(stderr, "pack requires <src> <archive-file> pairs\n");
            return 1;
        }
        {
            char **pairs = malloc((extra_count + 1) * sizeof(*pairs));
            if (!pairs) { fprintf(stderr, "pack: cannot allocate argument list\n"); return 1; }
            pairs[0] = (char *)arg;
            for (int i = 0; i < extra_count; i++) pairs[i + 1] = extra[i];
            int result = cmd_pack(mpq, extra_count + 1, pairs);
            free(pairs);
            return result;
        }
    }

    if (!SFileOpenArchive(mpq, 0, 0, &archive)) {
        fprintf(stderr, "Cannot open archive: %s\n", mpq);
        return 1;
    }

    if (strcmp(cmd, "grep") == 0) {
        if (!arg) { usage(); SFileCloseArchive(archive); return 1; }
        rc = cmd_grep(archive, arg, extra && extra_count > 0 ? extra[0] : NULL);
    } else if (strcmp(cmd, "ls") == 0) {
        rc = cmd_ls(archive, arg ? arg : "");
    } else if (strcmp(cmd, "list") == 0) {
        rc = cmd_list(archive);
    } else if (strcmp(cmd, "size") == 0 && arg) {
        char path[512];
        snprintf(path, sizeof(path), "%s", arg);
        Tool_NormalizeSlashes(path, '\\');
        Tool_TrimEdgeSlashes(path);
        rc = cmd_size(archive, path);
    } else if (strcmp(cmd, "cat") == 0) {
        char path[512];
        if (!arg) {
            usage();
            SFileCloseArchive(archive);
            return 1;
        }
        strncpy(path, arg, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
        Tool_NormalizeSlashes(path, '\\');
        Tool_TrimEdgeSlashes(path);
        rc = cmd_cat(archive, path);
    } else if (strcmp(cmd, "info") == 0) {
        char path[512];
        if (!arg) {
            usage();
            SFileCloseArchive(archive);
            return 1;
        }
        strncpy(path, arg, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
        Tool_NormalizeSlashes(path, '\\');
        Tool_TrimEdgeSlashes(path);
        rc = cmd_info(archive, path);
    } else if (strcmp(cmd, "verify") == 0) {
        clock_t const start = clock();
        rc = SFileVerifyStrongSignature(archive, mpq) ? 0 : 2;
        printf("%s: strong signature %s (%.1f ms)\n", mpq, rc ? "does not verify" : "verifies", (clock() - start) * 1000.0 / CLOCKS_PER_SEC);
    } else if (strcmp(cmd, "imginfo") == 0) {
        char path[512];
        if (!arg) {
            usage();
            SFileCloseArchive(archive);
            return 1;
        }
        strncpy(path, arg, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
        Tool_NormalizeSlashes(path, '\\');
        Tool_TrimEdgeSlashes(path);
        rc = cmd_imginfo(archive, path);
    } else {
        usage();
        rc = 1;
    }

    SFileCloseArchive(archive);
    return rc;
}
