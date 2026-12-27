/* The object tables of a CASC storage, in the shape 1.29 gave them.
 *
 * Reforged moved an object's looks out of its table: the model, scale, tint, sounds and shadow of a unit left
 * Units\UnitUI.slk for Units\UnitSkin.txt, where a key may have a value for each graphics mode ("walk:sd=260",
 * "walk:hd=320"). The game, the renderer, the menu and the editor all read the tables by their 1.29 columns, so the
 * storage answers with the columns put back: a table is its own text with the skin's keys as further columns, and a
 * profile (Units\CampaignUnitFunc.txt) its own text with the skin's keys as further lines. Built when first opened and
 * kept with the storage, one for each graphics mode: without the Quenching Mod, with it, and with its lighter trees. A
 * balance set (_balance\\custom_v1.w3mod:) has tables of its own and shares the skins, whose keys may name the set they
 * are for ("abilSkinList:custom,V1"). Included by casc_reader.inc. */

#define CASC_COLUMNS 128 // columns a table can gain; units gain 45

static struct { cstring_t name; cstring_t skins[2]; } const casc_tables[CASC_TABLES] = {
    { "units\\unitui.slk", { "units\\unitskin.txt" } },
    { "units\\unitweapons.slk", { "units\\unitweaponsskin.txt", "units\\unitweaponsfunc.txt" } },
    { "units\\itemdata.slk", { "units\\itemskin.txt" } },
    { "units\\destructabledata.slk", { "units\\destructableskin.txt" } },
    { "doodads\\doodads.slk", { "doodads\\doodadskins.txt" } },
    { "units\\campaignunitfunc.txt", { "units\\unitskin.txt" } },
    { "units\\campaignabilityfunc.txt", { "units\\abilityskin.txt" } },
};

/* "key:mode=value" of a section. `rank` orders the modes a key is given for; the highest is the one shown. */
typedef struct { cascText_t key, value; uint32_t rank; } cascKey_t;

/* A section's keys are keys[first .. first + count): a skin's text is read once, top to bottom. */
typedef struct { cascText_t id; uint32_t first, count; bool used; } cascSection_t;

typedef struct {
    ARRAY(cascKey_t, keys);
    ARRAY(cascSection_t, sections);
    uint32_t keys_cap, sections_cap;
    uint8_t *text;
    cstring_t balance; /* NULL: a list of changes, whose keys are kept as they are written, modes and all */
    graphicsMode_t graphics;
} cascSkin_t;

static struct { cstring_t layer, mode; } const casc_balances[CASC_BALANCES] = {
    { "", "" },
    { "_balance\\custom_v0.w3mod:", "custom,V0" },
    { "_balance\\custom_v1.w3mod:", "custom,V1" },
    { "_balance\\melee_v0.w3mod:", "melee,V0" },
};

typedef struct { char *at; uint32_t size, cap; bool failed; } cascOut_t;

static void Casc_Put(cascOut_t *out, cstring_t bytes, uint32_t size) {
    if (out->size + size + 1 > out->cap) {
        uint32_t const cap = MAX(out->cap * 2, out->size + size + 65536);
        char *grown = out->failed ? NULL : realloc(out->at, cap);
        if (!grown) { out->failed = true; return; }
        out->at = grown, out->cap = cap;
    }
    memcpy(out->at + out->size, bytes, size);
    out->at[out->size += size] = '\0';
}

static bool Casc_SameText(cascText_t a, cascText_t b) { return a.size == b.size && !strncasecmp(a.at, b.at, a.size); }

/* The next line of `*from`, without its ending. */
static bool Casc_Line(cstring_t *from, cascText_t *line) {
    cstring_t const at = *from;
    if (!*at) return false;
    uint32_t size = (uint32_t)strcspn(at, "\n");
    *from = at + size + (at[size] == '\n');
    while (size && (uint8_t)at[size - 1] <= ' ') size--;
    *line = (cascText_t){ at, size };
    return true;
}

