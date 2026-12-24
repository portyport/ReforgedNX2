/*
 * edition_rows.c - the data rows that a game of Reign of Chaos does without (#3054).
 *
 * UnitData, ItemData, DestructableData and AbilityData say in `version` whose a row is: 0 for Reign of Chaos, 1 for The
 * Frozen Throne. 1.29.2 has none of the rows with 1 while it plays Reign of Chaos: CreateUnit, CreateItem and
 * CreateDestructable answer null, UnitAddAbility false and GetObjectName "Default string", measured over every row of
 * the four tables. Ours made them all, some without a name. The rows leave their table as it loads, so nothing that
 * reads the tables meets them. A unit's rows of the other unit tables and its texts go with its UnitData row, and no
 * unit lists an ability that is gone. See docs/games/warcraft-3/edition-rows.md.
 */
#include "../g_local.h"
#include "../g_unitrow.h"
#include "edition_rows.h"

/* The tables with a `version` that counts, and the ids of the rows each lost when it was loaded last. */
typedef struct {
    cstring_t name;
    size_t version; /* offset of the column in a row */
    ARRAY(uint32_t, gone);
} editionMark_t;

enum { EDITION_UNITS, EDITION_ITEMS, EDITION_DESTRUCTABLES, EDITION_ABILITIES, EDITION_MARKS };

static editionMark_t edition_marks[EDITION_MARKS] = {
    [EDITION_UNITS] = { "UnitData", offsetof(UnitData_t, version) },
    [EDITION_ITEMS] = { "ItemData", offsetof(ItemData_t, version) },
    [EDITION_DESTRUCTABLES] = { "DestructableData", offsetof(DestructableData_t, version) },
    [EDITION_ABILITIES] = { "AbilityData", offsetof(AbilityData_t, version) },
};

/* The unit tables without the column. */
static cstring_t const edition_unit_tables[] = { "UnitBalance", "UnitUI", "UnitWeapons", "UnitAbilities" };

static bool edition_lost(editionMark_t const *mark, uint32_t id) {
    FOR_LOOP(i, ARRAY_COUNT(mark->gone))
        if (mark->gone[i] == id) return true;
    return false;
}

bool G_EditionHides(uint32_t id) {
    FOR_LOOP(i, EDITION_MARKS)
        if (edition_lost(&edition_marks[i], id)) return true;
    return false;
}

/* Takes the abilities that are gone out of a list of rawcodes parted by commas. */
static void edition_trim_list(cstring_t text) {
    string_t const list = (string_t)text; /* the row's own copy */
    string_t out = list;
    for (cstring_t in = text; in && *in; in += *in == ',') {
        size_t const size = strcspn(in, ",");
        if (!edition_lost(&edition_marks[EDITION_ABILITIES], FS_SLKKey(in + strspn(in, " ")))) {
            if (out != list) *out++ = ',';
            memmove(out, in, size);
            out += size;
        }
        in += size;
    }
    if (list) *out = '\0';
}

/* Whether the row at `row` stays: by its own mark, by its unit's, or for the texts by any. */
static bool edition_keeps(editionTable_t const *table, editionMark_t const *mark, uint8_t const *row) {
    uint32_t const id = *(uint32_t const *)row;
    if (mark) return *(int32_t const *)(row + mark->version) == 0;
    if (!strcmp(table->name, "UnitProfile")) return !G_EditionHides(id);
    FOR_LOOP(i, sizeof(edition_unit_tables) / sizeof(*edition_unit_tables))
        if (!strcmp(table->name, edition_unit_tables[i])) return !edition_lost(&edition_marks[EDITION_UNITS], id);
    return true;
}

uint32_t G_KeepEditionRows(editionTable_t const *table) {
    editionMark_t *mark = NULL;
    uint8_t *const rows = table->rows;
    uint32_t kept = 0;
    FOR_LOOP(i, EDITION_MARKS)
        if (!strcmp(table->name, edition_marks[i].name)) mark = &edition_marks[i];
    if (mark) {
        free(mark->gone);
        mark->gone = NULL, ARRAY_COUNT(mark->gone) = 0;
    }
    if (!table->count || atoi(gi.CvarString("fs_expansion", "0"))) return table->count;
    if (mark && !(mark->gone = malloc(table->count * sizeof(*mark->gone)))) {
        fprintf(stderr, "WC3: out of memory for the edition's rows of %s\n", table->name);
        return table->count;
    }
    FOR_LOOP(i, table->count) {
        uint8_t *const row = rows + i * table->size;
        if (!edition_keeps(table, mark, row)) {
            if (mark) mark->gone[ARRAY_COUNT(mark->gone)++] = *(uint32_t *)row;
            FS_SLKFreeRowText(table->schema, row);
            continue;
        }
        if (kept != i) memcpy(rows + kept * table->size, row, table->size);
        kept++;
    }
    if (!strcmp(table->name, "UnitAbilities"))
        FOR_LOOP(i, kept) {
            UnitAbilities_t const *const unit = (UnitAbilities_t const *)rows + i;
            edition_trim_list(unit->abilList);
            edition_trim_list(unit->heroAbilList);
        }
    return kept;
}
