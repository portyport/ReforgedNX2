#include "games/warcraft-3/common/w3_mapdoc.h"
#include "games/warcraft-3/common/w3_props.h"
#include "common/mapinfo.h"
#include "common/mpq.h"
#include <ctype.h>
#include <stdlib.h>

#define W3MAP_HEADER_SEARCH 1024 // bytes; Storm and common/mpq.c look this far for "MPQ\x1a" behind a map's HM3W header
#define W3MAP_MAX_FILES 4096     // entries; hash table sizing for a saved map, well above any retail map's file count
#define W3MAP_HM3W MAKEFOURCC('H', 'M', '3', 'W') // the map header's magic, its first four bytes
#define W3MAP_HEADER_FIXED 17    // bytes of the header that are not the name: magic, zero, the name's NUL, flags, users

/* Files a map may hold that no listfile is needed to find: the map's own files besides the codec ones. Protected maps
 * strip the (listfile); these and the imports war3map.imp names are what can still be read from them. */
static cstring_t const w3map_known_names[] = {
    "war3map.w3i", "war3map.w3e", "war3map.doo", "war3mapUnits.doo", "war3map.w3r", "war3map.w3c", "war3map.w3s",
    "war3map.wts", "war3map.j", "scripts\\war3map.j", "war3map.lua", "war3map.wpm", "war3map.shd", "war3map.w3u",
    "war3map.w3t", "war3map.w3b", "war3map.w3d", "war3map.w3a", "war3map.w3h", "war3map.w3q", "war3map.w3o",
    "war3map.imp", "war3map.mmp", "war3map.wtg", "war3map.wct", "war3map.wai", "war3mapMap.blp", "war3mapMap.tga",
    "war3mapPreview.tga", "war3mapPath.tga", "war3mapMisc.txt", "war3mapSkin.txt", "war3mapExtra.txt",
    "war3mapSkin.w3u", "war3mapSkin.w3t", "war3mapSkin.w3b", "war3mapSkin.w3d", "war3mapSkin.w3a",
    "war3mapSkin.w3h", "war3mapSkin.w3q", "conversation.json",
};

/* Archive bookkeeping that a save rebuilds ((listfile)) or that no longer matches the new archive ((attributes)
 * holds per-block CRCs and times, (signature) a signature over the old bytes). */
static cstring_t const w3map_archive_names[] = { "(listfile)", "(attributes)", "(signature)" };

static bool W3Map_SameName(cstring_t a, cstring_t b) {
    for (; *a && *b; a++, b++) {
        char const x = *a == '/' ? '\\' : (char)tolower((unsigned char)*a);
        char const y = *b == '/' ? '\\' : (char)tolower((unsigned char)*b);
        if (x != y) return false;
    }
    return *a == *b;
}

w3MapFile_t *W3Map_Find(w3MapDoc_t const *doc, cstring_t name) {
    FOR_EACH_ARRAY(w3MapFile_t, file, doc->files) if (W3Map_SameName(file->name, name)) return file;
    return NULL;
}

/* Read one named file into the document; a name the archive does not hold is skipped. */
static bool W3Map_ReadFile(w3MapDoc_t *doc, handle_t archive, cstring_t name, uint32_t *cap) {
    handle_t handle;
    uint32_t size, got = 0;
    FOR_LOOP(i, sizeof(w3map_archive_names) / sizeof(*w3map_archive_names))
        if (W3Map_SameName(name, w3map_archive_names[i])) return true;
    if (W3Map_Find(doc, name) || !SFileOpenFileEx(archive, name, SFILE_OPEN_FROM_MPQ, &handle)) return true;
    size = SFileGetFileSize(handle, NULL);
    uint8_t *bytes = malloc(size ? size : 1);
    bool const ok = bytes && (!size || (SFileReadFile(handle, bytes, size, &got, NULL) && got == size));
    SFileCloseFile(handle);
    if (!ok) {
        free(bytes);
        fprintf(stderr, "W3Map_Open: cannot read %s (%u of %u bytes)\n", name, got, size);
        return false;
    }
    if (ARRAY_COUNT(doc->files) == *cap) {
        uint32_t const next = MAX(*cap * 2, 32u);
        w3MapFile_t *grown = realloc(doc->files, next * sizeof(*grown));
        if (!grown) return free(bytes), false;
        doc->files = grown, *cap = next;
    }
    doc->files[ARRAY_COUNT(doc->files)++] = (w3MapFile_t){
        .name = strdup(name), .kind = W3_FileKind(name), .bytes = bytes, .bytes_count = size,
    };
    return doc->files[ARRAY_COUNT(doc->files) - 1].name != NULL;
}