/* "[id]", as the first thing of a line. */
static bool Casc_SectionId(cascText_t line, cascText_t *id) {
    cstring_t const end = line.size && *line.at == '[' ? memchr(line.at, ']', line.size) : NULL;
    if (end) *id = (cascText_t){ line.at + 1, (uint32_t)(end - line.at - 1) };
    return end;
}

/* How well a key for the graphics `mode` ("sd", "hd", "de") suits these; 0 when it is not for them. Definitive Edition
 * has keys of its own only where it differs from Reforged. */
static uint32_t Casc_GraphicsRank(cascText_t mode, graphicsMode_t graphics) {
    static cstring_t const names[GRAPHICS_MODES] = { "sd", "hd", "de" };
    if (Casc_SameText(mode, (cascText_t){ names[graphics], 2 })) return 2;
    return graphics == GRAPHICS_DEFINITIVE && Casc_SameText(mode, (cascText_t){ names[GRAPHICS_REFORGED], 2 });
}

/* 0 when the modes of a key ("sd", "melee,V0", "hd:melee,V0") name other graphics or another balance set than these. */
static uint32_t Casc_ModeRank(cascText_t modes, cascSkin_t const *skin) {
    uint32_t rank = 1;
    while (modes.size) {
        cstring_t const colon = memchr(modes.at, ':', modes.size);
        cascText_t const mode = { modes.at, colon ? (uint32_t)(colon - modes.at) : modes.size };
        uint32_t const taken = mode.size + (colon != NULL);
        uint32_t const graphics = Casc_GraphicsRank(mode, skin->graphics);
        if (graphics) rank += graphics;
        else if (mode.size && Casc_SameText(mode, (cascText_t){ skin->balance, (uint32_t)strlen(skin->balance) })) rank += 4;
        else return 0;
        modes.at += taken, modes.size -= taken;
    }
    return rank;
}

/* Ids tell 'Hamg' from 'hamg'; keys do not mind the case. */
static cascSection_t *Casc_Section(cascSkin_t const *skin, cascText_t id) {
    FOR_LOOP(i, ARRAY_COUNT(skin->sections)) {
        cascText_t const other = skin->sections[i].id;
        if (other.size == id.size && !memcmp(other.at, id.at, id.size)) return skin->sections + i;
    }
    return NULL;
}

/* The section of a table's row. 3.0.1 writes five doodads otherwise in the skins: 'YOgo' and [YOGO], 'Yosh' and [YOsh]. */
static cascSection_t *Casc_RowSection(cascSkin_t const *skin, cascText_t id) {
    cascSection_t *section = Casc_Section(skin, id);
    for (uint32_t i = 0; !section && i < ARRAY_COUNT(skin->sections); i++)
        if (Casc_SameText(skin->sections[i].id, id)) section = skin->sections + i;
    return section;
}

static cascKey_t *Casc_Key(cascSkin_t const *skin, cascSection_t const *section, cascText_t key) {
    FOR_LOOP(i, section->count)
        if (Casc_SameText(skin->keys[section->first + i].key, key)) return skin->keys + section->first + i;
    return NULL;
}

