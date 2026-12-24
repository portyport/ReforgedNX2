/* lua_jass.c: a JASS script (Blizzard.j) rewritten as Lua. A Lua map replaces Blizzard.j functions through _G, walks
 * them with `next`, and waits inside them (PolledWait), which works by itself once they are Lua functions. The JASS
 * parser reads the script; every statement goes on the line it had, so an error names the line of the .j file. */

#include "lua_local.h"

#include <stdlib.h>

#define BZ_LUA_JASS_LOCALS 256 // names; parameters and locals of one function, Lua itself has room for 200
#define BZ_LUA_JASS_BUFFER 65536 // bytes; first size of the text, which then doubles

typedef struct { cstring_t name; JASSTYPEID kind; } luaLocal_t;

typedef struct {
    luaVm_t *vm;
    lua_State *L;
    int declared; /* stack index of vm->declared */
    string_t source, text;
    token_t *program;
    size_t length, size;
    uint32_t line;
    luaLocal_t locals[BZ_LUA_JASS_LOCALS];
    uint32_t num_locals;
    bool missing;
} luaWriter_t;

/* =========================================================================
 * Text
 * ========================================================================= */

static void write_bytes(luaWriter_t *w, cstring_t bytes, size_t count) {
    if (w->length + count + 1 > w->size) {
        w->size = MAX(w->size * 2, w->length + count + BZ_LUA_JASS_BUFFER);
        string_t const larger = jass_alloc((long)w->size);
        if (w->length) memcpy(larger, w->text, w->length);
        SAFE_DELETE(w->text, jass_free);
        w->text = larger;
    }
    memcpy(w->text + w->length, bytes, count);
    w->length += count;
    w->text[w->length] = '\0';
}

static void write_text(luaWriter_t *w, cstring_t text) { write_bytes(w, text, strlen(text)); }

static void write_line(luaWriter_t *w, uint32_t line) {
    for (; w->line < line; w->line++) write_bytes(w, "\n", 1);
    write_bytes(w, " ", 1);
}

/* JASS lets a script name a parameter `end`. */
static void write_name(luaWriter_t *w, cstring_t name) {
    static cstring_t const reserved[] = { "break", "do", "end", "for", "goto", "in", "nil", "repeat", "until", "while" };
    write_text(w, name);
    FOR_LOOP(i, sizeof(reserved) / sizeof(*reserved)) if (!strcmp(name, reserved[i])) write_text(w, "_");
}

static void write_string(luaWriter_t *w, cstring_t text) {
    char code[8]; // bytes; "\ddd"
    write_text(w, "\"");
    for (; *text; text++) {
        uint8_t const c = (uint8_t)*text;
        if (c >= ' ' && c != '"' && c != '\\') { write_bytes(w, text, 1); continue; }
        snprintf(code, sizeof(code), "\\%03u", c);
        write_text(w, code);
    }
    write_text(w, "\"");
}

/* =========================================================================
 * Types
 * ========================================================================= */

static JASSTYPEID type_kind(luaWriter_t const *w, cstring_t name) {
    jassVar_t const typed = { .type = name ? jass_findtype(w->vm->root, name) : NULL };
    return jass_getvarbasetype(&typed);
}

/* What the scripts so far declared `name` as: a variable's type or a function's answer. -1: nothing. */
static int declared_kind(luaWriter_t *w, cstring_t name) {
    int kind = -1;
    lua_pushstring(w->L, name);
    if (lua_rawget(w->L, w->declared) == LUA_TNUMBER) kind = (int)lua_tointeger(w->L, -1);
    lua_pop(w->L, 1);
    return kind;
}

static void declare(luaWriter_t *w, cstring_t name, JASSTYPEID kind) {
    lua_pushstring(w->L, name);
    lua_pushinteger(w->L, kind);
    lua_rawset(w->L, w->declared);
}

static JASSTYPEID name_kind(luaWriter_t *w, cstring_t name) {
    for (uint32_t i = w->num_locals; i--;) if (!strcmp(w->locals[i].name, name)) return w->locals[i].kind;
    int const kind = declared_kind(w, name);
    return kind < 0 ? jasstype_handle : (JASSTYPEID)kind;
}

static void add_local(luaWriter_t *w, token_t const *token) {
    if (w->num_locals == BZ_LUA_JASS_LOCALS) luaL_error(w->L, "too many locals at line %d", (int)token->line);
    w->locals[w->num_locals++] = (luaLocal_t){ token->secondary, type_kind(w, token->primary) };
}

/* A JASS variable starts at its type's zero. */
static cstring_t kind_zero(JASSTYPEID kind) {
    switch (kind) {
        case jasstype_integer: return "0";
        case jasstype_real: return "0.0";
        case jasstype_boolean: return "false";
        default: return "nil";
    }
}

/* =========================================================================
 * Expressions
 * ========================================================================= */

static JASSTYPEID write_expression(luaWriter_t *w, token_t const *token);

