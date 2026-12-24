/*
 * w3_misc.c - World Editor's Gameplay Constants and Game Interface as data (w3_misc.h, docs/editor/
 * gameplay-constants.md): war3mapMisc.txt and war3mapSkin.txt edited as text, a key at a time, and the fields
 * Units\MiscMetaData.slk and UI\SkinMetaData.slk list with their standard values.
 */
#include "games/warcraft-3/common/w3_misc.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W3M_BOM_LEN 3 // bytes; UTF-8's byte order mark, which DotA's war3mapSkin.txt begins with

/* What a line of the text is. */
typedef enum { W3T_OTHER, W3T_SECTION, W3T_PAIR } w3TxtKind_t;

/* One line as W3T_Line reads it: where it starts and where the next one does, its end before the newline, and for a
 * section its name, for a pair its key and value, as offsets. next is the walk's place; 0 starts it. */
typedef struct {
    uint32_t start, stop, next;
    w3TxtKind_t kind;
    uint32_t name, name_len, value;
} w3TxtLine_t;

static cstring_t const w3_misc_profiles[] = {
    "Units\\MiscData.txt",
    "Units\\MiscGame.txt",
    "Units\\ItemFunc.txt",
    "Units\\ItemStrings.txt",
    NULL,
};

static cstring_t const w3_skin_profiles[] = {
    "UI\\war3skins.txt",
    "Units\\CommandStrings.txt",
    "Units\\UnitGlobalStrings.txt",
    NULL,
};

static w3MiscSource_t const w3_misc_sources[] = {
    { NULL },
};

static w3MiscSource_t const w3_skin_sources[] = {
    { "CustomSkin", "Default" },
    { "FrameDef", "FrameDef", "UI\\FrameDef\\GlobalStrings.fdf" },
    { NULL },
};

w3MiscKindInfo_t const w3_misc_kinds[W3M_KINDS] = {
    [W3M_MISC] = { "war3mapMisc.txt", W3F_MISC, "Units\\MiscMetaData.slk", w3_misc_profiles, w3_misc_sources },
    [W3M_SKIN] = { "war3mapSkin.txt", W3F_SKIN, "UI\\SkinMetaData.slk", w3_skin_profiles, w3_skin_sources },
};

/* A row of the metadata. Both tables have these columns in 1.29.2. */
static slkField_t const w3_misc_schema[] = {
    { "", offsetof(w3MiscField_t, id), STB_SLK_FOURCC },
    { "field", offsetof(w3MiscField_t, field), STB_SLK_STR },
    { "section", offsetof(w3MiscField_t, section), STB_SLK_STR },
    { "displayName", offsetof(w3MiscField_t, display), STB_SLK_STR },
    { "type", offsetof(w3MiscField_t, type), STB_SLK_STR },
    { "minVal", offsetof(w3MiscField_t, minv), STB_SLK_STR },
    { "maxVal", offsetof(w3MiscField_t, maxv), STB_SLK_STR },
    { "version", offsetof(w3MiscField_t, version), STB_SLK_INT },
    { "stringExt", offsetof(w3MiscField_t, stringExt), STB_SLK_INT },
    { "canBeEmpty", offsetof(w3MiscField_t, empty), STB_SLK_BOOL },
    { NULL },
};

/* The metadata's types that hold numbers, and how; any other type is a text (a string, a unit list, a file). */
static struct {
    cstring_t type;
    w3MiscForm_t form;
    bool list;
} const w3_misc_types[] = {
    { "bool", W3M_BOOL },
    { "int", W3M_INT },
    { "real", W3M_REAL },
    { "unreal", W3M_REAL },
    { "intList", W3M_INT, true },
    { "unrealList", W3M_REAL, true },
    { "defenseTable", W3M_REAL, true },
    { "attackTable", W3M_REAL, true },
};

/* ------------------------------------------------------------------------------------------------- the text */

static bool W3T_Blank(uint8_t c) { return c == ' ' || c == '\t'; }

/* The line at l->next: a "[section]", a "key=value" (the key without the blanks around it, the value everything after
 * the "=" up to the newline), or anything else (blank, a // comment, text without "="). False past the last. */
