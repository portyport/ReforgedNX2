/*
 * jcheck.c - jass_check (jass_api.h): a script checked as World Editor checks it before it saves, with the VM's own
 * parser (jparser.c) and without running it (docs/editor/script.md). Each source is parsed; a parse error is World
 * Editor's code at its line, and the source declares nothing. Then the declarations go into one table in order, and
 * every name a global's initial value or a function body uses must be declared before it: a type, a global, the
 * function's own argument or local, or a function (the function itself too, so it may call itself). A call passes as
 * many arguments as its function takes.
 * TODO: World Editor also checks types (TYPE_MISMATCH, ARG_TYPE, RETURN_TYPE, EXPR_TYPE), constants (SET_CONST,
 * NON_CONST_CALL, SET_CONST_CALL), arrays (NOT_ARRAY, NOT_ORDINAL) and returns (NEED_RETURN, VOID_RETURN); the parser
 * keeps no type with an expression, so a script with only those errors passes here and fails in the game.
 */
#include "jass.h"
#include "jparser.h"
#include <stdlib.h>

#define JASS_CHECK_SLACK 64 // symbols; the table's room beyond twice the declarations, so a probe ends soon

typedef enum { SYM_TYPE, SYM_GLOBAL, SYM_FUNCTION } jassSymKind_t;

/* One declaration in the table: its name (its token's), what it is and, for a function, how many arguments it takes. */
typedef struct {
    cstring_t name;
    jassSymKind_t kind;
    uint32_t args;
} jassSym_t;

/* The check under way: the table (open addressing, mask + 1 slots), the function whose body is checked (its arguments
 * and locals are names there), the source being checked, and the errors found. */
typedef struct {
    jassSym_t *syms;
    uint32_t mask;
    token_t const *fn;
    uint32_t source, count, max;
    jassCheckError_t *errors;
    jass_t *vm; /* name checks only, with the fixture's previously loaded globals and functions */
} jassCheck_t;

/* The types the language has without a declaration. */
static cstring_t const check_base_types[] = { "integer", "real", "boolean", "string", "handle", "code", "nothing" };

/* World Editor's error for a declaration without its name, by what it declares. */
static jassCheckCode_t const check_unnamed[] = {
    [SYM_TYPE] = JASS_ERR_EXP_TYPE,
    [SYM_GLOBAL] = JASS_ERR_EXP_VAR_NAME,
    [SYM_FUNCTION] = JASS_ERR_EXP_FUNC_NAME,
};

/* Each code's World Editor name: its text is WESTRING_SCRIPTERR_<name> in UI\WorldEditGameStrings.txt. */
static cstring_t const check_names[JASS_ERR_COUNT] = {
    [JASS_ERR_SYNTAX] = "SYNTAX",
    [JASS_ERR_EXP_THEN] = "EXP_THEN",
    [JASS_ERR_EXP_ENDIF] = "EXP_ENDIF",
    [JASS_ERR_EXP_ENDLOOP] = "EXP_ENDLOOP",
    [JASS_ERR_EXP_EXTENDS] = "EXP_EXTENDS",
    [JASS_ERR_EXP_FUNCTION] = "EXP_FUNCTION",
    [JASS_ERR_EXP_STATEMENT] = "EXP_STATEMENT",
    [JASS_ERR_EXP_VAR_NAME] = "EXP_VAR_NAME",
    [JASS_ERR_EXP_FUNC_NAME] = "EXP_FUNC_NAME",
    [JASS_ERR_EXP_TYPE] = "EXP_TYPE",
    [JASS_ERR_UNDECLARED] = "UNDECLARED_IDENTIFIER",
    [JASS_ERR_REDEFINITION] = "REDEFINITION",
    [JASS_ERR_ARG_COUNT] = "ARG_COUNT",
    [JASS_ERR_UNKNOWN] = "UNKNOWN",
};

static uint32_t check_hash(cstring_t name) {
    uint32_t h = 2166136261u; /* FNV-1a */
    for (; *name; name++) h = (h ^ (uint8_t)*name) * 16777619u;
    return h;
}

/* The slot of a name: its declaration, or the empty slot it would take. */
static jassSym_t *check_slot(jassCheck_t const *c, cstring_t name) {
    uint32_t i = check_hash(name) & c->mask;
    while (c->syms[i].name && strcmp(c->syms[i].name, name)) i = (i + 1) & c->mask;
    return &c->syms[i];
}