static struct { cstring_t name, text; bool compares; } const operators[] = {
    { "__add", " + ", false }, { "__sub", " - ", false }, { "__mul", " * ", false }, { "__div", " / ", false },
    { "__mod", " % ", false }, { "__and", " and ", true }, { "__or", " or ", true }, { "__eq", " == ", true },
    { "__ne", " ~= ", true }, { "__lt", " < ", true }, { "__le", " <= ", true }, { "__gt", " > ", true },
    { "__ge", " >= ", true },
};

static void insert_text(luaWriter_t *w, size_t at, cstring_t text) {
    size_t const count = strlen(text), length = w->length;
    write_text(w, text); /* makes the room */
    memmove(w->text + at + count, w->text + at, length - at);
    memcpy(w->text + at, text, count);
}

static JASSTYPEID write_operator(luaWriter_t *w, token_t const *token, uint32_t index) {
    token_t const *const a = token->args, *const b = a ? a->next : NULL;
    if (!b) luaL_error(w->L, "operator without two values at line %d", (int)token->line);
    /* What the operator means depends on both values, so its text goes between them when they are written. */
    size_t const start = w->length;
    JASSTYPEID const left = write_expression(w, a);
    size_t const middle = w->length;
    JASSTYPEID const right = write_expression(w, b);
    bool const joins = !strcmp(token->primary, "__add") && (left == jasstype_string || right == jasstype_string);
    bool const divides = !strcmp(token->primary, "__div") && left == jasstype_integer && right == jasstype_integer;
    write_text(w, ")");
    insert_text(w, middle, joins || divides ? ", " : operators[index].text);
    insert_text(w, start, joins ? "__cat(" : divides ? "__div(" : "(");
    if (operators[index].compares) return jasstype_boolean;
    if (joins) return jasstype_string;
    return left == jasstype_integer && right == jasstype_integer ? jasstype_integer : jasstype_real;
}

static JASSTYPEID write_call(luaWriter_t *w, token_t const *token) {
    FOR_LOOP(i, sizeof(operators) / sizeof(*operators))
        if (!strcmp(token->primary, operators[i].name)) return write_operator(w, token, i);
    bool const negates = !strcmp(token->primary, "__unm");
    if (negates || !strcmp(token->primary, "__not")) {
        write_text(w, negates ? "(-" : "(not ");
        JASSTYPEID const kind = write_expression(w, token->args);
        write_text(w, ")");
        return negates ? kind : jasstype_boolean;
    }
    write_name(w, token->primary);
    write_text(w, "(");
    FOR_EACH_LIST(token_t const, arg, token->args) {
        write_expression(w, arg);
        if (arg->next) write_text(w, ", ");
    }
    write_text(w, ")");
    return name_kind(w, token->primary);
}

static JASSTYPEID write_integer(luaWriter_t *w, uint32_t value) {
    char text[16]; // bytes; a 32-bit integer
    snprintf(text, sizeof(text), (int32_t)value < 0 ? "(%d)" : "%d", (int)(int32_t)value);
    write_text(w, text);
    return jasstype_integer;
}

static JASSTYPEID write_expression(luaWriter_t *w, token_t const *token) {
    if (!token) luaL_error(w->L, "value expected near line %d", (int)w->line);
    switch (token->type) {
        case TT_INTEGER: {
            bool const hex = *token->primary == '$';
            return write_integer(w, (uint32_t)strtoll(token->primary + hex, NULL, hex ? 16 : 0));
        }
        case TT_FOURCC: {
            uint32_t value = 0;
            for (size_t i = 0; i < 4 && token->primary[i]; i++) value = (value << 8) | (uint8_t)token->primary[i];
            return write_integer(w, value);
        }
        case TT_REAL: write_text(w, token->primary); return jasstype_real;
        case TT_STRING: write_string(w, token->primary); return jasstype_string;
        case TT_BOOLEAN: write_text(w, token->primary); return jasstype_boolean;
        case TT_IDENTIFIER:
            if (!strcmp(token->primary, "null")) { write_text(w, "nil"); return jasstype_handle; }
            write_name(w, token->primary);
            return token->flags & TF_FUNCTION ? jasstype_code : name_kind(w, token->primary);
        case TT_ARRAYACCESS:
            write_name(w, token->primary);
            for (token_t const *access = token; access; access = access->body) {
                write_text(w, "[");
                write_expression(w, access->index);
                write_text(w, "]");
            }
            return name_kind(w, token->primary);
        case TT_CALL:
        case TT_LOGIC: return write_call(w, token);
        default: luaL_error(w->L, "value expected at line %d", (int)token->line);
    }
    return jasstype_handle;
}

/* =========================================================================
 * Statements
 * ========================================================================= */

