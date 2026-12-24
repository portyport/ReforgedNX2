/*
 * w3_jassgen_trig.c - what World Editor 1.29.2 writes into war3map.j from war3map.wtg and war3map.wct (w3_jassgen.h,
 * docs/editor/triggers.md, docs/editor/trigger-functions.md): the variables' globals and InitGlobals, the Custom
 * Script Code section, each trigger's section (a custom-text trigger's text as it stands, a GUI trigger's functions
 * from w3_jassgen_nest.c in its frame), InitCustomTriggers and RunInitializationTriggers.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"

#define JT_TYPE_BASE 4   // field of a [TriggerTypes] line: the script type a variable of the type is declared as
#define JT_PARAM_CODE 2  // field of a [TriggerParams] line: a preset's script text
#define JT_ROC_ARRAY 1   // elements; a version 4 war3map.wtg holds no array size and World Editor initialises [0..1]

static cstring_t const jt_line = "//===========================================================================";

/* A trigger World Editor writes into the script: comments and disabled triggers are left out of it. */
static bool JT_Written(wtgTrigger_t const *g) { return !g->comment && g->enabled; }

void W3_JassType(stbIniCache_t const *data, cstring_t type, char *out, size_t size) {
    if (!type || !*type) {
        if (size) out[0] = '\0';
        return;
    }
    if (!W3_DataField(Stb_IniCacheFind(data, "TriggerTypes", type), JT_TYPE_BASE, out, size)) snprintf(out, size, "%s", type);
}

void W3_JassPreset(stbIniCache_t const *data, cstring_t name, char *out, size_t size) {
    char text[W3_JASS_LINE];
    if (!W3_DataField(Stb_IniCacheFind(data, "TriggerParams", name), JT_PARAM_CODE, text, sizeof(text))) snprintf(text, sizeof(text), "%s", name);
    /* a field between double quotes is the text inside them: retail's operators are "==" and "+", which the script
     * writes bare; a string's own quotes are backquotes in the data */
    size_t const n = strlen(text);
    bool const quoted = n >= 2 && text[0] == '"' && text[n - 1] == '"';
    snprintf(out, size, "%.*s", (int)(quoted ? n - 2 : n), text + quoted);
    for (char *p = out; *p; p++) if (*p == '`') *p = '"';
}

/* What a variable is set to in InitGlobals: its initial value in script form, else its type's default; false for a
 * type without one (a handle stays null). */
static bool JT_Value(stbIniCache_t const *data, wtgVar_t const *v, char *out, size_t size) {
    char base[W3_JASS_NAME], text[W3_JASS_LINE - 2]; /* the two quotes around it fit a line with it */
    W3_JassType(data, v->type, base, sizeof(base));
    bool const str = !strcmp(base, "string"), code = !strcmp(base, "integer") && strcmp(v->type, "integer");
    if (!v->init || !v->value) {
        if (str) return snprintf(out, size, "\"\""), true;
        return W3_DataField(Stb_IniCacheFind(data, "TriggerTypeDefaults", v->type), 0, out, size);
    }
    if (str) return W3_Quote(v->value, text, sizeof(text)), snprintf(out, size, "\"%s\"", text), true;
    if (code) return snprintf(out, size, "'%s'", v->value), true;
    /* a preset's script text; any other value is script text already */
    return W3_JassPreset(data, v->value, out, size), true;
}

/* The variables' lines of the globals block: a default where the type has one, null for a handle, nothing for a
 * string or an array. */
static void JT_Vars(w3JassWhole_t const *w, cstring_t eol, w3Text_t *t) {
    char type[W3_JASS_NAME], name[W3_JASS_NAME + 4], def[W3_JASS_NAME + 8]; /* with "udg_", with " array" */
    if (!ARRAY_COUNT(w->triggers->vars)) return;
    W3_Line(t, eol, 1, "// User-defined");
    FOR_EACH_ARRAY(wtgVar_t, v, w->triggers->vars) {
        W3_JassType(w->trigdata, v->type, type, sizeof(type)), snprintf(name, sizeof(name), "udg_%s", v->name);
        if (v->array) {
            snprintf(def, sizeof(def), "%s array", type), W3_Line(t, eol, 1, "%-23s %s", def, name);
            continue;
        }
        /* a value type starts as its script type's default; a handle as null, also one InitGlobals creates */
        bool const has = W3_DataField(Stb_IniCacheFind(w->trigdata, "TriggerTypeDefaults", type), 0, def, sizeof(def)) && !strchr(def, '(');
        if (!strcmp(type, "string")) W3_Line(t, eol, 1, "%-23s %s", type, name);
        else W3_Line(t, eol, 1, "%-23s %-26s = %s", type, name, has ? def : "null");
    }
    W3_Line(t, eol, 0, "");
}

