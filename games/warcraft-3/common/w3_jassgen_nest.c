/*
 * w3_jassgen_nest.c - a GUI trigger's events, conditions and actions as World Editor 1.29.2 writes them into war3map.j
 * (docs/editor/trigger-callbacks.md): their parameters' expressions, the actions' statements and the functions World
 * Editor nests out of them, each named by its function's path in the trigger: a filter's or an operand's boolean
 * function, a code parameter's function, a block's body (A) and conditions (C). w3_jassgen_trig.c writes the
 * trigger's frame around them.
 */
#include "games/warcraft-3/common/w3_jassgen_local.h"

#define JN_PATH 512       // bytes; a nested function's path, 7 a level ("Func%03u"), 3 a parameter: the install's deepest
                          // trigger (14 levels) takes about 100
#define JN_EXPR 2048      // bytes; one formatted expression or argument list
#define JN_ALL (-1)       // a group number: every function of a block's lists

/* What World Editor makes of a function of UI\TriggerData.txt: a call, or one of the forms its code writes itself. */
typedef enum {
    JN_CALL,    /* Name( args ) as a statement or condition, Name(args) as a parameter */
    JN_COMPARE, /* OperatorCompare*: ( a op b ) */
    JN_ARITH,   /* OperatorInt, OperatorReal: ( a op b ) */
    JN_CONCAT,  /* OperatorString: ( a + b ) */
    JN_EVENT,   /* AddTriggerEvent: the event's registration, Name( trigger, args ) */
    JN_AND,     /* AndMultiple: function <path>C, false at the first of its conditions that fails */
    JN_OR,      /* OrMultiple: function <path>C, true at the first that holds */
    JN_IF,      /* IfThenElseMultiple: if ( <path>C() ) then, the actions of list 1, else, those of list 2, endif */
    JN_IFCODE,  /* IfThenElse: if ( <path>001() ) then, the then and else actions in line */
    JN_LOOPA,   /* ForLoopA, ForLoopAMultiple: bj_forLoopAIndex from the first parameter to the second */
    JN_LOOPB,   /* ForLoopB, ForLoopBMultiple: bj_forLoopBIndex */
    JN_LOOPVAR, /* ForLoopVar, ForLoopVarMultiple: the variable of the first parameter */
    JN_ENUM,    /* ForForceMultiple, ForGroupMultiple, Enum*Multiple: its script name with function <path>A last */
    JN_SET,     /* SetVariable: set var = value */
    JN_COMMENT, /* CommentString: // text */
    JN_SCRIPT,  /* CustomScriptCode: the text */
    JN_RETURN,  /* ReturnAction: return */
} jnForm_t;

/* What a parameter is written as: its value, or a function nested out of it. */
typedef enum {
    JN_VALUE,   /* a value, a variable or a call */
    JN_FILTER,  /* a call's boolexpr: Condition(function <path>), a boolean function */
    JN_OPERAND, /* GetBooleanAnd's and GetBooleanOr's boolcall, IfThenElse's condition: <path>(), a boolean function */
    JN_CODE,    /* a code parameter: function <path>, the action in a function of its own */
    JN_INLINE,  /* the if's and the loops' actions: in line */
    JN_REGISTER, /* AddTriggerEvent's eventcall: written as the registration itself */
    JN_NONE,    /* a boolexpr World Editor writes in a form not known here (WaitForCondition's) */
} jnArg_t;

/* The functions World Editor writes in a form of its own, by name (a trailing * matches a prefix), with the
 * parameters the form reads (a function with fewer is written as a call) and whether the statements of its lists are
 * written: a block's are. Any other function's are not, though the files keep the lists a block had when its function
 * was changed to another ((10)ExtremeCandyWar2004's PolledWait holds a camera pan World Editor leaves out); the
 * functions nested out of them are written all the same ((10)Skibi'sCastleTD's filters under a TriggerSleepAction). */
