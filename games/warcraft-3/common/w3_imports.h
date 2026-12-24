#ifndef W3_IMPORTS_H
#define W3_IMPORTS_H

#include "games/warcraft-3/common/w3_mapdoc.h"

/* A map's imported files as World Editor 1.29.2's Import Manager keeps them (w3_imports.c,
 * docs/editor/import-manager.md): each is a file of the archive and an entry of war3map.imp, which holds its path
 * below war3mapImported\ (flag 8) or, with "use custom path", the whole path (flag 13). The editor's Import Manager
 * and maptool -imports change a map with these. */

#define W3_IMPORT_DIR "war3mapImported\\" /* where a file without a custom path lies in the archive */
#define W3_IMP_STANDARD 8  // war3map.imp flag World Editor 1.29.2 writes for a path below war3mapImported\ (5 in
                           // maps of older editors)
#define W3_IMP_CUSTOM 13   // the flag for a path written whole (10 in maps of older editors)
#define W3_IMP_VERSION 1u  // war3map.imp's version, the only one
#define W3_IMPORT_PATH 260 // bytes; an archive path with its end: Windows' MAX_PATH, which Storm's names keep to

/* Why an import, or a change of its path, was refused: World Editor's WESTRING_ERROR_IMPORT* (the editor's
 * ed_imp_errors), none for W3_IMP_OK. */
typedef enum {
    W3_IMP_OK,
    W3_IMP_EXISTS,   /* the archive holds a file of that path already */
    W3_IMP_TOO_LONG, /* the path does not fit an archive name, or is empty */
    W3_IMP_NO_LIST,  /* war3map.imp is kept as read, or memory ran out */
    W3_IMP_RESULTS
} w3ImpResult_t;

static inline bool W3_ImportStandard(uint8_t flags) { return flags == 5 || flags == W3_IMP_STANDARD; }
/* An entry's path in the archive. */
void W3_ImportName(impEntry_t const *e, char *out, size_t size);
/* The map's war3map.imp, decoded; NULL when it has none or keeps it as read. */
impFile_t *W3_Imports(w3MapDoc_t *doc);
/* A file of bytes (copied) joins the archive and war3map.imp, which a map without one gets: under war3mapImported\
 * by its name, or with custom at path as written. */
w3ImpResult_t W3_ImportAdd(w3MapDoc_t *doc, cstring_t path, bool custom, uint8_t const *bytes, uint32_t size);
/* Entry index gets another path: the archive's file is renamed with it. Without custom, path is the file's name. */
w3ImpResult_t W3_ImportMove(w3MapDoc_t *doc, uint32_t index, cstring_t path, bool custom);
/* Entry index's file gets other bytes (copied) under its path and flag, as World Editor's Replace File; a file the
 * archive lacks though war3map.imp lists it joins again. */
w3ImpResult_t W3_ImportReplace(w3MapDoc_t *doc, uint32_t index, uint8_t const *bytes, uint32_t size);
/* Entry index and its file leave the map. */
void W3_ImportRemove(w3MapDoc_t *doc, uint32_t index);
/* What names an archive path in a map (W3_ImportUsers), one use each; the editor's Find Uses lists them. */
typedef enum { W3_USE_SOUND, W3_USE_LOADSCREEN, W3_USE_OBJECT, W3_USE_SCRIPT } w3UseKind_t;
typedef struct {
    w3UseKind_t kind;
    uint32_t at;                /* SOUND: the sound's index in war3map.w3s; OBJECT: its kind (w3ObjKind_t); SCRIPT:
                                 * the line of war3map.j, from 1 */
    uint32_t obj, base, field, level; /* OBJECT: the object's id and base (both the base for a changed standard
                                 * object), the modification's id and level */
} w3ImportUse_t;
typedef void (*w3UseFn_t)(w3ImportUse_t const *use, void *user);
/* Each use of an archive path by the map's own files, handed to fn (NULL: only counted); the count. A use is a sound
 * of war3map.w3s, the loading screen's model (war3map.w3i), a text field of the object data (each element of a comma
 * list) and a string literal of war3map.j, which World Editor writes from the triggers. A value names the path alike
 * without case or slash kind, and a model's .mdl or a model without an end names the .mdx the engine reads. */
uint32_t W3_ImportUsers(w3MapDoc_t *doc, cstring_t name, w3UseFn_t fn, void *user);
static inline uint32_t W3_ImportUses(w3MapDoc_t *doc, cstring_t name) { return W3_ImportUsers(doc, name, NULL, NULL); }

#endif