static bool W3T_Line(blobFile_t const *f, w3TxtLine_t *l) {
    uint8_t const *s = f->bytes;
    uint32_t const n = ARRAY_COUNT(f->bytes), start = l->next;
    uint32_t end = start, t = start;
    if (start >= n) return false;
    if (!start && n >= W3M_BOM_LEN && !memcmp(s, "\xEF\xBB\xBF", W3M_BOM_LEN)) t = W3M_BOM_LEN;
    while (end < n && s[end] != '\n') end++;
    *l = (w3TxtLine_t){ .start = start, .stop = end > t && s[end - 1] == '\r' ? end - 1 : end, .next = end < n ? end + 1 : end };
    while (t < l->stop && W3T_Blank(s[t])) t++;
    uint8_t const *eq = memchr(s + t, '=', l->stop - t), *close = memchr(s + t, ']', l->stop - t);
    if (t < l->stop && s[t] == '[' && close) l->kind = W3T_SECTION, l->name = t + 1, l->name_len = (uint32_t)(close - s) - t - 1;
    else if (eq && eq > s + t && !(s[t] == '/' && s[t + 1] == '/')) {
        l->kind = W3T_PAIR, l->name = t, l->name_len = (uint32_t)(eq - s) - t, l->value = (uint32_t)(eq - s) + 1;
        while (l->name_len && W3T_Blank(s[t + l->name_len - 1])) l->name_len--;
    }
    return true;
}

static bool W3T_Is(blobFile_t const *f, w3TxtLine_t const *l, cstring_t name) {
    return strlen(name) == l->name_len && !strncasecmp((char const *)f->bytes + l->name, name, l->name_len);
}

static void W3T_Name(blobFile_t const *f, w3TxtLine_t const *l, char *out) {
    snprintf(out, W3M_MAX_NAME, "%.*s", (int)l->name_len, (char const *)f->bytes + l->name);
}

bool W3_TxtNext(blobFile_t const *f, w3TxtPair_t *it) {
    w3TxtLine_t l = { .next = it->at };
    while (W3T_Line(f, &l)) {
        it->at = l.next;
        if (l.kind == W3T_SECTION) W3T_Name(f, &l, it->section);
        if (l.kind != W3T_PAIR) continue;
        W3T_Name(f, &l, it->key), it->value = l.value, it->len = l.stop - l.value;
        return true;
    }
    return false;
}

/* Where a section's key is: W3T_KEY with its line in out; W3T_SECT when the text has the section without the key, *end
 * where a new line of it goes (after its last pair, or after its head); W3T_NONE when it has neither. */
typedef enum { W3T_NONE, W3T_SECT, W3T_KEY } w3TxtFound_t;

static w3TxtFound_t W3T_Find(blobFile_t const *f, cstring_t section, cstring_t key, w3TxtLine_t *out, uint32_t *end) {
    w3TxtLine_t l = { 0 };
    bool in = false, had = false;
    *end = ARRAY_COUNT(f->bytes);
    while (W3T_Line(f, &l)) {
        if (l.kind == W3T_SECTION) in = !had && W3T_Is(f, &l, section);
        if (!in || l.kind == W3T_OTHER) continue;
        *end = l.next, had = true;
        if (l.kind == W3T_PAIR && W3T_Is(f, &l, key)) return *out = l, W3T_KEY;
    }
    return had ? W3T_SECT : W3T_NONE;
}

bool W3_TxtGet(blobFile_t const *f, cstring_t section, cstring_t key, char *out, size_t size) {
    w3TxtLine_t l;
    uint32_t end;
    out[0] = '\0';
    if (W3T_Find(f, section, key, &l, &end) != W3T_KEY) return false;
    snprintf(out, size, "%.*s", (int)(l.stop - l.value), (char const *)f->bytes + l.value);
    return true;
}

/* del bytes at at replaced by the len bytes of ins; false, the text as it was, when memory runs out. */
static bool W3T_Splice(blobFile_t *f, uint32_t at, uint32_t del, cstring_t ins, uint32_t len) {
    uint32_t const n = ARRAY_COUNT(f->bytes);
    uint8_t *grown = len > del ? realloc(f->bytes, n - del + len) : f->bytes;
    if (!grown && len > del) return false;
    f->bytes = grown;
    memmove(grown + at + len, grown + at + del, n - at - del);
    memcpy(grown + at, ins, len);
    ARRAY_COUNT(f->bytes) = n - del + len;
    return true;
}

bool W3_TxtSet(blobFile_t *f, cstring_t section, cstring_t key, cstring_t value) {
    w3TxtLine_t l;
    uint32_t end;
    uint32_t const n = ARRAY_COUNT(f->bytes);
    bool const lf = n && !memchr(f->bytes, '\r', n), open = n && f->bytes[n - 1] != '\n';
    cstring_t const nl = lf ? "\n" : "\r\n";
    w3TxtFound_t const found = W3T_Find(f, section, key, &l, &end);
    if (found == W3T_KEY) return W3T_Splice(f, l.value, l.stop - l.value, value, (uint32_t)strlen(value));
    size_t const size = strlen(section) + strlen(key) + strlen(value) + 16;
    char *line = malloc(size);
    if (!line) return false;
    /* the section's last line may be the text's last, without its newline */
    if (found == W3T_SECT) snprintf(line, size, "%s%s=%s%s", end == n && open ? nl : "", key, value, nl);
    else snprintf(line, size, "%s[%s]%s%s=%s%s%s", open ? nl : "", section, nl, key, value, nl, nl);
    bool const ok = W3T_Splice(f, found == W3T_SECT ? end : n, 0, line, (uint32_t)strlen(line));
    free(line);
    return ok;
}

