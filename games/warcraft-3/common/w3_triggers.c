/*
 * w3_triggers.c - war3map.wtg and war3map.wct (w3_triggers.h, docs/editor/triggers.md). The flat part of
 * war3map.wtg is a table over w3Triggers_t (w3_codec.h); a function with its parameters, their calls and array
 * indices, and the functions nested in it, is the one recursive production, written by hand over the same
 * primitives so reading and writing stay one walk. war3map.wct is a second walk over the same struct.
 */
#include "games/warcraft-3/common/w3_triggers.h"
#include "games/warcraft-3/common/w3_melee.h"
#include <stdio.h>

#define WTG_NAME 64   // bytes; a key of [DefaultTriggers] ("Trigger01Action08") or of a function's script name
#define WTG_DEPTH 128 // functions and parameters nested in one another; the install's deepest is 14, and a file
                      // that claims more is refused before the walk's own stack runs out
#define WTG_LEAD 1    // fields before a function's parameter types in [TriggerEvents], -Conditions, -Actions: its version
#define WTG_CALL_LEAD 3 // in [TriggerCalls]: its version, whether events may use it, its return type

/* What a walk needs that its records do not hold: the data's function lists, the file's version and how deep the
 * walk is. One walk at a time (the editor's and the tools' threads read maps one by one). */
static struct {
    stbIniCache_t const *data;
    uint32_t version, depth;
} wtg_ctx;

static cstring_t const wtg_sections[WTG_KINDS] = { "TriggerEvents", "TriggerConditions", "TriggerActions", "TriggerCalls" };

static void WTG_Func(mcIO_t *io, wtgFunc_t *f, bool nested, bool call);

cstring_t W3_TriggerSection(wtgKind_t kind) { return wtg_sections[kind]; }

/* UI\TriggerData.txt lists a function as its lowest version, then (a call) whether events may use it and its return
 * type, then its parameters' types, "nothing" for none. */
int32_t W3_TriggerArgc(stbIniCache_t const *data, uint32_t kind, cstring_t name) {
    cstring_t def = kind < WTG_KINDS && data ? Stb_IniCacheFind(data, wtg_sections[kind], name) : NULL;
    int32_t n = 0;
    if (!def) return -1;
    FOR_LOOP(i, kind == WTG_CALL ? WTG_CALL_LEAD : WTG_LEAD) def = strchr(def, ',') ? strchr(def, ',') + 1 : "";
    for (; *def; def += strcspn(def, ","), def += *def == ',') n += strncmp(def, "nothing", strcspn(def, ",")) != 0;
    return n;
}

/* count elements of size bytes for a read; NULL, the walk failed, when memory runs out. */
static void *WTG_Alloc(mcIO_t *io, uint32_t count, size_t size) {
    void *p = calloc(MAX(count, 1u), size);
    if (!p) MC_Fail(io, "out of memory for %u records of war3map.wtg", count);
    return p;
}

/* One parameter: its type and value, the function it calls, the word after it and a variable's array index. */
static void WTG_Param(mcIO_t *io, wtgParam_t *p) {
    MC_Bytes(io, &p->type, sizeof(p->type)), MC_String(io, &p->value), MC_Bytes(io, &p->hascall, sizeof(p->hascall));
    if (io->ok && p->hascall && (io->write || (p->call = WTG_Alloc(io, 1, sizeof(*p->call))))) WTG_Func(io, p->call, false, true);
    if (wtg_ctx.version < WTG_TFT ? p->type == WTG_FUNCTION : p->hascall) MC_Bytes(io, &p->word, sizeof(p->word));
    if (wtg_ctx.version < WTG_TFT && p->type == WTG_FUNCTION) return;
    MC_Bytes(io, &p->array, sizeof(p->array));
    if (io->ok && p->array && (io->write || (p->index = WTG_Alloc(io, 1, sizeof(*p->index))))) WTG_Param(io, p->index);
}

/* One function: nested ones have their list's number after the kind; a parameter's call has neither parameters,
 * unless its word says so, nor nested functions. A read takes the parameter count from the data. */