static struct {
    cstring_t name;
    jnForm_t form;
    uint32_t argc;
    bool lists;
} const jn_forms[] = {
    { "OperatorCompare*", JN_COMPARE, 3, false },
    { "OperatorInt", JN_ARITH, 3, false },
    { "OperatorReal", JN_ARITH, 3, false },
    { "OperatorString", JN_CONCAT, 2, false },
    { "AddTriggerEvent", JN_EVENT, 2, false },
    { "AndMultiple", JN_AND, 0, true },
    { "OrMultiple", JN_OR, 0, true },
    { "IfThenElseMultiple", JN_IF, 0, true },
    { "IfThenElse", JN_IFCODE, 3, false },
    { "ForLoopAMultiple", JN_LOOPA, 2, true },
    { "ForLoopBMultiple", JN_LOOPB, 2, true },
    { "ForLoopVarMultiple", JN_LOOPVAR, 3, true },
    { "ForLoopA", JN_LOOPA, 3, false },
    { "ForLoopB", JN_LOOPB, 3, false },
    { "ForLoopVar", JN_LOOPVAR, 4, false },
    { "ForForceMultiple", JN_ENUM, 0, true },
    { "ForGroupMultiple", JN_ENUM, 0, true },
    { "EnumDestructablesInRectAllMultiple", JN_ENUM, 0, true },
    { "EnumDestructablesInCircleBJMultiple", JN_ENUM, 0, true },
    { "EnumItemsInRectBJMultiple", JN_ENUM, 0, true },
    { "SetVariable", JN_SET, 2, false },
    { "CommentString", JN_COMMENT, 1, false },
    { "CustomScriptCode", JN_SCRIPT, 1, false },
    { "ReturnAction", JN_RETURN, 0, false },
};

/* One GUI trigger's walk: what it writes with (w3JassGui_t) and the data. */
typedef w3JassGui_t jnCtx_t;

/* A walk of W3_JassGuiFits: the data, the trigger's name and the reason it does not fit; index counts the array
 * indices the walk is in, where World Editor's name for a nested function is not known. */
typedef struct {
    stbIniCache_t const *data;
    cstring_t trig;
    char *why;
    size_t size;
    uint32_t index;
} jnFit_t;

/* f's row of jn_forms, -1 for a call: a function of no row, or with fewer parameters than its form reads. */
static int32_t JN_Row(wtgFunc_t const *f) {
    for (uint32_t i = 0; f->name && i < sizeof(jn_forms) / sizeof(jn_forms[0]); i++) {
        size_t const n = strcspn(jn_forms[i].name, "*");
        if (strncmp(f->name, jn_forms[i].name, n) || (jn_forms[i].name[n] != '*' && f->name[n])) continue;
        return ARRAY_COUNT(f->params) >= jn_forms[i].argc ? (int32_t)i : -1;
    }
    return -1;
}

static jnForm_t JN_Form(wtgFunc_t const *f) { return JN_Row(f) < 0 ? JN_CALL : jn_forms[JN_Row(f)].form; }
static bool JN_Lists(wtgFunc_t const *f) { return JN_Row(f) >= 0 && jn_forms[JN_Row(f)].lists; }

/* Some maps retain old subtrees on ordinary calls. Only offer insertion into actual control flow. */
uint32_t W3_JassGuiGroups(wtgFunc_t const *f) {
    int32_t const row = JN_Row(f);
    return row < 0 || !jn_forms[row].lists ? 0 : jn_forms[row].form == JN_IF ? 3 : 1;
}

static bool JN_Loop(jnForm_t form) { return form == JN_LOOPA || form == JN_LOOPB || form == JN_LOOPVAR; }

/* Parameter idx's declared type in UI\TriggerData.txt for function name of kind. */
static void JN_ArgType(stbIniCache_t const *data, wtgFunc_t const *f, uint32_t idx, char *out, size_t size) {
    cstring_t const sec = W3_TriggerSection((wtgKind_t)f->kind);
    cstring_t const line = data && sec ? Stb_IniCacheFind(data, sec, f->name) : NULL;
    uint32_t const field = (f->kind == WTG_CALL ? 3u : 1u) + idx;
    if (!W3_DataField(line, field, out, size)) out[0] = '\0';
}

/* How parameter i of f is written: a call's boolexpr is a filter, a code parameter its own function, except where the
 * if and the loops write their actions in line. A comparison's boolexpr (the fixture data's) is a value. */