bool W3_TxtUnset(blobFile_t *f, cstring_t section, cstring_t key) {
    w3TxtLine_t l, h = { 0 }, r;
    uint32_t end;
    if (W3T_Find(f, section, key, &l, &end) != W3T_KEY || !W3T_Splice(f, l.start, l.next - l.start, "", 0)) return false;
    /* its section, when nothing but blank lines is left of it, goes with them */
    while (W3T_Line(f, &h)) {
        if (h.kind != W3T_SECTION || !W3T_Is(f, &h, section)) continue;
        for (r = h; W3T_Line(f, &r) && r.kind != W3T_SECTION;)
            if (r.kind == W3T_PAIR || r.stop > r.start) return true;
        end = r.kind == W3T_SECTION && r.start > h.start ? r.start : ARRAY_COUNT(f->bytes);
        W3T_Splice(f, h.start, end - h.start, "", 0);
        return true;
    }
    return true;
}

/* ------------------------------------------------------------------------------------------------- the data */

/* A file of the data as a NUL-ended text through d's reader; NULL, logged, when the data lacks it. */
static char *W3M_Text(w3MiscData_t const *d, cstring_t name) {
    void *buf;
    int const size = d->read(name, &buf);
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    if (text) memcpy(text, buf, (size_t)size), text[size] = '\0';
    if (size >= 0) d->release(buf);
    if (!text) fprintf(stderr, "misc data: %s %s\n", name, size >= 0 ? "does not fit in memory" : "is not in the data");
    return text;
}

/* An FDF file's string lists as the INI text of one section: each KEY "text", line becomes KEY=text, every other
 * line goes. text is freed; NULL, logged, when memory runs out. */
static char *W3M_FdfToIni(char *text, cstring_t section) {
    char key[W3M_MAX_NAME], value[W3M_MAX_VALUE];
    char *ini = malloc(strlen(text) + strlen(section) + 4), *out = ini;
    if (!ini) fprintf(stderr, "misc data: out of memory for [%s]\n", section);
    else out += sprintf(out, "[%s]\n", section);
    for (char *line = text; ini && *line;) {
        size_t const len = strcspn(line, "\n");
        bool const last = !line[len];
        line[len] = '\0';
        if (sscanf(line, " %63[A-Za-z0-9_] \"%1023[^\"]\"", key, value) == 2) out += sprintf(out, "%s=%s\n", key, value);
        line += len + !last;
    }
    free(text);
    return ini;
}

/* The kind's profile files and FDF string lists as one INI text, each after the one before. */
static void W3M_LoadProfile(w3MiscData_t *d) {
    w3MiscKindInfo_t const *k = &w3_misc_kinds[d->kind];
    size_t len = 0;
    uint32_t files = 0, fdfs = 0;
    while (k->profiles[files]) files++;
    while (k->sources[fdfs].section) fdfs++;
    FOR_LOOP(i, files + fdfs) {
        w3MiscSource_t const *s = i < files ? NULL : &k->sources[i - files];
        cstring_t const name = s ? s->fdf : k->profiles[i];
        char *text = name ? W3M_Text(d, name) : NULL, *grown;
        if (text && s) text = W3M_FdfToIni(text, s->standard);
        size_t const n = text ? strlen(text) : 0;
        if (text && !(grown = realloc(d->ptext, len + n + 2))) fprintf(stderr, "misc data: out of memory for %s\n", name);
        else if (text) d->ptext = grown, memcpy(d->ptext + len, text, n), d->ptext[len + n] = '\n', len += n + 1, d->ptext[len] = '\0';
        free(text);
    }
    if (d->ptext && !Stb_IniCacheLoadBuffer(&d->profile, d->ptext)) fprintf(stderr, "misc data: %s's standard values do not parse\n", k->meta);
}