static void WTG_Func(mcIO_t *io, wtgFunc_t *f, bool nested, bool call) {
    uint32_t subs = ARRAY_COUNT(f->subs);
    if (++wtg_ctx.depth > WTG_DEPTH) MC_Fail(io, "functions nested more than %u deep", WTG_DEPTH);
    MC_Bytes(io, &f->kind, sizeof(f->kind));
    if (nested) MC_Bytes(io, &f->group, sizeof(f->group));
    MC_String(io, &f->name), MC_Bytes(io, &f->enabled, sizeof(f->enabled));
    if (io->ok && !io->write && (!call || f->enabled)) {
        int32_t const n = W3_TriggerArgc(wtg_ctx.data, f->kind, f->name);
        if (n < 0) MC_Fail(io, "function %s is not in UI\\TriggerData.txt's [%s]", f->name, f->kind < WTG_KINDS ? wtg_sections[f->kind] : "?");
        else if ((f->params = WTG_Alloc(io, (uint32_t)n, sizeof(*f->params)))) ARRAY_COUNT(f->params) = (uint32_t)n;
    }
    FOR_EACH_ARRAY(wtgParam_t, p, f->params) if (io->ok) WTG_Param(io, p);
    if (!call && wtg_ctx.version >= WTG_TFT) {
        MC_Bytes(io, &subs, sizeof(subs));
        if (io->ok && !io->write && subs > MC_Remaining(io)) MC_Fail(io, "function %s holds %u functions, %u bytes left", f->name, subs, MC_Remaining(io));
        if (io->ok && !io->write && (f->subs = WTG_Alloc(io, subs, sizeof(*f->subs)))) ARRAY_COUNT(f->subs) = subs;
        FOR_EACH_ARRAY(wtgFunc_t, s, f->subs) if (io->ok) WTG_Func(io, s, true, false);
    }
    wtg_ctx.depth--;
}

void W3_FreeTrigParam(wtgParam_t *p) {
    if (p->call) W3_FreeTrigFunc(p->call);
    if (p->index) W3_FreeTrigParam(p->index);
    free(p->call), free(p->index), free(p->value);
    *p = (wtgParam_t){ 0 };
}

void W3_FreeTrigFunc(wtgFunc_t *f) {
    FOR_EACH_ARRAY(wtgParam_t, p, f->params) W3_FreeTrigParam(p);
    FOR_EACH_ARRAY(wtgFunc_t, s, f->subs) W3_FreeTrigFunc(s);
    free(f->params), free(f->subs), free(f->name);
    *f = (wtgFunc_t){ 0 };
}

static bool WTG_TopFunc(mcIO_t *io, void *rec) { return WTG_Func(io, rec, false, false), io->ok; }
static void WTG_ReleaseFunc(void *rec) { W3_FreeTrigFunc(rec); }

static bool WTG_Version(mcIO_t *io, void *rec) {
    w3Triggers_t const *t = rec;
    wtg_ctx.version = t->version, wtg_ctx.depth = 0;
    if (t->version != WTG_ROC && t->version != WTG_TFT) MC_Fail(io, "version %u is not 4 or 7", t->version);
    return io->ok;
}

static mcField_t const wtg_category[] = {
    MC_ROW(wtgCategory_t, id, MC_U32),
    MC_ROW(wtgCategory_t, name, MC_STR),
    MC_ROW(wtgCategory_t, comment, MC_U32, MC_IF(MC_ROOT, w3Triggers_t, version, MC_GE, WTG_TFT)),
    MC_ENDROW,
};

static mcField_t const wtg_var[] = {
    MC_ROW(wtgVar_t, name, MC_STR),
    MC_ROW(wtgVar_t, type, MC_STR),
    MC_ROW(wtgVar_t, one, MC_U32),
    MC_ROW(wtgVar_t, array, MC_U32),
    MC_ROW(wtgVar_t, size, MC_U32, MC_IF(MC_ROOT, w3Triggers_t, version, MC_GE, WTG_TFT)),
    MC_ROW(wtgVar_t, init, MC_U32),
    MC_ROW(wtgVar_t, value, MC_STR),
    MC_ENDROW,
};

static mcField_t const wtg_func[] = {
    { .name = "function", .type = MC_CALL, .call = WTG_TopFunc, .release = WTG_ReleaseFunc },
    MC_ENDROW,
};