static jnArg_t JN_ArgKind(stbIniCache_t const *data, wtgFunc_t const *f, uint32_t i) {
    char type[W3_JASS_NAME];
    jnForm_t const form = JN_Form(f);
    JN_ArgType(data, f, i, type, sizeof(type));
    if (!strcmp(type, "code")) return form == JN_IFCODE || JN_Loop(form) ? JN_INLINE : JN_CODE;
    if (!strcmp(type, "boolcall")) return JN_OPERAND;
    if (!strcmp(type, "eventcall")) return JN_REGISTER;
    if (strcmp(type, "boolexpr")) return JN_VALUE;
    return form == JN_IFCODE ? JN_OPERAND : f->kind == WTG_CALL ? JN_FILTER : form == JN_COMPARE ? JN_VALUE : JN_NONE;
}

/* A user variable's declared type in war3map.wtg (for typing SetVariable's value). */
static cstring_t JN_VarType(w3Triggers_t const *t, cstring_t name) {
    if (!t || !name) return "";
    FOR_EACH_ARRAY(wtgVar_t, v, t->vars) if (v->name && !strcmp(v->name, name)) return v->type ? v->type : "";
    return "";
}

static void JN_Expr(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, bool top, char *out, size_t size);

/* An expression of len bytes written into size: one cut to fit is said, as W3_Line says of a line, since the script
 * it ends in is not the one World Editor writes. */
static void JN_Cut(size_t len, size_t size) {
    if (len >= size) fprintf(stderr, "w3_jassgen: an expression is longer than %u bytes, cut\n", (unsigned)size);
}

/* A parameter's value of its declared type: a preset's script text, a variable, a call, or the text (a string quoted,
 * an object id between single quotes). path is the parameter's own: a call in it nests its parameters' below. */
static void JN_Value(jnCtx_t const *c, wtgParam_t const *p, cstring_t type, cstring_t path, char *out, size_t size) {
    cstring_t const val = p->value ? p->value : "";
    char base[W3_JASS_NAME], quoted[W3_JASS_LINE - 2], idx[JN_EXPR / 4];
    if (p->hascall && p->call) return JN_Expr(c, p->call, path, false, out, size);
    if (p->type == WTG_PRESET) return W3_JassPreset(c->w->trigdata, val, out, size);
    if (p->type == WTG_VARIABLE) {
        cstring_t const pre = !strncmp(val, "gg_", 3) ? "" : "udg_";
        if (!p->array || !p->index) return (void)snprintf(out, size, "%s%s", pre, val);
        JN_Value(c, p->index, "integer", path, idx, sizeof(idx));
        return (void)snprintf(out, size, "%s%s[%s]", pre, val, idx);
    }
    W3_JassType(c->w->trigdata, type, base, sizeof(base));
    if (!strcmp(type, "scriptcode")) snprintf(out, size, "%s", val);
    else if (!strcmp(base, "string") || !strcmp(type, "StringExt")) {
        size_t const qcap = size > 2 ? MIN(sizeof(quoted), size - 2) : 1;
        W3_Quote(val, quoted, qcap);
        snprintf(out, size, "\"%.*s\"", (int)(qcap - 1), quoted);
    } else if (!strcmp(base, "integer") && strcmp(type, "integer") && strlen(val) == 4)
        snprintf(out, size, "'%s'", val);
    else snprintf(out, size, "%s", val);
}

/* Parameter i of f (path: f's) as its argument: its value, or the name of the function nested out of it. */
static void JN_Arg(jnCtx_t const *c, wtgFunc_t const *f, uint32_t i, cstring_t path, char *out, size_t size) {
    char type[W3_JASS_NAME], sub[JN_PATH];
    snprintf(sub, sizeof(sub), "%s%03u", path, i + 1);
    switch (JN_ArgKind(c->w->trigdata, f, i)) {
    case JN_FILTER: return (void)snprintf(out, size, "Condition(function Trig_%s_%s)", c->var, sub);
    case JN_OPERAND: return (void)snprintf(out, size, "Trig_%s_%s()", c->var, sub);
    case JN_CODE: return (void)snprintf(out, size, "function Trig_%s_%s", c->var, sub);
    default: break;
    }
    JN_ArgType(c->w->trigdata, f, i, type, sizeof(type));
    JN_Value(c, &f->params[i], type, sub, out, size);
}

/* A call: Name( a, b ) at the top of a statement or condition, Name(a, b) as a parameter (Name(  ) and Name() without
 * any); tail, when there is one, is a last argument (an enum block's body function). An action is called by its
 * _ScriptName. */