/* A second skin's section of an id the first one has starts a section of its own, so a reader asks each skin. */
static bool Casc_ReadSkin(cascSkin_t *skin, cstring_t text) {
    cascSection_t *section = NULL;
    cascText_t line, id;
    /* DestructableSkin.txt begins with a byte order mark, which hid its first section: the trees of Ashenvale. */
    if (!strncmp(text, "\xEF\xBB\xBF", 3)) text += 3;
    while (Casc_Line(&text, &line)) {
        if (Casc_SectionId(line, &id)) {
            if (ARRAY_COUNT(skin->sections) == skin->sections_cap) {
                uint32_t const cap = skin->sections_cap * 2 + 1024;
                cascSection_t *grown = realloc(skin->sections, cap * sizeof(*grown));
                if (!grown) return false;
                skin->sections = grown, skin->sections_cap = cap;
            }
            section = skin->sections + ARRAY_COUNT(skin->sections)++;
            *section = (cascSection_t){ .id = id, .first = ARRAY_COUNT(skin->keys) };
            continue;
        }
        cstring_t const equal = section && line.size && *line.at != '/' ? memchr(line.at, '=', line.size) : NULL;
        if (!equal || equal == line.at) continue;
        cascKey_t key = { .key = { line.at, (uint32_t)(equal - line.at) } }, *old;
        cascText_t mode = { 0 };
        cstring_t const colon = skin->balance ? memchr(key.key.at, ':', key.key.size) : NULL;
        if (colon) mode = (cascText_t){ colon + 1, (uint32_t)(equal - colon - 1) }, key.key.size = (uint32_t)(colon - line.at);
        key.value = (cascText_t){ equal + 1, line.size - (uint32_t)(equal + 1 - line.at) };
        if (!(key.rank = Casc_ModeRank(mode, skin))) continue;
        if ((old = Casc_Key(skin, section, key.key))) {
            if (key.rank > old->rank) *old = key;
            continue;
        }
        if (ARRAY_COUNT(skin->keys) == skin->keys_cap) {
            uint32_t const cap = skin->keys_cap * 2 + 16384;
            cascKey_t *grown = realloc(skin->keys, cap * sizeof(*grown));
            if (!grown) return false;
            skin->keys = grown, skin->keys_cap = cap;
        }
        skin->keys[ARRAY_COUNT(skin->keys)++] = key, section->count++;
    }
    return true;
}

static void Casc_FreeSkin(cascSkin_t *skin) {
    free(skin->keys);
    free(skin->sections);
    free(skin->text);
}

/* A cell's value: a number bare, anything else in quotes. */
static void Casc_PutCell(cascOut_t *out, uint32_t column, cascText_t value) {
    char head[32];
    char *end = NULL;
    if (value.size) (void)strtod(value.at, &end);
    bool const number = value.size && end == value.at + value.size;
    Casc_Put(out, head, (uint32_t)snprintf(head, sizeof(head), "C;X%u;K%s", column, number ? "" : "\""));
    Casc_Put(out, value.at, value.size);
    Casc_Put(out, number ? "\n" : "\"\n", number ? 1 : 2);
}

/* The number after `field` in a record such as C;X1;Y2;K"hfoo", 0 without one; what follows ;K is a value. */
static uint32_t Casc_RecordNumber(cascText_t line, char field) {
    for (uint32_t i = 0; i + 2 < line.size && !(line.at[i] == ';' && line.at[i + 1] == 'K'); i++)
        if (line.at[i] == ';' && line.at[i + 1] == field) return (uint32_t)strtoul(line.at + i + 2, NULL, 10);
    return 0;
}
static cascText_t Casc_RecordValue(cascText_t line) {
    FOR_LOOP(i, line.size) {
        if (line.at[i] != ';' || i + 1 >= line.size || line.at[i + 1] != 'K') continue;
        cascText_t value = { line.at + i + 2, line.size - i - 2 };
        if (value.size >= 2 && *value.at == '"') value.at++, value.size -= 2;
        return value;
    }
    return (cascText_t){ 0 };
}

typedef struct {
    cascText_t names[CASC_COLUMNS];
    uint32_t count, width; /* the table's own columns end at width */
} cascColumns_t;

/* The skin's keys the table's first row, `head`, does not name yet. */
static void Casc_NewColumns(cascSkin_t const *skin, cstring_t head, cascColumns_t *columns) {
    cascText_t line, own[CASC_COLUMNS * 2];
    uint32_t num_own = 0, column = 0;
    while (Casc_Line(&head, &line)) {
        if (!line.size || *line.at != 'C') continue;
        if (Casc_RecordNumber(line, 'Y') > 1) break;
        if (Casc_RecordNumber(line, 'X')) column = Casc_RecordNumber(line, 'X');
        columns->width = MAX(columns->width, column);
        if (num_own < CASC_COLUMNS * 2) own[num_own++] = Casc_RecordValue(line);
    }
    FOR_LOOP(i, ARRAY_COUNT(skin->keys)) {
        cascText_t const key = skin->keys[i].key;
        bool known = false;
        for (uint32_t k = 0; k < num_own && !known; k++) known = Casc_SameText(own[k], key);
        for (uint32_t k = 0; k < columns->count && !known; k++) known = Casc_SameText(columns->names[k], key);
        if (!known && columns->count < CASC_COLUMNS) columns->names[columns->count++] = key;
    }
}