/* Imported files are named by war3map.imp: flags 5 and 8 put them under war3mapImported\, 10 and 13 keep the path. */
static bool W3Map_ReadImports(w3MapDoc_t *doc, handle_t archive, uint32_t *cap) {
    w3MapFile_t *imp = W3Map_Find(doc, "war3map.imp");
    char err[160];
    if (!imp) return true;
    impFile_t *list = W3_DecodeFile(W3F_IMP, imp->bytes, ARRAY_COUNT(imp->bytes), NULL, err, sizeof(err));
    bool ok = true;
    if (!list) return true;
    FOR_EACH_ARRAY(impEntry_t, entry, list->files) {
        char path[1024];
        cstring_t const folder = entry->flags == 5 || entry->flags == 8 ? "war3mapImported\\" : "";
        snprintf(path, sizeof(path), "%s%s", folder, entry->path);
        ok &= W3Map_ReadFile(doc, archive, path, cap);
    }
    W3_FreeFile(W3F_IMP, list);
    return ok;
}

bool W3Map_Open(w3MapDoc_t *doc, uint8_t const *data, uint32_t size, char *err, size_t errsz) {
    handle_t archive, find;
    sfileFindData_t found;
    uint32_t cap = 0, at = 0;
    bool ok = true;

    memset(doc, 0, sizeof(*doc));
    while (at + 4 <= MIN(size, W3MAP_HEADER_SEARCH) && memcmp(data + at, "MPQ\x1a", 4)) at++;
    if (at + 4 > MIN(size, W3MAP_HEADER_SEARCH)) return snprintf(err, errsz, "no MPQ header"), false;
    if (at && (doc->prefix = malloc(at))) memcpy(doc->prefix, data, at), ARRAY_COUNT(doc->prefix) = at;
    if (!SFileOpenArchiveFromMemory(data, size, 0, &archive)) return snprintf(err, errsz, "not an MPQ archive"), false;
    if ((find = SFileFindFirstFile(archive, "*", &found, NULL))) {
        doc->listed = true;
        do ok &= W3Map_ReadFile(doc, archive, found.cFileName, &cap);
        while (SFileFindNextFile(find, &found));
        SFileFindClose(find);
    }
    FOR_LOOP(i, sizeof(w3map_known_names) / sizeof(*w3map_known_names))
        ok &= W3Map_ReadFile(doc, archive, w3map_known_names[i], &cap);
    ok &= W3Map_ReadImports(doc, archive, &cap);
    FOR_LOOP(i, sizeof(w3map_archive_names) / sizeof(*w3map_archive_names)) {
        handle_t handle;
        if (SFileOpenFileEx(archive, w3map_archive_names[i], SFILE_OPEN_FROM_MPQ, &handle))
            doc->dropped++, SFileCloseFile(handle);
    }
    doc->held = SFileCountFiles(archive);
    SFileCloseArchive(archive);
    if (!ok) snprintf(err, errsz, "some files could not be read");
    return ok;
}

static void W3Map_DecodeOne(w3MapDoc_t *doc, w3MapFile_t *file) {
    if (file->kind == W3F_RAW || file->data) return;
    file->data = W3_DecodeFile(file->kind, file->bytes, ARRAY_COUNT(file->bytes), &doc->ctx, file->note, sizeof(file->note));
}

void W3Map_Decode(w3MapDoc_t *doc) {
    w3MapFile_t *info = W3Map_Find(doc, "war3map.w3i");
    if (info) {
        W3Map_DecodeOne(doc, info);
        doc->ctx = W3_MapContext(info->data);
    }
    FOR_EACH_ARRAY(w3MapFile_t, file, doc->files) W3Map_DecodeOne(doc, file);
}

bool W3Map_EncodeFile(w3MapFile_t const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz) {
    if (file->data) return W3_EncodeFile(file->kind, file->data, out, size, err, errsz);
    *size = ARRAY_COUNT(file->bytes);
    *out = malloc(MAX(ARRAY_COUNT(file->bytes), 1u));
    if (!*out) return snprintf(err, errsz, "out of memory"), false;
    memcpy(*out, file->bytes, ARRAY_COUNT(file->bytes));
    return true;
}

