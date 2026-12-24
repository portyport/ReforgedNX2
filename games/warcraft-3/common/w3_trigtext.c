/*
 * w3_trigtext.c - a map's GUI triggers in World Editor's words (docs/editor/trigger-text.md): a function as
 * UI\TriggerStrings.txt lays it out, moved here from the Trigger Editor (ed_trigger.c) so maptool -trigtext writes
 * the rows the editor shows, and the whole of war3map.wtg and war3map.wct as text, one row a line, for diffs.
 */
#include "games/warcraft-3/common/w3_trigtext.h"
#include "games/warcraft-3/common/w3_jassgen_local.h"

#include <stdio.h>
#include <string.h>

#define W3_TT_PARAM_NAME 3 // field of a [TriggerParams] line: the preset's name, a key or a quoted text
#define W3_TT_LINE 1024    // bytes of one function in words in the dump; a longer one is cut

/* UI\TriggerStrings.txt's section of a function's words, by its kind. */
static cstring_t const w3_tt_words[WTG_KINDS] = {
    "TriggerEventStrings",
    "TriggerConditionStrings",
    "TriggerActionStrings",
    "TriggerCallStrings",
};

/* A function whose nested functions stand in named lists (World Editor's keys); any other holds one, a loop's. */
typedef struct {
    cstring_t name;
    uint32_t count;
    cstring_t groups[3];
} w3TtSubs_t;

static w3TtSubs_t const w3_tt_subs[] = {
    { "IfThenElseMultiple", 3, { "WESTRING_TRIGSUBFUNC_IFCONDITIONS", "WESTRING_TRIGSUBFUNC_IFTHENACTIONS", "WESTRING_TRIGSUBFUNC_IFELSEACTIONS" } },
    { "AndMultiple", 1, { "WESTRING_TRIGSUBFUNC_ANDORCONDITIONS" } },
    { "OrMultiple", 1, { "WESTRING_TRIGSUBFUNC_ANDORCONDITIONS" } },
    { NULL, 1, { "WESTRING_TRIGSUBFUNC_FORLOOPACTIONS" } },
};

/* A trigger's three heads, by function kind. */
static cstring_t const w3_tt_heads[3] = { "WESTRING_EVENTS", "WESTRING_CONDITIONS", "WESTRING_ACTIONS" };

/* A World Editor key in words; the key itself where the caller has none. */
static cstring_t W3_TtKey(w3TrigWords_t const *w, cstring_t key) {
    cstring_t const text = w->text ? w->text(w->ctx, key) : NULL;
    return text ? text : key;
}

/* Text appended to out at *n, cut at size. */
static void W3_TtAdd(char *out, size_t size, size_t *n, cstring_t text, size_t len) {
    size_t const fit = *n + 1 < size ? MIN(len, size - 1 - *n) : 0;
    memcpy(out + *n, text, fit), *n += fit, out[*n] = '\0';
}

static void W3_TtFunc(w3TrigWords_t const *w, wtgFunc_t const *f, char *out, size_t size, size_t *n);

/* A parameter's value in words: a function in brackets, a preset's name, the parameter's name in the function's words
 * while unset, the caller's words for a value (a map string, a generated global), the text itself; then a variable's
 * array index.
 * TODO: World Editor names an object id's object (a unit-type parameter's 'hfoo' as Footman); this shows the id. */
static void W3_TtParam(w3TrigWords_t const *w, wtgParam_t const *p, cstring_t unset, size_t ulen, char *out, size_t size, size_t *n) {
    char key[W3_TT_LINE], text[W3_TT_LINE];
    cstring_t const value = p->value ? p->value : "";
    if (p->type == WTG_FUNCTION && p->call) {
        W3_TtAdd(out, size, n, "(", 1), W3_TtFunc(w, p->call, out, size, n), W3_TtAdd(out, size, n, ")", 1);
    } else if (p->type == WTG_PRESET && w->data && W3_DataField(Stb_IniCacheFind(w->data, "TriggerParams", value), W3_TT_PARAM_NAME, key, sizeof(key))) {
        cstring_t const name = W3_TtKey(w, key);
        W3_TtAdd(out, size, n, name, strlen(name));
    } else if (p->type == WTG_UNSET) {
        W3_TtAdd(out, size, n, unset, ulen);
    } else if (w->value && w->value(w->ctx, value, text, sizeof(text))) {
        W3_TtAdd(out, size, n, text, strlen(text));
    } else W3_TtAdd(out, size, n, value, strlen(value));
    if (!p->array || !p->index) return;
    W3_TtAdd(out, size, n, "[", 1), W3_TtParam(w, p->index, "", 0, out, size, n), W3_TtAdd(out, size, n, "]", 1);
}

