/*
 * casc_reader.inc - read-only CASC storage of a Warcraft III: Reforged install, behind the SFile API (common/mpq.c).
 *
 * common/mpq.c includes this file, so every module that links the archive reader opens a Reforged folder exactly as it
 * opens an .mpq: SFileOpenArchive(<folder with .build.info>). docs/nx/casc.md describes the format, the layers and the
 * names. Nothing here decrypts: a frame stored encrypted fails to read and says so.
 *
 * On disk: .build.info names the active build config, which lists the "vfs" manifests. Data/data/XX*.idx map a file's
 * 9-byte encoded key to a place in Data/data/data.NNN, where it is stored as BLTE frames. The manifests are TVFS prefix
 * trees from path to key; one manifest's entry may be another manifest, its paths following after a ':'.
 */

#include "shared.h"
#include <ctype.h>
#include <dirent.h>

#define CASC_EKEY 9               // bytes; how much of an encoded key the indexes and manifests keep
#define CASC_BUCKETS 16           // index files; the key's bytes folded to four bits choose one
#define CASC_INDEX_ENTRY 18       // bytes; key, 5-byte place, 4-byte size
#define CASC_SEGMENT_BITS 30      // bits of the 5-byte place that are the offset in one data file; the rest number it
#define CASC_SPAN_HEADER 30       // bytes before the BLTE signature: reversed key, size, flags, two checksums
#define CASC_MAX_DATA 1024        // data files; what 10 bits of a place can number
#define CASC_MAX_VFS 256          // manifests; 3.0.1.24371 lists 86
#define CASC_MAX_LAYERS 16        // mounted name prefixes, searched in order
#define CASC_MAX_PATH 512         // bytes; the longest name in 3.0.1 is under 200
#define CASC_MAX_DEPTH 64         // nested path-table folders; a damaged manifest must not overflow the stack
#define CASC_MAX_FRAMES 0x10000   // frames; 64K frames of 256 KiB is far past the largest movie
#define CASC_MAX_MANIFEST (64 << 20) // bytes; a manifest is under 2 MiB, more means a damaged size
#define CASC_NESTED 4             // map archives held open; a game reads its own map and its campaign's next
#define CASC_ROOT "war3.w3mod:"   // the manifest entry that holds the game's data; the rest is installers and programs
#define CASC_LOCALES "_locales\\" // the folder of language layers under it and under each graphics layer
#define CASC_MOD "_quenching.w3mod:" // before every name of the player's own Quenching Mod folder (docs/nx/quenching.md)
#define CASC_MOD_FILES 16             // its data files
#define CASC_MOD_LIGHT CASC_MOD "_light.w3mod:" // before the table that names its lighter trees
#define CASC_MOD_FORMAT "reforged-nx quenching 1" // how files.txt begins; tools/quenching/setup.py writes it
#define CASC_MOD_CHANGES ".changes" // after a table's name: the rows the mod gives new values, not the table (casc_changes.inc)
#define CASC_MOD_TABLES 16          // the most of them
#define CASC_MOD_BORROWED 1024      // the most files of the mod's that are the game's in other colours (casc_borrow.inc)
#define CASC_TEXT 1                // what a language layer is searched for: all but sounds
#define CASC_SPEECH 2              // sounds

/* One stored file. Names live in cascStorage_t.names, lowercase, with '\' between folders. */
typedef struct {
    uint32_t name;    /* offset in names */
    uint32_t hash;    /* Casc_Hash of the name */
    uint32_t size;    /* bytes once decoded */
    uint32_t encoded; /* bytes in the data file, span header included */
    uint32_t offset;  /* in the data file */
    uint32_t data;    /* which data.NNN */
} cascEntry_t;

/* A map archive opened out of the storage and kept, since the renderer and the game ask a map for many files. `users`
 * counts the open files that read from it. */
typedef struct {
    char name[CASC_MAX_PATH];
    uint8_t *memory;
    handle_t archive;
    _Atomic uint32_t users;
    uint32_t used_at;
} cascNested_t;

/* A file of the mod's that is read from the game. */
typedef struct {
    uint32_t entry;             /* its number in entries */
    uint32_t source;            /* the game's file: offset in names */
    int32_t tint[12];
    uint32_t recipe;            /* bytes of the recipe the pack has in its place, 0 for a picture */
    bool made;                  /* false: taken as it is */
    _Atomic bool works;         /* the recipe has been followed once: this is the game it was written for */
} cascBorrowed_t;

/* A piece of a text, without a terminator. */
typedef struct { cstring_t at; uint32_t size; } cascText_t;

#define CASC_TABLES 7 // rows of casc_tables (casc_tables.inc)
#define CASC_BALANCES 4 // rows of casc_balances
#define CASC_TABLE_SETS (GRAPHICS_MODES * 3) // a skin's keys depend on the graphics, and the mod has skins of its own, others with lighter trees

typedef struct cascStorage_s {
    char path[MAX_PATHLEN * 2];   /* the install folder */
    char build[33], locale[8];    /* the install's own language, its first text one */
    char texts[128], speeches[128]; /* the installed languages, each followed by a space */
    uint8_t language[CASC_MAX_LAYERS]; /* of a layer: CASC_TEXT, CASC_SPEECH, or 0 for both and for no language */
    FILE *data[CASC_MAX_DATA + CASC_MOD_FILES]; /* opened on first use, under the archive's lock; the mod's last */
    char mod_path[MAX_PATHLEN * 2], mod_version[32]; /* the mod's folder and what files.txt calls it; "" without one */
    uint8_t mod_graphics;         /* a bit for each graphics mode the mod has day/night models for */
    struct { uint32_t name; _Atomic(cascText_t *) text; } changed[CASC_MOD_TABLES]; /* the mod's tables that are only changes: the entry's name, and the whole table once opened */
    uint32_t num_changed;
    cascBorrowed_t borrowed[CASC_MOD_BORROWED];
    uint32_t num_borrowed;
    bool mod_light;               /* the mod's trees of fewer triangles */
    uint8_t mod;                  /* the look shown, quenchingLook_t; 0: the mod's layers are not mounted */
    char *names;
    uint32_t names_size, names_cap;
    ARRAY(cascEntry_t, entries);
    uint32_t entries_cap;
    uint32_t *slots;              /* open addressing over entries: index + 1, 0 is free */
    uint32_t slot_mask;
    char layers[CASC_MAX_LAYERS][64]; /* searched first to last, each a prefix such as "_locales\\enus.w3mod:" */
    uint32_t num_layers;
    graphicsMode_t graphics;
    uint32_t classic; /* CLASSIC_ART_* */
    char *aliases;                /* "from\0to\0" pairs of filealiases.json, ended by an empty string */
    uint32_t *alias_slots;        /* open addressing over both names of each pair: twice its offset in aliases, + 1 for "to", + 1 */
    uint32_t alias_mask;
    cascNested_t nested[CASC_NESTED];
    char absent[CASC_MAX_PATH];   /* the last map archive asked for that the storage has not */
    uint32_t clock;               /* counts nested lookups, for used_at */
    _Atomic(cascText_t *) tables[CASC_TABLE_SETS * CASC_TABLES * CASC_BALANCES]; /* casc_tables.inc, each built when first opened */
    /* Only while the storage opens. */
    uint8_t *index[CASC_BUCKETS];
    uint32_t index_count[CASC_BUCKETS];
    uint8_t vfs[CASC_MAX_VFS][CASC_EKEY];
    uint32_t num_vfs, missing, multispan;
} cascStorage_t;