static void JN_Call(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, bool top, cstring_t tail, char *out, size_t size) {
    cstring_t const name = f->kind == WTG_ACTION ? W3_TriggerScriptName(c->w->trigdata, f->name) : f->name;
    size_t pos = (size_t)snprintf(out, size, "%s(%s", name, top ? " " : "");
    uint32_t const n = ARRAY_COUNT(f->params);
    FOR_LOOP(i, n + (tail != NULL)) {
        char arg[JN_EXPR / 2];
        if (i < n) JN_Arg(c, f, i, path, arg, sizeof(arg));
        pos += (size_t)snprintf(out + pos, pos < size ? size - pos : 0, "%s%s", i ? ", " : "", i < n ? arg : tail);
    }
    JN_Cut(pos + (size_t)snprintf(out + pos, pos < size ? size - pos : 0, "%s)", top ? " " : ""), size);
}

/* An event's registration, Name( trigger, args ), the trigger first: a trigger's own events in its InitTrig, and
 * AddTriggerEvent, which registers its event on the trigger of its first parameter. */
static void JN_Event(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, cstring_t trig, char *out, size_t size) {
    size_t pos = (size_t)snprintf(out, size, "%s( %s", f->name, trig);
    FOR_LOOP(i, ARRAY_COUNT(f->params)) {
        char arg[JN_EXPR / 2];
        JN_Arg(c, f, i, path, arg, sizeof(arg));
        pos += (size_t)snprintf(out + pos, pos < size ? size - pos : 0, ", %s", arg);
    }
    JN_Cut(pos + (size_t)snprintf(out + pos, pos < size ? size - pos : 0, " )"), size);
}

/* An expression: a comparison or arithmetic in parentheses, an and or or block by its C function, else a call. */
static void JN_Expr(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, bool top, char *out, size_t size) {
    char a[JN_EXPR / 2], op[64], b[JN_EXPR / 2];
    switch (JN_Form(f)) {
    case JN_COMPARE:
    case JN_ARITH:
        JN_Arg(c, f, 0, path, a, sizeof(a)), JN_Arg(c, f, 1, path, op, sizeof(op)), JN_Arg(c, f, 2, path, b, sizeof(b));
        return JN_Cut((size_t)snprintf(out, size, "( %s %s %s )", a, op, b), size);
    case JN_CONCAT:
        JN_Arg(c, f, 0, path, a, sizeof(a)), JN_Arg(c, f, 1, path, b, sizeof(b));
        return JN_Cut((size_t)snprintf(out, size, "( %s + %s )", a, b), size);
    case JN_AND:
    case JN_OR: return (void)snprintf(out, size, "Trig_%s_%sC()", c->var, path);
    default: return JN_Call(c, f, path, top, NULL, out, size);
    }
}

static void JN_Do(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, int indent);

/* The enabled actions of f's lists (group: one list, JN_ALL every one) at indent, each at its path below f's. */
static void JN_Subs(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, int32_t group, int indent) {
    char sub[JN_PATH];
    FOR_LOOP(j, ARRAY_COUNT(f->subs)) {
        wtgFunc_t const *s = &f->subs[j];
        if (!s->enabled || s->kind != WTG_ACTION || (group != JN_ALL && s->group != (uint32_t)group)) continue;
        snprintf(sub, sizeof(sub), "%sFunc%03u", path, j + 1), JN_Do(c, s, sub, indent);
    }
}

/* The action of f's code parameter i written in line (the if's branches, a loop's body). */
static void JN_Inline(jnCtx_t const *c, wtgFunc_t const *f, uint32_t i, cstring_t path, int indent) {
    char sub[JN_PATH];
    if (!f->params[i].hascall || !f->params[i].call) return;
    snprintf(sub, sizeof(sub), "%s%03u", path, i + 1), JN_Do(c, f->params[i].call, sub, indent);
}

/* A loop: the index from the first bound to the second; ForLoopVar counts its variable to the bound itself, the
 * others bj_forLoopAIndex or B to its End. The body is the block's actions, or the single form's code parameter. */