static mcField_t const wtg_trigger[] = {
    MC_ROW(wtgTrigger_t, name, MC_STR),
    MC_ROW(wtgTrigger_t, desc, MC_STR),
    MC_ROW(wtgTrigger_t, comment, MC_U32, MC_IF(MC_ROOT, w3Triggers_t, version, MC_GE, WTG_TFT)),
    MC_ROW(wtgTrigger_t, enabled, MC_U32),
    MC_ROW(wtgTrigger_t, custom, MC_U32),
    MC_ROW(wtgTrigger_t, off, MC_U32),
    MC_ROW(wtgTrigger_t, runinit, MC_U32),
    MC_ROW(wtgTrigger_t, category, MC_U32),
    MC_ARR(wtgTrigger_t, funcs, MC_LIST, MC_N_U32, sizeof(wtgFunc_t), .sub = wtg_func),
    MC_ENDROW,
};

static mcField_t const wtg_file[] = {
    MC_ROW(w3Triggers_t, magic, MC_U32),
    MC_ROW(w3Triggers_t, magic, MC_CHECK, MC_IF(MC_ROOT, w3Triggers_t, magic, MC_EQ, WTG_MAGIC)),
    MC_ROW(w3Triggers_t, version, MC_U32),
    { .name = "version", .type = MC_CALL, .call = WTG_Version },
    MC_ARR(w3Triggers_t, categories, MC_LIST, MC_N_U32, sizeof(wtgCategory_t), .sub = wtg_category),
    MC_ROW(w3Triggers_t, sub, MC_U32),
    MC_ARR(w3Triggers_t, vars, MC_LIST, MC_N_U32, sizeof(wtgVar_t), .sub = wtg_var),
    MC_ARR(w3Triggers_t, triggers, MC_LIST, MC_N_U32, sizeof(wtgTrigger_t), .sub = wtg_trigger),
    MC_ENDROW,
};

/* A text of war3map.wct: its size, then that many bytes (the text and its NUL). */
static void WCT_Text(mcIO_t *io, uint8_t **text, uint32_t *size) {
    MC_Bytes(io, size, sizeof(*size));
    if (io->ok && !io->write && *size > MC_Remaining(io)) MC_Fail(io, "a text of %u bytes, %u left", *size, MC_Remaining(io));
    if (io->ok && !io->write && *size && !(*text = malloc(*size))) MC_Fail(io, "out of memory for a text of %u bytes", *size);
    MC_Bytes(io, *text, *size);
}

/* war3map.wct: its version, then in version 1 the comment over the map's custom script code and that code, then a
 * count and that many triggers' custom texts, in war3map.wtg's order: a size for every trigger, a comment too, and
 * the text of those that have one. */
static void WCT_Walk(mcIO_t *io, w3Triggers_t *t) {
    uint32_t count = ARRAY_COUNT(t->triggers);
    MC_Bytes(io, &t->wct, sizeof(t->wct));
    if (io->ok && t->wct > 1) MC_Fail(io, "war3map.wct's version %u is not 0 or 1", t->wct);
    if (t->wct) MC_String(io, &t->note), WCT_Text(io, &t->code, &ARRAY_COUNT(t->code));
    MC_Bytes(io, &count, sizeof(count));
    if (io->ok && count != ARRAY_COUNT(t->triggers)) MC_Fail(io, "war3map.wct holds %u triggers' texts, war3map.wtg %u triggers", count, ARRAY_COUNT(t->triggers));
    FOR_EACH_ARRAY(wtgTrigger_t, g, t->triggers) if (io->ok) WCT_Text(io, &g->text, &ARRAY_COUNT(g->text));
}

bool W3_TriggerRunsAtInit(wtgTrigger_t const *t) {
    if (t->custom) return t->runinit;
    FOR_EACH_ARRAY(wtgFunc_t, f, t->funcs) if (f->kind == WTG_EVENT && f->enabled && !strcmp(f->name, WTG_INIT_EVENT)) return true;
    return false;
}

bool W3_DataField(cstring_t line, uint32_t n, char *out, size_t size) {
    for (; line && n; n--) line = strchr(line, ',') ? strchr(line, ',') + 1 : NULL;
    if (!line || !*line) return false;
    return snprintf(out, size, "%.*s", (int)strcspn(line, ",\r\n"), line), *out != '\0';
}