static void check_error(jassCheck_t *c, jassCheckCode_t code, uint32_t line, cstring_t name) {
    /* The VM tests deliberately exercise runtime argument checks and opaque handle types. */
    if (c->vm && code != JASS_ERR_UNDECLARED && code != JASS_ERR_UNKNOWN) return;
    if (c->count++ >= c->max) return;
    c->errors[c->count - 1] = (jassCheckError_t){ .code = code, .source = c->source, .line = line };
    snprintf(c->errors[c->count - 1].name, JASS_CHECK_NAME, "%s", name ? name : "");
}

static uint32_t check_length(token_t const *list) {
    uint32_t n = 0;
    for (; list; list = list->next) n++;
    return n;
}

/* A declaration joins the table; a name already there is World Editor's REDEFINITION. */
static void check_declare(jassCheck_t *c, token_t const *t, cstring_t name, jassSymKind_t kind) {
    jassSym_t *s = name ? check_slot(c, name) : NULL;
    if (!name) check_error(c, check_unnamed[kind], t->line, NULL);
    else if (s->name) check_error(c, JASS_ERR_REDEFINITION, t->line, name);
    else *s = (jassSym_t){ name, kind, kind == SYM_FUNCTION ? check_length(t->args) : 0 };
}

static void check_type(jassCheck_t *c, token_t const *t, cstring_t name) {
    jassSym_t const *s = name ? check_slot(c, name) : NULL;
    if (!s || !s->name || s->kind != SYM_TYPE) check_error(c, JASS_ERR_EXP_TYPE, t->line, name);
}

/* A variable: an argument or local of the function being checked, which hide a global of the name, or a global. */
static bool check_variable(jassCheck_t const *c, cstring_t name) {
    if (!strcmp(name, "null")) return true;
    for (token_t const *a = c->fn ? c->fn->args : NULL; a; a = a->next)
        if (a->secondary && !strcmp(a->secondary, name)) return true;
    for (token_t const *l = c->fn ? c->fn->body : NULL; l; l = l->next)
        if (l->type == TT_VARDECL && l->secondary && !strcmp(l->secondary, name)) return true;
    jassSym_t const *s = check_slot(c, name);
    return s->name ? s->kind == SYM_GLOBAL : c->vm && jass_hasglobal(c->vm, name);
}

/* A function by name, called with args arguments, or referred to (function Name) when args is NULL. */
static void check_function(jassCheck_t *c, token_t const *t, token_t const *args, bool call) {
    jassSym_t const *s = check_slot(c, t->primary);
    /* A call also accepts the host's registered natives. A code reference needs a script declaration. */
    if (!s->name && c->vm && (jass_hasfunction(c->vm, t->primary) || (call && jass_hasnative(c->vm, t->primary))))
        return;
    if (!s->name || s->kind != SYM_FUNCTION) check_error(c, JASS_ERR_UNDECLARED, t->line, t->primary);
    else if (call && check_length(args) != s->args) check_error(c, JASS_ERR_ARG_COUNT, t->line, t->primary);
}

static void check_value(jassCheck_t *c, token_t const *t);

static void check_list(jassCheck_t *c, token_t const *t) {
    for (; t; t = t->next) check_value(c, t);
}

/* One value and the values in it: a call (an operator is one, named __add ...), a variable, a function reference, an
 * array element and its indices (each further index hangs off the one before as its body). */
static void check_value(jassCheck_t *c, token_t const *t) {
    if (!t) return;
    switch (t->type) {
    case TT_CALL:
        if (strncmp(t->primary, "__", 2)) check_function(c, t, t->args, true);
        check_list(c, t->args);
        break;
    case TT_LOGIC: check_list(c, t->args); break;
    case TT_IDENTIFIER:
        if (t->flags & TF_FUNCTION) check_function(c, t, NULL, false);
        else if (!check_variable(c, t->primary)) check_error(c, JASS_ERR_UNDECLARED, t->line, t->primary);
        break;
    case TT_ARRAYACCESS:
        if (!check_variable(c, t->primary)) check_error(c, JASS_ERR_UNDECLARED, t->line, t->primary);
        for (token_t const *a = t; a; a = a->body) check_value(c, a->index);
        break;
    default: break;
    }
}

/* A function body's statements; an if's else and elseif blocks hang off it, each as an if of its own. */
static void check_block(jassCheck_t *c, token_t const *t) {
    for (; t; t = t->next) switch (t->type) {
    case TT_SET:
        if (!t->secondary) check_error(c, JASS_ERR_EXP_VAR_NAME, t->line, NULL);
        else if (!check_variable(c, t->secondary)) check_error(c, JASS_ERR_UNDECLARED, t->line, t->secondary);
        check_value(c, t->index), check_value(c, t->init);
        break;
    case TT_VARDECL:
        check_type(c, t, t->primary), check_value(c, t->init);
        if (!t->secondary) check_error(c, JASS_ERR_EXP_VAR_NAME, t->line, NULL);
        break;
    case TT_IF:
    case TT_ELSE: check_value(c, t->condition), check_block(c, t->body), check_block(c, t->elseblock); break;
    case TT_LOOP: check_block(c, t->body); break;
    case TT_EXITWHEN: check_value(c, t->condition); break;
    case TT_RETURN: check_value(c, t->body); break;
    default: check_value(c, t); break;
    }
}