static void JN_Loops(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, int indent) {
    jnForm_t const form = JN_Form(f);
    uint32_t const lo = form == JN_LOOPVAR;
    char var[JN_EXPR / 4], from[JN_EXPR / 4], to[JN_EXPR / 4];
    JN_Arg(c, f, lo, path, from, sizeof(from)), JN_Arg(c, f, lo + 1, path, to, sizeof(to));
    if (form == JN_LOOPVAR) JN_Arg(c, f, 0, path, var, sizeof(var));
    else snprintf(var, sizeof(var), "bj_forLoop%cIndex", form == JN_LOOPA ? 'A' : 'B');
    W3_Line(c->t, c->eol, indent, "set %s = %s", var, from);
    if (form != JN_LOOPVAR) W3_Line(c->t, c->eol, indent, "set %sEnd = %s", var, to);
    W3_Line(c->t, c->eol, indent, "loop");
    if (form == JN_LOOPVAR) W3_Line(c->t, c->eol, indent + 1, "exitwhen %s > %s", var, to);
    else W3_Line(c->t, c->eol, indent + 1, "exitwhen %s > %sEnd", var, var);
    JN_Lists(f) ? JN_Subs(c, f, path, JN_ALL, indent + 1) : JN_Inline(c, f, lo + 2, path, indent + 1);
    W3_Line(c->t, c->eol, indent + 1, "set %s = %s + 1", var, var);
    W3_Line(c->t, c->eol, indent, "endloop");
}

/* One action's statements at indent (f a trigger's action, a block's, or a code parameter's call). */
static void JN_Do(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, int indent) {
    char expr[JN_EXPR], lhs[JN_EXPR / 2], rhs[JN_EXPR / 2], tail[JN_PATH + W3_JASS_NAME + 16], sub[JN_PATH];
    cstring_t const val = ARRAY_COUNT(f->params) && f->params[0].value ? f->params[0].value : "";
    jnForm_t const form = JN_Form(f);
    switch (form) {
    case JN_COMMENT: return (void)W3_Line(c->t, c->eol, indent, "// %s", val);
    case JN_SCRIPT: return (void)W3_Line(c->t, c->eol, indent, "%s", val);
    case JN_RETURN: return (void)W3_Line(c->t, c->eol, indent, "return");
    case JN_SET: {
        cstring_t const vt = JN_VarType(c->w->triggers, val);
        snprintf(sub, sizeof(sub), "%s001", path), JN_Value(c, &f->params[0], vt, sub, lhs, sizeof(lhs));
        snprintf(sub, sizeof(sub), "%s002", path), JN_Value(c, &f->params[1], vt, sub, rhs, sizeof(rhs));
        return (void)W3_Line(c->t, c->eol, indent, "set %s = %s", lhs, rhs);
    }
    case JN_IF:
    case JN_IFCODE:
        W3_Line(c->t, c->eol, indent, form == JN_IF ? "if ( Trig_%s_%sC() ) then" : "if ( Trig_%s_%s001() ) then", c->var, path);
        form == JN_IF ? JN_Subs(c, f, path, 1, indent + 1) : JN_Inline(c, f, 1, path, indent + 1);
        W3_Line(c->t, c->eol, indent, "else");
        form == JN_IF ? JN_Subs(c, f, path, 2, indent + 1) : JN_Inline(c, f, 2, path, indent + 1);
        return (void)W3_Line(c->t, c->eol, indent, "endif");
    case JN_LOOPA:
    case JN_LOOPB:
    case JN_LOOPVAR: return JN_Loops(c, f, path, indent);
    case JN_ENUM:
        snprintf(tail, sizeof(tail), "function Trig_%s_%sA", c->var, path);
        JN_Call(c, f, path, true, tail, expr, sizeof(expr));
        return (void)W3_Line(c->t, c->eol, indent, "call %s", expr);
    case JN_EVENT:
        JN_Arg(c, f, 0, path, lhs, sizeof(lhs)), snprintf(sub, sizeof(sub), "%s002", path);
        JN_Event(c, f->params[1].call, sub, lhs, expr, sizeof(expr));
        return (void)W3_Line(c->t, c->eol, indent, "call %s", expr);
    default:
        JN_Expr(c, f, path, true, expr, sizeof(expr));
        return (void)W3_Line(c->t, c->eol, indent, "call %s", expr);
    }
}

/* A boolean function of the enabled conditions among f's lists, World Editor's form of a trigger's conditions, an if's
 * and an and block's: false at the first that fails, else true; an or block's (any): true at the first that holds. */
