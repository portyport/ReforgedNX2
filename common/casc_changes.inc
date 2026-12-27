/* The Quenching Mod's tables as changes to the game's (docs/nx/quenching.md#tables).
 *
 * A pack that is shared holds none of the game's tables, only what the mod gives other values: under "[id]" a line
 * "column=value" for each cell of that row of a .slk, "key=value" for a profile's section. Opening the table gives the
 * player's own with these put in. A row or section the game does not have is added at the end. Included by
 * casc_reader.inc. */

#define CASC_CHANGE_DONE 0u // cascKey_t.rank of a change that has its place

static void Casc_PutChange(cascOut_t *out, cascKey_t *key) {
    Casc_Put(out, key->key.at, key->key.size);
    Casc_Put(out, "=", 1);
    Casc_Put(out, key->value.at, key->value.size);
    Casc_Put(out, "\n", 1);
    key->rank = CASC_CHANGE_DONE;
}

/* The changes of a section whose key the game's does not have. */
static void Casc_PutNewKeys(cascOut_t *out, cascSkin_t *changes, cascSection_t *section) {
    if (section) FOR_LOOP(i, section->count) {
        cascKey_t *key = changes->keys + section->first + i;
        if (key->rank != CASC_CHANGE_DONE) Casc_PutChange(out, key);
    }
}

static void Casc_ChangeProfile(cascOut_t *out, cstring_t text, cascSkin_t *changes) {
    cascSection_t *section = NULL;
    cascText_t line, id;
    if (!strncmp(text, "\xEF\xBB\xBF", 3)) text += 3;
    while (Casc_Line(&text, &line)) {
        cstring_t const equal = line.size ? memchr(line.at, '=', line.size) : NULL;
        cascKey_t *key = NULL;
        if (Casc_SectionId(line, &id)) {
            Casc_PutNewKeys(out, changes, section);
            if ((section = Casc_Section(changes, id))) section->used = true;
        } else if (section && equal) key = Casc_Key(changes, section, (cascText_t){ line.at, (uint32_t)(equal - line.at) });
        if (key && key->rank != CASC_CHANGE_DONE) { Casc_PutChange(out, key); continue; }
        Casc_Put(out, line.at, line.size);
        Casc_Put(out, "\n", 1);
    }
    Casc_PutNewKeys(out, changes, section);
    FOR_LOOP(i, ARRAY_COUNT(changes->sections)) {
        if (changes->sections[i].used) continue;
        Casc_Put(out, "[", 1);
        Casc_Put(out, changes->sections[i].id.at, changes->sections[i].id.size);
        Casc_Put(out, "]\n", 2);
        Casc_PutNewKeys(out, changes, changes->sections + i);
    }
}

/* The changed cells of a row that the game leaves empty. The record before them set the row. */
static void Casc_PutNewCells(cascOut_t *out, cascSkin_t *changes, cascSection_t *section, cascText_t const *columns) {
    if (section) FOR_LOOP(i, section->count) {
        cascKey_t *key = changes->keys + section->first + i;
        for (uint32_t x = 1; x < CASC_COLUMNS && key->rank != CASC_CHANGE_DONE; x++) {
            if (!Casc_SameText(columns[x], key->key)) continue;
            Casc_PutCell(out, x, key->value);
            key->rank = CASC_CHANGE_DONE;
        }
    }
}

