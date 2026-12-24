/* jsave.c: what a save calls the functions that triggers, timers, handles and threads hold. A JASS function goes by its
 * name, a function of a Lua map script by its number (`=12`), and what And, Or and Not made by its operator and the
 * names of its operands: `&IsHero;!IsDead;;`. */

#include "jstate.h"

#include <stdlib.h>

#define BZ_JASS_SAVED_DEPTH 200u // And, Or and Not in each other; bounds the recursion, evaluation has its own limit
#define BZ_JASS_SAVED_LENGTH (1u << 19) // bytes; And(b, b) over and over doubles the name each time

typedef struct {
    string_t text; /* NULL: only the length counts */
    size_t length;
} jassSavedName_t;

static void saved_name_add(jassSavedName_t *name, cstring_t text) {
    size_t const length = strlen(text);
    if (name->text) memcpy(name->text + name->length, text, length + 1);
    name->length += length;
}

static bool saved_name_put(jass_t *root, jassSavedName_t *name, jassFunc_t const *func, uint32_t depth) {
    jassFunc_t const *parts[2] = { NULL, NULL };
    char number[16];
    if (!func) return true;
    if (depth > BZ_JASS_SAVED_DEPTH || name->length > BZ_JASS_SAVED_LENGTH) {
        fprintf(stderr, "JASS snapshot: too many boolexprs in each other\n");
        return false;
    }
    cstring_t const op = jass_boolexprparts(func, parts);
    if (!op && func->step) {
        snprintf(number, sizeof(number), "=%u", (unsigned)root->guest.Number(func));
        saved_name_add(name, number);
        return true;
    }
    if (!op) { saved_name_add(name, func->name); return true; }
    saved_name_add(name, op);
    FOR_LOOP(i, *op == '!' ? 1 : 2) {
        if (!saved_name_put(root, name, parts[i], depth + 1)) return false;
        saved_name_add(name, ";");
    }
    return true;
}

string_t jass_savedname(jass_t *j, jassFunc_t const *func) {
    jass_t *const root = jass_getroot(j);
    jassSavedName_t name = { 0 };
    if (!func || !saved_name_put(root, &name, func, 0) || !(name.text = jass_alloc((long)name.length + 1))) return NULL;
    name.length = 0, name.text[0] = '\0';
    saved_name_put(root, &name, func, 0);
    return name.text;
}

/* The function whose name begins at `*at`, which goes on past it. False for a name that is none. An operand may be
 * null, as And(null, null) has it. */
static bool saved_name_get(jass_t *root, cstring_t *at, uint32_t depth, jassFunc_t const **func) {
    char name[256]; // bytes; longer than any identifier the parser takes
    char const op = **at;
    *func = NULL;
    if (depth > BZ_JASS_SAVED_DEPTH) return false;
    if (op == '&' || op == '|' || op == '!') {
        jassFunc_t const *parts[2] = { NULL, NULL };
        (*at)++;
        FOR_LOOP(i, op == '!' ? 1 : 2) {
            if (!saved_name_get(root, at, depth + 1, parts + i) || **at != ';') return false;
            (*at)++;
        }
        return (*func = jass_makeboolexpr(op, parts[0], parts[1])) != NULL;
    }
    size_t const length = strcspn(*at, ";");
    if (!length) return depth > 0;
    if (length >= sizeof(name)) return false;
    memcpy(name, *at, length);
    name[length] = '\0';
    *at += length;
    if (op != '=') return (*func = jass_snapshot_function(root, name)) != NULL;
    char *end;
    unsigned long const number = strtoul(name + 1, &end, 10); // decimal
    if (!root->guest.state || !name[1] || *end || number > UINT32_MAX) return false;
    return (*func = root->guest.ByNumber(root->guest.state, (uint32_t)number)) != NULL;
}

jassFunc_t const *jass_savedfunction(jass_t *j, cstring_t name) {
    jassFunc_t const *func;
    if (!name || !*name) return NULL;
    return saved_name_get(jass_getroot(j), &name, 0, &func) && !*name ? func : NULL;
}

bool jass_beginload(jass_t *j) {
    jass_t *const root = jass_getroot(j);
    return !root->guest.state || root->guest.Begin(root->guest.state);
}