static void JN_Test(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, cstring_t name, bool any) {
    char expr[JN_EXPR], sub[JN_PATH];
    W3_Line(c->t, c->eol, 0, "function %s takes nothing returns boolean", name);
    FOR_LOOP(j, ARRAY_COUNT(f->subs)) {
        if (!f->subs[j].enabled || f->subs[j].kind != WTG_CONDITION) continue;
        snprintf(sub, sizeof(sub), "%sFunc%03u", path, j + 1), JN_Expr(c, &f->subs[j], sub, true, expr, sizeof(expr));
        W3_Line(c->t, c->eol, 1, any ? "if ( %s ) then" : "if ( not %s ) then", expr);
        W3_Line(c->t, c->eol, 2, any ? "return true" : "return false");
        W3_Line(c->t, c->eol, 1, "endif");
    }
    W3_Line(c->t, c->eol, 1, any ? "return false" : "return true");
    W3_Line(c->t, c->eol, 0, "endfunction");
    W3_Line(c->t, c->eol, 0, "");
}

/* A function of the enabled actions among f's lists: a trigger's actions, an enum block's body. */
static void JN_Body(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path, cstring_t name) {
    W3_Line(c->t, c->eol, 0, "function %s takes nothing returns nothing", name);
    JN_Subs(c, f, path, JN_ALL, 1);
    W3_Line(c->t, c->eol, 0, "endfunction");
    W3_Line(c->t, c->eol, 0, "");
}

/* The functions World Editor nests out of f, in its order: per parameter those of its call, then the parameter's own
 * (a filter's or an operand's boolean function, a code parameter's action); then those of each enabled function of
 * f's lists; then f's own (a block's C or A). */
static void JN_Nested(jnCtx_t const *c, wtgFunc_t const *f, cstring_t path) {
    char sub[JN_PATH], name[W3_JASS_NAME + JN_PATH], expr[JN_EXPR];
    FOR_LOOP(i, ARRAY_COUNT(f->params)) {
        wtgFunc_t const *call = f->params[i].hascall ? f->params[i].call : NULL;
        if (!call) continue;
        jnArg_t const kind = JN_ArgKind(c->w->trigdata, f, i);
        snprintf(sub, sizeof(sub), "%s%03u", path, i + 1), JN_Nested(c, call, sub);
        if (kind != JN_FILTER && kind != JN_OPERAND && kind != JN_CODE) continue;
        W3_Line(c->t, c->eol, 0, "function Trig_%s_%s takes nothing returns %s", c->var, sub, kind == JN_CODE ? "nothing" : "boolean");
        if (kind == JN_CODE) JN_Do(c, call, sub, 1);
        else JN_Expr(c, call, sub, true, expr, sizeof(expr)), W3_Line(c->t, c->eol, 1, "return %s", expr);
        W3_Line(c->t, c->eol, 0, "endfunction");
        W3_Line(c->t, c->eol, 0, "");
    }
    FOR_LOOP(j, ARRAY_COUNT(f->subs)) {
        if (f->subs[j].enabled) snprintf(sub, sizeof(sub), "%sFunc%03u", path, j + 1), JN_Nested(c, &f->subs[j], sub);
    }
    switch (JN_Form(f)) {
    case JN_AND:
    case JN_OR:
    case JN_IF: snprintf(name, sizeof(name), "Trig_%s_%sC", c->var, path), JN_Test(c, f, path, name, JN_Form(f) == JN_OR); break;
    case JN_ENUM: snprintf(name, sizeof(name), "Trig_%s_%sA", c->var, path), JN_Body(c, f, path, name); break;
    default: break;
    }
}

void W3_JassGuiFuncs(w3JassGui_t const *c) {
    char name[W3_JASS_NAME + 16], sub[JN_PATH];
    wtgFunc_t const top = { .subs = c->g->funcs, .subs_count = ARRAY_COUNT(c->g->funcs) };
    bool conds = false;
    /* the conditions' functions and Trig_<name>_Conditions stand before the actions' */
    FOR_LOOP(k, 2) {
        wtgKind_t const kind = k ? WTG_ACTION : WTG_CONDITION;
        FOR_LOOP(j, ARRAY_COUNT(c->g->funcs)) {
            wtgFunc_t const *f = &c->g->funcs[j];
            if (!f->enabled || f->kind != kind) continue;
            conds |= kind == WTG_CONDITION;
            snprintf(sub, sizeof(sub), "Func%03u", j + 1), JN_Nested(c, f, sub);
        }
        if (!k && conds) snprintf(name, sizeof(name), "Trig_%s_Conditions", c->var), JN_Test(c, &top, "", name, false);
    }
    snprintf(name, sizeof(name), "Trig_%s_Actions", c->var), JN_Body(c, &top, "", name);
}

