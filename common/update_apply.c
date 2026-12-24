/*
 * update_apply.c — a downloaded release unpacked into <root>/.oww-update/staged, and at the next start moved over
 * the install (docs/updates.md).
 *
 * Only the release's own files are written: bin/, lib/, share/ and licenses/, and on Windows the executable and the
 * DLLs beside it. A release archive holding anything else is refused before a byte is written, so Warcraft III's
 * files (a Windows install may sit in the Warcraft III folder), maps and the player's config and saves (in
 * ~/.local/share/warcraft-3 or %APPDATA%\warcraft-3) are never replaced. Files the release does not have are left
 * alone. Replaced files go to .oww-update/old (a running Windows executable can be moved but not deleted), which
 * the next start removes.
 */
#include "update.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <zlib.h>
#ifdef _WIN32
#include <direct.h>
#define upd_mkdir(path) _mkdir(path)
#define upd_rmdir(path) _rmdir(path)
#else
#include <unistd.h>
#define upd_mkdir(path) mkdir(path, 0755)
#define upd_rmdir(path) rmdir(path)
#endif

#define UPD_CHUNK 65536 // bytes; one read or inflate step while unpacking
#define UPD_TAR_BLOCK 512 // bytes; a tar header and the unit its data is padded to
#define UPD_ZIP_EOCD 0x06054b50u // "PK\5\6": zip's end-of-central-directory record
#define UPD_ZIP_CENTRAL 0x02014b50u // "PK\1\2": a central directory entry
#define UPD_ZIP_LOCAL 0x04034b50u // "PK\3\4": a local file header
#define UPD_ZIP_TAIL 65557 // bytes; the end record (22) plus the longest zip comment (65535)
#define UPD_MAX_FILES 4096 // files; a release has about 130, so more means a broken archive

/* One file of the staged release: where it goes and whether an older copy was moved aside for it. */
typedef struct {
    PATHSTR rel;
    bool replaced;
} updMove_t;

/* The release's top-level folders; anything else in an archive is refused. */
static cstring_t const upd_dirs[] = {
    "bin",
    "lib",
    "share",
    "licenses",
};

static uint8_t upd_buf[UPD_CHUNK], upd_out[UPD_CHUNK]; /* the download thread unpacks one archive at a time */