/* `= value` of a declaration, or the zero of its type. */
static void write_initial(luaWriter_t *w, token_t const *token) {
    JASSTYPEID const kind = type_kind(w, token->primary);
    write_text(w, " = ");
    if (token->flags & TF_ARRAY) {
        write_text(w, "__array(");
        write_text(w, kind_zero(kind));
        write_text(w, ")");
    } else if (!token->init) write_text(w, kind_zero(kind));
    else {
        JASSTYPEID const got = write_expression(w, token->init);
        if (kind == jasstype_real && got == jasstype_integer && token->init->type == TT_INTEGER) write_text(w, ".0");
    }
}

static void write_statements(luaWriter_t *w, token_t const *token);

static void write_if(luaWriter_t *w, token_t const *token) {
    for (token_t const *branch = token; branch; branch = branch->elseblock) {
        if (branch != token) write_line(w, branch->line);
        write_text(w, branch == token ? "if " : branch->condition ? "elseif " : "else ");
        if (branch->condition) {
            write_expression(w, branch->condition);
            write_text(w, " then");
        }
        write_statements(w, branch->body);
    }
    write_text(w, " end");
}

static void write_statement(luaWriter_t *w, token_t const *token) {
    write_line(w, token->line);
    switch (token->type) {
        case TT_CALL: write_expression(w, token); break;
        case TT_IF: write_if(w, token); break;
        case TT_VARDECL:
            write_text(w, "local ");
            write_name(w, token->secondary);
            write_initial(w, token);
            add_local(w, token);
            break;
        case TT_SET:
            write_name(w, token->secondary);
            if (token->index) {
                write_text(w, "[");
                write_expression(w, token->index);
                write_text(w, "]");
            }
            write_text(w, " = ");
            write_expression(w, token->init);
            break;
        case TT_LOOP:
            write_text(w, "while true do");
            write_statements(w, token->body);
            write_text(w, " end");
            break;
        case TT_EXITWHEN:
            write_text(w, "if ");
            write_expression(w, token->condition);
            write_text(w, " then break end");
            break;
        case TT_RETURN: /* Lua takes a return only at the end of a block, JASS anywhere */
            write_text(w, "do return ");
            if (token->body) write_expression(w, token->body);
            write_text(w, " end");
            break;
        default: luaL_error(w->L, "statement expected at line %d", (int)token->line);
    }
}

static void write_statements(luaWriter_t *w, token_t const *token) {
    luaL_checkstack(w->L, 4, "blocks nested too deep");
    FOR_EACH_LIST(token_t const, statement, token)
        if (!(statement->flags & TF_DEBUG)) write_statement(w, statement); /* a release game leaves `debug` lines out */
}

static void write_function(luaWriter_t *w, token_t const *token) {
    w->num_locals = 0;
    write_line(w, token->line);
    write_text(w, "function ");
    write_name(w, token->primary);
    write_text(w, "(");
    FOR_EACH_LIST(token_t const, arg, token->args) {
        write_name(w, arg->secondary);
        if (arg->next) write_text(w, ", ");
        add_local(w, arg);
    }
    write_text(w, ")");
    declare(w, token->primary, type_kind(w, token->secondary));
    write_statements(w, token->body);
    write_text(w, " end");
    w->num_locals = 0;
}

static int write_program(lua_State *L) {
    luaWriter_t *const w = lua_touserdata(L, 1);
    w->L = L, w->line = 1;
    lua_rawgeti(L, LUA_REGISTRYINDEX, w->vm->declared);
    w->declared = lua_gettop(L);
    write_text(w, "local __cat, __div, __array = ...");
    FOR_EACH_LIST(token_t const, token, w->program) {
        cstring_t const name = token->type == TT_GLOBAL ? token->secondary : token->primary;
        if (token->type != TT_GLOBAL && token->type != TT_FUNCTION) continue; /* types mean nothing to Lua */
        if (w->missing && declared_kind(w, name) >= 0) continue;
        if (token->flags & TF_NATIVE) luaL_error(L, "native %s declared outside common.j", name);
        if (token->type == TT_FUNCTION) { write_function(w, token); continue; }
        write_line(w, token->line);
        write_name(w, name);
        write_initial(w, token);
        declare(w, name, type_kind(w, token->primary));
    }
    write_text(w, "\n");
    return 0;
}

string_t lua_from_jass(luaVm_t *vm, cstring_t source, bool missing) {
    luaWriter_t *const w = jass_alloc(sizeof(*w));
    size_t const size = strlen(source) + 1;
    *w = (luaWriter_t){ .vm = vm, .missing = missing, .source = jass_alloc((long)size) };
    memcpy(w->source, source, size);
    jass_cleansource(w->source);
    wordExtractor_t parser = { .buffer = w->source, .start = w->source, .delimiters = JASS_DELIMITERS };
    w->program = JASS_ParseTokens(&parser);
    if (parser.error) jass_guesterror(vm->root, "parse error", false);
    else if (!lua_protect(vm, vm->root, write_program, w)) SAFE_DELETE(w->text, jass_free);
    string_t const text = w->text;
    JASS_FreeTokens(w->program);
    jass_free(w->source);
    jass_free(w);
    return text;
}