static void Casc_ChangeTable(cascOut_t *out, cstring_t text, cascSkin_t *changes) {
    cascText_t columns[CASC_COLUMNS] = { 0 }, line;
    cascSection_t *section = NULL;
    uint32_t row = 0, column = 0, rows = 0;
    cstring_t const whole = text;
    char head[48];
    while (Casc_Line(&text, &line)) if (line.size && *line.at == 'C') rows = MAX(rows, Casc_RecordNumber(line, 'Y'));
    uint32_t const most = rows + ARRAY_COUNT(changes->sections); /* if the game had none of them */
    for (text = whole; Casc_Line(&text, &line);) {
        bool const cell = line.size && *line.at == 'C', end = line.size == 1 && *line.at == 'E';
        uint32_t const at = cell ? Casc_RecordNumber(line, 'Y') : 0;
        if (line.size > 1 && *line.at == 'B' && line.at[1] == ';') {
            Casc_Put(out, head, (uint32_t)snprintf(head, sizeof(head), "B;X%u;Y%u;D0\n", Casc_RecordNumber(line, 'X'), most));
            continue;
        }
        if (end || (at && at != row)) Casc_PutNewCells(out, changes, section, columns), section = NULL;
        if (at) row = at;
        if (cell && Casc_RecordNumber(line, 'X')) column = Casc_RecordNumber(line, 'X');
        if (cell && row == 1 && column < CASC_COLUMNS) columns[column] = Casc_RecordValue(line);
        if (cell && row > 1 && column == 1 && (section = Casc_Section(changes, Casc_RecordValue(line)))) section->used = true;
        cascKey_t *key = cell && section && column < CASC_COLUMNS ? Casc_Key(changes, section, columns[column]) : NULL;
        if (key && key->rank != CASC_CHANGE_DONE) {
            if (at) Casc_Put(out, head, (uint32_t)snprintf(head, sizeof(head), "C;Y%u;", row));
            else Casc_Put(out, "C;", 2);
            key->rank = CASC_CHANGE_DONE;
            uint32_t const from = out->size;
            Casc_PutCell(out, column, key->value); /* "C;X4;K..." without its first two letters */
            if (!out->failed) memmove(out->at + from, out->at + from + 2, out->size - from - 1), out->size -= 2;
            continue;
        }
        if (end) FOR_LOOP(i, ARRAY_COUNT(changes->sections)) {
            cascSection_t *added = changes->sections + i;
            if (added->used) continue;
            Casc_Put(out, head, (uint32_t)snprintf(head, sizeof(head), "C;Y%u;X1;K\"", ++rows));
            Casc_Put(out, added->id.at, added->id.size);
            Casc_Put(out, "\"\n", 2);
            Casc_PutNewCells(out, changes, added, columns);
        }
        Casc_Put(out, line.at, line.size);
        Casc_Put(out, "\n", 1);
    }
}

/* The game's table with the changes in it; .at is NULL without memory. */
static cascText_t Casc_Change(cstring_t name, cstring_t text, cstring_t list) {
    cascSkin_t changes = { 0 };
    cascOut_t out = { 0 };
    size_t const size = strlen(name);
    bool const ok = Casc_ReadSkin(&changes, list);
    if (ok && size > 4 && !strcmp(name + size - 4, ".slk")) Casc_ChangeTable(&out, text, &changes);
    else if (ok) Casc_ChangeProfile(&out, text, &changes);
    Casc_FreeSkin(&changes);
    if (!ok || out.failed) SAFE_DELETE(out.at, free);
    return (cascText_t){ out.at, out.at ? out.size : 0 };
}

/* The table of an entry of the mod's that is only changes, kept with the storage; NULL for any other. The game's own table
 * when the changes cannot be read. */
static cascText_t const *Casc_ChangedTable(cascStorage_t *casc, sysMutex_t *lock, cascEntry_t const *entry) {
    cstring_t const name = casc->names + entry->name;
    if (entry->data < CASC_MAX_DATA) return NULL;
    FOR_LOOP(i, casc->num_changed) {
        cascText_t *made = NULL, *none = NULL;
        if (casc->changed[i].name != entry->name) continue;
        if (atomic_load(&casc->changed[i].text)) return atomic_load(&casc->changed[i].text);
        cascEntry_t const *own = Casc_FindExact(casc, "", strrchr(name, ':') + 1);
        uint8_t *text = own ? Casc_Load(casc, lock, own) : NULL, *list = Casc_Load(casc, lock, entry);
        cascText_t const changed = text && list ? Casc_Change(name, (cstring_t)text, (cstring_t)list) : (cascText_t){ 0 };
        if (!changed.at) fprintf(stderr, "Quenching: cannot change %s\n", name);
        free(text);
        free(list);
        if (changed.at && (made = malloc(sizeof(*made)))) *made = changed;
        else free((void *)changed.at);
        if (made && !atomic_compare_exchange_strong(&casc->changed[i].text, &none, made)) { /* another thread was faster */
            free((void *)made->at);
            free(made);
        }
        return atomic_load(&casc->changed[i].text);
    }
    return NULL;
}

#ifdef MPQ_TEST_API
/* For tests/test_casc_tables.c: the caller frees the text; NULL without memory. */
char *Mpq_TestChange(cstring_t name, cstring_t text, cstring_t list) { return (char *)Casc_Change(name, text, list).at; }
#endif