static uint16_t upd_le16(uint8_t const *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t upd_le32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
/* a/b into a PATHSTR; false when it does not fit. Not snprintf: MinGW's GCC inlines this into callers with
 * 256-byte arguments and fails -Werror=format-truncation on a fit only the length check here proves. */
static bool upd_join(string_t out, cstring_t a, cstring_t b) {
    size_t const na = strlen(a), nb = strlen(b), sep = na && nb;
    if (na + sep + nb >= MAX_PATHLEN) return false;
    memmove(out, a, na), out[na] = '/', memmove(out + na + sep, b, nb), out[na + sep + nb] = '\0';
    return true;
}
static bool upd_exists(cstring_t path) { struct stat st; return !stat(path, &st); }

/* A relative path from another machine as one inside a folder: '/' separated, without '.' parts; false for a '..',
 * drive, absolute or control-character part. `first` gets its first part and `parts` their count. The updater's
 * archive entries and a LAN share's manifest (lan_share.c) both come from elsewhere and go through it. */
bool UPD_NormalizeEntry(cstring_t name, string_t out, size_t size, string_t first, size_t first_size,
                        uint32_t *parts) {
    char part[MAX_PATHLEN];
    size_t len = 0, n;
    *parts = 0, *first = '\0';
    if (!name || *name == '/' || *name == '\\' || strchr(name, ':') || !size) return false;
    *out = '\0';
    for (cstring_t p = name; *p; p += n + (p[n] != '\0')) {
        n = strcspn(p, "/\\");
        if (n >= sizeof(part)) return false;
        memcpy(part, p, n);
        part[n] = '\0';
        if (!n || !strcmp(part, ".")) continue;
        if (!strcmp(part, "..")) return false;
        FOR_LOOP(i, n)
            if ((unsigned char)part[i] < ' ') return false;
        if (!(*parts)++) strlcpy(first, part, first_size);
        if (len + n + 2 > size) return false;
        len += (size_t)snprintf(out + len, size - len, "%s%s", len ? "/" : "", part);
    }
    return *parts != 0;
}

/* A release archive's entry as a path inside the install (UPD_NormalizeEntry), under one of upd_dirs, a top-level
 * .exe/.dll, or the top-level recomplauncher.json RecompLauncher reads beside the program (docs/recomplauncher.md).
 * False refuses the entry and with it the archive. */
bool UPD_SafeEntry(cstring_t name, string_t out, size_t size) {
    char first[MAX_PATHLEN];
    size_t n;
    uint32_t parts;
    if (!UPD_NormalizeEntry(name, out, size, first, sizeof(first), &parts)) return false;
    if (parts == 1) {
        n = strlen(first);
        return (n > 4 && (!strcasecmp(first + n - 4, ".exe") || !strcasecmp(first + n - 4, ".dll"))) ||
               !strcmp(first, "recomplauncher.json");
    }
    FOR_LOOP(i, sizeof(upd_dirs) / sizeof(*upd_dirs))
        if (parts && !strcmp(first, upd_dirs[i])) return true;
    return false;
}

/* The folders above a file ('/' separated); a LAN share's copy (lan_share.c) makes its folders with it too. */
void UPD_MakeDirs(cstring_t file) {
    PATHSTR path;
    strlcpy(path, file, sizeof(path));
    for (char *p = path + 1; *p; p++)
        if (*p == '/') *p = '\0', upd_mkdir(path), *p = '/';
}

static FILE *upd_create(cstring_t dest, cstring_t rel, string_t path) {
    if (!upd_join(path, dest, rel)) return NULL;
    UPD_MakeDirs(path);
    return fopen(path, "wb");
}

/* A tar header's octal number (GNU and Python pad with zeros, old tars with spaces). */
static uint64_t upd_octal(uint8_t const *p, size_t n) {
    uint64_t v = 0;
    size_t i = 0;
    while (i < n && p[i] == ' ') i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (uint64_t)(p[i] - '0');
    return v;
}

/* Copy (out set) or skip `size` bytes of the gzip stream, then the tar padding after them. */
static bool upd_tar_data(gzFile gz, FILE *out, uint64_t size) {
    uint64_t left = size + (UPD_TAR_BLOCK - size % UPD_TAR_BLOCK) % UPD_TAR_BLOCK;
    for (uint64_t done = 0; left;) {
        unsigned const take = left < UPD_CHUNK ? (unsigned)left : UPD_CHUNK;
        if (gzread(gz, upd_buf, take) != (int)take) return false;
        uint64_t const data = done < size ? (size - done < take ? size - done : take) : 0;
        if (out && data && fwrite(upd_buf, 1, (size_t)data, out) != data) return false;
        done += take, left -= take;
    }
    return true;
}

/* The Linux release: a ustar archive, gzip-compressed, of regular files and folders. */
static bool upd_untar(cstring_t archive, cstring_t dest, string_t err, size_t errsz) {
    uint8_t hdr[UPD_TAR_BLOCK];
    char name[MAX_PATHLEN + 160], rel[MAX_PATHLEN];
    PATHSTR path;
    gzFile gz = gzopen(archive, "rb");
    bool ok = false;
    if (!gz) return snprintf(err, errsz, "cannot open %s", archive), false;
    for (;;) {
        uint32_t sum = 0, zero = 0;
        if (gzread(gz, hdr, sizeof(hdr)) != (int)sizeof(hdr)) { snprintf(err, errsz, "%s ends early", archive); break; }
        FOR_LOOP(i, sizeof(hdr)) sum += (i >= 148 && i < 156) ? ' ' : hdr[i], zero |= hdr[i];
        if (!zero) { ok = true; break; } /* the end-of-archive block */
        if (sum != upd_octal(hdr + 148, 8)) { snprintf(err, errsz, "%s is not a tar archive", archive); break; }
        uint64_t const size = upd_octal(hdr + 124, 12);
        char const type = (char)hdr[156];
        bool const ustar = !memcmp(hdr + 257, "ustar", 6); /* POSIX ustar; GNU's "ustar " keeps times there */
        snprintf(name, sizeof(name), "%.155s%s%.100s", ustar ? (char const *)hdr + 345 : "", ustar && hdr[345] ? "/" : "", (char const *)hdr);
        if (type == '5') {
            if (!upd_tar_data(gz, NULL, size)) { snprintf(err, errsz, "%s ends early", archive); break; }
            continue;
        }
        if (type != '0' && type != '\0') { snprintf(err, errsz, "%s holds %s, which is not a plain file", archive, name); break; }
        if (!UPD_SafeEntry(name, rel, sizeof(rel))) { snprintf(err, errsz, "%s holds %s, which no release has", archive, name); break; }
        FILE *out = upd_create(dest, rel, path);
        if (!out) { snprintf(err, errsz, "cannot write %s", rel); break; }
        bool const copied = upd_tar_data(gz, out, size);
        if (fclose(out) || !copied) { snprintf(err, errsz, "cannot unpack %s", rel); break; }
#ifndef _WIN32
        chmod(path, (upd_octal(hdr + 100, 8) & 0111) ? 0755 : 0644);
#endif
    }
    gzclose(gz);
    return ok;
}

/* One zip entry's data (at `at`, stored or deflated) into out, checked against its size and CRC-32. */
static bool upd_unzip_entry(FILE *f, long at, uint8_t const *entry, FILE *out) {
    uint16_t const method = upd_le16(entry + 10);
    uint32_t const want = upd_le32(entry + 16), packed = upd_le32(entry + 20), size = upd_le32(entry + 24);
    uint32_t left = packed, made = 0;
    uLong crc = crc32(0, NULL, 0);
    z_stream z = { 0 };
    int zr = Z_OK;
    if ((method != 0 && method != 8) || fseek(f, at, SEEK_SET) || (method == 8 && inflateInit2(&z, -MAX_WBITS) != Z_OK))
        return false;
    while (left && zr != Z_STREAM_END) {
        uInt const take = left < UPD_CHUNK ? left : UPD_CHUNK;
        if (fread(upd_buf, 1, take, f) != take) break;
        left -= take;
        if (method == 0) {
            crc = crc32(crc, upd_buf, take), made += take;
            if (fwrite(upd_buf, 1, take, out) != take) break;
            continue;
        }
        z.next_in = upd_buf, z.avail_in = take;
        do {
            z.next_out = upd_out, z.avail_out = UPD_CHUNK;
            zr = inflate(&z, Z_NO_FLUSH);
            uInt const n = UPD_CHUNK - z.avail_out;
            if ((zr != Z_OK && zr != Z_STREAM_END) || fwrite(upd_out, 1, n, out) != n) { zr = Z_DATA_ERROR; break; }
            crc = crc32(crc, upd_out, n), made += n;
            /* If both buffers ended together, refill before calling inflate again. An empty retry can
             * return Z_BUF_ERROR on a valid entry. Only drain without input after the final read. */
        } while (zr == Z_OK && !z.avail_out && (z.avail_in || !left));
        if (zr == Z_DATA_ERROR) break;
    }
    if (method == 8) inflateEnd(&z);
    return made == size && crc == want && (method == 0 ? !left : zr == Z_STREAM_END);
}

/* The Windows release: a zip of stored or deflated files, read through its central directory. */
static bool upd_unzip(cstring_t archive, cstring_t dest, string_t err, size_t errsz) {
    FILE *f = fopen(archive, "rb");
    uint8_t *tail = NULL, *dir = NULL, local[30];
    long end = 0, size = 0, back, at;
    uint32_t count = 0, dir_size = 0, dir_at = 0;
    bool ok = false;
    if (!f) return snprintf(err, errsz, "cannot open %s", archive), false;
    if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 22) {
        back = size < UPD_ZIP_TAIL ? size : UPD_ZIP_TAIL;
        if ((tail = malloc((size_t)back)) && !fseek(f, size - back, SEEK_SET) && fread(tail, 1, (size_t)back, f) == (size_t)back)
            for (end = back - 22; end >= 0 && upd_le32(tail + end) != UPD_ZIP_EOCD; end--) {}
        if (tail && end >= 0)
            count = upd_le16(tail + end + 10), dir_size = upd_le32(tail + end + 12), dir_at = upd_le32(tail + end + 16);
    }
    if (!count || (uint64_t)dir_at + dir_size > (uint64_t)size || !(dir = malloc(dir_size ? dir_size : 1)) ||
        fseek(f, (long)dir_at, SEEK_SET) || fread(dir, 1, dir_size, f) != dir_size) {
        snprintf(err, errsz, "%s is not a zip archive", archive);
        count = 0;
    }
    at = 0;
    for (uint32_t i = 0; i < count; i++) {
        char name[MAX_PATHLEN], rel[MAX_PATHLEN];
        PATHSTR path;
        uint8_t const *e = dir + at;
        uint32_t const nlen = (uint32_t)at + 46 <= dir_size ? upd_le16(e + 28) : 0;
        if (!nlen || upd_le32(e) != UPD_ZIP_CENTRAL || (uint32_t)at + 46 + nlen > dir_size || nlen >= sizeof(name)) {
            snprintf(err, errsz, "%s has a broken directory", archive);
            break;
        }
        memcpy(name, e + 46, nlen);
        name[nlen] = '\0';
        at += 46 + nlen + upd_le16(e + 30) + upd_le16(e + 32);
        if (name[nlen - 1] == '/') {
            ok = i + 1 == count;
            continue;
        }
        if (upd_le16(e + 8) & 1) { snprintf(err, errsz, "%s is encrypted", name); break; }
        if (!UPD_SafeEntry(name, rel, sizeof(rel))) { snprintf(err, errsz, "%s holds %s, which no release has", archive, name); break; }
        long const lat = (long)upd_le32(e + 42);
        if (fseek(f, lat, SEEK_SET) || fread(local, 1, sizeof(local), f) != sizeof(local) || upd_le32(local) != UPD_ZIP_LOCAL) {
            snprintf(err, errsz, "%s has a broken entry %s", archive, name);
            break;
        }
        FILE *out = upd_create(dest, rel, path);
        if (!out) { snprintf(err, errsz, "cannot write %s", rel); break; }
        bool const copied = upd_unzip_entry(f, lat + 30 + upd_le16(local + 26) + upd_le16(local + 28), e, out);
        if (fclose(out) || !copied) { snprintf(err, errsz, "cannot unpack %s", rel); break; }
        ok = i + 1 == count;
    }
    free(tail);
    free(dir);
    fclose(f);
    return ok;
}