/* The cells row `id` gains; row 1 names the columns. */
static void Casc_PutRow(cascOut_t *out, cascSkin_t const *skins, cascColumns_t const *columns, uint32_t row, cascText_t id) {
    cascSection_t const *section[2] = { 0 };
    if (!row) return;
    if (row > 1) FOR_LOOP(s, 2) section[s] = Casc_RowSection(skins + s, id);
    FOR_LOOP(i, columns->count) {
        cascKey_t const *key = NULL;
        if (row == 1) { Casc_PutCell(out, columns->width + 1 + i, columns->names[i]); continue; }
        for (uint32_t s = 0; s < 2 && !key; s++) if (section[s]) key = Casc_Key(skins + s, section[s], columns->names[i]);
        if (key) Casc_PutCell(out, columns->width + 1 + i, key->value);
    }
}

static void Casc_MergeTable(cascOut_t *out, cstring_t text, cascSkin_t const *skins) {
    cascColumns_t columns = { 0 };
    cascText_t line, id = { 0 };
    uint32_t row = 0;
    FOR_LOOP(s, 2) Casc_NewColumns(skins + s, text, &columns);
    while (Casc_Line(&text, &line)) {
        uint32_t const at = line.size && *line.at == 'C' ? Casc_RecordNumber(line, 'Y') : 0;
        bool const end = line.size == 1 && *line.at == 'E';
        if (line.size > 1 && *line.at == 'B' && line.at[1] == ';') {
            char size[64];
            Casc_Put(out, size, (uint32_t)snprintf(size, sizeof(size), "B;X%u;Y%u;D0\n", Casc_RecordNumber(line, 'X') +
                                                   columns.count, Casc_RecordNumber(line, 'Y')));
            continue;
        }
        if (end || (at && at != row)) Casc_PutRow(out, skins, &columns, row, id), row = end ? 0 : at, id.size = 0;
        if (at && Casc_RecordNumber(line, 'X') == 1) id = Casc_RecordValue(line);
        Casc_Put(out, line.at, line.size);
        Casc_Put(out, "\n", 1);
    }
}

/* The keys of a skin's section that the profile does not set for it itself. */
static void Casc_PutKeys(cascOut_t *out, cascSkin_t const *skin, cascSection_t *section, cstring_t own) {
    cascText_t line, id;
    section->used = true;
    FOR_LOOP(i, section->count) {
        cascKey_t const *key = skin->keys + section->first + i;
        bool set = false;
        for (cstring_t at = own; !set && at && Casc_Line(&at, &line) && !Casc_SectionId(line, &id);)
            set = line.size > key->key.size && line.at[key->key.size] == '=' && !strncasecmp(line.at, key->key.at, key->key.size);
        if (set) continue;
        Casc_Put(out, key->key.at, key->key.size);
        Casc_Put(out, "=", 1);
        Casc_Put(out, key->value.at, key->value.size);
        Casc_Put(out, "\n", 1);
    }
}

static void Casc_MergeProfile(cascOut_t *out, cstring_t text, cascSkin_t *skin) {
    cascText_t line, id;
    while (Casc_Line(&text, &line)) {
        Casc_Put(out, line.at, line.size);
        Casc_Put(out, "\n", 1);
        cascSection_t *section = Casc_SectionId(line, &id) ? Casc_Section(skin, id) : NULL;
        if (section && !section->used) Casc_PutKeys(out, skin, section, text);
    }
    FOR_LOOP(i, ARRAY_COUNT(skin->sections)) {
        cascSection_t *section = skin->sections + i;
        if (section->used) continue;
        Casc_Put(out, "\n[", 2);
        Casc_Put(out, section->id.at, section->id.size);
        Casc_Put(out, "]\n", 2);
        Casc_PutKeys(out, skin, section, NULL);
    }
}

static cascText_t const *Casc_ChangedTable(cascStorage_t *casc, sysMutex_t *lock, cascEntry_t const *entry); /* casc_changes.inc */