void W3_JassGuiEvents(w3JassGui_t const *c) {
    char expr[JN_EXPR], trig[W3_JASS_NAME + 8], path[16];
    snprintf(trig, sizeof(trig), "gg_trg_%s", c->var);
    FOR_LOOP(j, ARRAY_COUNT(c->g->funcs)) {
        wtgFunc_t const *f = &c->g->funcs[j];
        /* the map initialization event registers nothing: RunInitializationTriggers runs its trigger */
        if (f->kind != WTG_EVENT || !f->enabled || !strcmp(f->name, WTG_INIT_EVENT)) continue;
        snprintf(path, sizeof(path), "Func%03u", j + 1), JN_Event(c, f, path, trig, expr, sizeof(expr));
        W3_Line(c->t, c->eol, 1, "call %s", expr);
    }
}

static bool JN_Refuse(jnFit_t const *ft, cstring_t fn, cstring_t what, cstring_t name) {
    return snprintf(ft->why, ft->size, "trigger %s's %s %s%s", ft->trig, fn, what, name), false;
}

static bool JN_FuncFits(jnFit_t *ft, wtgFunc_t const *f, uint32_t len);

/* Whether parameter p of f has a form: set, a known preset, a function where one is called for. */
static bool JN_ParamFits(jnFit_t *ft, wtgFunc_t const *f, wtgParam_t const *p, jnArg_t kind, uint32_t len) {
    if (p->type == WTG_UNSET) return JN_Refuse(ft, f->name, "has an unset parameter", "");
    if (kind == JN_NONE) return JN_Refuse(ft, f->name, "takes a boolexpr World Editor writes in a form not known here", "");
    if (kind != JN_VALUE && ft->index) return JN_Refuse(ft, f->name, "nests a function in an array index", "");
    if (kind != JN_VALUE && (!p->hascall || !p->call)) return JN_Refuse(ft, f->name, "lacks the function of a callback", "");
    if (p->hascall) return p->call ? JN_FuncFits(ft, p->call, len + 3) : JN_Refuse(ft, f->name, "lacks a parameter call", "");
    if (p->type == WTG_FUNCTION) return JN_Refuse(ft, f->name, "lacks a function call", "");
    if (p->type == WTG_PRESET && (!p->value || !Stb_IniCacheFind(ft->data, "TriggerParams", p->value)))
        return JN_Refuse(ft, f->name, "names unknown preset ", p->value ? p->value : "");
    if (p->type != WTG_VARIABLE || !p->array || !p->index) return true;
    ft->index++;
    bool const ok = JN_ParamFits(ft, f, p->index, JN_VALUE, len);
    return ft->index--, ok;
}

/* Whether the writer has World Editor's form for f and everything in it, a plain function's lists included: their
 * statements are not written, the functions nested out of them are. */
static bool JN_FuncFits(jnFit_t *ft, wtgFunc_t const *f, uint32_t len) {
    if (!f->enabled) return true;
    if (len + 8 > JN_PATH) return JN_Refuse(ft, f->name, "is nested deeper than a function's name holds", "");
    FOR_LOOP(i, ARRAY_COUNT(f->params))
        if (!JN_ParamFits(ft, f, &f->params[i], JN_ArgKind(ft->data, f, i), len)) return false;
    FOR_EACH_ARRAY(wtgFunc_t, s, f->subs) if (!JN_FuncFits(ft, s, len + 7)) return false;
    return true;
}

bool W3_JassGuiFits(wtgTrigger_t const *g, stbIniCache_t const *data, char *why, size_t size) {
    jnFit_t ft = { data, g->name, why, size, 0 };
    FOR_EACH_ARRAY(wtgFunc_t, f, g->funcs) if (!JN_FuncFits(&ft, f, 7)) return false;
    return true;
}