/* Unpack a release archive into dest by its kind: .tar.gz (Linux) or .zip (Windows). */
bool UPD_Extract(cstring_t archive, cstring_t dest, string_t err, size_t errsz) {
    size_t const n = strlen(archive);
    if (n > 7 && !strcasecmp(archive + n - 7, ".tar.gz")) return upd_untar(archive, dest, err, errsz);
    if (n > 4 && !strcasecmp(archive + n - 4, ".zip")) return upd_unzip(archive, dest, err, errsz);
    return snprintf(err, errsz, "%s is neither .tar.gz nor .zip", archive), false;
}

/* An AppImage's update: the checked download takes the AppImage's place in one rename, so a failure at any point
 * leaves the old file whole. The running copy keeps the old file open and runs on until it starts the new one. */
bool UPD_ReplaceFile(cstring_t part, cstring_t target, string_t err, size_t errsz) {
#ifdef _WIN32
    (void)part, (void)target;
    return snprintf(err, errsz, "only an AppImage replaces its own file"), false;
#else
    if (chmod(part, 0755))
        return snprintf(err, errsz, "cannot make %.100s executable: %s", part, strerror(errno)), false;
    if (rename(part, target))
        return snprintf(err, errsz, "cannot replace %.100s: %s", target, strerror(errno)), false;
    return true;
#endif
}