uint8_t const *W3Map_Blob(w3MapFile_t const *file, uint32_t *size) {
    blobFile_t const *blob = file ? file->data : NULL;
    bool const held = blob && (file->kind == W3F_J || file->kind == W3F_SHD || file->kind == W3F_WTG || file->kind == W3F_WCT);
    *size = held ? ARRAY_COUNT(blob->bytes) : file ? ARRAY_COUNT(file->bytes) : 0;
    return held ? blob->bytes : file ? file->bytes : NULL;
}

bool W3Map_RoundTrips(w3MapFile_t *file) {
    uint8_t *out;
    uint32_t size;
    if (!file->data) return false;
    if (!W3Map_EncodeFile(file, &out, &size, file->note, sizeof(file->note))) return false;
    uint32_t at = 0;
    while (at < size && at < ARRAY_COUNT(file->bytes) && out[at] == file->bytes[at]) at++;
    free(out);
    if (at == size && size == ARRAY_COUNT(file->bytes)) return true;
    snprintf(file->note, sizeof(file->note), "writes %u bytes, read %u; differs from offset %u", size, ARRAY_COUNT(file->bytes), at);
    return false;
}

bool W3Map_Changed(w3MapFile_t const *file) {
    uint8_t *out;
    uint32_t size;
    char err[160];
    if (!file->data) return false;
    if (!W3Map_EncodeFile(file, &out, &size, err, sizeof(err))) return true;
    /* an empty file encodes to no buffer at all: memcmp is not called with it */
    bool const same = size == ARRAY_COUNT(file->bytes) && (!size || !memcmp(out, file->bytes, size));
    free(out);
    return !same;
}

bool W3Map_Add(w3MapDoc_t *doc, w3MapFile_t const *in, char *err, size_t errsz) {
    w3MapFile_t f = { .name = strdup(in->name), .kind = in->kind, .bytes = in->bytes };
    uint32_t size = ARRAY_COUNT(in->bytes);
    bool ok = f.name && (f.kind == W3F_RAW || W3_EncodeFile(f.kind, in->data, &f.bytes, &size, err, errsz));
    if (f.kind != W3F_RAW) W3_FreeFile(f.kind, in->data);
    ARRAY_COUNT(f.bytes) = size;
    ok = ok && (f.kind == W3F_RAW || (f.data = W3_DecodeFile(f.kind, f.bytes, size, &doc->ctx, err, errsz)));
    w3MapFile_t *grown = ok ? realloc(doc->files, (ARRAY_COUNT(doc->files) + 1) * sizeof(*grown)) : NULL;
    if (!grown) {
        if (ok || !f.name) snprintf(err, errsz, "out of memory for %s", in->name);
        return W3_FreeFile(f.kind, f.data), free(f.name), free(f.bytes), false;
    }
    doc->files = grown, doc->files[ARRAY_COUNT(doc->files)++] = f;
    return true;
}

void W3Map_Header(w3iFile_t const *w3i, wtsFile_t const *wts, uint8_t out[W3MAP_HEADER]) {
    uint32_t const magic = W3MAP_HM3W;
    uint32_t players = 0;
    cstring_t const name = W3_TextOf(wts, w3i->name);
    /* The count is of the user (human) slots, not of every player: all 337 maps of the 1.29.2 install hold that, 149
     * of them with computer or neutral players besides (maptool -roundtrip). New Map's header counted every player,
     * which only its one user player made right. */
    FOR_EACH_ARRAY(w3iPlayer_t, p, w3i->playerList) players += p->type == kPlayerTypeHuman;
    /* TODO: a name too long for the header is cut; what World Editor does with one is not known (the longest of the
     * install's 187 maps has 34 bytes) */
    size_t const len = MIN(strlen(name), (size_t)W3MAP_HEADER - W3MAP_HEADER_FIXED);
    memset(out, 0, W3MAP_HEADER);
    memcpy(out, &magic, 4), memcpy(out + 8, name, len); /* the name's NUL is the memset's */
    memcpy(out + 9 + len, &w3i->flags, 4), memcpy(out + 13 + len, &players, 4);
}

