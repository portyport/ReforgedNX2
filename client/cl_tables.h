/*
 * cl_tables.h — reading the client's tables by a number from the server.
 *
 * A snapshot, an event and a layout name pictures, models, fonts, sounds and entities by number, and on the wire such
 * a number has room for more than its table holds. Our server never sends one past a table, but the host of a game can
 * be any computer, and a replay is a file from anywhere: such a number was read out of the memory behind the table and
 * drawn as a picture or a model, which crashed the client. So the tables are read here alone, outside of what fills
 * them (cl_configstrings.c, cl_main.c); tools/lint.py keeps it that way.
 *
 * A number past its table is told once per table and read as 0, the entry nothing is ever registered in. Every drawer
 * takes an empty entry, as it does for art that is still loading (docs/architecture/network.md#what-a-host-sends).
 */
#ifndef cl_tables_h
#define cl_tables_h

#include "client.h"

typedef enum {
    CL_TABLE_PICTURE,
    CL_TABLE_MODEL,
    CL_TABLE_FONT,
    CL_TABLE_SOUND,
    CL_TABLE_ENTITY,
    CL_TABLE_NAME,
    CL_NUM_TABLES
} clTable_t;

/* The number itself, or 0 when it is past the table's `size`. */
static inline uint32_t CL_TableSlot(clTable_t table, uint32_t number, uint32_t size) {
    static cstring_t const names[CL_NUM_TABLES] = { "picture", "model", "font", "sound", "entity", "name" };
    if (number < size) return number;
    if (!(cl.told_tables & (1u << table)))
        fprintf(stderr, "CL_TableSlot: the server's %s number %u is past the table's %u entries; read as none\n",
                names[table], (unsigned)number, (unsigned)size);
    cl.told_tables |= 1u << table;
    return 0;
}

static inline texture_t const *CL_Pic(uint32_t number) { return cl.pics[CL_TableSlot(CL_TABLE_PICTURE, number, MAX_IMAGES)]; }
static inline model_t *CL_Model(uint32_t number) { return cl.models[CL_TableSlot(CL_TABLE_MODEL, number, MAX_MODELS)]; }
static inline model_t *CL_Portrait(uint32_t number) { return cl.portraits[CL_TableSlot(CL_TABLE_MODEL, number, MAX_MODELS)]; }
static inline font_t const *CL_Font(uint32_t number) { return cl.fonts[CL_TableSlot(CL_TABLE_FONT, number, MAX_FONTSTYLES)]; }

/* A sound's path, "" for none. */
static inline cstring_t CL_SoundName(uint32_t number) {
    uint32_t const i = CL_TableSlot(CL_TABLE_SOUND, number, MAX_SOUNDS);
    return i ? cl.configstrings[CS_SOUNDS + i] : "";
}

static inline entityState_t const *CL_EntityState(uint32_t number) {
    return &cl.ents[CL_TableSlot(CL_TABLE_ENTITY, number, MAX_CLIENT_ENTITIES)].current;
}

/* A name of the pool in CS_GENERAL: entityState_t.name and the like count from 1. NULL for none. */
static inline cstring_t CL_EntityName(uint32_t name) {
    uint32_t const i = CL_TableSlot(CL_TABLE_NAME, name, CS_MAX_NAMES + 1) - 1;
    return i < CS_MAX_NAMES ? cl.configstrings[CS_GENERAL + i / ENT_NAMES_PER_CS] + i % ENT_NAMES_PER_CS * ENT_NAME_SLOT_SIZE
                            : NULL;
}

#endif