void W3_TrigParamText(w3TrigWords_t const *w, wtgParam_t const *p, char *out, size_t size) {
    size_t n = 0;
    out[0] = '\0', W3_TtParam(w, p, "?", 1, out, size, &n);
}

cstring_t W3_TrigPattern(stbIniCache_t const *words, wtgFunc_t const *f) {
    return f->kind < WTG_KINDS && words ? Stb_IniCacheFind(words, w3_tt_words[f->kind], f->name) : NULL;
}

/* The block view and plain text use the same quoted phrases and ~parameters. Commas in quotes are literal. */
bool W3_TrigPart(cstring_t *pattern, w3TrigPart_t *part) {
    cstring_t p = *pattern ? strpbrk(*pattern, "\"~") : NULL;
    if (!p) return false;
    part->slot = *p == '~', part->text = ++p;
    part->len = strcspn(p, part->slot ? "," : "\"");
    p += part->len, *pattern = p + (*p != '\0');
    return true;
}

/* A function the file has no words for shows as its name and its parameters, which is what the data gives. */
static void W3_TtFunc(w3TrigWords_t const *w, wtgFunc_t const *f, char *out, size_t size, size_t *n) {
    cstring_t at = W3_TrigPattern(w->words, f);
    w3TrigPart_t part;
    uint32_t next = 0;
    if (!at) {
        W3_TtAdd(out, size, n, f->name, strlen(f->name));
        FOR_EACH_ARRAY(wtgParam_t, p, f->params) W3_TtAdd(out, size, n, " ", 1), W3_TtParam(w, p, "?", 1, out, size, n);
        return;
    }
    while (W3_TrigPart(&at, &part)) {
        if (!part.slot) W3_TtAdd(out, size, n, part.text, part.len);
        else if (next < ARRAY_COUNT(f->params)) W3_TtParam(w, &f->params[next++], part.text, part.len, out, size, n);
    }
}

void W3_TrigFuncText(w3TrigWords_t const *w, wtgFunc_t const *f, char *out, size_t size) {
    size_t n = 0;
    out[0] = '\0', W3_TtFunc(w, f, out, size, &n);
}

/* A text of several lines at indent, each after prefix; nothing for an empty one. */
static void W3_TtLines(w3Text_t *t, int indent, cstring_t prefix, cstring_t text, size_t len) {
    for (size_t at = 0; at < len && text[at];) {
        size_t const end = at + strcspn(text + at, "\r\n");
        W3_Line(t, "\n", indent, "%s%.*s", prefix, (int)(MIN(end, len) - at), text + at);
        at = end + (text[end] == '\r' && text[end + 1] == '\n') + (text[end] != '\0');
    }
}

/* A function and, under its lists' names, the functions nested in it; a disabled one is marked with "-". */
static void W3_TtRow(w3TrigWords_t const *w, wtgFunc_t const *f, int depth, w3Text_t *t) {
    char text[W3_TT_LINE];
    w3TtSubs_t const *subs = w3_tt_subs;
    W3_TrigFuncText(w, f, text, sizeof(text));
    W3_Line(t, "\n", depth, "%s%s", f->enabled ? "" : "- ", text);
    if (!ARRAY_COUNT(f->subs)) return;
    while (subs->name && strcmp(subs->name, f->name)) subs++;
    FOR_LOOP(k, subs->count) {
        W3_Line(t, "\n", depth + 1, "%s", W3_TtKey(w, subs->groups[k]));
        FOR_EACH_ARRAY(wtgFunc_t, s, f->subs) if (s->group == k) W3_TtRow(w, s, depth + 2, t);
    }
}

