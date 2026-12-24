#ifndef W3_MAPDOC_H
#define W3_MAPDOC_H

#include "games/warcraft-3/common/w3_mapfiles.h"

/* A map archive opened for editing: every file it holds, decoded where a codec knows the format and kept byte for
 * byte otherwise. Saving encodes each file again and packs a new archive behind an HM3W header written fresh from
 * war3map.w3i, as World Editor writes it (docs/editor/map-header.md). Owned by w3_mapdoc.c; used by tools/maptool.c
 * (-roundtrip), the codec tests and the editor. See docs/editor.md. */

#define W3MAP_HEADER 512 // bytes; the HM3W header World Editor writes before a map's archive, as all 337 maps of the
                         // 1.29.2 install hold it: magic, a zero, name and its NUL, flags, user slots, zeros

typedef struct {
    char *name;            /* archive path as the listfile spells it */
    w3FileKind_t kind;     /* W3F_RAW for a file no codec reads */
    ARRAY(uint8_t, bytes); /* the file as read */
    void *data;            /* the decoded struct (w3_mapfiles.h), NULL while the file is kept raw */
    char note[160];        /* why a known file is kept raw */
} w3MapFile_t;

typedef struct {
    ARRAY(uint8_t, prefix); /* bytes before the MPQ header: the map's 512-byte HM3W header, if it has one */
    ARRAY(w3MapFile_t, files);
    w3MapCtx_t ctx;         /* from war3map.w3i, once decoded */
    bool listed;            /* the archive has a (listfile); without one only well-known and imported names are found */
    uint32_t dropped;       /* (listfile), (attributes) and (signature): rebuilt or invalid after a save */
    uint32_t held;          /* files in the archive's block table; more than files_count + dropped means some are
                             * unnamed and a save cannot carry them over */
} w3MapDoc_t;

/* Read every file of a map archive held in memory. */
bool W3Map_Open(w3MapDoc_t *doc, uint8_t const *data, uint32_t size, char *err, size_t errsz);
/* Decode every file a codec knows, war3map.w3i first; a file that does not decode stays raw with a note. */
void W3Map_Decode(w3MapDoc_t *doc);
/* The bytes a save writes for one file: its codec's output, or the original bytes of a raw file. */
bool W3Map_EncodeFile(w3MapFile_t const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz);
/* Whether a decoded file encodes back to exactly the bytes it was read from; a mismatch goes into its note. */
bool W3Map_RoundTrips(w3MapFile_t *file);
/* Whether a decoded file now encodes to other bytes than it holds: an edit changed it. A raw file never has; one that
 * does not encode has (the save then reports it). */
bool W3Map_Changed(w3MapFile_t const *file);
/* A file the archive did not hold, added at the end of the document, which takes what in holds: a decoded struct
 * (in->data; in->bytes NULL) is encoded and the file decoded again from those bytes, as a read file is; a W3F_RAW
 * file keeps in->bytes. New Map builds its map with it, the script window and maptool -script add war3map.j. On
 * failure (err says why) what in held is freed. */
bool W3Map_Add(w3MapDoc_t *doc, w3MapFile_t const *in, char *err, size_t errsz);
/* Write the map as a new archive at path: an HM3W header from W3Map_Header where the map was read with one (its prefix
 * as read where war3map.w3i is not decoded or its name does not resolve, nothing for a bare archive), every file
 * encoded, and a fresh (listfile). */
bool W3Map_Save(w3MapDoc_t const *doc, cstring_t path, char *err, size_t errsz);
/* The HM3W header World Editor 1.29.2 writes at every save, which the game's map list reads without opening the
 * archive: the magic, a zero, war3map.w3i's name as its text (a TRIGSTR_ reference resolved through wts), its flags
 * and its user slots (players of type 1), then zeros. New Map builds its map's header with it, W3Map_Save every saved
 * map's. */
void W3Map_Header(w3iFile_t const *w3i, wtsFile_t const *wts, uint8_t out[W3MAP_HEADER]);
w3MapFile_t *W3Map_Find(w3MapDoc_t const *doc, cstring_t name);
/* The bytes of a file held as bytes (war3map.j, .shd, .wtg, .wct) as they are now: the decoded blob's, which an
 * edit changes, or the bytes read when the file is kept raw. NULL and 0 for no file. */
uint8_t const *W3Map_Blob(w3MapFile_t const *file, uint32_t *size);
/* A file the map does not hold yet, with its decoded struct (the document's to free from then on): the object file the
 * Object Editor's first edit of a kind makes. Unlike W3Map_Add it is not encoded: it has no bytes, so W3Map_Changed
 * holds it changed, and the struct the caller keeps editing is the file's. NULL, data still the caller's, when memory
 * runs out. Pointers to the document's files may move. */
w3MapFile_t *W3Map_AddData(w3MapDoc_t *doc, cstring_t name, void *data);
/* A file taken out of the map, freed: an object file W3Map_AddData made, removed again by undo. */
void W3Map_Remove(w3MapDoc_t *doc, w3MapFile_t *file);
void W3Map_Free(w3MapDoc_t *doc);

#endif