/* Row `number` of casc_tables in a balance set, NULL when the storage lacks a part of it or memory: the caller serves the file as it is. */
static cascText_t const *Casc_Table(cascStorage_t *casc, sysMutex_t *lock, uint32_t number, uint32_t balance) {
    uint32_t const set = casc->graphics * 3 + (casc->mod != QUENCHING_OFF) + casc->mod_light;
    _Atomic(cascText_t *) *kept = casc->tables + (set * CASC_BALANCES + balance) * CASC_TABLES + number;
    cascSkin_t skins[2] = { { .balance = casc_balances[balance].mode, .graphics = casc->graphics } };
    cascOut_t out = { 0 };
    cascText_t *made = NULL, *none = NULL;
    cascEntry_t const *entry = Casc_FindExact(casc, casc_balances[balance].layer, casc_tables[number].name);
    uint8_t *text = NULL;

    skins[1] = skins[0];
    if (atomic_load(kept)) return atomic_load(kept);
    bool ok = entry && (text = Casc_Load(casc, lock, entry));
    FOR_LOOP(s, 2) {
        cstring_t const name = casc_tables[number].skins[s];
        if (!ok || !name) continue;
        entry = NULL; /* the mod's, of its layers after the look's: for these graphics, then for all */
        if (casc->mod) for (uint32_t i = 1; !entry && i <= (casc->mod_light ? 4u : 2u); i++) entry = Casc_FindExact(casc, casc->layers[i], name);
        if (!entry) entry = Casc_FindExact(casc, "", name);
        cascText_t const *changed = entry ? Casc_ChangedTable(casc, lock, entry) : NULL;
        ok = entry && (changed || (skins[s].text = Casc_Load(casc, lock, entry))) &&
             Casc_ReadSkin(skins + s, changed ? changed->at : (cstring_t)skins[s].text);
    }
    if (ok && strstr(casc_tables[number].name, ".slk")) Casc_MergeTable(&out, (cstring_t)text, skins);
    else if (ok) Casc_MergeProfile(&out, (cstring_t)text, skins);
    if (ok && !out.failed && out.at && (made = malloc(sizeof(*made)))) *made = (cascText_t){ out.at, out.size };
    else free(out.at);
    FOR_LOOP(s, 2) Casc_FreeSkin(skins + s);
    free(text);
    if (made && !atomic_compare_exchange_strong(kept, &none, made)) { /* another thread was faster */
        free((void *)made->at);
        free(made);
    }
    return atomic_load(kept);
}

/* The table built for an entry of the common data or a balance set; NULL for any other file. */
static cascText_t const *Casc_TableFor(cascStorage_t *casc, sysMutex_t *lock, cascEntry_t const *entry) {
    cstring_t const name = casc->names + entry->name, colon = strrchr(name, ':'), base = colon ? colon + 1 : name;
    FOR_LOOP(i, CASC_TABLES) {
        if (strcmp(base, casc_tables[i].name)) continue;
        FOR_LOOP(b, CASC_BALANCES)
            if (strlen(casc_balances[b].layer) == (size_t)(base - name) && !strncmp(name, casc_balances[b].layer, base - name))
                return Casc_Table(casc, lock, i, b);
    }
    return NULL;
}

#ifdef MPQ_TEST_API
/* The merge alone, for tests/test_casc_tables.c: the caller frees the text; NULL without memory. */
char *Mpq_TestMergeTable(cstring_t name, cstring_t text, cstring_t skin, cstring_t balance, graphicsMode_t graphics) {
    cascSkin_t skins[2] = { { .balance = balance, .graphics = graphics }, { .balance = balance, .graphics = graphics } };
    cascOut_t out = { 0 };
    bool const ok = Casc_ReadSkin(skins, skin);
    if (ok && strstr(name, ".slk")) Casc_MergeTable(&out, text, skins);
    else if (ok) Casc_MergeProfile(&out, text, skins);
    FOR_LOOP(s, 2) Casc_FreeSkin(skins + s);
    if (!ok || out.failed) SAFE_DELETE(out.at, free);
    return out.at;
}