cstring_t W3_TriggerScriptName(stbIniCache_t const *data, cstring_t action) {
    char key[WTG_NAME * 2];
    snprintf(key, sizeof(key), "_%s_ScriptName", action);
    cstring_t const name = Stb_IniCacheFind(data, wtg_sections[WTG_ACTION], key);
    return name && *name ? name : action;
}

void W3_FreeTrigger(wtgTrigger_t *g) {
    MC_Release(wtg_trigger, g);
    free(g->text);
    *g = (wtgTrigger_t){ 0 };
}

void W3_FreeTriggers(w3Triggers_t *t) {
    FOR_EACH_ARRAY(wtgTrigger_t, g, t->triggers) free(g->text);
    MC_Release(wtg_file, t);
    free(t->note), free(t->code);
    *t = (w3Triggers_t){ 0 };
}

bool W3_ReadTriggers(w3Bytes_t wtg, w3Bytes_t wct, stbIniCache_t const *data, w3Triggers_t *out, char *err, size_t errsz) {
    mcIO_t io = { .ok = true, .src = wtg.bytes, .size = ARRAY_COUNT(wtg.bytes) };
    mcIO_t text = { .ok = true, .src = wct.bytes, .size = ARRAY_COUNT(wct.bytes) };
    *out = (w3Triggers_t){ 0 };
    wtg_ctx.data = data;
    if (MC_Walk(&io, wtg_file, out) && MC_Remaining(&io)) MC_Fail(&io, "%u bytes follow its triggers", MC_Remaining(&io));
    if (io.ok) WCT_Walk(&text, out);
    if (io.ok && text.ok && MC_Remaining(&text)) MC_Fail(&text, "%u bytes follow war3map.wct's texts", MC_Remaining(&text));
    if (io.ok && text.ok) return true;
    snprintf(err, errsz, "%s", io.ok ? text.err : io.err);
    return W3_FreeTriggers(out), false;
}

bool W3_WriteTriggers(w3Triggers_t const *t, w3Bytes_t *wtg, w3Bytes_t *wct) {
    mcIO_t io = { .write = true, .ok = true }, text = { .write = true, .ok = true };
    MC_Walk(&io, wtg_file, (void *)t);
    WCT_Walk(&text, (w3Triggers_t *)t);
    if (!io.ok || !text.ok) return free(io.dst), free(text.dst), false;
    wtg->bytes = io.dst, ARRAY_COUNT(wtg->bytes) = io.pos, wct->bytes = text.dst, ARRAY_COUNT(wct->bytes) = text.pos;
    return true;
}

bool W3Map_ReadTriggers(w3MapDoc_t *doc, stbIniCache_t const *data, w3Triggers_t *out, char *err, size_t errsz) {
    w3MapFile_t const *fg = W3Map_Find(doc, "war3map.wtg"), *fc = W3Map_Find(doc, "war3map.wct");
    w3Bytes_t g = { 0 }, c = { 0 };
    *out = (w3Triggers_t){ 0 };
    if (!fg || !fc) return snprintf(err, errsz, "it has no war3map.wtg and war3map.wct"), false;
    g.bytes = (uint8_t *)W3Map_Blob(fg, &ARRAY_COUNT(g.bytes)), c.bytes = (uint8_t *)W3Map_Blob(fc, &ARRAY_COUNT(c.bytes));
    return W3_ReadTriggers(g, c, data, out, err, errsz);
}

/* One of the two files takes its new bytes: a decoded blob's, a raw file's, or a file added to the map. */
static bool W3Map_PutBlob(w3MapDoc_t *doc, cstring_t name, w3Bytes_t bytes, char *err, size_t errsz) {
    w3MapFile_t *file = W3Map_Find(doc, name);
    blobFile_t *blob = file ? file->data : NULL;
    if (blob) return free(blob->bytes), blob->bytes = bytes.bytes, ARRAY_COUNT(blob->bytes) = ARRAY_COUNT(bytes.bytes), true;
    if (file) return free(file->bytes), file->bytes = bytes.bytes, ARRAY_COUNT(file->bytes) = ARRAY_COUNT(bytes.bytes), true;
    w3MapFile_t made = { .name = (char *)name, .kind = W3F_RAW, .bytes = bytes.bytes };
    ARRAY_COUNT(made.bytes) = ARRAY_COUNT(bytes.bytes);
    return W3Map_Add(doc, &made, err, errsz); /* which frees the bytes when it fails */
}

