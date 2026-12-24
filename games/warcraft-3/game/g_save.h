#ifndef g_save_h
#define g_save_h

/* The save schema of g_save.c: the field descriptors that fix up pointers in raw edict and pool records, and the pool
 * table. Owner g_save.c; its other consumer is the save tests (tests/t_game.c), which check the schema itself. */

#include "g_local.h"

typedef enum {
    F_INT,
    F_FLOAT,
    F_LSTRING,            // string on disk, pointer in memory, TAG_LEVEL
    F_GSTRING,            // string on disk, pointer in memory, TAG_GAME
    F_ANIMSTRING,        // shared animation string; text on disk, interned pointer in memory
    F_VECTOR,
    F_REGION,
    F_REGION_REGISTRY,
    F_LEADERBOARD_REGISTRY, // count, then each heap board's fields; the registry is rebuilt on load
    F_MULTIBOARD_CELLS, // count (rows*cols), then each cell of the board's heap block; resized on load
    F_ANGLEHACK,
    F_EDICT,            // index on disk, pointer in memory
    F_ITEM,                // index on disk, pointer in memory
    F_TRIGGER,          // index on disk, pointer in memory
    F_TIMER,            // index on disk, pointer in memory
    F_EVENT,            // index on disk, pointer in memory
    F_FUNCTION,            // JASS function name; timers/triggers
    F_FUNCTION_LIST,
    F_CFUNCTION,           // C callback roster index; edict think/stand/die
    F_MMOVE,
    F_STRUCT,
    F_STRUCT_RING,
    F_IGNORE
} fieldtype_t;

typedef struct {
    cstring_t name;
    uint32_t ofs;
    fieldtype_t type;
    size_t size;
    uint32_t array_size;
    uintptr_t flags; /* field flags, or child schema pointer for F_STRUCT */
    uint32_t count_ofs;
} field_t;

enum {
    FIELD_NONE,
    FIELD_RUNTIME = 1 << 0,
};

/* Pool records use the same raw-record and pointer-fixup contract as edicts. */
typedef struct {
    char const *name;
    size_t offset, size;
    field_t const *fields;
    void *(*alloc)(void);
    uint32_t capacity;
    componentId_t component; /* zero for direct attachments; otherwise exact saved component type, allocated through the registry */
} savePool_t;

extern field_t edict_fields[];
extern savePool_t const save_pools[];
extern uint32_t const save_pool_count; /* rows of save_pools */
void *SavePoolAlloc(savePool_t const *pool);
void *SavePoolSlot(edict_t const *ent, savePool_t const *pool);
void AttachPoolSlot(edict_t *ent, savePool_t const *pool, void *slot);
bool WritePool(FILE *f, savePool_t const *pool);
bool ReadPool(FILE *f, savePool_t const *pool);

#endif /* g_save_h */