/* Which language layer answers for `name` in a storage holding it in every installed language, for
 * tests/test_casc_tables.c: "dede" or the like into `found`, "" for none. */
void Mpq_TestLanguage(cstring_t tags, cstring_t text, cstring_t speech, cstring_t name, char found[8]) {
    cascStorage_t *casc = calloc(1, sizeof(*casc));
    found[0] = '\0';
    if (!casc) return;
    Casc_ReadTags(casc, tags);
    FOR_LOOP(k, 2) for (cstring_t at = k ? casc->speeches : casc->texts; *at; at += 5) {
        char path[CASC_MAX_PATH];
        snprintf(path, sizeof(path), CASC_LOCALES "%.4s.w3mod:%s", at, name);
        if (Casc_WantPath(casc, path)) Casc_AddEntry(casc, path, (cascEntry_t){ 0 });
    }
    SFileSetLanguages(text, speech);
    cascEntry_t const *entry = Casc_BuildSlots(casc) ? (Casc_DefaultLayers(casc), Casc_Find(casc, name)) : NULL;
    if (entry) snprintf(found, 8, "%.4s", casc->names + entry->name + strlen(CASC_LOCALES));
    SFileSetLanguages("", "");
    Casc_Close(casc);
}

/* Adds the mod's folder to a storage of `files` and tells which file answers for `name`, and its bytes. */
void Mpq_TestQuenching(cstring_t files, graphicsMode_t mode, cstring_t name, char *found, size_t size) {
    cascStorage_t *casc = calloc(1, sizeof(*casc));
    sysMutex_t lock = (sysMutex_t)SYS_MUTEX_INIT;
    graphicsMode_t const before = casc_graphics.mode;
    found[0] = '\0';
    if (!casc) return;
    for (; *files; files += strlen(files) + 1) Casc_AddEntry(casc, files, (cascEntry_t){ 0 });
    SFileSetGraphics(mode, false);
    Casc_LoadMod(casc);
    cascEntry_t const *entry = Casc_BuildSlots(casc) ? (Casc_JoinBorrowed(casc), Casc_DefaultLayers(casc), Casc_Find(casc, name)) : NULL;
    if (entry && Casc_BorrowedOf(casc, entry)) Casc_CloseFile(Casc_OpenFile(casc, &lock, name)), entry = Casc_Find(casc, name);
    if (entry) snprintf(found, size, "%s", casc->names + entry->name);
    uint8_t *bytes = entry && entry->data >= CASC_MAX_DATA ? Casc_Load(casc, &lock, entry) : NULL;
    if (bytes) snprintf(found + strlen(found), size - strlen(found), "=%s", (char *)bytes);
    free(bytes);
    casc_graphics.mode = before;
    Casc_Close(casc);
}

/* Which of `files`, full names with a NUL after each and an empty one last, a storage shown in `mode` gives for `name`.
 * "old>new" is a row of filealiases.json instead, 1 KB of them at most. */
void Mpq_TestGraphics(cstring_t files, graphicsMode_t mode, cstring_t name, char *found, size_t size) {
    cascStorage_t *casc = calloc(1, sizeof(*casc));
    graphicsMode_t const before = casc_graphics.mode;
    size_t used = 0;
    found[0] = '\0';
    if (!casc) return;
    if (!(casc->aliases = calloc(1, 1024))) return Casc_Close(casc);
    for (; *files; files += strlen(files) + 1) {
        cstring_t const to = strchr(files, '>');
        if (!to) Casc_AddEntry(casc, files, (cascEntry_t){ 0 });
        else if (used + strlen(files) + 2 < 1024) {
            memcpy(casc->aliases + used, files, strlen(files)), casc->aliases[used + (to - files)] = '\0';
            used += strlen(files) + 1;
        }
    }
    Casc_IndexAliases(casc);
    SFileSetGraphics(mode, false);
    cascEntry_t const *entry = Casc_BuildSlots(casc) ? (Casc_DefaultLayers(casc), Casc_Find(casc, name)) : NULL;
    if (entry) snprintf(found, size, "%s", casc->names + entry->name);
    casc_graphics.mode = before;
    Casc_Close(casc);
}
#endif