bool W3_LoadMiscData(w3MiscData_t *d, w3MiscKind_t kind) {
    *d = (w3MiscData_t){ .kind = kind, .read = d->read, .release = d->release };
    char *text = W3M_Text(d, w3_misc_kinds[kind].meta);
    ARRAY_COUNT(d->fields) = text ? Stb_SlkLoadBuffer(text, w3_misc_schema, (void **)&d->fields, sizeof(*d->fields)) : 0;
    free(text);
    if (!ARRAY_COUNT(d->fields)) return fprintf(stderr, "misc data: %s has no fields\n", w3_misc_kinds[kind].meta), false;
    FOR_EACH_ARRAY(w3MiscField_t, f, d->fields) {
        FOR_LOOP(t, sizeof(w3_misc_types) / sizeof(*w3_misc_types))
            if (f->type && !strcmp(f->type, w3_misc_types[t].type)) f->form = w3_misc_types[t].form, f->list = w3_misc_types[t].list;
        if (!f->field || !f->section) fprintf(stderr, "misc data: %s's %.4s has no field or section\n", w3_misc_kinds[kind].meta, (char const *)&f->id);
    }
    W3M_LoadProfile(d);
    return true;
}

void W3_FreeMiscData(w3MiscData_t *d) {
    if (d->fields) FS_SLKFreeRows(w3_misc_schema, d->fields, ARRAY_COUNT(d->fields), sizeof(*d->fields));
    Stb_IniCacheFree(&d->profile), free(d->ptext);
    *d = (w3MiscData_t){ .kind = d->kind, .read = d->read, .release = d->release };
}

w3MiscField_t const *W3_MiscField(w3MiscData_t const *d, cstring_t section, cstring_t key) {
    FOR_EACH_ARRAY(w3MiscField_t, f, d->fields)
        if (f->field && f->section && !strcasecmp(f->section, section) && !strcasecmp(f->field, key)) return f;
    return NULL;
}

bool W3_MiscBase(w3MiscData_t const *d, w3MiscField_t const *f, char *out, size_t size) {
    cstring_t section = f->section ? f->section : "";
    for (w3MiscSource_t const *s = w3_misc_kinds[d->kind].sources; s->section; s++)
        if (!strcmp(s->section, section)) section = s->standard;
    cstring_t v = Stb_IniCacheFind(&d->profile, section, f->field ? f->field : "");
    size_t len = v ? strlen(v) : 0;
    /* the game's files comment a value on its line ("10.0<tab>// hp per second"): a // after a blank ends it, which
     * leaves a path or a URL whole */
    for (size_t i = 1; v && i + 1 < len; i++)
        if (v[i] == '/' && v[i + 1] == '/' && W3T_Blank((uint8_t)v[i - 1])) len = i;
    while (len && W3T_Blank((uint8_t)v[len - 1])) len--;
    if (len >= 2 && v[0] == '"' && v[len - 1] == '"') v++, len -= 2; /* a profile's text in quotes */
    snprintf(out, size, "%.*s", (int)len, v ? v : "");
    return v != NULL;
}

/* Whether one number of a field is one: a bool 0 or 1, an int or real, within the limits the metadata gives. */
static bool W3M_Number(w3MiscField_t const *f, cstring_t text) {
    char *end;
    double const v = f->form == W3M_REAL ? strtod(text, &end) : (double)strtol(text, &end, 10);
    while (*end == ' ') end++;
    if (!*text || *end) return false;
    if (f->form == W3M_BOOL) return v == 0 || v == 1;
    return !(f->minv && *f->minv && v < atof(f->minv)) && !(f->maxv && *f->maxv && v > atof(f->maxv));
}

bool W3_MiscValid(w3MiscField_t const *f, cstring_t text) {
    char one[W3M_MAX_NAME];
    if (!*text) return f->empty;
    if (f->form == W3M_TEXT) return !strpbrk(text, "\r\n");
    if (!f->list) return W3M_Number(f, text);
    for (cstring_t v = text;; v += strcspn(v, ",") + 1) {
        snprintf(one, sizeof(one), "%.*s", (int)strcspn(v, ","), v);
        if (!W3M_Number(f, one)) return false;
        if (!v[strcspn(v, ",")]) return true;
    }
}

bool W3_MiscSet(blobFile_t *file, w3MiscField_t const *f, cstring_t text, wtsFile_t *wts) {
    char was[W3M_MAX_VALUE];
    W3_TxtGet(file, f->section, f->field, was, sizeof(was));
    char *value = strdup(was);
    /* a stringExt text goes into war3map.wts, behind the reference the file holds or a new one */
    bool const ok = value && (f->stringExt && wts ? W3_SetText(&value, wts, text) : (free(value), (value = strdup(text)) != NULL));
    bool const set = ok && W3_TxtSet(file, f->section, f->field, value);
    free(value);
    return set;
}
