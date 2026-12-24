#ifndef W3_CODEC_H
#define W3_CODEC_H

#include "common/shared.h"

/* Binary map-file grammar engine. Every Warcraft III map file the editor reads and writes is described as a table of
 * mcField_t rows over one file-shaped struct (w3_mapfiles.h); one schema walk reads the bytes into the struct and the
 * same walk writes them back, so a reader and its writer cannot disagree about a field. Owned by w3_codec.c; the
 * schemas live in w3_mapfiles.c, the archive document in w3_mapdoc.c. See docs/editor.md. */

/* Byte stream of one walk. Reading consumes src[pos..size); writing appends to dst, growing cap. The first failure
 * clears ok and leaves its reason in err; every later primitive is then a no-op. */
typedef struct {
    bool write, ok;
    uint8_t const *src;
    uint8_t *dst;
    uint32_t pos, size, cap;
    char err[160];
} mcIO_t;

/* Row kinds. Scalars repeat .count times (an inline C array); arrays are ARRAY(type, field) pairs. */
typedef enum {
    MC_END,
    MC_U8,
    MC_U16,
    MC_U32,   /* also int32 and four-character codes */
    MC_F32,
    MC_STR,   /* NUL-terminated string, held as a malloc'ed char * */
    MC_HAS,   /* reads nothing: sets the bool field when at least .count bytes remain (optional trailing tables) */
    MC_CHECK, /* reads nothing: the walk fails unless .when holds (magic numbers, supported versions) */
    MC_RAW,   /* .size-byte elements copied as one block into ARRAY(type, field) */
    MC_LIST,  /* records walked with .sub into ARRAY(type, field) */
    MC_CALL,  /* a custom production: .call reads or writes the record itself, .release frees what it allocated */
} mcType_t;

/* Where an array's element count comes from. */
typedef enum {
    MC_N_U32,   /* a uint32 on disk before the elements */
    MC_N_ONE,   /* exactly one element and nothing on disk (an implicit single set) */
    MC_N_REST,  /* as many elements as the rest of the file holds */
    MC_N_AREA,  /* the product of two root uint32 fields (.ref.ofs, .ref.ofs2): w3e and wpm grids */
    MC_N_FIELD, /* a uint32 field already read (.ref.ofs in .ref.scope) */
} mcCount_t;

/* Which record a condition or count reads: the file's root struct, the record being walked, or its parent. */
typedef enum { MC_ROOT, MC_SELF, MC_PARENT } mcScope_t;

/* Condition operators: compare a uint32 field, or as int32 (MC_IGE, MC_ILT); MC_BIT tests bits, MC_SET a bool. */
typedef enum { MC_ALWAYS, MC_GE, MC_LT, MC_EQ, MC_NE, MC_IGE, MC_ILT, MC_BIT, MC_SET } mcOp_t;

typedef struct {
    uint16_t ofs;
    uint8_t op, scope;
    uint32_t value;
} mcCond_t;

typedef struct {
    uint16_t ofs, ofs2;
    uint8_t scope;
} mcRef_t;

/* One row of a grammar: a field's name, where it lives in the struct and how it is stored. */
typedef struct mcField_s {
    cstring_t name;
    uint16_t ofs, nofs;   /* offsetof the field, and of its _count for arrays */
    uint8_t type, ntype;  /* mcType_t, mcCount_t */
    uint16_t count;       /* scalar repeat (0 means 1); MC_HAS minimum bytes */
    uint32_t size;        /* array element size: sizeof the packed element or record */
    mcCond_t when;        /* the row applies only when this holds (MC_ALWAYS by default) */
    mcRef_t ref;          /* count source for MC_N_AREA and MC_N_FIELD */
    struct mcField_s const *sub;
    bool (*call)(mcIO_t *io, void *rec);
    void (*release)(void *rec);
} mcField_t;

/* Row builders keep each schema table one field per line. T is the struct, f the field. */
#define MC_ROW(T, f, ty, ...) { .name = #f, .ofs = offsetof(T, f), .type = ty, __VA_ARGS__ }
#define MC_ARR(T, f, ty, n, sz, ...) \
    { .name = #f, .ofs = offsetof(T, f), .nofs = offsetof(T, f##_count), .type = ty, .ntype = n, .size = sz, \
      __VA_ARGS__ }
#define MC_IF(sc, T, f, o, v) .when = { .ofs = offsetof(T, f), .op = o, .scope = sc, .value = v }
#define MC_REF(sc, T, f) .ref = { .ofs = offsetof(T, f), .scope = sc }
#define MC_AREA(T, w, h) .ref = { .ofs = offsetof(T, w), .ofs2 = offsetof(T, h), .scope = MC_ROOT }
#define MC_ENDROW { .type = MC_END }

/* Primitives for custom productions: they read into or write from the caller's memory. */
void MC_Fail(mcIO_t *io, cstring_t fmt, ...);
void MC_Bytes(mcIO_t *io, void *data, uint32_t size);
void MC_String(mcIO_t *io, char **text);
uint32_t MC_Remaining(mcIO_t const *io);

/* Walk a schema over one record. Reading allocates arrays and strings; MC_Release frees them again. */
bool MC_Walk(mcIO_t *io, mcField_t const *rows, void *rec);
void MC_Release(mcField_t const *rows, void *rec);

#endif