typedef struct {
    uint32_t offset;            /* from the BLTE signature */
    uint32_t encoded, position, size; /* bytes stored, where its decoded bytes start in the file, and how many */
} cascFrame_t;

/* An open file: its frame table is read with the first byte asked for, so testing that a file exists costs no read. */
typedef struct cascFile_s {
    cascStorage_t *casc;
    sysMutex_t *lock;           /* the archive's: guards the shared data-file streams */
    cascEntry_t entry;
    ARRAY(cascFrame_t, frames);
    uint8_t *cache;             /* the last frame read in part */
    uint32_t cached;            /* its number + 1 */
    cascText_t const *table;    /* read instead of the stored bytes */
    cascBorrowed_t const *borrowed; /* made from the game's files */
    uint8_t *made;              /* all of it, once the first byte is asked for */
} cascFile_t;

static uint32_t Casc_BE(uint8_t const *p, uint32_t bytes) {
    uint32_t v = 0;
    while (bytes--) v = v << 8 | *p++;
    return v;
}

static uint32_t Casc_LE32(uint8_t const *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static char Casc_Fold(char c) { return c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* FNV-1a over the folded name; `hash` continues an earlier part, so a layer's prefix and a name need no joining. */
static uint32_t Casc_Hash(uint32_t hash, cstring_t s) {
    for (; *s; s++) hash = (hash ^ (uint8_t)Casc_Fold(*s)) * 16777619u;
    return hash;
}
#define CASC_HASH_SEED 2166136261u // FNV-1a's 32-bit offset basis

/* ------------------------------------------------------------------------------------------------ stored bytes */

static bool Casc_ReadData(cascStorage_t *casc, uint32_t number, uint32_t offset, void *out, uint32_t size) {
    if (number >= CASC_MAX_DATA + CASC_MOD_FILES) return false;
    if (!casc->data[number]) {
        char path[MAX_PATHLEN * 3];
        if (number < CASC_MAX_DATA) snprintf(path, sizeof(path), "%s/Data/data/data.%03u", casc->path, number);
        else snprintf(path, sizeof(path), "%s/data.%03u", casc->mod_path, number - CASC_MAX_DATA);
        if (!(casc->data[number] = fopen(path, "rb"))) return fprintf(stderr, "CASC: cannot open %s\n", path), false;
        setvbuf(casc->data[number], NULL, _IONBF, 0); /* reads are whole frames; stdio's copy would only cost */
    }
    return !fseek(casc->data[number], (long)offset, SEEK_SET) && fread(out, 1, size, casc->data[number]) == size;
}

static bool Casc_Inflate(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t dst_size) {
    z_stream zs = { .next_in = (Bytef *)src, .avail_in = src_size, .next_out = dst, .avail_out = dst_size };
    if (inflateInit(&zs) != Z_OK) return false;
    int const result = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    return result == Z_STREAM_END && zs.total_out == dst_size;
}

/* One BLTE frame: a mode letter, then the bytes stored as they are or deflated. */
static bool Casc_DecodeFrame(uint8_t const *src, uint32_t src_size, uint8_t *dst, uint32_t dst_size) {
    if (!src_size) return false;
    switch (*src) {
    case 'N':
        if (src_size - 1 != dst_size) return false;
        memcpy(dst, src + 1, dst_size);
        return true;
    case 'Z': return Casc_Inflate(src + 1, src_size - 1, dst, dst_size);
    case 'E': return fprintf(stderr, "CASC: a frame is stored encrypted; it is not read\n"), false;
    default: return fprintf(stderr, "CASC: unknown frame type 0x%02x\n", *src), false;
    }
}

/* Reads the frame table of a file at `entry`. Caller holds the archive's lock. */
static bool Casc_ReadFrames(cascFile_t *file) {
    cascEntry_t const *entry = &file->entry;
    uint8_t head[12], *table;
    uint32_t header, count, offset, position = 0;

    if (entry->encoded < CASC_SPAN_HEADER + 9 ||
        !Casc_ReadData(file->casc, entry->data, entry->offset + CASC_SPAN_HEADER, head, 8) || memcmp(head, "BLTE", 4))
        return false;
    if (!(header = Casc_BE(head + 4, 4))) { /* no table: all of it is one frame */
        if (!(file->frames = malloc(sizeof(*file->frames)))) return false;
        file->frames[0] = (cascFrame_t){ 8, entry->encoded - CASC_SPAN_HEADER - 8, 0, entry->size };
        ARRAY_COUNT(file->frames) = 1;
        return true;
    }
    if (!Casc_ReadData(file->casc, entry->data, entry->offset + CASC_SPAN_HEADER + 8, head + 8, 4)) return false;
    count = Casc_BE(head + 9, 3);
    if (!count || count > CASC_MAX_FRAMES || header != 12 + count * 24 || header > entry->encoded) return false;
    table = malloc(count * 24);
    file->frames = malloc(count * sizeof(*file->frames));
    bool ok = table && file->frames &&
              Casc_ReadData(file->casc, entry->data, entry->offset + CASC_SPAN_HEADER + 12, table, count * 24);
    offset = header;
    for (uint32_t i = 0; ok && i < count; i++) {
        cascFrame_t const frame = { offset, Casc_BE(table + i * 24, 4), position, Casc_BE(table + i * 24 + 4, 4) };
        ok = frame.encoded <= entry->encoded - CASC_SPAN_HEADER - offset && frame.size <= entry->size - position;
        file->frames[i] = frame, offset += frame.encoded, position += frame.size;
    }
    free(table);
    if (ok && position == entry->size) return ARRAY_COUNT(file->frames) = count, true;
    SAFE_DELETE(file->frames, free);
    return false;
}

/* A frame may be megabytes. Between its pieces another thread gets its turn: the game's logic could wait a third of a second
 * with a voice of 100 KB while a card gave a track or a texture to a loader. */
#define CASC_READ_PIECE (256u << 10)
static bool Casc_ReadFrame(cascFile_t *file, cascFrame_t const *frame, uint8_t *out) {
    uint8_t *stored = malloc(frame->encoded ? frame->encoded : 1);
    uint32_t const start = file->entry.offset + CASC_SPAN_HEADER + frame->offset;
    bool ok = true;
    if (!stored) return false;
    for (uint32_t at = 0; ok && at < frame->encoded; at += CASC_READ_PIECE) {
        Sys_MutexLock(file->lock);
        ok = Casc_ReadData(file->casc, file->entry.data, start + at, stored + at, MIN(CASC_READ_PIECE, frame->encoded - at));
        Sys_MutexUnlock(file->lock);
    }
    ok = ok && Casc_DecodeFrame(stored, frame->encoded, out, frame->size);
    free(stored);
    return ok;
}

static uint8_t *Casc_Load(cascStorage_t *casc, sysMutex_t *lock, cascEntry_t const *entry);
static bool Casc_MakeFile(cascFile_t *file); /* casc_borrow.inc */

/* Reads decoded bytes [offset, offset + size). Whole frames go straight to `out`; a part is copied from the cache. */
static bool Casc_ReadFile(cascFile_t *file, uint32_t offset, uint8_t *out, uint32_t size) {
    if (file->table) return memcpy(out, file->table->at + offset, size), true;
    if (file->borrowed) return Casc_MakeFile(file) && memcpy(out, file->made + offset, size);
    if (!file->frames) {
        Sys_MutexLock(file->lock);
        bool const ok = Casc_ReadFrames(file);
        Sys_MutexUnlock(file->lock);
        if (!ok) return fprintf(stderr, "CASC: %s is damaged\n", file->casc->names + file->entry.name), false;
    }
    FOR_LOOP(i, ARRAY_COUNT(file->frames)) {
        cascFrame_t const *frame = file->frames + i;
        if (!size) break;
        if (offset >= frame->position + frame->size) continue;
        uint32_t const skip = offset - frame->position, part = MIN(size, frame->size - skip);
        if (part == frame->size) {
            if (!Casc_ReadFrame(file, frame, out)) return false;
        } else {
            if (file->cached != i + 1) {
                uint8_t *cache = realloc(file->cache, frame->size);
                file->cached = 0;
                if (!cache) return false;
                file->cache = cache;
                if (!Casc_ReadFrame(file, frame, cache)) return false;
                file->cached = i + 1;
            }
            memcpy(out, file->cache + skip, part);
        }
        out += part, offset += part, size -= part;
    }
    return !size;
}

static void Casc_CloseFile(cascFile_t *file) {
    if (!file) return;
    free(file->frames);
    free(file->cache);
    free(file->made);
    free(file);
}

static uint8_t *Casc_Load(cascStorage_t *casc, sysMutex_t *lock, cascEntry_t const *entry) {
    cascFile_t file = { .casc = casc, .lock = lock, .entry = *entry };
    uint8_t *bytes = malloc((size_t)entry->size + 1);
    if (bytes && !Casc_ReadFile(&file, 0, bytes, entry->size)) SAFE_DELETE(bytes, free);
    if (bytes) bytes[entry->size] = 0;
    free(file.frames);
    free(file.cache);
    return bytes;
}

/* --------------------------------------------------------------------------------------------- opening a storage */

/* The newest index of each bucket: XXVVVVVVVV.idx, XX the bucket and V its version, both hexadecimal. */
static bool Casc_LoadIndexes(cascStorage_t *casc) {
    char path[MAX_PATHLEN * 3], folder[MAX_PATHLEN * 2 + 16];
    uint32_t newest[CASC_BUCKETS] = { 0 }, bucket, version;
    struct dirent *entry;

    snprintf(folder, sizeof(folder), "%s/Data/data", casc->path);
    DIR *dir = opendir(folder);
    if (!dir) return fprintf(stderr, "CASC: no folder %s\n", folder), false;
    while ((entry = readdir(dir)))
        if (strlen(entry->d_name) == 14 && !strcasecmp(entry->d_name + 10, ".idx") &&
            sscanf(entry->d_name, "%2x%8x", &bucket, &version) == 2 && bucket < CASC_BUCKETS)
            newest[bucket] = MAX(newest[bucket], version);
    closedir(dir);
    FOR_LOOP(i, CASC_BUCKETS) {
        uint8_t head[0x28];
        snprintf(path, sizeof(path), "%s/%02x%08x.idx", folder, i, newest[i]);
        FILE *file = fopen(path, "rb");
        /* A 16-byte header block after its size and hash, padded to 0x20; then the entries' size and hash. */
        bool ok = file && fread(head, 1, sizeof(head), file) == sizeof(head) && head[8] == 7 && head[12] == 4 &&
                  head[13] == 5 && head[14] == CASC_EKEY && head[15] == CASC_SEGMENT_BITS;
        uint32_t const size = ok ? Casc_LE32(head + 0x20) / CASC_INDEX_ENTRY * CASC_INDEX_ENTRY : 0;
        ok = ok && size && (casc->index[i] = malloc(size)) && fread(casc->index[i], 1, size, file) == size;
        casc->index_count[i] = size / CASC_INDEX_ENTRY;
        if (file) fclose(file);
        if (!ok) return fprintf(stderr, "CASC: cannot read index %s\n", path), false;
    }
    return true;
}

/* Where the bytes of an encoded key are; false for a file this install did not download (another language's). */
static bool Casc_Locate(cascStorage_t const *casc, uint8_t const *key, cascEntry_t *out) {
    uint8_t fold = 0;
    FOR_LOOP(i, CASC_EKEY) fold ^= key[i];
    uint32_t const bucket = (fold & 15) ^ (fold >> 4);
    uint32_t low = 0, high = casc->index_count[bucket];
    while (low < high) {
        uint32_t const middle = low + (high - low) / 2;
        uint8_t const *entry = casc->index[bucket] + middle * CASC_INDEX_ENTRY;
        int const order = memcmp(key, entry, CASC_EKEY);
        if (!order) {
            uint64_t const place = (uint64_t)entry[9] << 32 | Casc_BE(entry + 10, 4);
            out->data = (uint32_t)(place >> CASC_SEGMENT_BITS);
            out->offset = (uint32_t)(place & ((1u << CASC_SEGMENT_BITS) - 1));
            out->encoded = Casc_LE32(entry + 14);
            return true;
        }
        if (order < 0) high = middle;
        else low = middle + 1;
    }
    return false;
}

/* Every mounted layer is loaded, so a graphics mode can change without opening the storage again; languages other than
 * the install's are dropped, half of the names. */
static bool Casc_HasLocale(cstring_t list, cstring_t code) {
    size_t const length = strlen(code);
    for (cstring_t at = list; length && *at; at += strcspn(at, " "), at += *at == ' ')
        if (!strncmp(at, code, length) && at[length] == ' ') return true;
    return false;
}

static bool Casc_WantPath(cascStorage_t const *casc, cstring_t name) {
    cstring_t const locale = strstr(name, CASC_LOCALES);
    char code[8] = "";
    if (!locale) return true;
    snprintf(code, sizeof(code), "%.*s", (int)strcspn(locale + strlen(CASC_LOCALES), "."), locale + strlen(CASC_LOCALES));
    return !strcmp(code, casc->locale) || Casc_HasLocale(casc->texts, code) || Casc_HasLocale(casc->speeches, code);
}

static bool Casc_KeepName(cascStorage_t *casc, cstring_t name, uint32_t *offset) {
    uint32_t const length = (uint32_t)strlen(name) + 1;
    if (casc->names_size + length > casc->names_cap) {
        uint32_t const cap = MAX(casc->names_cap * 2, 1u << 20);
        char *grown = realloc(casc->names, cap);
        if (!grown) return false;
        casc->names = grown, casc->names_cap = cap;
    }
    memcpy(casc->names + casc->names_size, name, length);
    *offset = casc->names_size;
    casc->names_size += length;
    return true;
}

static bool Casc_AddEntry(cascStorage_t *casc, cstring_t name, cascEntry_t entry) {
    if (ARRAY_COUNT(casc->entries) == casc->entries_cap) {
        uint32_t const cap = MAX(casc->entries_cap * 2, 1u << 14);
        cascEntry_t *grown = realloc(casc->entries, cap * sizeof(*grown));
        if (!grown) return false;
        casc->entries = grown, casc->entries_cap = cap;
    }
    if (!Casc_KeepName(casc, name, &entry.name)) return false;
    entry.hash = Casc_Hash(CASC_HASH_SEED, name);
    casc->entries[ARRAY_COUNT(casc->entries)++] = entry;
    return true;
}

/* One TVFS manifest while it is walked. */
typedef struct {
    cascStorage_t *casc;
    sysMutex_t *lock;
    uint8_t const *paths, *spans, *keys; /* the path, file and container tables */
    uint32_t paths_size, spans_size, keys_size;
    uint32_t key_bytes;                  /* how wide a container-table offset is: by that table's size */
    char *name;                          /* CASC_MAX_PATH bytes shared by all levels */
    uint32_t depth;
} cascWalk_t;

static bool Casc_LoadManifest(cascWalk_t *parent, uint8_t const *key, uint32_t size, uint32_t length);

static bool Casc_WalkFile(cascWalk_t *walk, uint32_t value, uint32_t length) {
    cascStorage_t *casc = walk->casc;
    uint32_t const span = 8 + walk->key_bytes;
    cascEntry_t entry = { 0 };

    if (value >= walk->spans_size) return false;
    uint8_t const *p = walk->spans + value;
    if (*p == 0 || *p > 224) return true; /* a deleted or special entry */
    if (value + 1 + span * *p > walk->spans_size) return false;
    if (*p != 1) return casc->multispan++, true;
    uint32_t const offset = Casc_BE(p + 9, walk->key_bytes);
    entry.size = Casc_BE(p + 5, 4);
    if (offset + CASC_EKEY > walk->keys_size) return false;
    uint8_t const *key = walk->keys + offset;
    walk->name[length] = '\0';
    FOR_LOOP(i, casc->num_vfs) {
        if (memcmp(casc->vfs[i], key, CASC_EKEY)) continue;
        if (length + 2 > CASC_MAX_PATH) return false;
        walk->name[length] = ':', walk->name[length + 1] = '\0';
        return !Casc_WantPath(casc, walk->name) || Casc_LoadManifest(walk, key, entry.size, length + 1);
    }
    if (strncmp(walk->name, CASC_ROOT, strlen(CASC_ROOT)) || !Casc_WantPath(casc, walk->name)) return true;
    if (!Casc_Locate(casc, key, &entry)) return casc->missing++, true;
    return Casc_AddEntry(casc, walk->name + strlen(CASC_ROOT), entry);
}

/* A node is an optional separator, a length and that much of a name, an optional separator, and 0xff with a value: a
 * file's place in the span table, or with the top bit the byte size (itself included) of a folder's nodes. A node
 * without a value is a prefix of the node after it. */
static bool Casc_WalkPaths(cascWalk_t *walk, uint8_t const *p, uint8_t const *end, uint32_t length) {
    uint32_t const start = length;
    if (++walk->depth > CASC_MAX_DEPTH) return false;
    while (p < end) {
        if (!*p) {
            if (length + 1 >= CASC_MAX_PATH || ++p >= end) return false;
            walk->name[length++] = '\\';
        }
        if (*p != 0xff) {
            uint32_t const part = *p++;
            if (part > (uint32_t)(end - p) || length + part + 1 >= CASC_MAX_PATH) return false;
            FOR_LOOP(i, part) walk->name[length++] = Casc_Fold((char)*p++);
        }
        if (p < end && !*p) walk->name[length++] = '\\', p++;
        else if (p < end && *p != 0xff) walk->name[length++] = '\\';
        if (p >= end || *p != 0xff) continue;
        if (end - p < 5) return false;
        uint32_t const value = Casc_BE(p + 1, 4);
        p += 5;
        if (value & 0x80000000u) {
            uint32_t const size = (value & 0x7fffffffu) - 4;
            if ((value & 0x7fffffffu) < 4 || size > (uint32_t)(end - p) || !Casc_WalkPaths(walk, p, p + size, length)) return false;
            p += size;
        } else if (!Casc_WalkFile(walk, value, length))
            return false;
        length = start;
    }
    walk->depth--;
    return true;
}

static bool Casc_LoadManifest(cascWalk_t *parent, uint8_t const *key, uint32_t size, uint32_t length) {
    cascEntry_t entry = { .size = size };
    cascWalk_t walk = *parent;
    bool ok = false;

    if (!Casc_Locate(walk.casc, key, &entry)) return walk.casc->missing++, true;
    uint8_t *data = size < CASC_MAX_MANIFEST ? Casc_Load(walk.casc, walk.lock, &entry) : NULL;
    if (data && size >= 38 && !memcmp(data, "TVFS", 4) && data[4] == 1 && data[6] == CASC_EKEY) {
        uint32_t const paths = Casc_BE(data + 12, 4), spans = Casc_BE(data + 20, 4), keys = Casc_BE(data + 28, 4);
        walk.paths_size = Casc_BE(data + 16, 4), walk.spans_size = Casc_BE(data + 24, 4), walk.keys_size = Casc_BE(data + 32, 4);
        walk.paths = data + paths, walk.spans = data + spans, walk.keys = data + keys;
        walk.key_bytes = walk.keys_size > 0xffffff ? 4 : walk.keys_size > 0xffff ? 3 : walk.keys_size > 0xff ? 2 : 1;
        ok = paths <= size && walk.paths_size <= size - paths && spans <= size && walk.spans_size <= size - spans &&
             keys <= size && walk.keys_size <= size - keys && walk.depth < CASC_MAX_DEPTH &&
             Casc_WalkPaths(&walk, walk.paths, walk.paths + walk.paths_size, length);
    }
    free(data);
    if (!ok) fprintf(stderr, "CASC: manifest '%.*s' is damaged\n", (int)length, walk.name);
    return ok;
}

static bool Casc_ParseKey(cstring_t hex, uint8_t *key) {
    unsigned byte;
    FOR_LOOP(i, CASC_EKEY) {
        if (sscanf(hex + i * 2, "%2x", &byte) != 1) return false;
        key[i] = (uint8_t)byte;
    }
    return true;
}

/* "... enUS speech?:... deDE text?" names what is installed, each language once for its words and once for its voices. */
static void Casc_ReadTags(cascStorage_t *casc, cstring_t tags) {
    static struct { cstring_t tag; bool speech; } const kinds[] = { { " text?", false }, { " speech?", true } };
    FOR_LOOP(k, 2) {
        char *list = kinds[k].speech ? casc->speeches : casc->texts;
        for (cstring_t p = tags; p && (p = strstr(p, kinds[k].tag)); p++) {
            char code[5] = "";
            if (p - tags < 4) continue;
            FOR_LOOP(i, 4) code[i] = Casc_Fold(p[(int)i - 4]);
            if (!kinds[k].speech && !casc->locale[0]) strcpy(casc->locale, code);
            if (!Casc_HasLocale(list, code) && strlen(list) + 6 < sizeof(casc->texts)) strcat(strcat(list, code), " ");
        }
    }
    if (!casc->locale[0]) strcpy(casc->locale, "enus");
}

/* The active row of .build.info: its build key and the language its tags install ("enUS speech?:... enUS text?"). */
static bool Casc_ReadBuildInfo(cascStorage_t *casc) {
    static cstring_t const wanted[] = { "Active!", "Build Key!", "Tags!" };
    char path[MAX_PATHLEN * 3], line[4096], *field[3];
    int column[3] = { -1, -1, -1 };
    bool found = false;

    snprintf(path, sizeof(path), "%s/.build.info", casc->path);
    FILE *file = fopen(path, "r");
    if (!file) return false;
    for (bool header = true; !found && fgets(line, sizeof(line), file); header = false) {
        int number = 0;
        memset(field, 0, sizeof(field));
        for (char *p = line, *next; p; p = next, number++) {
            if ((next = strpbrk(p, "|\r\n"))) *next++ = '\0';
            FOR_LOOP(i, 3) {
                if (header && !strncasecmp(p, wanted[i], strlen(wanted[i]))) column[i] = number;
                if (!header && column[i] == number) field[i] = p;
            }
        }
        if (header || !field[1] || strlen(field[1]) != 32 || (field[0] && !strcmp(field[0], "0"))) continue;
        snprintf(casc->build, sizeof(casc->build), "%s", field[1]);
        Casc_ReadTags(casc, field[2]);
        found = true;
    }
    fclose(file);
    if (!casc->locale[0]) strcpy(casc->locale, "enus");
    return found;
}

/* The build config's "vfs-root = <content key> <encoded key>", "vfs-root-size = <decoded> <encoded>" and "vfs-N". */
static bool Casc_ReadConfig(cascStorage_t *casc, uint8_t *root, uint32_t *root_size) {
    char path[MAX_PATHLEN * 3], line[1024], name[32], content[40], encoded[40];
    bool have_root = false;

    snprintf(path, sizeof(path), "%s/Data/config/%.2s/%.2s/%s", casc->path, casc->build, casc->build + 2, casc->build);
    FILE *file = fopen(path, "r");
    if (!file) return fprintf(stderr, "CASC: cannot open %s\n", path), false;
    while (fgets(line, sizeof(line), file)) {
        if (sscanf(line, "%31s = %39s %39s", name, content, encoded) != 3 || strncmp(name, "vfs-", 4)) continue;
        if (!strcmp(name, "vfs-root-size")) *root_size = (uint32_t)strtoul(content, NULL, 10);
        if (strstr(name, "-size") || strlen(encoded) != 32) continue;
        if (!strcmp(name, "vfs-root")) have_root = Casc_ParseKey(encoded, root);
        else if (casc->num_vfs < CASC_MAX_VFS && Casc_ParseKey(encoded, casc->vfs[casc->num_vfs])) casc->num_vfs++;
    }
    fclose(file);
    return have_root && *root_size;
}

static bool Casc_BuildSlots(cascStorage_t *casc) {
    uint32_t size = 1024;
    while (size < ARRAY_COUNT(casc->entries) * 2) size *= 2;
    if (!(casc->slots = calloc(size, sizeof(*casc->slots)))) return false;
    casc->slot_mask = size - 1;
    FOR_LOOP(i, ARRAY_COUNT(casc->entries)) {
        uint32_t slot = casc->entries[i].hash & casc->slot_mask;
        while (casc->slots[slot]) slot = (slot + 1) & casc->slot_mask;
        casc->slots[slot] = i + 1;
    }
    return true;
}

static cascEntry_t const *Casc_FindExact(cascStorage_t const *casc, cstring_t prefix, cstring_t name) {
    uint32_t const hash = Casc_Hash(Casc_Hash(CASC_HASH_SEED, prefix), name);
    size_t const length = strlen(prefix);
    for (uint32_t slot = hash & casc->slot_mask; casc->slots[slot]; slot = (slot + 1) & casc->slot_mask) {
        cascEntry_t const *entry = casc->entries + casc->slots[slot] - 1;
        cstring_t have = casc->names + entry->name;
        if (entry->hash != hash || strncmp(have, prefix, length)) continue;
        cstring_t want = name;
        for (have += length; *have && *have == Casc_Fold(*want); have++) want++;
        if (!*have && !*want) return entry;
    }
    return NULL;
}

/* A name that is nowhere was compared with all 331 pairs, 3 microseconds on a PC, some 20,000 times as a map loads. */
static void Casc_IndexAliases(cascStorage_t *casc) {
    uint32_t pairs = 0, size = 1024;
    for (cstring_t it = casc->aliases; *it; it += strlen(it) + 1, it += strlen(it) + 1) pairs++;
    while (size < pairs * 4) size *= 2;
    if (!(casc->alias_slots = calloc(size, sizeof(*casc->alias_slots)))) return;
    casc->alias_mask = size - 1;
    /* In their order, "from" first: those of one name are then found in it. */
    for (cstring_t from = casc->aliases, to; *from; from = to + strlen(to) + 1) {
        to = from + strlen(from) + 1;
        FOR_LOOP(back, 2) {
            uint32_t slot = Casc_Hash(CASC_HASH_SEED, back ? to : from) & casc->alias_mask;
            while (casc->alias_slots[slot]) slot = (slot + 1) & casc->alias_mask;
            casc->alias_slots[slot] = (uint32_t)(from - casc->aliases) * 2 + back + 1;
        }
    }
}

/* filealiases.json: [{"src":"SharedModels/X.blp", "dest":"Textures/X.blp", ...}, ...]. A name it moved is asked for
 * under the old folder by maps and models, and stored under either. */
static void Casc_LoadAliases(cascStorage_t *casc, sysMutex_t *lock) {
    cascEntry_t const *entry = Casc_FindExact(casc, "", "filealiases.json");
    char *text = entry ? (char *)Casc_Load(casc, lock, entry) : NULL, *out;
    if (!text) return;
    if (!(out = casc->aliases = malloc(entry->size + 1))) { free(text); return; }
    for (char *p = text; (p = strstr(p, "\"src\""));) {
        char src[CASC_MAX_PATH], dest[CASC_MAX_PATH];
        int used = 0;
        if (sscanf(p, "\"src\" : \"%511[^\"]\" , \"dest\" : \"%511[^\"]\"%n", src, dest, &used) == 2 && used) {
            out += sprintf(out, "%s", src) + 1;
            out += sprintf(out, "%s", dest) + 1;
            p += used;
        } else p += 5;
    }
    *out = '\0';
    free(text);
    Casc_IndexAliases(casc);
}

static void Casc_Close(cascStorage_t *casc) {
    if (!casc) return;
    FOR_LOOP(i, CASC_NESTED) {
        if (casc->nested[i].archive) SFileCloseArchive(casc->nested[i].archive);
        free(casc->nested[i].memory);
    }
    FOR_LOOP(i, CASC_MAX_DATA + CASC_MOD_FILES) if (casc->data[i]) fclose(casc->data[i]);
    FOR_LOOP(i, CASC_BUCKETS) free(casc->index[i]);
    FOR_LOOP(i, sizeof(casc->tables) / sizeof(*casc->tables)) {
        cascText_t *table = atomic_load(casc->tables + i);
        if (table) free((void *)table->at), free(table);
    }
    FOR_LOOP(i, casc->num_changed) {
        cascText_t *table = atomic_load(&casc->changed[i].text);
        if (table) free((void *)table->at), free(table);
    }
    free(casc->names);
    free(casc->entries);
    free(casc->slots);
    free(casc->aliases);
    free(casc->alias_slots);
    free(casc);
}

/* The Classic (SD) look: the language, the common data, then what 3.0 retired but older maps still name. */
/* What SFileSetGraphics asked for; a storage takes it when it opens. */
static struct {
    graphicsMode_t mode;
    bool teen;
    uint32_t classic;
    char text[8], speech[8], mod_path[MAX_PATHLEN * 2];
    quenchingLook_t mod;
    bool mod_light;
} casc_graphics;

/* The files of a graphics mode lie over the common ones: a name the mode does not have falls through to Classic's. */
static cstring_t const casc_mode_layers[GRAPHICS_MODES] = { "", "_hd.w3mod:", "_de.w3mod:" };

/* Under a graphics layer of the mod: the day and night of one look. */
static cstring_t const casc_mod_looks[QUENCHING_LOOKS] = { "", "_versus.w3mod:", "_standard.w3mod:", "_rpg.w3mod:" };

static void Casc_AddLayer(cascStorage_t *casc, cstring_t mode, cstring_t part) {
    snprintf(casc->layers[casc->num_layers++], sizeof(casc->layers[0]), "%s%s", mode, part);
}

static void Casc_AddLanguage(cascStorage_t *casc, cstring_t mode, cstring_t code, uint8_t kind) {
    char locale[32];
    snprintf(locale, sizeof(locale), CASC_LOCALES "%s.w3mod:", code);
    casc->language[casc->num_layers] = kind;
    Casc_AddLayer(casc, mode, locale);
}

static void Casc_DefaultLayers(cascStorage_t *casc) {
    /* A language asked for that is not installed is the install's own. */
    cstring_t const text = Casc_HasLocale(casc->texts, casc_graphics.text) ? casc_graphics.text : casc->locale;
    cstring_t const speech = Casc_HasLocale(casc->speeches, casc_graphics.speech) ? casc_graphics.speech : casc->locale;
    bool const split = strcmp(text, speech) != 0;
    casc->graphics = casc_graphics.mode;
    casc->classic = casc_graphics.classic;
    casc->mod = casc->mod_graphics >> casc->graphics & 1 ? casc_graphics.mod : QUENCHING_OFF;
    casc->mod_light = casc->mod && casc_graphics.mod_light;
    casc->num_layers = 0;
    memset(casc->language, 0, sizeof(casc->language));
    if (casc->mod) { /* over all of the game's own, whose pictures it replaces under the same names */
        cstring_t const mode = casc_mode_layers[casc->graphics];
        snprintf(casc->layers[casc->num_layers++], sizeof(casc->layers[0]), CASC_MOD "%s%s", mode, casc_mod_looks[casc->mod]);
        if (casc->mod_light) Casc_AddLayer(casc, CASC_MOD_LIGHT, mode), Casc_AddLayer(casc, CASC_MOD_LIGHT, "");
        Casc_AddLayer(casc, CASC_MOD, mode);
        Casc_AddLayer(casc, CASC_MOD, "");
    }
    for (int mode = casc->graphics; ; mode = GRAPHICS_CLASSIC) {
        Casc_AddLanguage(casc, casc_mode_layers[mode], text, split ? CASC_TEXT : 0);
        if (split) Casc_AddLanguage(casc, casc_mode_layers[mode], speech, CASC_SPEECH);
        if (casc_graphics.teen) Casc_AddLayer(casc, casc_mode_layers[mode], "_teen.w3mod:");
        Casc_AddLayer(casc, casc_mode_layers[mode], "");
        if (mode == GRAPHICS_CLASSIC) break;
    }
    Casc_AddLayer(casc, "", "_deprecated.w3mod:");
}

#include "casc_borrow.inc"

/* files.txt of the mod's folder: a line that names it, then "name|size|stored|offset|data file" for each file. They are
 * stored as the game stores its own, so nothing past this list knows them apart. */
static void Casc_LoadMod(cascStorage_t *casc) {
    char line[CASC_MAX_PATH * 2 + 128], name[CASC_MAX_PATH + sizeof(CASC_MOD)];
    size_t const mark = strlen(CASC_MOD_FORMAT);
    FILE *file;
    if (!casc_graphics.mod_path[0]) return;
    snprintf(line, sizeof(line), "%s/files.txt", casc_graphics.mod_path);
    if (!(file = fopen(line, "rb"))) return;
    if (!fgets(line, sizeof(line), file) || strncmp(line, CASC_MOD_FORMAT, mark) || line[mark] != ' ') {
        fprintf(stderr, "Quenching: %s/files.txt was not made by this version's setup script\n", casc_graphics.mod_path);
        fclose(file);
        return;
    }
    snprintf(casc->mod_path, sizeof(casc->mod_path), "%s", casc_graphics.mod_path);
    snprintf(casc->mod_version, sizeof(casc->mod_version), "%.*s", (int)strcspn(line + mark + 1, "\r\n"), line + mark + 1);
    uint32_t count = 0;
    while (fgets(line, sizeof(line), file)) {
        cascEntry_t entry = { 0 };
        char *const rest = strchr(line, '|');
        if (!rest || rest - line >= CASC_MAX_PATH) continue;
        bool const borrowed = rest[1] == '=';
        uint32_t recipe = 0;
        if (!borrowed && (sscanf(rest, "|%u|%u|%u|%u|%u", &entry.size, &entry.encoded, &entry.offset, &entry.data, &recipe) < 4 ||
                          entry.data >= CASC_MOD_FILES)) continue;
        *rest = '\0';
        snprintf(name, sizeof(name), CASC_MOD "%.*s", CASC_MAX_PATH - 1, line);
        for (char *c = name; *c; c++) *c = Casc_Fold(*c);
        for (int mode = GRAPHICS_REFORGED; mode < GRAPHICS_MODES; mode++) {
            cstring_t const own = name + strlen(CASC_MOD), prefix = casc_mode_layers[mode];
            if (!strncmp(own, prefix, strlen(prefix)) && strstr(own, "environment\\dnc\\"))
                casc->mod_graphics |= 1u << mode;
        }
        if (borrowed) { count += Casc_ReadBorrowed(casc, name, rest + 2); continue; }
        entry.data += CASC_MAX_DATA;
        size_t const own_size = strlen(name), ending = strlen(CASC_MOD_CHANGES);
        bool const changes = own_size > ending && !strcmp(name + own_size - ending, CASC_MOD_CHANGES);
        if (changes) name[own_size - ending] = '\0';
        if (!Casc_AddEntry(casc, name, entry)) break;
        if (recipe) Casc_KeepRecipe(casc, recipe);
        if (changes && casc->num_changed < CASC_MOD_TABLES)
            casc->changed[casc->num_changed++].name = casc->entries[ARRAY_COUNT(casc->entries) - 1].name;
        count++;
    }
    fclose(file);
    fprintf(stderr, "Quenching: %s, %u files\n", casc->mod_version, count);
}

static cascStorage_t *Casc_Open(cstring_t folder, sysMutex_t *lock) {
    cascStorage_t *casc = calloc(1, sizeof(*casc));
    uint8_t root[CASC_EKEY];
    uint32_t root_size = 0;
    char name[CASC_MAX_PATH] = "";

    if (!casc) return NULL;
    snprintf(casc->path, sizeof(casc->path), "%s", folder);
    cascWalk_t walk = { .casc = casc, .lock = lock, .name = name };
    if (!Casc_ReadBuildInfo(casc) || !Casc_ReadConfig(casc, root, &root_size) || !Casc_LoadIndexes(casc) ||
        !Casc_LoadManifest(&walk, root, root_size, 0) || !ARRAY_COUNT(casc->entries)) {
        Casc_Close(casc);
        return NULL;
    }
    Casc_LoadMod(casc);
    if (!Casc_BuildSlots(casc)) return Casc_Close(casc), NULL;
    Casc_JoinBorrowed(casc);
    FOR_LOOP(i, CASC_BUCKETS) SAFE_DELETE(casc->index[i], free);
    Casc_DefaultLayers(casc);
    Casc_LoadAliases(casc, lock);
    if (casc->multispan) fprintf(stderr, "CASC: %u files in several spans are not supported and are missing\n", casc->multispan);
    fprintf(stderr, "CASC: %u files, language %s, %u not installed\n", ARRAY_COUNT(casc->entries), casc->locale, casc->missing);
    return casc;
}

/* A folder is a storage when Battle.net's record is in it and it keeps its data in Data/data. */
static bool Casc_IsStorage(cstring_t folder) {
    char path[MAX_PATHLEN * 3];
    FILE *file;
    DIR *dir;
    snprintf(path, sizeof(path), "%s/.build.info", folder);
    if (!(file = fopen(path, "r"))) return false;
    fclose(file);
    snprintf(path, sizeof(path), "%s/Data/data", folder);
    if (!(dir = opendir(path))) return false;
    closedir(dir);
    return true;
}

/* ------------------------------------------------------------------------------------------------------- names */

/* Where 3.0 keeps what 1.29 named otherwise. The first rows are whole layers of their own: the game's data sets and
 * the tilesets, which were archives inside War3.mpq. '?' stands for any one letter and is copied. */
static struct { cstring_t from, to; } const casc_moved[] = {
    { "Custom_V?\\", "_balance\\custom_v?.w3mod:" },
    { "Melee_V?\\", "_balance\\melee_v?.w3mod:" },
    { "?.mpq\\", "_tilesets\\?.w3mod:" },
    { "Maps\\FrozenThrone\\Campaign\\", "campaign\\classic\\tft\\" },
    { "Maps\\Campaign\\", "campaign\\classic\\roc\\" },
    /* The last map of the Reforged campaign goes on to credits that only the classic folder has. */
    { "Campaign\\Reforged\\ROC\\BonusCredits.w3x", "campaign\\classic\\roc\\bonuscredits.w3m" },
};

/* Endings that name the same picture or sound: 3.0 stores most .blp as .dds and most .wav as .flac or .ogg, while the
 * tables and models still say what 1.29 did. */
static cstring_t const casc_pictures[] = { ".dds", ".blp", ".tga", ".tif", NULL };
static cstring_t const casc_sounds[] = { ".flac", ".ogg", ".wav", ".mp3", NULL };

static cstring_t const *Casc_Endings(cstring_t ending) {
    for (cstring_t const *it = casc_pictures; *it; it++) if (!strcasecmp(ending, *it)) return casc_pictures;
    for (cstring_t const *it = casc_sounds; *it; it++) if (!strcasecmp(ending, *it)) return casc_sounds;
    return NULL;
}

/* `name` in one layer: as asked, else with another ending. */
static cascEntry_t const *Casc_FindInLayer(cascStorage_t const *casc, cstring_t layer, cstring_t name) {
    cascEntry_t const *entry = Casc_FindExact(casc, layer, name);
    cstring_t const dot = strrchr(name, '.');
    cstring_t const *endings = !entry && dot ? Casc_Endings(dot) : NULL;
    char other[CASC_MAX_PATH];

    if (!endings || (size_t)(dot - name) + 8 > sizeof(other)) return entry;
    memcpy(other, name, dot - name);
    for (; !entry && *endings; endings++) {
        if (!strcasecmp(dot, *endings)) continue;
        strcpy(other + (dot - name), *endings);
        entry = Casc_FindExact(casc, layer, other);
    }
    return entry;
}

/* Whether `name` is read past the graphics set's own layers: a cursor or a sound the player keeps Classic. */
static bool Casc_KeptClassic(cascStorage_t const *casc, cstring_t name) {
    static char const cursors[] = "ui\\cursor\\";
    cstring_t const dot = strrchr(name, '.');
    size_t i = 0;
    if (!casc->graphics || !casc->classic) return false;
    while (cursors[i] && name[i] && Casc_Fold(name[i]) == cursors[i]) i++;
    if ((casc->classic & CLASSIC_ART_CURSOR) && !cursors[i]) return true;
    return (casc->classic & CLASSIC_ART_SOUND) && dot && Casc_Endings(dot) == casc_sounds;
}

/* A layer of the graphics set or of the mod over it: what Classic art lies under. */
static bool Casc_ModernLayer(cascStorage_t const *casc, uint32_t layer) {
    cstring_t const set = casc_mode_layers[casc->graphics], name = casc->layers[layer];
    return !strncmp(name, CASC_MOD, strlen(CASC_MOD)) || (*set && !strncmp(name, set, strlen(set)));
}

static cascEntry_t const *Casc_FindLayered(cascStorage_t const *casc, cstring_t name) {
    bool const skip = Casc_KeptClassic(casc, name);
    cstring_t const dot = strrchr(name, '.');
    uint8_t const other = dot && Casc_Endings(dot) == casc_sounds ? CASC_TEXT : CASC_SPEECH;
    FOR_LOOP(i, casc->num_layers) {
        if (casc->language[i] == other) continue;
        if (skip && Casc_ModernLayer(casc, i)) continue;
        cascEntry_t const *entry = Casc_FindInLayer(casc, casc->layers[i], name);
        if (entry) return entry;
    }
    return NULL;
}

/* The rest of `name` after `pattern`, and what its '?' matched; NULL when it does not start so. */
static cstring_t Casc_MatchPrefix(cstring_t name, cstring_t pattern, char *any) {
    for (; *pattern; pattern++, name++) {
        if (!*name) return NULL;
        if (*pattern == '?') *any = Casc_Fold(*name);
        else if (Casc_Fold(*pattern) != Casc_Fold(*name)) return NULL;
    }
    return name;
}

/* The file of that name past the layers of the graphics set. */
static cascEntry_t const *Casc_FindUnder(cascStorage_t const *casc, cstring_t name) {
    cascEntry_t const *entry = NULL;
    for (uint32_t i = 0; i < casc->num_layers && !entry; i++)
        if (!Casc_ModernLayer(casc, i)) entry = Casc_FindInLayer(casc, casc->layers[i], name);
    return entry;
}

/* The file under the name itself, or where 3.0 has moved it to. */
static cascEntry_t const *Casc_FindNamed(cascStorage_t const *casc, cstring_t name) {
    cascEntry_t const *entry;
    char moved[CASC_MAX_PATH];

    if ((entry = Casc_FindLayered(casc, name))) return entry;
    FOR_LOOP(i, sizeof(casc_moved) / sizeof(*casc_moved)) {
        char any = 0;
        cstring_t const rest = Casc_MatchPrefix(name, casc_moved[i].from, &any);
        if (!rest) continue;
        snprintf(moved, sizeof(moved), "%s%s", casc_moved[i].to, rest);
        char *mark = strchr(moved, '?');
        if (mark) *mark = any;
        if (casc->graphics && !Casc_KeptClassic(casc, moved) && (entry = Casc_FindInLayer(casc, casc_mode_layers[casc->graphics], moved))) return entry;
        if ((entry = Casc_FindInLayer(casc, "", moved))) return entry;
    }
    return NULL;
}

static cascEntry_t const *Casc_Find(cascStorage_t const *casc, cstring_t name) {
    cascEntry_t const *entry;
    cstring_t classic;
    char moved[CASC_MAX_PATH], any;

    while (*name == '\\' || *name == '/') name++;
    if (!*name || strlen(name) >= CASC_MAX_PATH) return NULL;
    if (strchr(name, ':')) return Casc_FindExact(casc, "", name); /* a tool's full name, layer and all */
    if ((classic = Casc_MatchPrefix(name, CLASSIC_ART_PREFIX, moved))) return Casc_FindUnder(casc, classic);
    if ((entry = Casc_FindNamed(casc, name))) return entry;
    /* A tileset's own copy of a file has the new name too, under the same folder. */
    cstring_t const own = Casc_MatchPrefix(name, "?.mpq\\", &any), asked = own ? own : name;
    if (!casc->alias_slots) return NULL;
    uint32_t slot = Casc_Hash(CASC_HASH_SEED, asked) & casc->alias_mask;
    for (; casc->alias_slots[slot]; slot = (slot + 1) & casc->alias_mask) {
        uint32_t const at = casc->alias_slots[slot] - 1;
        cstring_t const from = casc->aliases + at / 2, to = from + strlen(from) + 1;
        cstring_t const rest = Casc_MatchPrefix(asked, at & 1 ? to : from, &any);
        if (!rest || *rest) continue;
        snprintf(moved, sizeof(moved), "%.*s%s", (int)(asked - name), name, at & 1 ? from : to);
        if ((entry = Casc_FindNamed(casc, moved))) return entry;
    }
    return NULL;
}

static cascFile_t *Casc_OpenFile(cascStorage_t *casc, sysMutex_t *lock, cstring_t name);
#include "casc_tables.inc"
#include "casc_changes.inc"

static cascFile_t *Casc_OpenFile(cascStorage_t *casc, sysMutex_t *lock, cstring_t name) {
    cascEntry_t const *entry = Casc_Find(casc, name);
    cascFile_t *file = entry ? calloc(1, sizeof(*file)) : NULL;
    if (!file) return NULL;
    file->casc = casc, file->lock = lock, file->entry = *entry;
    if (!(file->table = Casc_TableFor(casc, lock, entry))) file->table = Casc_ChangedTable(casc, lock, entry);
    if (file->table) file->entry.size = file->table->size;
    else file->borrowed = Casc_BorrowedOf(casc, entry);
    /* Another version of the game may not have what a recipe was written for. Its own file is shown then. */
    if (file->borrowed && file->borrowed->recipe && !file->borrowed->works) {
        if (!Casc_MakeFile(file)) {
            ((cascEntry_t *)entry)->hash = 0;
            free(file);
            return Casc_OpenFile(casc, lock, name);
        }
        ((cascBorrowed_t *)file->borrowed)->works = true;
    }
    return file;
}

/* The name a listing gives an entry: without its layer; NULL when no mounted layer holds it. */
static cstring_t Casc_ListedName(cascStorage_t const *casc, cascEntry_t const *entry) {
    cstring_t const name = casc->names + entry->name, colon = strrchr(name, ':');
    size_t const length = colon ? (size_t)(colon + 1 - name) : 0;
    FOR_LOOP(i, casc->num_layers)
        if (strlen(casc->layers[i]) == length && !strncmp(name, casc->layers[i], length)) return name + length;
    return NULL;
}
