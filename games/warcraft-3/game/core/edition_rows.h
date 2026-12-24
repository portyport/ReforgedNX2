#ifndef EDITION_ROWS_H
#define EDITION_ROWS_H

#include "common/stb_slk.h"

/* One data table as it was loaded, before its index is built. Its rows begin with their id. */
typedef struct {
    cstring_t name; /* as slk_stores names it, or "UnitProfile" */
    slkField_t const *schema;
    void *rows;
    uint32_t count;
    size_t size; /* bytes of one row */
} editionTable_t;

/* Takes the rows the edition played does not have out of the table and returns how many are left. */
uint32_t G_KeepEditionRows(editionTable_t const *table);
/* Whether the tables had a row of this id that the edition played does not have. */
bool G_EditionHides(uint32_t id);

#endif