void UPD_RemoveTree(cstring_t path) {
    struct stat st;
    DIR *dir;
    if (stat(path, &st)) return;
    if (!S_ISDIR(st.st_mode)) {
        remove(path);
        return;
    }
    if ((dir = opendir(path))) {
        PATHSTR sub;
        for (struct dirent *e; (e = readdir(dir));)
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && upd_join(sub, path, e->d_name)) UPD_RemoveTree(sub);
        closedir(dir);
    }
    upd_rmdir(path);
}

/* Unpack the downloaded archive into <root>/.oww-update/staged and mark it ready for the next start. */
bool UPD_Stage(cstring_t root, cstring_t archive, cstring_t version, string_t err, size_t errsz) {
    PATHSTR staged, ready, exe;
    FILE *f;
    if (!upd_join(staged, root, UPD_DIR "/staged") || !upd_join(ready, root, UPD_DIR "/ready"))
        return snprintf(err, errsz, "the install's path is too long"), false;
    remove(ready);
    UPD_RemoveTree(staged);
    if (!UPD_Extract(archive, staged, err, errsz)) return UPD_RemoveTree(staged), false;
#ifdef UPD_EXE_REL
    if (!upd_join(exe, staged, UPD_EXE_REL) || !upd_exists(exe))
        return UPD_RemoveTree(staged), snprintf(err, errsz, "the release has no %s", UPD_EXE_REL), false;
#else
    (void)exe; /* no platform: there is no executable to look for */
#endif
    if (!(f = fopen(ready, "w")) || fprintf(f, "%s\n", version) < 0 || fclose(f))
        return snprintf(err, errsz, "cannot write %s", ready), false;
    return true;
}