/* A parsed source's declarations in order: a type after its parent, a global after its initial value, a function
 * before its body. */
static void check_program(jassCheck_t *c, token_t const *program) {
    for (token_t const *t = program; t; t = t->next) switch (t->type) {
    case TT_TYPEDEF: check_type(c, t, t->secondary), check_declare(c, t, t->primary, SYM_TYPE); break;
    case TT_GLOBAL:
        check_type(c, t, t->primary), check_value(c, t->init), check_declare(c, t, t->secondary, SYM_GLOBAL);
        break;
    case TT_FUNCTION:
        check_declare(c, t, t->primary, SYM_FUNCTION);
        for (token_t const *a = t->args; a; a = a->next) check_type(c, a, a->primary);
        if (t->secondary) check_type(c, t, t->secondary);
        c->fn = t, check_block(c, t->body), c->fn = NULL;
        break;
    default: break;
    }
}

/* Keep enough empty slots that a probe always terminates, even for an empty source. */
static void check_table(jassCheck_t *c, uint32_t decls) {
    uint32_t size = 1;
    while (size < 2 * decls + JASS_CHECK_SLACK) size <<= 1;
    c->mask = size - 1;
    c->syms = calloc(size, sizeof(*c->syms));
}

/* Check the already parsed map in declaration order. The VM has the exact base scripts, including any
 * missing-only additions, so there is no need to parse the libraries again for each test. */
bool jass_checknames(jass_t *vm, token_t const *program, jassCheckError_t *error) {
    jassCheck_t c = { .vm = vm, .errors = error, .max = 1 };
    check_table(&c, check_length(program));
    if (!c.syms) check_error(&c, JASS_ERR_UNKNOWN, 0, NULL);
    else check_program(&c, program);
    free(c.syms);
    return !c.count;
}

/* One source parsed as the VM parses it; NULL, with World Editor's code and line in err, when it does not parse. */
static token_t *check_parse(jassSource_t const *src, jassParseError_t *err) {
    string_t buf = malloc((size_t)src->size + 1);
    if (!buf) return fprintf(stderr, "jass_check: out of memory for a %u-byte script\n", src->size), NULL;
    memcpy(buf, src->text, src->size), buf[src->size] = '\0';
    jass_cleansource(buf);
    wordExtractor_t parser = MAKE(wordExtractor_t, .buffer = buf, .start = buf, .delimiters = JASS_DELIMITERS);
    token_t *program = JASS_ParseTokens(&parser);
    *err = parser.error ? jass_parse_error : (jassParseError_t){ JASS_ERR_COUNT, 0 };
    free(buf);
    return program;
}

uint32_t jass_check(jassSource_t const *sources, uint32_t count, jassCheckError_t *errors, uint32_t max) {
    token_t **programs = calloc(count ? count : 1, sizeof(*programs));
    jassParseError_t *parse = calloc(count ? count : 1, sizeof(*parse));
    uint32_t const bases = sizeof(check_base_types) / sizeof(*check_base_types);
    uint32_t decls = bases;
    jassCheck_t c = { .errors = errors, .max = max };
    FOR_LOOP(i, programs && parse ? count : 0) decls += check_length(programs[i] = check_parse(&sources[i], &parse[i]));
    if (programs && parse) check_table(&c, decls);
    if (!c.syms) fprintf(stderr, "jass_check: out of memory for %u declarations\n", decls);
    if (!c.syms) check_error(&c, JASS_ERR_UNKNOWN, 0, NULL); /* a check that could not run never passes */
    FOR_LOOP(i, c.syms ? bases : 0) *check_slot(&c, check_base_types[i]) = (jassSym_t){ check_base_types[i], SYM_TYPE };
    FOR_LOOP(i, c.syms ? count : 0) {
        c.source = i;
        if (parse[i].code != JASS_ERR_COUNT) check_error(&c, (jassCheckCode_t)parse[i].code, parse[i].line, NULL);
        else check_program(&c, programs[i]);
    }
    FOR_LOOP(i, programs ? count : 0) JASS_FreeTokens(programs[i]);
    free(programs), free(parse), free(c.syms);
    return c.count;
}

cstring_t jass_checkname(jassCheckCode_t code) { return code < JASS_ERR_COUNT ? check_names[code] : NULL; }