bool W3Map_WriteTriggers(w3MapDoc_t *doc, w3Triggers_t const *t, char *err, size_t errsz) {
    w3Bytes_t wtg = { 0 }, wct = { 0 };
    if (!W3_WriteTriggers(t, &wtg, &wct)) return snprintf(err, errsz, "out of memory for its triggers"), false;
    return W3Map_PutTriggers(doc, wtg, wct, err, errsz);
}

bool W3Map_PutTriggers(w3MapDoc_t *doc, w3Bytes_t wtg, w3Bytes_t wct, char *err, size_t errsz) {
    if (!W3Map_PutBlob(doc, "war3map.wtg", wtg, err, errsz)) return free(wct.bytes), false;
    return W3Map_PutBlob(doc, "war3map.wct", wct, err, errsz);
}

/* A numbered key of [DefaultTriggers] or [DefaultTriggerCategories] ("Trigger01Name") as the text it names. */
static char *WTG_DefaultText(stbIniCache_t const *data, cstring_t section, cstring_t fmt, uint32_t n, w3TrigText_f text, void *ctx) {
    char key[WTG_NAME];
    snprintf(key, sizeof(key), fmt, n);
    cstring_t const value = Stb_IniCacheFind(data, section, key);
    return strdup(value ? text(ctx, value) : "");
}

/* The sections' triggers and functions are w3_melee.c's reading (W3_LoadDefaultTriggers), which the melee rule
 * compares a war3map.wtg with; this adds what a file holds besides: the names and comments, in the editor's
 * language. A default function takes no parameter, as 1.29.2's nine. */
bool W3_DefaultTriggers(stbIniCache_t const *data, w3TrigText_f text, void *ctx, bool tft, w3Triggers_t *out) {
    w3DefTriggers_t def;
    *out = (w3Triggers_t){ .magic = WTG_MAGIC, .version = tft ? WTG_TFT : WTG_ROC, .sub = tft ? WTG_TFT_SUB : WTG_ROC_SUB, .wct = tft };
    if (!W3_LoadDefaultTriggers(data, &def) || !def.num)
        return fprintf(stderr, "w3_triggers: UI\\TriggerData.txt has no [DefaultTriggers]; a new map gets no triggers\n"), false;
    out->categories = calloc(MAX(def.categories, 1u), sizeof(*out->categories)), out->triggers = calloc(def.num, sizeof(*out->triggers));
    if (!out->categories || !out->triggers) return W3_FreeTriggers(out), false;
    ARRAY_COUNT(out->categories) = def.categories, ARRAY_COUNT(out->triggers) = def.num;
    if (tft) out->note = strdup(text(ctx, "WESTRING_CUSTOMSCRIPTCODE_DEFAULTCOMMENT"));
    FOR_LOOP(i, def.categories)
        out->categories[i] = (wtgCategory_t){ .id = i, .name = WTG_DefaultText(data, "DefaultTriggerCategories", "Category%02u", i + 1, text, ctx) };
    FOR_LOOP(i, def.num) {
        w3DefTrigger_t const *d = &def.triggers[i];
        wtgTrigger_t *g = &out->triggers[i];
        *g = (wtgTrigger_t){ .name = WTG_DefaultText(data, "DefaultTriggers", "Trigger%02uName", i + 1, text, ctx),
                             .desc = WTG_DefaultText(data, "DefaultTriggers", "Trigger%02uComment", i + 1, text, ctx),
                             .enabled = 1, .category = d->category, .funcs = calloc(MAX(d->num, 1u), sizeof(*g->funcs)) };
        if (!g->funcs) return W3_FreeTriggers(out), false;
        FOR_LOOP(n, d->num) g->funcs[n] = (wtgFunc_t){ .kind = d->funcs[n].kind, .name = strdup(d->funcs[n].name), .enabled = 1 };
        ARRAY_COUNT(g->funcs) = d->num;
    }
    return true;
}