/* InitGlobals: each variable with a value set, an array's elements in a loop to its size. */
static void JT_InitGlobals(w3JassWhole_t const *w, cstring_t eol, w3Text_t *t) {
    char value[W3_JASS_LINE];
    W3_Line(t, eol, 0, "function InitGlobals takes nothing returns nothing");
    bool loops = false;
    /* the loops' counter, declared when a variable is an array, also when no array is set */
    FOR_EACH_ARRAY(wtgVar_t, v, w->triggers->vars) loops |= v->array != 0;
    if (loops) W3_Line(t, eol, 1, "local integer i = 0");
    FOR_EACH_ARRAY(wtgVar_t, v, w->triggers->vars) {
        if (!JT_Value(w->trigdata, v, value, sizeof(value))) continue;
        if (!v->array) {
            W3_Line(t, eol, 1, "set udg_%s = %s", v->name, value);
            continue;
        }
        W3_Line(t, eol, 1, "set i = 0");
        W3_Line(t, eol, 1, "loop");
        W3_Line(t, eol, 2, "exitwhen (i > %u)", w->triggers->version >= WTG_TFT ? v->size : JT_ROC_ARRAY);
        W3_Line(t, eol, 2, "set udg_%s[i] = %s", v->name, value);
        W3_Line(t, eol, 2, "set i = i + 1");
        W3_Line(t, eol, 1, "endloop");
        W3_Line(t, eol, 0, "");
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* The Custom Script Code section: the map's own code as it stands, one line end after it. */
static void JT_Code(w3JassWhole_t const *w, cstring_t eol, w3Text_t *t) {
    w3Triggers_t const *g = w->triggers;
    uint32_t const len = g->code ? (uint32_t)strnlen((char const *)g->code, ARRAY_COUNT(g->code)) : 0;
    if (!len) return;
    W3_Header("Custom Script Code", eol, t);
    t->len -= (uint32_t)strlen(eol); /* no blank line stands between this header and the code */
    W3_Append(t, (char const *)g->code, len);
    W3_Line(t, eol, 0, "");
}

void W3_JassTrigger(w3JassWhole_t const *w, wtgTrigger_t const *g, cstring_t eol, w3Text_t *t) {
    char var[W3_JASS_NAME];
    if (!JT_Written(g)) return;
    W3_VarName("", g->name, var, sizeof(var));
    W3_Line(t, eol, 0, "%s", jt_line);
    W3_Line(t, eol, 0, "// Trigger: %s", g->name);
    if (g->desc && *g->desc) {
        W3_Line(t, eol, 0, "//");
        /* a comment that starts with a line break opens with one empty line, however many breaks; any other empty line
         * is left out ((10)Skibi'sCastleTD's OB2 Win, (12)WormWar's Spawn Powerup, (8)AzerothGrandPrix's Place
         * Functions; this left out the first too, and their headers differed) */
        if (strchr("\r\n", *g->desc)) W3_Line(t, eol, 0, "// ");
        for (cstring_t p = g->desc; *p; p += strcspn(p, "\r\n"), p += strspn(p, "\r\n"))
            if (strcspn(p, "\r\n")) W3_Line(t, eol, 0, "// %.*s", (int)strcspn(p, "\r\n"), p);
    }
    W3_Line(t, eol, 0, "%s", jt_line);
    if (g->custom) return W3_Append(t, (char const *)g->text, g->text ? (uint32_t)strnlen((char const *)g->text, ARRAY_COUNT(g->text)) : 0);
    w3JassGui_t const gui = { w, g, var, eol, t };
    bool has_conds = false;
    FOR_EACH_ARRAY(wtgFunc_t, f, g->funcs) has_conds |= f->kind == WTG_CONDITION && f->enabled != 0;
    W3_JassGuiFuncs(&gui);
    W3_Line(t, eol, 0, "%s", jt_line);
    W3_Line(t, eol, 0, "function InitTrig_%s takes nothing returns nothing", var);
    W3_Line(t, eol, 1, "set gg_trg_%s = CreateTrigger(  )", var);
    if (g->off) W3_Line(t, eol, 1, "call DisableTrigger( gg_trg_%s )", var);
    W3_JassGuiEvents(&gui);
    if (has_conds) W3_Line(t, eol, 1, "call TriggerAddCondition( gg_trg_%s, Condition( function Trig_%s_Conditions ) )", var, var);
    W3_Line(t, eol, 1, "call TriggerAddAction( gg_trg_%s, function Trig_%s_Actions )", var, var);
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* InitCustomTriggers, which creates every trigger, or RunInitializationTriggers, which runs those of the map
 * initialization event; that function only when one has it. */
static void JT_Calls(w3JassWhole_t const *w, bool run, cstring_t eol, w3Text_t *t) {
    char var[W3_JASS_NAME];
    bool any = !run;
    FOR_EACH_ARRAY(wtgTrigger_t, g, w->triggers->triggers) any |= JT_Written(g) && W3_TriggerRunsAtInit(g);
    if (!any) return;
    W3_Line(t, eol, 0, "%s", jt_line);
    W3_Line(t, eol, 0, "function %s takes nothing returns nothing", run ? "RunInitializationTriggers" : "InitCustomTriggers");
    FOR_EACH_ARRAY(wtgTrigger_t, g, w->triggers->triggers) {
        if (!JT_Written(g) || (run && !W3_TriggerRunsAtInit(g))) continue;
        W3_VarName("", g->name, var, sizeof(var));
        if (run) W3_Line(t, eol, 1, "call ConditionalTriggerExecute( gg_trg_%s )", var);
        else W3_Line(t, eol, 1, "call InitTrig_%s(  )", var);
    }
    W3_Line(t, eol, 0, "endfunction");
    W3_Line(t, eol, 0, "");
}

/* The triggers' own globals, which the generated globals follow, and whether main calls RunInitializationTriggers.
 * Every trigger but a comment is declared, a disabled one too though nothing creates it: the install's maps and a
 * 107-trigger GUI map declare theirs (this wrote only the written ones before, and such a map's script differed). */
static bool JT_Refs(w3JassWhole_t const *w, cstring_t eol, w3Text_t *t) {
    char var[W3_JASS_NAME];
    bool runinit = false;
    FOR_EACH_ARRAY(wtgTrigger_t, g, w->triggers->triggers) {
        if (g->comment) continue;
        W3_VarName("gg_trg_", g->name, var, sizeof(var)), W3_Line(t, eol, 1, "%-23s %-26s = null", "trigger", var);
        runinit |= JT_Written(g) && W3_TriggerRunsAtInit(g);
    }
    return runinit;
}

bool W3_JassTrigPart(w3JassWhole_t const *w, w3JassTrig_t part, cstring_t eol, w3Text_t *t) {
    switch (part) {
    case JT_VARS: return JT_Vars(w, eol, t), true;
    case JT_INITGLOBALS: return JT_InitGlobals(w, eol, t), true;
    case JT_CODE: return JT_Code(w, eol, t), true;
    case JT_INIT: return JT_Calls(w, false, eol, t), true;
    case JT_RUNINIT: return JT_Calls(w, true, eol, t), true;
    case JT_REFS: return JT_Refs(w, eol, t);
    default: return false;
    }
}

bool W3_JassTriggersFit(w3Triggers_t const *t, stbIniCache_t const *trigdata, char *why, size_t size) {
    FOR_EACH_ARRAY(wtgTrigger_t, g, t->triggers) if (JT_Written(g) && !g->custom && !W3_JassGuiFits(g, trigdata, why, size)) return false;
    return true;
}
