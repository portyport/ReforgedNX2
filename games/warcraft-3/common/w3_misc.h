#ifndef W3_MISC_H
#define W3_MISC_H

#include "games/warcraft-3/common/w3_mapfiles.h"
#include "games/warcraft-3/common/w3_props.h"
#include "common/stb_slk.h"

/* World Editor 1.29.2's Gameplay Constants and Game Interface as its data describes them (docs/editor/
 * gameplay-constants.md): the fields of Units\MiscMetaData.slk and UI\SkinMetaData.slk (the section and key a map's
 * war3mapMisc.txt or war3mapSkin.txt overrides, the display name, type and limits), each field's standard value from
 * the game's own files, and the edits of the map's file as text: a key set or taken out, every other byte kept, so a
 * file written by hand (a byte order mark, bare line feeds, sections no metadata names) stays as it is. Data only,
 * shared by the editor's dialog (games/warcraft-3/editor/ed_misc.c) and maptool -misc. */

#define W3M_MAX_VALUE 1024 // bytes of one value as text: the longest in the 1.29.2 maps' files is about 300
#define W3M_MAX_NAME 64    // bytes; a section's or key's name: SkinMetaData.slk's longest field has 37

/* The two files, in the Advanced menu's order. */
typedef enum { W3M_MISC, W3M_SKIN, W3M_KINDS } w3MiscKind_t;

/* A metadata section whose standard values the game keeps under another name or in another form: war3mapSkin.txt's
 * [CustomSkin] overrides UI\war3skins.txt's [Default]; fdf: the values are an FDF StringList's (UI\FrameDef\
 * GlobalStrings.fdf), read as that section. */
typedef struct {
    cstring_t section, standard, fdf;
} w3MiscSource_t;

/* A kind: its map file and codec, its metadata, the profile files its standard values come from (NULL ends the
 * list) and the sections that differ (a NULL section ends the list). */
typedef struct {
    cstring_t file;
    w3FileKind_t codec;
    cstring_t meta;
    cstring_t const *profiles;
    w3MiscSource_t const *sources;
} w3MiscKindInfo_t;

extern w3MiscKindInfo_t const w3_misc_kinds[W3M_KINDS];

/* How a field's value is checked and edited: the metadata's type through w3_misc_types. */
typedef enum { W3M_TEXT, W3M_BOOL, W3M_INT, W3M_REAL } w3MiscForm_t;

/* One row of the metadata: a field. Read through w3_misc_schema; form and list follow from type. */
typedef struct {
    uint32_t id;             /* ID: World Editor's four letters for the field */
    char *field, *section;   /* the key and its section in the map's file */
    char *display;           /* displayName, a WESTRING key */
    char *type;              /* bool, int, real, unreal, string, intList, unrealList, defenseTable, attackTable,
                              * unitList; icon, model, soundLabel, musicFile */
    char *minv, *maxv;       /* limits of a number; empty: none */
    uint32_t version;        /* 1: The Frozen Throne's */
    uint32_t stringExt;      /* 1: World Editor keeps the text in war3map.wts behind a TRIGSTR_ reference */
    bool empty;              /* canBeEmpty */
    w3MiscForm_t form;
    bool list;               /* a comma list of form's values */
} w3MiscField_t;

/* One kind's fields and standard values, read through the caller's file reader (FS_ReadFile's contract: the size,
 * below 0 when the data lacks the file). */
typedef struct {
    w3MiscKind_t kind;
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    ARRAY(w3MiscField_t, fields);
    stbIniCache_t profile;   /* the profile files and the FDF string lists as one INI text */
    char *ptext;
} w3MiscData_t;

/* One key = value line of the text as W3_TxtNext walks it: the section it stands in and its key, NUL-ended copies,
 * and where its value is. at is the walk's place; 0 starts it. */
typedef struct {
    uint32_t at;
    char section[W3M_MAX_NAME], key[W3M_MAX_NAME];
    uint32_t value, len;
} w3TxtPair_t;

/* The next key = value line; false past the last. A key or section longer than W3M_MAX_NAME is cut. */
bool W3_TxtNext(blobFile_t const *f, w3TxtPair_t *it);
/* A key's value in a section (either case, as the game reads them), the first when the text repeats it; false, out
 * empty, when the text has none. */
bool W3_TxtGet(blobFile_t const *f, cstring_t section, cstring_t key, char *out, size_t size);
/* A key set as World Editor writes it: its line's value replaced; else a line added at the end of its section; else
 * the section added at the end of the text, a blank line after it, in the text's own newlines (CRLF for a new text).
 * False, nothing changed, when memory runs out. */
bool W3_TxtSet(blobFile_t *f, cstring_t section, cstring_t key, cstring_t value);
/* A key's line taken out, and its section with it when that was its last line and it holds nothing else. True when
 * there was one. */
bool W3_TxtUnset(blobFile_t *f, cstring_t section, cstring_t key);

/* A kind's metadata and standard values through d's reader; false, logged, when the data lacks the metadata. A
 * profile file the data lacks is logged and its values are empty. */
bool W3_LoadMiscData(w3MiscData_t *d, w3MiscKind_t kind);
void W3_FreeMiscData(w3MiscData_t *d);
/* The field a section's key is, either case; NULL when the metadata names none. */
w3MiscField_t const *W3_MiscField(w3MiscData_t const *d, cstring_t section, cstring_t key);
/* A field's standard value; false, out empty, when the game's files hold none (World Editor's own default). */
bool W3_MiscBase(w3MiscData_t const *d, w3MiscField_t const *f, char *out, size_t size);
/* Whether a text is a value the field takes: a bool 0 or 1, a number within the field's limits, a list of them; any
 * text for the other types, an empty one only where the field can be empty. */
bool W3_MiscValid(w3MiscField_t const *f, cstring_t text);
/* A field of the map's file set from text as World Editor sets it: a stringExt field through war3map.wts as the Map
 * Properties texts are (W3_SetText; wts may be NULL), any other as the text itself. False when memory runs out. */
bool W3_MiscSet(blobFile_t *file, w3MiscField_t const *f, cstring_t text, wtsFile_t *wts);

#endif