/* A trigger: its name with the switches that are on, its comment as // lines, then its custom text or its three
 * heads with their functions. */
static void W3_TtTrigger(w3TrigWords_t const *w, wtgTrigger_t const *g, w3Text_t *t) {
    static cstring_t const keys[3] = { "WESTRING_TRIGGERENABLED", "WESTRING_TRIGGERINITENABLED", "WESTRING_TRIGGERCUSTOMMAPINIT" };
    bool const set[3] = { g->enabled, !g->off, g->custom && g->runinit };
    char on[W3_TT_LINE] = "";
    size_t n = 0;
    FOR_LOOP(i, g->comment ? 0 : 3) {
        cstring_t const word = set[i] ? W3_TtKey(w, keys[i]) : NULL; /* used at once: text may reuse its buffer */
        if (word) W3_TtAdd(on, sizeof(on), &n, ", ", n ? 2 : 0), W3_TtAdd(on, sizeof(on), &n, word, strlen(word));
    }
    W3_Line(t, "\n", 1, "%s [%s]", g->name ? g->name : "", g->comment ? W3_TtKey(w, "WESTRING_TRIGGERCOMMENT") : on);
    W3_TtLines(t, 2, "// ", g->desc ? g->desc : "", g->desc ? strlen(g->desc) : 0);
    if (g->custom && !g->comment) W3_TtLines(t, 2, "", (cstring_t)g->text, ARRAY_COUNT(g->text));
    FOR_LOOP(k, g->comment || g->custom ? 0 : 3) {
        W3_Line(t, "\n", 2, "%s", W3_TtKey(w, w3_tt_heads[k]));
        FOR_EACH_ARRAY(wtgFunc_t, f, g->funcs) if (f->kind == k) W3_TtRow(w, f, 3, t);
    }
}

static bool W3_TtFiled(w3Triggers_t const *t, uint32_t id) {
    FOR_EACH_ARRAY(wtgCategory_t, c, t->categories) if (c->id == id) return true;
    return false;
}

void W3_TrigDump(w3TrigWords_t const *w, w3Triggers_t const *t, w3Text_t *out) {
    W3_Line(out, "\n", 0, "%s", W3_TtKey(w, "WESTRING_VARIABLES"));
    FOR_EACH_ARRAY(wtgVar_t, v, t->vars) {
        char size[16] = "";
        if (v->array && v->size) snprintf(size, sizeof(size), "[%u]", v->size);
        else if (v->array) snprintf(size, sizeof(size), "[]"); /* version 4 files keep no size */
        W3_Line(out, "\n", 1, "%s%s: %s%s%s", v->name, size, v->type, v->init ? " = " : "", v->init && v->value ? v->value : "");
    }
    FOR_EACH_ARRAY(wtgCategory_t, c, t->categories) {
        W3_Line(out, "\n", 0, "%s%s", c->name ? c->name : "", c->comment ? " [comment]" : "");
        FOR_EACH_ARRAY(wtgTrigger_t, g, t->triggers) if (g->category == c->id) W3_TtTrigger(w, g, out);
    }
    /* the Trigger Editor lists a trigger under its category only; one whose category is gone still shows here */
    FOR_EACH_ARRAY(wtgTrigger_t, g, t->triggers) {
        if (W3_TtFiled(t, g->category)) continue;
        fprintf(stderr, "trigtext: trigger %s names category %u, which the map lacks\n", g->name ? g->name : "", g->category);
        W3_Line(out, "\n", 0, "? [category %u]", g->category), W3_TtTrigger(w, g, out);
    }
    if (!t->wct) return;
    W3_Line(out, "\n", 0, "%s", W3_TtKey(w, "WESTRING_CUSTOMSCRIPT"));
    W3_TtLines(out, 1, "// ", t->note ? t->note : "", t->note ? strlen(t->note) : 0);
    W3_TtLines(out, 1, "", (cstring_t)t->code, ARRAY_COUNT(t->code));
}