/* Whether a save writes the header World Editor would (into head) rather than the bytes read before the archive: a
 * map read with an HM3W header whose war3map.w3i is decoded. A map read without one (a bare archive, which World
 * Editor does not write) is saved without one, as it always was; one whose war3map.w3i is kept as read keeps the
 * header as read, since no edit can have changed the fields it copies; one whose name is a TRIGSTR_ reference no
 * decoded war3map.wts holds keeps it too, logged, rather than showing the reference in the map list. */
static bool W3Map_FreshHeader(w3MapDoc_t const *doc, uint8_t head[W3MAP_HEADER]) {
    w3MapFile_t const *info = W3Map_Find(doc, "war3map.w3i"), *strs = W3Map_Find(doc, "war3map.wts");
    w3iFile_t const *w3i = info ? info->data : NULL;
    wtsFile_t const *wts = strs ? strs->data : NULL;
    uint32_t magic = 0;
    if (ARRAY_COUNT(doc->prefix) >= 4) memcpy(&magic, doc->prefix, 4);
    if (magic != W3MAP_HM3W || !w3i) return false;
    if (w3i->name && !strncmp(w3i->name, "TRIGSTR_", 8) && W3_TrigStr(wts, w3i->name) < 0)
        return fprintf(stderr, "W3Map_Save: the map's name %s is in no war3map.wts read; its header is kept as read\n", w3i->name), false;
    W3Map_Header(w3i, wts, head);
    return true;
}

bool W3Map_Save(w3MapDoc_t const *doc, cstring_t path, char *err, size_t errsz) {
    handle_t archive;
    bool ok = true;
    uint8_t head[W3MAP_HEADER];
    uint32_t const slots = MAX(ARRAY_COUNT(doc->files) + 1, W3MAP_MAX_FILES);
    /* The header used to be written back as read, so a map renamed, given players or flags (Map Properties, the
     * Scenario dialog, the melee rule, ed_mapinfo) and saved kept its old name, flags and player count in the game's
     * map list, which reads the header without opening the archive. World Editor writes it fresh at every save. */
    bool const fresh = W3Map_FreshHeader(doc, head);
    if (!SFileCreateArchiveWithPrefix(path, fresh ? head : doc->prefix, fresh ? W3MAP_HEADER : ARRAY_COUNT(doc->prefix), slots, &archive))
        return snprintf(err, errsz, "cannot create %s", path), false;
    FOR_EACH_ARRAY(w3MapFile_t, file, doc->files) {
        uint8_t *bytes;
        uint32_t size;
        if (!W3Map_EncodeFile(file, &bytes, &size, err, errsz)) {
            ok = false;
            break;
        }
        ok = SFileAddFileFromBuffer(archive, file->name, bytes, size);
        free(bytes);
        if (!ok) {
            snprintf(err, errsz, "cannot add %s", file->name);
            break;
        }
    }
    if (!SFileCloseArchive(archive) && ok) return snprintf(err, errsz, "cannot finish %s", path), false;
    return ok;
}

w3MapFile_t *W3Map_AddData(w3MapDoc_t *doc, cstring_t name, void *data) {
    w3MapFile_t *grown = realloc(doc->files, (ARRAY_COUNT(doc->files) + 1) * sizeof(*grown));
    char *copy = strdup(name);
    if (grown) doc->files = grown;
    if (!grown || !copy) return free(copy), NULL;
    grown[ARRAY_COUNT(doc->files)] = (w3MapFile_t){ .name = copy, .kind = W3_FileKind(name), .data = data };
    return &grown[ARRAY_COUNT(doc->files)++];
}

void W3Map_Remove(w3MapDoc_t *doc, w3MapFile_t *file) {
    W3_FreeFile(file->kind, file->data), free(file->name), free(file->bytes);
    memmove(file, file + 1, (size_t)(doc->files + ARRAY_COUNT(doc->files) - file - 1) * sizeof(*file));
    ARRAY_COUNT(doc->files)--;
}

void W3Map_Free(w3MapDoc_t *doc) {
    FOR_EACH_ARRAY(w3MapFile_t, file, doc->files) {
        W3_FreeFile(file->kind, file->data);
        free(file->name);
        free(file->bytes);
    }
    free(doc->files);
    free(doc->prefix);
    memset(doc, 0, sizeof(*doc));
}
