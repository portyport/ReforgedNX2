/*
 * w3_models.c - the model a placed object shows, shared by the game (g_spawn.c, g_monster.c, g_teamcolor.c) and the map
 * editor (ed_models.c, docs/editor/models.md): which file a table row names for a placement's
 * variation, and its team colour and owner. The game reads the tables through its own sheet; the editor and maptool
 * read the columns they need here.
 */
#include "games/warcraft-3/common/w3_models.h"
#include "common/mapinfo.h"
#include <stdlib.h>

#define W3_MOD_VERSIONS MAKEFOURCC('u', 'v', 'e', 'r') // object data field of a unit's fileVerFlags, stored as an int
#define W3_DEFAULT_TINT "255" // unit and destructable colour channels when absent: untinted, as the game reads them

static slkField_t const w3_model_doodads[] = {
    { "", offsetof(w3ModelRow_t, id), STB_SLK_FOURCC },
    { "dir", offsetof(w3ModelRow_t, dir), STB_SLK_STR },
    { "file", offsetof(w3ModelRow_t, file), STB_SLK_STR },
    { "numVar", offsetof(w3ModelRow_t, numVar), STB_SLK_INT },
    { "selSize", offsetof(w3ModelRow_t, sel), STB_SLK_FLOAT },
    { "useClickHelper", offsetof(w3ModelRow_t, helper), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_model_destructs[] = {
    { "", offsetof(w3ModelRow_t, id), STB_SLK_FOURCC },
    { "dir", offsetof(w3ModelRow_t, dir), STB_SLK_STR },
    { "file", offsetof(w3ModelRow_t, file), STB_SLK_STR },
    { "texFile", offsetof(w3ModelRow_t, skin), STB_SLK_STR },
    { "shadow", offsetof(w3ModelRow_t, shadow), STB_SLK_STR },
    { "colorR", offsetof(w3ModelRow_t, tint[0]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "colorG", offsetof(w3ModelRow_t, tint[1]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "colorB", offsetof(w3ModelRow_t, tint[2]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "numVar", offsetof(w3ModelRow_t, numVar), STB_SLK_INT },
    { "selcircsize", offsetof(w3ModelRow_t, sel), STB_SLK_FLOAT },
    { "radius", offsetof(w3ModelRow_t, radius), STB_SLK_FLOAT },
    { "useClickHelper", offsetof(w3ModelRow_t, helper), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_model_units[] = {
    { "", offsetof(w3ModelRow_t, id), STB_SLK_FOURCC },
    { "file", offsetof(w3ModelRow_t, file), STB_SLK_STR },
    { "fileVerFlags", offsetof(w3ModelRow_t, versions), STB_SLK_INT },
    { "modelScale", offsetof(w3ModelRow_t, scale), STB_SLK_FLOAT },
    { "scale", offsetof(w3ModelRow_t, sel), STB_SLK_FLOAT },
    { "teamColor", offsetof(w3ModelRow_t, team), STB_SLK_INT },
    { "customTeamColor", offsetof(w3ModelRow_t, custom), STB_SLK_BOOL },
    { "red", offsetof(w3ModelRow_t, tint[0]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "green", offsetof(w3ModelRow_t, tint[1]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "blue", offsetof(w3ModelRow_t, tint[2]), STB_SLK_INT, NULL, W3_DEFAULT_TINT },
    { "useClickHelper", offsetof(w3ModelRow_t, helper), STB_SLK_BOOL },
    { NULL, 0, 0 },
};

static slkField_t const w3_model_items[] = {
    { "", offsetof(w3ModelRow_t, id), STB_SLK_FOURCC },
    { "file", offsetof(w3ModelRow_t, file), STB_SLK_STR },
    { "scale", offsetof(w3ModelRow_t, scale), STB_SLK_FLOAT },
    { "selSize", offsetof(w3ModelRow_t, sel), STB_SLK_FLOAT },
    { NULL, 0, 0 },
};

/* The object data field naming each table's model file. */
static uint32_t const w3_model_mods[W3_MODEL_TABLES] = {
    [W3_MODEL_DOODADS] = MAKEFOURCC('d', 'f', 'i', 'l'),
    [W3_MODEL_DESTRUCTS] = MAKEFOURCC('b', 'f', 'i', 'l'),
    [W3_MODEL_UNITS] = MAKEFOURCC('u', 'm', 'd', 'l'),
    [W3_MODEL_ITEMS] = MAKEFOURCC('i', 'f', 'i', 'l'),
};

static w3TableDef_t const w3_model_tables[W3_MODEL_TABLES] = {
    [W3_MODEL_DOODADS] = { W3_DOODADS_SLK, w3_model_doodads, sizeof(w3ModelRow_t) },
    [W3_MODEL_DESTRUCTS] = { W3_DESTRUCTS_SLK, w3_model_destructs, sizeof(w3ModelRow_t) },
    [W3_MODEL_UNITS] = { W3_UNITUI_SLK, w3_model_units, sizeof(w3ModelRow_t) },
    [W3_MODEL_ITEMS] = { W3_ITEMDATA_SLK, w3_model_items, sizeof(w3ModelRow_t) },
};

bool W3_LoadModelTables(w3ModelTables_t *t) {
    bool all = true;
    FOR_LOOP(i, W3_MODEL_TABLES) {
        t->count[i] = W3_ReadTable(t->path, &w3_model_tables[i], (void **)&t->rows[i]);
        FS_SLKBuildIndex(&t->index[i], t->rows[i], t->count[i], sizeof(w3ModelRow_t));
        all &= t->count[i] > 0;
    }
    return all;
}

void W3_FreeModelTables(w3ModelTables_t *t) {
    FOR_LOOP(i, W3_MODEL_TABLES) {
        FS_SLKFreeRows(w3_model_tables[i].schema, t->rows[i], t->count[i], sizeof(w3ModelRow_t));
        FS_SLKFreeIndex(&t->index[i]);
        t->rows[i] = NULL, t->count[i] = 0;
    }
}

w3ModelRow_t const *W3_ModelRow(w3ModelTables_t const *t, bool units, uint32_t id, w3ModelTable_t *table) {
    FOR_LOOP(i, 2) {
        w3ModelTable_t const at = (w3ModelTable_t)((units ? W3_MODEL_UNITS : W3_MODEL_DOODADS) + i);
        w3ModelRow_t const *row = FS_SLKLookup(&t->index[at], id);
        if (row) return *table = at, row;
    }
    return NULL;
}

w3ModelRow_t const *W3_MapModelRow(w3ModelTables_t const *t, w3MapObjects_t const *objs, bool units, uint32_t id,
                                   w3ModelTable_t *table, w3ModelRow_t *out) {
    *out = (w3ModelRow_t){ 0 };
    FOR_LOOP(i, 2) {
        w3ModelTable_t const at = (w3ModelTable_t)((units ? W3_MODEL_UNITS : W3_MODEL_DOODADS) + i);
        objFile_t const *f = objs ? objs->files[at] : NULL;
        objRecord_t const *rec = NULL;
        if (f) FOR_EACH_ARRAY(objRecord_t, r, f->custom) rec = r->id == id ? r : rec;
        if (f) FOR_EACH_ARRAY(objRecord_t, r, f->original) rec = r->base == id ? r : rec;
        w3ModelRow_t const *row = rec ? FS_SLKLookup(&t->index[at], rec->base) : NULL;
        if (!row) continue;
        *out = *row;
        if (!IS_ARRAY_EMPTY(rec->sets)) FOR_EACH_ARRAY(objMod_t, m, rec->sets[0].mods) {
            if (m->id == w3_model_mods[at] && m->type == OBJ_STRING && m->value.s && *m->value.s) out->file = m->value.s;
            if (at == W3_MODEL_UNITS && m->id == W3_MOD_VERSIONS && m->type == OBJ_INT) out->versions = m->value.i;
        }
        return *table = at, row;
    }
    w3ModelRow_t const *row = W3_ModelRow(t, units, id, table);
    if (row) *out = *row;
    return row;
}

bool W3_ModelMod(uint32_t field) {
    FOR_LOOP(i, W3_MODEL_TABLES) if (w3_model_mods[i] == field) return true;
    return field == W3_MOD_VERSIONS;
}

void W3_ModelFile(cstring_t authored, string_t out, size_t size) {
    cstring_t const back = authored ? strrchr(authored, '\\') : NULL, fwd = authored ? strrchr(authored, '/') : NULL;
    cstring_t const slash = back && (!fwd || back > fwd) ? back : fwd, dot = authored ? strrchr(authored, '.') : NULL;
    if (!out || !size) return;
    out[0] = '\0';
    if (authored && *authored) snprintf(out, size, dot && (!slash || dot > slash) ? "%s" : "%s.mdx", authored);
}

bool W3_ObjectModel(w3ObjectModel_t const *m, w3Exists_t exists, string_t out, size_t size) {
    PATHSTR stem;
    if (!m->file || !*m->file) return false;
    /* Reign of Chaos rows pair dir with a short file name; newer rows store the whole path. */
    bool const path = strchr(m->file, '\\') || strchr(m->file, '/') || !m->dir || !*m->dir;
    if (path) snprintf(stem, sizeof(stem), "%s", m->file);
    else snprintf(stem, sizeof(stem), "%s\\%s\\%s", m->dir, m->file, m->file);
    char *dot = strrchr(stem, '.');
    if (dot && (!strcasecmp(dot, ".mdx") || !strcasecmp(dot, ".mdl"))) *dot = '\0';
    if (m->numVar > 1) {
        int const n = snprintf(out, size, "%s%u.mdx", stem, MIN(m->variation, m->numVar - 1));
        if (n < 0 || (size_t)n >= size) return fprintf(stderr, "models: the path of %s is too long\n", stem), false;
        /* Some rows advertise more variations than their files: a doodad falls back to the base model. */
        if (!exists || exists(out)) return true;
    }
    int const n = snprintf(out, size, "%s.mdx", stem);
    if (n < 0 || (size_t)n >= size) return fprintf(stderr, "models: the path of %s is too long\n", stem), false;
    return true;
}

void W3_UnitModel(w3UnitModel_t const *m, w3Exists_t exists, string_t out, size_t size) {
    W3_ModelFile(m->file, out, size);
    if (exists && m->edition < 32 && m->versions >> m->edition & 1) {
        PATHSTR own;
        cstring_t const dot = strrchr(out, '.');
        int const n = dot ? snprintf(own, sizeof(own), "%.*s_V%u.mdx", (int)(dot - out), out, m->edition) : 0;
        if (n > 0 && (size_t)n < MIN(sizeof(own), size) && exists(own)) snprintf(out, size, "%s", own);
    }
    /* 1.29's stock UnitUI row gives the Phoenix Egg (hpxe) the Phoenix's model; a map's own hpxe keeps its own. */
    if (m->id == MAKEFOURCC('h', 'p', 'x', 'e') && !strcasecmp(out, "Units\\Human\\Phoenix\\Phoenix.mdx"))
        snprintf(out, size, "%s", "Units\\Human\\Phoenix\\PhoenixEgg.mdx");
}

bool W3_RowModel(w3ModelRow_t const *row, w3ModelTable_t table, w3ModelPick_t const *pick, string_t out, size_t size) {
    if (table == W3_MODEL_UNITS)
        W3_UnitModel(&MAKE(w3UnitModel_t, row->id, row->file, row->versions, pick->edition), pick->exists, out, size);
    else if (table == W3_MODEL_ITEMS) W3_ModelFile(row->file, out, size);
    else {
        w3ObjectModel_t const m = { row->dir, row->file, row->numVar, pick->variation };
        return W3_ObjectModel(&m, table == W3_MODEL_DOODADS ? pick->exists : NULL, out, size);
    }
    return out[0];
}

float W3_SelectionRadius(w3ModelTable_t table, float sel, float radius) {
    if (table == W3_MODEL_UNITS) return sel * W3_SEL_SCALE / 2;
    if (table == W3_MODEL_ITEMS) return W3_SEL_SCALE / 2;
    return sel > 0 ? sel * 0.5f : radius > 0 ? radius : W3_SEL_DEFAULT;
}

bool W3_UnitColorAuthored(int32_t team, bool custom) { return team > 0 || (team == 0 && custom); }

uint32_t W3_UnitColor(int32_t team, bool custom, int32_t placed, uint32_t player) {
    return custom && placed >= 0 ? (uint32_t)placed : W3_UnitColorAuthored(team, custom) ? (uint32_t)team : player;
}

bool W3_SlotPlayer(uint32_t slot, uint32_t neutral, uint32_t *number) {
    uint32_t const base = slot >= MAP_WIDE_PLAYER_SLOTS ? MAP_WIDE_PLAYER_SLOTS : neutral;
    *number = slot < neutral ? slot : slot - base + PLAYER_NEUTRAL_AGGRESSIVE;
    return slot < neutral || (slot >= base && slot < base + MAX_PLAYERS - PLAYER_NEUTRAL_AGGRESSIVE);
}