/* Every file under base/rel, depth first. */
static bool upd_list(cstring_t base, cstring_t rel, updMove_t *moves, uint32_t *count) {
    PATHSTR dir, sub, full;
    struct stat st;
    bool ok = true;
    DIR *d = upd_join(dir, base, rel) ? opendir(dir) : NULL;
    if (!d) return false;
    for (struct dirent *e; ok && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!upd_join(sub, rel, e->d_name) || !upd_join(full, base, sub) || stat(full, &st)) ok = false;
        else if (S_ISDIR(st.st_mode)) ok = upd_list(base, sub, moves, count);
        else if (*count >= UPD_MAX_FILES) ok = false;
        else strlcpy(moves[(*count)++].rel, sub, sizeof(moves->rel));
    }
    closedir(d);
    return ok;
}

/* Move the staged files over the install; on a failure put back every file moved so far. */
static bool upd_swap(cstring_t root, updMove_t *moves, uint32_t count, string_t err, size_t errsz) {
    PATHSTR staged, old, from, to, aside;
    uint32_t done = 0;
    upd_join(staged, root, UPD_DIR "/staged");
    upd_join(old, root, UPD_DIR "/old");
    for (; done < count; done++) {
        updMove_t *m = &moves[done];
        if (!upd_join(from, staged, m->rel) || !upd_join(to, root, m->rel) || !upd_join(aside, old, m->rel)) break;
        UPD_MakeDirs(to);
        if ((m->replaced = upd_exists(to))) {
            UPD_MakeDirs(aside);
            remove(aside);
            if (rename(to, aside)) { m->replaced = false; break; }
        }
        if (rename(from, to)) {
            if (m->replaced) rename(aside, to);
            break;
        }
    }
    if (done == count) return true;
    snprintf(err, errsz, "cannot replace %s (is another copy of the game running?)", moves[done].rel);
    while (done--) {
        updMove_t const *m = &moves[done];
        upd_join(from, staged, m->rel), upd_join(to, root, m->rel), upd_join(aside, old, m->rel);
        rename(to, from);
        if (m->replaced) rename(aside, to);
    }
    return false;
}

/* At the start, before anything is loaded: put a staged release newer than this build in place. The caller starts
 * the new executable on UPD_APPLY_DONE. A failure leaves the install and the staged release as they were, so the
 * next start tries again. */
updApply_t UPD_ApplyStaged(cstring_t root, cstring_t running, string_t err, size_t errsz) {
    PATHSTR ready, staged;
    char line[32] = "";
    updVersion_t have, want;
    updMove_t *moves;
    uint32_t count = 0;
    FILE *f;
    if (!UPD_ParseVersion(running, &have) || !upd_join(ready, root, UPD_DIR "/ready") || !(f = fopen(ready, "r")))
        return UPD_APPLY_NONE;
    bool const read = fgets(line, sizeof(line), f) != NULL;
    fclose(f);
    line[strcspn(line, "\r\n")] = '\0';
    upd_join(staged, root, UPD_DIR "/staged");
    if (!read || !UPD_ParseVersion(line, &want) || UPD_CompareVersions(want, have) <= 0) {
        remove(ready);
        UPD_RemoveTree(staged);
        return UPD_APPLY_DISCARDED;
    }
    if (!(moves = calloc(UPD_MAX_FILES, sizeof(*moves)))) return snprintf(err, errsz, "out of memory"), UPD_APPLY_FAILED;
    bool ok = upd_list(staged, "", moves, &count);
    if (!ok) snprintf(err, errsz, "cannot read the staged release %s", line);
    else ok = upd_swap(root, moves, count, err, errsz);
    free(moves);
    if (!ok) return UPD_APPLY_FAILED;
    remove(ready);
    UPD_RemoveTree(staged);
    return UPD_APPLY_DONE;
}
