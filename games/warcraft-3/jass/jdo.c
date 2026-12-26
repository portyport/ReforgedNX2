/* jdo.c — JASS VM execution engine, public C API, and coroutine scheduler.
 *
 * Mirrors the combined role of Lua's ldo.c (execution/coroutines) and
 * lapi.c (stack API).  Internal struct definitions live in jstate.h.
 */

#include "game/g_local.h"
#include "jass.h"
#include "jstate.h"
#include "jvm.h"
#include "jparser.h"


#define JASS_CONSTANT  "constant"
#define JASS_ARRAY     "array"
#define JASS_NULL      "null"
#define JASS_FALSE     "false"
#define JASS_TRUE      "true"
#define JASS_UNM       "-"
#define JASS_COMMA     ","
#define JASS_OPERATOR(NAME) { #NAME, NAME }
#define INF_LOOP_PROTECTION 300000 // iterations per loop without a scheduler break; bounds runaway map scripts
#define BZ_JASS_OP_LIMIT 3000000u // first blocked operation per thread slice, measured by vm-batch.j
#define BZ_JASS_SNAPSHOT_VERSION 23 // format version; v12 per-player values (lanes), v13 the return-bug handle id table,
                                    // v14 28 lanes (MAX_PLAYERS of 1.29's layout, was 16), v15 contexts keep
                                    // eventAmount (fractional GetEventDamage, #1663), v16 marks unassigned locals (#1921),
                                    // v17 preserves public ids and retired handle identities (#1917),
                                    // v18 extends unified consecutive public ids across all agent families (#1917),
                                    // v19 numbers players, trackables, unit pools and defeat conditions (#2897),
                                    // v20 a number's owner (jassNumber_t.life) and the numbers threads hold (#2897),
                                    // v21 the hashtables' contents (jtable.c), and the type of an object without a
                                    // number in a variable of a wider type,
                                    // v22 the names of jsave.c and the state of a Lua map script,
                                    // v23 an object without the zeros at its end
#define BZ_JASS_SNAPSHOT_PERPLAYER 2 // tag; writevar "present" of a per-player value, one value per lane follows
#define BZ_JASS_SNAPSHOT_UNINITIALIZED 3 // tag; an unassigned local, with no payload
#define BZ_JASS_SNAPSHOT_MAX_COUNT (1u << 20) // records; bounds allocations and list walks from corrupt snapshots
#define BZ_JASS_SNAPSHOT_MAX_STRING (1u << 20) // bytes; bounds strings from corrupt snapshots
#define BZ_JASS_SNAPSHOT_MAX_OWNED (16u << 20) // bytes; the same for a handle's own data, of which a game cache is the largest
#define BZ_JASS_SNAPSHOT_OBJECT_ROOM 4096u // bytes; more than any VM-owned object takes, the largest being an item pool
#define BZ_JASS_SNAPSHOT_CHAINS 4096u // chains; keep the VM-owned objects a load has read by id, a few in each
#define BZ_JASS_NATIVE_DEPTH_LIMIT 256u
_Static_assert(BZ_JASS_LANES < 32, "lane masks are uint32_t");

typedef struct {
    trigger_t *trigger;
    edict_t *unit;
    edict_t *source;
    edict_t *sold_unit;
    uint32_t sold_unit_spawn_time;
    int32_t value;
    float amount;
    int32_t event_type;
    uint32_t dialog_id, dialog_button_id;
    player_t *event_player;
    vec2_t const *point;
    bool has_point;
    bool is_attack;
    handle_t timer;
    handle_t region;
    bool timer_pending;
    cstring_t chat_string;
    cstring_t chat_matched;
} jassTriggerContextParams_t;

/* One code function the engine evaluates on its caller's state (jass_evaluatecode): a trigger condition, a unit or
 * force filter, an AI callback. What it runs with, and what it answered. */
typedef struct {
    jassContext_t context; /* its event context: the caller's, with the evaluation's trigger, unit or player */
    edict_t *unit;         /* currentunit while it runs */
    JASSTYPEID type;       /* jasstype_boolean (any value, read for its truth) or jasstype_integer */
    int32_t value;         /* what it returned, when jass_evaluatecode says it returned a `type` */
} jassEvaluation_t;

/* One `set` (or a declaration's initializer): where the value goes and whether a player's context writes only
 * that player's lane (jass_assign). name is set for globals, for the VariableChanged hook. */
typedef struct {
    jassVar_t *dest;
    token_t const *init;
    cstring_t name, op;
    bool lanewrite;
} jassAssign_t;

/* Name the native and the innermost script function (a synchronous call, else the thread's); the bare type left
 * map errors untraceable. "?" for the native means the VM itself checked the value, for example an array index. */
#define assert_type(var, type) do { \
    if (!jass_checktype(var, type)) { \
        char assert_message[200]; \
        jass_t *const assert_root = jass_root(j); \
        cstring_t const native = assert_root->calling_native; \
        snprintf(assert_message, sizeof(assert_message), "invalid native argument: expected " #type " (%s in %s)", \
                 native ? native : "?", assert_root->calling_function ? jass_functionname(assert_root->calling_function) \
                                                                       : jass_currentfunctionname(j)); \
        jass_rterror(j, assert_message); \
    } \
} while (0)
/* Name the innermost script function like assert_type: a map's spinning loop is otherwise untraceable. */
#define jass_looplimit(j) do { \
    char loop_message[200]; \
    jass_t *const loop_root = jass_root(j); \
    snprintf(loop_message, sizeof(loop_message), "loop iteration limit reached in %s; thread ended like retail's op limit", \
             loop_root->calling_function ? jass_functionname(loop_root->calling_function) : jass_currentfunctionname(j)); \
    jass_rterror(j, loop_message); \
} while (0)
#define JASSALLOC(type) jass_alloc(sizeof(type))

static void jass_deletedict(jassdict_t *dict);
static void jass_deletelocals(jassdict_t *locals);

#define JASS_ADD_STACK(j, VAR, TYPE) \
jassVar_t *VAR = jass_stack_push(j); \
VAR->type = &jass_types[TYPE];

static void jass_store_value(jassVar_t *var, void const *value, uint32_t size) {
    jass_setnull(var);
    if (!value) {
        return;
    }
    var->value = jass_alloc(size);
    memcpy(var->value, value, size);
}

/* Integers compare exactly: rawcodes exceed the 24-bit float mantissa, so 'A000' < 'A001'
 * is false when both are converted to float. */
#define JASS_CMPOP(NAME, OP) \
uint32_t NAME(jass_t *j) { \
    if (jass_gettype(j, 1) == jasstype_integer && jass_gettype(j, 2) == jasstype_integer) { \
        return jass_pushboolean(j, jass_checkinteger(j, 1) OP jass_checkinteger(j, 2)); \
    } \
    return jass_pushboolean(j, jass_checknumber(j, 1) OP jass_checknumber(j, 2)); \
}

#ifdef TOKENFUNC
#undef TOKENFUNC
#endif
#ifdef TOKENEVAL
#undef TOKENEVAL
#endif
#define TOKENFUNC(NAME) void eval_##NAME(jass_t *j, token_t const *token)
#define TOKENEVAL(NAME) { #NAME, TT_##NAME, eval_##NAME }

player_t *currentplayer = NULL;
edict_t *currentunit = NULL;
edict_t *currentenumunit = NULL;
player_t *currentenumplayer = NULL;
static handle_t currenttimer = NULL;

cstring_t keywords[] = {
    "elseif", "else", "endif", "set", "endfunction", "local", "then", NULL
};

jassHost_t jass_host;

/* jass_profile's running total: how deep the VM is in timed calls (only the outermost one reads the clock), when it
 * entered, and the milliseconds summed since the last jass_profile. Shared by every VM state; the game runs one. */
static struct {
    bool on;
    uint32_t depth;
    double start, total;
} jass_busy;

typedef struct {
    cstring_t delimiters;
    token_t * (*parse)(wordExtractor_t *p);
} jassSyntax_t;


static const jassSyntax_t jass_syntax[] = {
    [JASS_MODE_JASS] = { JASS_DELIMITERS, JASS_ParseTokens },
    [JASS_MODE_JASS_MISSING] = { JASS_DELIMITERS, JASS_ParseTokens },
    [JASS_MODE_CHECK_NAMES] = { JASS_DELIMITERS, JASS_ParseTokens },
    [JASS_MODE_AI] = { JASS_DELIMITERS, JASS_ParseTokens },
    [JASS_MODE_AI_RESTORE] = { JASS_DELIMITERS, JASS_ParseTokens },
};


/* =========================================================================
 * Primitive type table (indexed by JASSTYPEID)
 * ========================================================================= */

jassType_t jass_types[] = {
    { NULL, NULL, "integer" },
    { NULL, NULL, "real" },
    { NULL, NULL, "string" },
    { NULL, NULL, "boolean" },
    { NULL, NULL, "code" },
    { NULL, NULL, "handle" },
    { NULL, NULL, "cfunction" },
};

/* =========================================================================
 * Forward declarations
 * ========================================================================= */

static void jass_missingcall(jass_t *j, cstring_t name, bool native);
static jassVar_t *jass_topvalue(jass_t *j);
static uint32_t jass_dotoken(jass_t *j, token_t const *token);
static jassFunc_t const *find_function(jass_t const *j, cstring_t name);
static jassFunc_t const *jass_entry(jass_t *j, cstring_t name);
static jassVar_t *find_global(jass_t const *j, cstring_t name);
static void eval_SINGLETOKEN(jass_t *j, token_t const *token);
static void eval_VARDECL(jass_t *j, token_t const *token);
static void eval_TOKENS(jass_t *j, token_t const *token);
void jass_setreturn(jass_t *j);
static void jass_doreturn(jass_t *j, token_t const *body, jassFunc_t const *func);
bool jass_mustreturn(jass_t *j);
static uint32_t jass_popmask(jass_t *j);
static uint32_t jass_truthmask(jassVar_t const *var);
static void jass_runperplayerif(jass_t *j, token_t const *branch, uint32_t mask);
static jassType_t const *get_base_type(jassType_t const *type);
static jassVar_t *ensure_array_value(jass_t *j, jassVar_t *dest, uint32_t index);
static float jass_numbervalue(jassVar_t const *var);
static void jass_unwindeval(jass_t *j, uint32_t depth);
static void jass_freeeval(jass_t *j);
static uint32_t jass_execute_function(jass_t *j, uint32_t args, jassFunc_t const *func);
static uint32_t jass_native_call(jass_t *j, uint32_t args);

static uint32_t jass_finishcall(jass_t *j, uint32_t base, uint32_t previous, uint32_t ret) {
    uint32_t const first = j->num_stack - ret;
    for (uint32_t i = base; i < first; i++) jass_setnull(jass_slot(j, i));
    if (first != base) FOR_LOOP(i, ret) *jass_slot(j, base + i) = *jass_slot(j, first + i);
    j->num_stack = base + ret;
    j->stack_base = previous;
    return ret;
}

/* =========================================================================
 * Host interface
 * ========================================================================= */

static bool jass_atob(cstring_t str) {
    return !strcmp(str, "true");
}

static void jass_default_error(cstring_t message) { fprintf(stderr, "JASS runtime error: %s\n", message); }

void jass_sethost(jassHost_t const *host) {
    jass_host = *host;
    if (!jass_host.RuntimeError) jass_host.RuntimeError = jass_default_error;
}

handle_t jass_alloc(long size) {
    return jass_host.MemAlloc(size);
}

void jass_free(handle_t ptr) {
    jass_host.MemFree(ptr);
}

static uint32_t jass_gettime(void) {
    return jass_host.GetTime ? jass_host.GetTime() : 0;
}

/* Bracket a call that runs script code; nested brackets (a ForGroup callback inside an action) count once. */
static void jass_busyenter(void) {
    if (jass_busy.depth++ == 0 && jass_busy.on) jass_busy.start = jass_host.Clock();
}

static void jass_busyleave(void) {
    if (--jass_busy.depth == 0 && jass_busy.on) jass_busy.total += jass_host.Clock() - jass_busy.start;
}

double jass_profile(bool on) {
    double const total = jass_busy.total;
    jass_busy.total = 0;
    /* Switch only between outermost calls, so an enter and its leave always agree on whether the clock was read. */
    if (!jass_busy.depth) jass_busy.on = on && jass_host.Clock;
    return total;
}

static uint32_t jass_hostserial(handle_t value, cstring_t type) {
    return value && jass_host.HandleSerial ? jass_host.HandleSerial(value, type) : 0;
}

/* A handle whose host object ended: its storage holds another lifetime now (a removed unit's edict given to the next
 * unit). 1.29.2 keeps such a handle naming the removed object, on which natives do nothing; the raw pointer alone
 * named the newcomer, and Footmen Frenzy's periodic RemoveUnit of a defeated team's shops removed whatever took
 * their slots. */
bool jass_handleended(jassVar_t const *var) {
    return var->ref && var->ref->serial && jass_hostserial(var->value, var->ref->type ? var->ref->type->name : NULL) != var->ref->serial;
}

static player_t *jass_getplayerbyindex(uint32_t number) {
    return jass_host.GetPlayerByNumber ? jass_host.GetPlayerByNumber(number) : NULL;
}

/* Enter lane k's context. False for a lane the host gives no player (a classic map's engine players 12-23 have no
 * machine): it runs no per-player code and agrees with every value. Without a host every lane counts. */
static bool jass_enterlane(uint32_t k) {
    return (currentplayer = jass_getplayerbyindex(k)) || !jass_host.GetPlayerByNumber;
}

static bool jass_lanelive(uint32_t k) { return !jass_host.GetPlayerByNumber || jass_getplayerbyindex(k); }

/* Lane of the player whose context runs (currentplayer), or -1 in the shared context. */
int32_t jass_currentlane(void) {
    if (currentplayer) FOR_LOOP(k, BZ_JASS_LANES) if (jass_getplayerbyindex(k) == currentplayer) return (int32_t)k;
    return -1;
}

/* Where a per-player value meets something that holds one value for every player, retail machines would disagree
 * (a desync) and this VM keeps one answer. Say so once per native rather than silently. */
static void jass_perplayerlimit(cstring_t name, cstring_t what) {
    static jassmissing_t *logged;
    FOR_EACH_LIST(jassmissing_t, item, logged) if (!strcmp(item->name, name)) return;
    jassmissing_t *item = jass_alloc(sizeof(*item) + strlen(name) + 1);
    strcpy(item->name, name);
    item->next = logged;
    logged = item;
    fprintf(stderr, "JASS: %s %s\n", name, what);
}

/* =========================================================================
 * Operators (built-in native functions for arithmetic / comparison)
 * ========================================================================= */

#define JASS_CONCAT_MAX_BYTES 4096u // bytes; retain only this prefix of a string concatenation in 1.29.2

/* 1.29.2's integers wrap at 32 bits (custom-map hashes count on it). The signed operators did it on the machines we
 * ship for, but C leaves their overflow undefined, so they run unsigned. */
#define JASS_WRAP(A, OP, B) ((int32_t)((uint32_t)(A) OP (uint32_t)(B)))

uint32_t __add(jass_t *j) {
    if (jass_gettype(j, 1) == jasstype_string && jass_gettype(j, 2) == jasstype_string) {
        cstring_t a = jass_checknullablestring(j, 1);
        cstring_t b = jass_checknullablestring(j, 2);
        if (!a && !b) return jass_pushnullhandle(j, "string");
        uint32_t alen = a ? (uint32_t)strnlen(a, JASS_CONCAT_MAX_BYTES) : 0;
        uint32_t blen = b ? (uint32_t)strnlen(b, JASS_CONCAT_MAX_BYTES - alen) : 0;
        string_t text = jass_alloc(alen + blen + 1);

        if (alen) {
            memcpy(text, a, alen);
        }
        if (blen) {
            memcpy(text + alen, b, blen);
        }
        text[alen + blen] = '\0';
        jass_pushstringlen(j, text, alen + blen);
        jass_free(text);
        return 1;
    }

    if (jass_gettype(j, 1) == jasstype_integer && jass_gettype(j, 2) == jasstype_integer) {
        return jass_pushinteger(j, JASS_WRAP(jass_checkinteger(j, 1), +, jass_checkinteger(j, 2)));
    }
    return jass_pushnumber(j, jass_real_add(jass_checknumber(j, 1), jass_checknumber(j, 2)));
}

uint32_t __unm(jass_t *j) {
    if (jass_gettype(j, 1) == jasstype_integer) {
        return jass_pushinteger(j, JASS_WRAP(0, -, jass_checkinteger(j, 1)));
    } else {
        return jass_pushnumber(j, -jass_checknumber(j, 1));
    }
}

uint32_t __sub(jass_t *j) {
    if (jass_gettype(j, 1) == jasstype_integer && jass_gettype(j, 2) == jasstype_integer) {
        return jass_pushinteger(j, JASS_WRAP(jass_checkinteger(j, 1), -, jass_checkinteger(j, 2)));
    }
    return jass_pushnumber(j, jass_real_add(jass_checknumber(j, 1), -jass_checknumber(j, 2)));
}

/* Retail gives a zero factor a positive zero product. Host multiplication kept the sign visible to !=. */
uint32_t __mul(jass_t *j) {
    if (jass_gettype(j, 1) == jasstype_integer && jass_gettype(j, 2) == jasstype_integer)
        return jass_pushinteger(j, JASS_WRAP(jass_checkinteger(j, 1), *, jass_checkinteger(j, 2)));
    return jass_pushnumber(j, jass_real_mul(jass_checknumber(j, 1), jass_checknumber(j, 2)));
}

/* End the JASS thread before invalid integer or real quotients reach the host division. */
uint32_t __div(jass_t *j) {
    if (jass_gettype(j, 1) == jasstype_integer && jass_gettype(j, 2) == jasstype_integer) {
        int32_t dividend = jass_checkinteger(j, 1);
        int32_t divisor = jass_checkinteger(j, 2);
        if (divisor == 0)
            jass_rterror(j, "integer division by zero");
        if (dividend == INT32_MIN && divisor == -1)
            jass_rterror(j, "integer division overflow");
        return jass_pushinteger(j, dividend / divisor);
    }
    float dividend = jass_checknumber(j, 1);
    float divisor = jass_checknumber(j, 2);
    if (divisor == 0.0f)
        jass_rterror(j, "real division by zero");
    /* A zero numerator likewise yields positive zero even with a negative divisor. */
    return jass_pushnumber(j, jass_real_div(dividend, divisor));
}

/* The remainder with the dividend's sign, for integers alone: 1.29.2 does not compile a real beside %. A remainder by
 * zero is 0 and the thread goes on, unlike a quotient by zero. The lowest integer % -1 closes 1.29.2, as / does; here
 * only its thread ends. */
uint32_t __mod(jass_t *j) {
    if (jass_gettype(j, 1) != jasstype_integer || jass_gettype(j, 2) != jasstype_integer)
        jass_rterror(j, "'%' takes two integers");
    int32_t const dividend = jass_checkinteger(j, 1), divisor = jass_checkinteger(j, 2);
    if (dividend == INT32_MIN && divisor == -1) jass_rterror(j, "integer division overflow");
    return jass_pushinteger(j, divisor ? dividend % divisor : 0);
}

JASS_CMPOP(__le, <=);
JASS_CMPOP(__ge, >=);
JASS_CMPOP(__gt, >);
JASS_CMPOP(__lt, <);

bool jass_valuehandle(cstring_t type) {
    static cstring_t const value_handles[] = {
        "race", "alliancetype", "racepreference", "igamestate", "fgamestate", "playerstate",
        "playergameresult", "unitstate", "eventid", "gameevent", "playerevent", "playerunitevent", "widgetevent",
        "dialogevent", "unitevent", "limitop", "unittype", "gamespeed", "placement", "startlocprio",
        "gamedifficulty", "aidifficulty", "gametype", "mapflag", "mapvisibility", "mapsetting", "mapdensity", "mapcontrol",
        "playercolor", "playerslotstate", "volumegroup", "camerafield", "blendmode", "raritycontrol",
        "texmapflags", "fogstate", "effecttype", "itemtype", "version",
        "attacktype", "damagetype", "weapontype", "soundtype", "pathingtype",
        "mousebuttontype", "playerscore", "oskeytype", "frameeventtype",
        "framepointtype", "originframetype", "textaligntype"
    };
    FOR_LOOP(i, sizeof(value_handles) / sizeof(value_handles[0])) if (!strcmp(type, value_handles[i])) return true;
    return false;
}

bool jass_eventid_family(cstring_t type) {
    static cstring_t const names[] = { "eventid", "gameevent", "playerevent", "playerunitevent", "unitevent", "widgetevent", "dialogevent" };
    FOR_LOOP(i, sizeof(names) / sizeof(*names)) if (!strcmp(type, names[i])) return true;
    return false;
}

/* Retail's != distinguishes opposite zero signs, which the host's numeric comparison loses. */
static bool real_eq(float a, float b, bool approximate) {
    if (approximate) return a == b || fabsf(a - b) < 0.001f;
    return a == b && signbit(a) == signbit(b);
}

/* Two objects that had one address after each other have different numbers, or one number in different lives. A removed
 * unit's cleared edict is pushed without a number and is still the unit a variable holds: the serial tells then. */
bool jass_samehandle(jassVar_t const *a, jassVar_t const *b) {
    jassref_t const *x = a->ref, *y = b->ref;
    if (x && y && x->number.id && y->number.id) {
        if (!jass_samenumber(x->number, y->number)) return false;
        if (x->invalid && y->invalid) return true;
    }
    return a->value == b->value && (x ? x->serial : 0) == (y ? y->serial : 0);
}

/* The type a handle was pushed with, not the `handle` variable or parameter it went through (jassref_t.type). */
static jassType_t const *jass_objecttype(jassVar_t const *var) {
    return var->ref && var->ref->type ? var->ref->type : var->type;
}

static bool var_eq(jassVar_t const *a, jassVar_t const *b, bool approximate) {
    switch ((a->value == NULL) + (b->value == NULL)) {
        case 2: return true;
        case 1: {
            /* Unwritten primitive array slots and uninitialized primitive globals default to 0 / 0.0 / false
             * on retail, and optimized maps also emit `(cond) != null` / `0 == null`. */
            jassVar_t const *set = a->value ? a : b;
            if (!set->type) return false;
            switch (jass_getvarbasetype(set)) {
                case jasstype_boolean: return !*(bool const *)set->value;
                case jasstype_integer: return *(int32_t const *)set->value == 0;
                case jasstype_real: return *(float const *)set->value == 0.0f;
                case jasstype_handle: return jass_host.IsZeroHandle && jass_host.IsZeroHandle(set->value);
                default: return false;
            }
        }
    }
    if (jass_getvarbasetype(a) != jass_getvarbasetype(b)) {
        /* JASS promotes an integer compared with a real. Treating them as unequal kept the Missiles library's
         * `exitwhen i == Missiles_SWEET_SPOT` (a constant real) from ever ending, spawning dummies forever. */
        bool const an = jass_getvarbasetype(a) == jasstype_integer || jass_getvarbasetype(a) == jasstype_real;
        bool const bn = jass_getvarbasetype(b) == jasstype_integer || jass_getvarbasetype(b) == jasstype_real;
        return an && bn && real_eq(jass_numbervalue(a), jass_numbervalue(b), approximate);
    }
    switch (jass_getvarbasetype(a)) {
        case jasstype_integer: return !memcmp(a->value, b->value, sizeof(int32_t));
        case jasstype_real: return real_eq(*(float const *)a->value, *(float const *)b->value, approximate);
        case jasstype_string: return !strcmp(a->value, b->value);
        case jasstype_boolean: return !memcmp(a->value, b->value, sizeof(bool));
        case jasstype_code: return !memcmp(a->value, b->value, sizeof(handle_t));
        case jasstype_cfunction: return a->cfunction == b->cfunction;
        case jasstype_handle: {
            jassType_t const *const x = jass_objecttype(a), *const y = jass_objecttype(b);
            /* One edict, two lifetimes: a removed unit is not the unit that took its slot. */
            if (a->value == b->value || (a->ref && b->ref && a->ref->invalid && b->ref->invalid))
                return jass_samehandle(a, b);
            /* Undeclared (opaque) types have no type record; unequal identities must not dereference a null type. */
            if (!x || !y) return false;
            /* GetTriggerEventId() returns eventid; the constants it is compared with are its subtypes. */
            if (x != y && !(jass_eventid_family(x->name) && jass_eventid_family(y->name))) return false;
            return jass_valuehandle(x->name) && !memcmp(a->value, b->value, sizeof(uint32_t));
        }
    }
    return false;
}

uint32_t __eq(jass_t *j) {
    return jass_pushboolean(j, var_eq(jass_stackvalue(j, 1), jass_stackvalue(j, 2), true));
}

uint32_t __ne(jass_t *j) {
    return jass_pushboolean(j, !var_eq(jass_stackvalue(j, 1), jass_stackvalue(j, 2), false));
}

uint32_t __not(jass_t *j) {
    return jass_pushboolean(j, !jass_toboolean(j, 1));
}

uint32_t __lsh(jass_t *j) {
    return jass_pushinteger(j, (int32_t)jass_checkinteger(j, 1) << (int32_t)jass_checkinteger(j, 2));
}
uint32_t __rsh(jass_t *j) {
    return jass_pushinteger(j, (int32_t)jass_checkinteger(j, 1) >> (int32_t)jass_checkinteger(j, 2));
}
uint32_t __bor(jass_t *j) {
    return jass_pushinteger(j, (int32_t)jass_checkinteger(j, 1) | (int32_t)jass_checkinteger(j, 2));
}
uint32_t __band(jass_t *j) {
    return jass_pushinteger(j, (int32_t)jass_checkinteger(j, 1) & (int32_t)jass_checkinteger(j, 2));
}
uint32_t __xor(jass_t *j) {
    return jass_pushinteger(j, (int32_t)jass_checkinteger(j, 1) ^ (int32_t)jass_checkinteger(j, 2));
}

jassModule_t jass_operators[] = {
    JASS_OPERATOR(__add),
    JASS_OPERATOR(__sub),
    JASS_OPERATOR(__mul),
    JASS_OPERATOR(__div),
    JASS_OPERATOR(__mod),
    JASS_OPERATOR(__ne),
    JASS_OPERATOR(__eq),
    JASS_OPERATOR(__ge),
    JASS_OPERATOR(__le),
    JASS_OPERATOR(__gt),
    JASS_OPERATOR(__lt),
    JASS_OPERATOR(__unm),
    JASS_OPERATOR(__not),
    JASS_OPERATOR(__lsh),
    JASS_OPERATOR(__rsh),
    JASS_OPERATOR(__bor),
    JASS_OPERATOR(__band),
    JASS_OPERATOR(__xor),
    { NULL },
};

/* =========================================================================
 * String utilities
 * ========================================================================= */

bool is_integer(cstring_t tok) {
    string_t endptr;
    if (!tok || !*tok) return false;
    if (*tok == '$') {
        if (!tok[1]) return false;
        strtol(tok + 1, &endptr, 16);
        return *endptr == '\0';
    }
    strtol(tok, &endptr, 0); /* base 0 accepts 0x hex used by Vexorian output */
    return *endptr == '\0';
}

bool is_float(cstring_t tok) {
    string_t endptr;
    strtod(tok, &endptr);
    return *endptr == '\0';
}

bool is_fourcc(cstring_t tok) {
    return *tok == '\'';
}

bool is_string(cstring_t tok) {
    return *tok == '\"';
}

bool is_identifier(cstring_t str) {
    if (!isalpha(*str) && *str != '_')
        return false;
    for (cstring_t s = str; *s; ++s) {
        if (!isalnum(*s) && *s != '_')
            return false;
    }
    for (cstring_t *kw = keywords; *kw; kw++) {
        if (!strcmp(str, *kw)) {
            return false;
        }
    }
    return true;
}

bool is_comma(cstring_t str) {
    return !strcmp(str, ",");
}

/* =========================================================================
 * Context
 * ========================================================================= */

jassContext_t const *jass_getcontext(jass_t *j) {
    return &j->context;
}

/* Fix (#3072): a player's SUMMON gave the summoner. 1.29.2's trigger unit there is the summoned one (event-filters.j),
 * while the unit's own SUMMON keeps the summoner. */
edict_t *jass_triggerunit(jassContext_t const *context) {
    return context->eventType == EVENT_PLAYER_UNIT_SUMMON ? context->source : context->unit;
}

static jass_t *jass_root(jass_t *j) { return j->root ? j->root : j; }
jass_t *jass_getroot(jass_t *j)     { return jass_root(j); }
bool jass_isrunning(jass_t *j)     { return jass_root(j)->current_coroutine != NULL; }
bool jass_context_references_entity(jass_t *j, edict_t const *ent) {
    jass_t *root;

    if (!j || !ent) return false;
    root = jass_root(j);
    if (root->context.unit == ent || root->context.enumunit == ent || root->context.source == ent ||
        root->context.soldUnit == ent) return true;
    FOR_EACH_LIST(jasscoroutine_t, co, root->coroutines) {
        if (!co->done && co->state &&
            (co->state->context.unit == ent || co->state->context.enumunit == ent ||
             co->state->context.source == ent || co->state->context.soldUnit == ent))
            return true;
    }
    return false;
}
void jass_haltevents(jass_t *j)    { jass_root(j)->halt_events = true; }

/* =========================================================================
 * Coroutine frame management
 * ========================================================================= */

static void jass_free_frame(jasscoroutine_t *co, jassCoroutineframe_t *frame) {
    if (frame->slice) frame->func->step(co->state, frame, true);
    if (frame->locals) {
        FOR_LOOP(i, co->state->num_stack)
            if (jass_slot(co->state, i)->env.locals == frame->locals) jass_slot(co->state, i)->env.locals = NULL;
        jass_deletelocals(frame->locals);
    }
    jass_free(frame);
}

void jass_free_coroutine(jasscoroutine_t *co) {
    jass_endthread(co);
    while (co->frames) {
        jassCoroutineframe_t *next = co->frames->next;
        jass_free_frame(co, co->frames);
        co->frames = next;
    }
    FOR_LOOP(i, co->state->num_stack) jass_setnull(jass_slot(co->state, i));
    jass_freeeval(co->state);
    jass_stack_trim(co->state, 0);
    SAFE_DELETE(co->state, jass_free);
    jass_free(co);
}

static jassCoroutineframe_t *jass_coroutine_newframe(JASSFRAMETYPE type, jassFunc_t const *func,
                                                    token_t const *body, jassdict_t *locals) {
    jassCoroutineframe_t *frame = JASSALLOC(jassCoroutineframe_t);
    *frame = (jassCoroutineframe_t){ .type = type, .func = func, .body = body, .pc = body, .locals = locals };
    return frame;
}

static jassCoroutineframe_t *jass_coroutine_pushframe(jasscoroutine_t *co, JASSFRAMETYPE type,
                                                     jassFunc_t const *func, token_t const *body, jassdict_t *locals) {
    jassCoroutineframe_t *frame = jass_coroutine_newframe(type, func, body, locals);
    ADD_TO_LIST(frame, co->frames);
    return frame;
}

static void jass_coroutine_popframe(jasscoroutine_t *co) {
    jassCoroutineframe_t *frame = co->frames;
    if (frame) {
        JASSFRAMETYPE type = frame->type;
        co->frames = frame->next;
        jass_free_frame(co, frame);
        /* Coroutine calls used as statements discard returned values.  The old path retained one value per return. */
        if (type == JASS_FRAME_FUNCTION && co->state->num_stack > 1)
            jass_discard(co->state, co->state->num_stack - 1);
    }
}

static jassCoroutineframe_t *jass_coroutine_functionframe(jasscoroutine_t *co) {
    FOR_EACH_LIST(jassCoroutineframe_t, frame, co->frames) {
        if (frame->type == JASS_FRAME_FUNCTION) {
            return frame;
        }
    }
    return NULL;
}

static void jass_coroutine_useframe(jass_t *j, jasscoroutine_t *co) {
    jassCoroutineframe_t *frame = jass_coroutine_functionframe(co);
    if (j->num_stack && frame) {
        jass_slot(j, 0)->env.locals = frame->locals;
    }
}

/* A loop-only counter missed calls and charged every body equally. Charge the executing thread,
 * including synchronous expressions inside a coroutine, before committing each operation. */
static void jass_charge(jass_t *j, uint32_t cost) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->current_coroutine;
    uint32_t *work = co ? &co->work : &root->sync_work;
    *work += cost;
    if (*work >= BZ_JASS_OP_LIMIT) jass_looplimit(j);
}

/* Empty script calls cost three. Arguments add a push and binding per argument and one
 * cleanup for the list. The argument expressions themselves are metered as they execute. */
static void jass_script_cost(jass_t *j, uint32_t args) {
    jass_charge(j, 3 + 2 * args + (args != 0));
}

static jassdict_t *jass_coroutine_buildlocals(jass_t *j, jassFunc_t const *func, token_t const *args) {
    jassdict_t *locals = NULL;
    token_t const *arg_token = args;
    /* Evaluate on the unwindable stack first. An argument can exhaust the slice before
     * a new function frame owns the locals. */
    uint32_t const base = j->num_stack;
    FOR_EACH_LIST(jassarg_t, arg, func->args) {
        if (!arg_token) break;
        if (!jass_dotoken(j, arg_token)) jass_pushnull(j);
        arg_token = arg_token->next;
    }
    jass_script_cost(j, j->num_stack - base);
    uint32_t slot = base;
    FOR_EACH_LIST(jassarg_t, arg, func->args) {
        jassdict_t *local = JASSALLOC(jassdict_t);
        local->key = arg->name;
        local->value.type = arg->type;
        local->argument = true;
        if (slot < j->num_stack) jass_copy(j, &local->value, jass_slot(j, slot++));
        PUSH_BACK(jassdict_t, local, locals);
    }
    jass_discard(j, j->num_stack - base);
    return locals;
}

/* =========================================================================
 * Coroutine lifecycle
 * ========================================================================= */

static void jass_reset_cloned_state(jass_t *state) {
    state->stack_pages = NULL;
    state->stack_pages_used = state->stack_pages_capacity = 0;
    state->num_stack = state->stack_base = 0;
    state->eval_page = NULL;
    state->eval_depth = 0;
    state->native_depth = 0;
    state->coroutines = state->coroutine_tail = NULL;
    state->current_coroutine = NULL;
}

jasscoroutine_t *jass_startcoroutine(jass_t *j, jassContext_t const *context) {
    jass_t *root = jass_root(j);
    jass_t *co_state = JASSALLOC(jass_t);
    memcpy(co_state, root, sizeof(jass_t));
    jass_reset_cloned_state(co_state);
    co_state->context = *context;
    /* Event-response state and GetLocalPlayer() selection are independent.
     * Nested TriggerExecute/ExecuteFunc calls inherit the event response from
     * their parent coroutine, while local-player branches inherit only the
     * active presentation selector. */
    if (!co_state->context.playerState) {
        co_state->context.playerState = jass_getcontext(j)->playerState;
    }
    if (!co_state->context.localPlayerState) {
        co_state->context.localPlayerState = currentplayer;
    }
    if (!co_state->context.unit) {
        co_state->context.unit = currentunit;
    }
    if (!co_state->context.enumunit) {
        co_state->context.enumunit = currentenumunit;
    }
    if (!co_state->context.region) {
        co_state->context.region = jass_getcontext(j)->region;
    }
    if (!co_state->context.chatString && !co_state->context.eventType) {
        co_state->context.chatString = jass_getcontext(j)->chatString;
        co_state->context.chatMatched = jass_getcontext(j)->chatMatched;
    }
    co_state->root = root;

    jasscoroutine_t *co = JASSALLOC(jasscoroutine_t);
    co->state = co_state;
    co->frames = NULL;
    co->wake_time = jass_gettime();
    co->yielded = false;
    co->done = false;
    co->loop_a_index = 0;
    co->loop_a_index_valid = false;
    co->next = NULL;
    if (context->func) {
        jass_coroutine_pushframe(co,
                                 JASS_FRAME_FUNCTION,
                                 context->func,
                                 context->func->code,
                                 NULL);
    }
    if (root->current_coroutine) jass_inheritholds(co, root->current_coroutine);

    /* Fix: PUSH_BACK walked the whole list, and Legend of the Dragon keeps thousands of threads asleep while its
     * events queue thousands of actions; that walk was most of its run time. */
    if (root->coroutine_tail) root->coroutine_tail->next = co;
    else root->coroutines = co;
    root->coroutine_tail = co;
    return co;
}

jasscoroutine_t *jass_startcoroutinebyname(jass_t *j, cstring_t name) {
    jassFunc_t const *func = jass_entry(j, name);
    jassContext_t context = *jass_getcontext(j);

    if (!func) {
        jass_missingcall(j, name, false);
        return NULL;
    }
    context.func = func;
    return jass_startcoroutine(j, &context);
}

/* AI roots have no ambient map-trigger context, so their entrypoint must carry the owning player explicitly. */
jasscoroutine_t *jass_startcoroutinebynameforplayer(jass_t *j, cstring_t name, struct playerState_s *player) {
    jassFunc_t const *func = jass_entry(j, name);
    jassContext_t context = *jass_getcontext(j);
    if (!func) {
        jass_missingcall(j, name, false);
        return NULL;
    }
    context.func = func;
    context.playerState = player;
    return jass_startcoroutine(j, &context);
}

/* Dynamic wait-done calls must share the active coroutine so yielded child frames resume before their caller. */
bool jass_callcoroutinebyname(jass_t *j, cstring_t name) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->current_coroutine;
    jassFunc_t const *func = jass_entry(root, name);

    if (!co || !func || func->nativefunc) return false;
    jass_coroutine_pushframe(co, JASS_FRAME_FUNCTION, func, func->code, NULL);
    return true;
}

cstring_t jass_functionname(jassFunc_t const *func) {
    return func ? func->name : NULL;
}

cstring_t jass_currentfunctionname(jass_t *j) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->current_coroutine;
    jassCoroutineframe_t *frame = co ? jass_coroutine_functionframe(co) : NULL;
    jassFunc_t const *func = frame ? frame->func : j->context.func;
    return jass_functionname(func);
}

uint32_t jass_formatcallchain(jass_t *j, string_t buffer, uint32_t size) {
    jass_t *root;
    jasscoroutine_t *co;
    uint32_t used = 0;
    bool any = false;

    if (!buffer || !size) return 0;
    buffer[0] = '\0';
    if (!j) return 0;
    root = jass_root(j);
    co = root->current_coroutine;
    if (co) {
        FOR_EACH_LIST(jassCoroutineframe_t, frame, co->frames) {
            cstring_t name;
            int wrote;
            if (frame->type != JASS_FRAME_FUNCTION || !frame->func) continue;
            name = jass_functionname(frame->func);
            if (!name || !*name) continue;
            wrote = snprintf(buffer + used, size - used, "%s%s", any ? " <- " : "", name);
            if (wrote < 0) break;
            if ((uint32_t)wrote >= size - used) { used = size - 1; break; }
            used += (uint32_t)wrote;
            any = true;
        }
    }
    if (!any && j->context.func) {
        cstring_t name = jass_functionname(j->context.func);
        if (name) snprintf(buffer, size, "%s", name);
    }
    return (uint32_t)strlen(buffer);
}

jassFunc_t const *jass_functionbyname(jass_t *j, cstring_t name) { return jass_entry(j, name); }
void jass_settimercontext(handle_t timer) { currenttimer = timer; }

bool jass_triggerdisabled(trigger_t *trigger) {
    return trigger ? trigger->disabled : false;
}

/* =========================================================================
 * Sleep / yield
 * ========================================================================= */

/* A sound or AI wait uses the game clock. Only TriggerSleepAction joins the script turns. */
static void jass_yielduntil(jass_t *j, uint32_t deadline, bool next_run, bool timed) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->current_coroutine;
    if (!co) return;
    co->wake_time = deadline;
    co->wake_run = root->runs + next_run;
    co->timed = timed;
    co->yielded = true;
}

void jass_sleep(jass_t *j, uint32_t msec) { jass_yielduntil(j, jass_gettime() + msec, true, false); }

void jass_sleepuntil(jass_t *j, uint32_t deadline, bool next_run) { jass_yielduntil(j, deadline, next_run, true); }

bool jass_resuming(jass_t *j) {
    jasscoroutine_t const *co = jass_root(j)->current_coroutine;
    return co && co->resuming;
}

static bool jass_yielded(jass_t *j) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->current_coroutine;
    return co && co->yielded;
}

/* =========================================================================
 * Runtime error boundary  (JASS equivalent of Lua error())
 * ========================================================================= */

static void jass_setruntimeerror(jass_t *j, cstring_t message) {
    jass_t *root = jass_root(j);
    root->rterror_pending = true;
    snprintf(root->rterror_message, sizeof(root->rterror_message), "%s", message ? message : "(nil)");
    jass_host.RuntimeError(root->rterror_message);
}

bool jass_notemissing(jass_t *root, cstring_t name) {
    jassmissing_t *item = root->missing;
    while (item && strcmp(item->name, name)) item = item->next;
    if (item) return false;
    item = jass_alloc(sizeof(*item) + strlen(name) + 1);
    strcpy(item->name, name);
    item->next = root->missing;
    root->missing = item;
    return true;
}

/* Missing calls unwind like native errors; returning no value used to let broken callers continue. */
static void jass_missingcall(jass_t *j, cstring_t name, bool native) {
    jass_t *root = jass_root(j);
    char message[256];
    jass_notemissing(root, name);
    snprintf(message, sizeof(message), "%s: %s", native ? "unimplemented native" : "unknown function", name);
#ifdef WC3_TRACE_AI
    if (native && (!strcmp(name, "AddAssault") || !strcmp(name, "SuicidePlayer") ||
                   !strcmp(name, "CommandsWaiting") || !strcmp(name, "GetLastCommand")))
        fprintf(stderr, "WC3_JASS_TRACE missing_native=%s\n", name);
#endif
    if (root->current_coroutine || root->sync_rterror_jmp) jass_rterror(j, message);
    else jass_setruntimeerror(j, message);
}

uint32_t jass_missingcount(jass_t *j) {
    uint32_t count = 0;
    for (jassmissing_t *item = jass_root(j)->missing; item; item = item->next) count++;
    return count;
}

cstring_t jass_missingname(jass_t *j, uint32_t index) {
    jassmissing_t *item = jass_root(j)->missing;
    while (item && index--) item = item->next;
    return item ? item->name : NULL;
}

/* Where a runtime error raised now unwinds to: the running thread's resume, else the outermost synchronous call;
 * NULL outside both. */
static jmp_buf *jass_errorboundary(jass_t *root) {
    jasscoroutine_t *co = root->current_coroutine;
    return co && co->rterror_jmp_set ? &co->rterror_jmp : root->sync_rterror_jmp;
}

/* Put back what an evaluation (jass_evaluatecode) changed on its caller's state: the stack above the caller's frame
 * (already empty unless an error skipped the pops), the context and the current unit. */
static void jass_leavefilter(jassfilterframe_t const *f) {
    jass_unwindeval(f->state, f->eval_depth);
    jass_discard(f->state, f->state->num_stack - f->num_stack);
    f->state->stack_base = f->stack_base, f->state->context = f->context, currentunit = f->unit;
}

void jass_rterror(jass_t *j, cstring_t message) {
    jass_t *root = jass_root(j);
    jmp_buf *boundary = jass_errorboundary(root);
    /* A Lua script may catch the error of a native it called, so that is not one of the map's yet. */
    if (boundary && boundary == root->guest_jmp)
        snprintf(root->guest_error, sizeof(root->guest_error), "%s", message ? message : "(nil)");
    else jass_setruntimeerror(root, message);
    root->calling_native = NULL, root->calling_function = NULL; /* the longjmp below skips the calls' own restore */
    root->lane_ids = NULL; /* and a per-player call's, whose numbers live on the stack it unwinds */
    /* No active coroutine boundary — abort process (parser-path fallback). */
    if (!boundary) abort();
    /* It skips the evaluations' own restore too: put their callers' states back, innermost first, so each state ends
     * as the outermost of them found it. One whose own jass_call is the boundary restores itself after the catch. */
    for (; root->filters && root->filters->boundary == boundary; root->filters = root->filters->prev)
        jass_leavefilter(root->filters);
    longjmp(*boundary, 1);
}

bool jass_rterror_pending(jass_t *j) {
    return jass_root(j)->rterror_pending;
}

cstring_t jass_rterror_message(jass_t *j) {
    return jass_root(j)->rterror_message;
}

void jass_rterror_clear(jass_t *j) {
    jass_t *root = jass_root(j);
    root->rterror_pending = false;
    root->rterror_message[0] = '\0';
}

/* =========================================================================
 * Player event helpers
 * ========================================================================= */

static player_t *jass_eventplayer(edict_t *unit) {
    if (!unit) {
        return NULL;
    }
    if (unit->client) {
        return &unit->client->ps;
    }
    return jass_getplayerbyindex(unit->s.player);
}

/* =========================================================================
 * Coroutine resume engine
 * ========================================================================= */

static bool jass_coroutine_callstatement(jass_t *j, jasscoroutine_t *co, token_t const *token) {
    jassFunc_t const *func = NULL;
    jassdict_t *locals;

    if (token->type != TT_CALL || !(func = find_function(j, token->primary))) {
        return false;
    }
    if (func->nativefunc) {
        return false;
    }
    /* Native declarations without host bindings must not run as empty script functions. */
    if (func->native) {
        jass_missingcall(j, func->name, true);
        return true;
    }
    locals = jass_coroutine_buildlocals(j, func, token->args);
    jass_coroutine_pushframe(co, JASS_FRAME_FUNCTION, func, func->code, locals);
    return true;
}

/* `not Function(...)`: the condition's one call is the argument of __not. */
static bool jass_conditionnegated(token_t const *condition) {
    return condition->type == TT_CALL && condition->primary && !strcmp(condition->primary, "__not") &&
           condition->args && !condition->args->next;
}

/* Keep a sleeping JASS function used as an if condition on the coroutine
 * stack. This handles direct calls and the common.ai `not Function(...)` form.
 * A condition that differs per player runs the chain in each player's context (jass_runperplayerif).
 */
static bool jass_coroutine_schedule_if(jass_t *j, jasscoroutine_t *co, token_t const *branch) {
    while (branch) {
        token_t const *condition = branch->condition;
        token_t const *call = condition;
        jassFunc_t const *func;

        if (!condition) {
            if (branch->body)
                jass_coroutine_pushframe(co, JASS_FRAME_BLOCK, NULL, branch->body, NULL);
            return true;
        }
        if (branch->body || branch->elseblock) jass_charge(j, 1);
        bool const negate = jass_conditionnegated(condition);
        if (negate) call = condition->args;
        func = call->type == TT_CALL && call->primary ? find_function(j, call->primary) : NULL;
        if (func && !func->native && !func->nativefunc) {
            if (negate) jass_charge(j, 1);
            jassdict_t *locals = jass_coroutine_buildlocals(j, func, call->args);
            jassCoroutineframe_t *continuation = jass_coroutine_pushframe(
                co, JASS_FRAME_IF_CONDITION, NULL, (token_t *)branch, NULL);
            continuation->negate_condition = negate;
            jass_coroutine_pushframe(co, JASS_FRAME_FUNCTION, func, func->code, locals)->return_boolean = true;
            return true;
        }
        if (!jass_dotoken(j, condition)) jass_pushnull(j);
        uint32_t const mask = jass_popmask(j);
        if (mask == BZ_JASS_ALL_LANES) {
            if (branch->body)
                jass_coroutine_pushframe(co, JASS_FRAME_BLOCK, NULL, branch->body, NULL);
            return true;
        }
        if (mask) {
            jass_runperplayerif(j, branch, mask);
            return true;
        }
        if (branch->body) jass_charge(j, 1);
        branch = branch->elseblock;
    }
    return true;
}

static void jass_coroutine_return(jasscoroutine_t *co) {
    while (co->frames) {
        jassCoroutineframe_t *frame = co->frames;
        JASSFRAMETYPE type = co->frames->type;
        if (type == JASS_FRAME_FUNCTION && frame->return_boolean && frame->next &&
            frame->next->type == JASS_FRAME_IF_CONDITION && co->state->num_stack > 1)
            frame->next->condition_mask = jass_truthmask(jass_stackvalue(co->state, -1));
        if (type == JASS_FRAME_FUNCTION && jass_host.FunctionTrace && frame->func &&
            (!strcmp(jass_functionname(frame->func), "main") ||
             !strcmp(jass_functionname(frame->func), "CampaignAI") ||
             !strcmp(jass_functionname(frame->func), "WaitForSignal") ||
             !strcmp(jass_functionname(frame->func), "SuicideOnPlayer") ||
             !strcmp(jass_functionname(frame->func), "SuicideUnits")))
            jass_host.FunctionTrace(co->state, co, jass_functionname(frame->func), "return");
        jass_coroutine_popframe(co);
        if (type == JASS_FRAME_FUNCTION) {
            return;
        }
    }
}

static void jass_resumecoroutine(jasscoroutine_t *co) {
    jass_t *j = co->state;
    jass_t *root = jass_root(j);
    uint32_t const native_depth = root->native_depth;

    if (!j->num_stack) {
        jass_pushfunction(j, j->context.func);
        j->stack_base = 0;
        jass_slot(j, 0)->env.done = false;
        jass_slot(j, 0)->env.returnstack = -1;
    }
    /* A thread started inside one player's branch (TriggerExecute there) runs for that player alone. */
    jass_slot(j, 0)->env.lane_frame = currentplayer != NULL;

    /* Establish the runtime-error abort boundary for this resume. */
    co->rterror_jmp_set = true;
    if (setjmp(co->rterror_jmp) != 0) {
        /* jass_rterror() jumped here — mark coroutine done and return. */
        co->rterror_jmp_set = false;
        jass_endthread(co);
        root->native_depth = native_depth;
        jass_discard(j, j->num_stack - 1);
        jass_freeeval(j);
        return;
    }

    co->yielded = false;
    while (co->frames && !co->yielded) {
        jassCoroutineframe_t *frame = co->frames;
        token_t const *token = frame->pc;
        token_t const *next;

        if (frame->type == JASS_FRAME_IF_CONDITION) {
            token_t const *branch = frame->body;
            uint32_t const mask = frame->negate_condition ? frame->condition_mask ^ BZ_JASS_ALL_LANES
                                                          : frame->condition_mask;
            jass_coroutine_popframe(co);
            if (mask == BZ_JASS_ALL_LANES) {
                if (branch->body)
                    jass_coroutine_pushframe(co, JASS_FRAME_BLOCK, NULL, branch->body, NULL);
            } else if (mask) {
                jass_coroutine_useframe(j, co);
                jass_runperplayerif(j, branch, mask);
            } else {
                /* An elseif condition reads the enclosing function's locals. Without this the VM still held the
                 * returned condition function's (popped) locals, so FF_gr_Poll's `elseif A(s) and not x[s]` read
                 * no `s`. */
                jass_coroutine_useframe(j, co);
                if (branch->body) jass_charge(j, 1);
                jass_coroutine_schedule_if(j, co, branch->elseblock);
            }
            continue;
        }

        if (frame->type == JASS_FRAME_FUNCTION && frame->func && frame->func->step) {
            if (frame->func->step(j, frame, false)) jass_coroutine_popframe(co);
            continue;
        }

        jass_coroutine_useframe(j, co);
        if (!token) {
            if (frame->type == JASS_FRAME_LOOP) {
                frame->pc = frame->body;
                /* Retail ends a thread that runs past its op limit and the map plays on; Footmen Frenzy's name
                 * parser never leaves its loop otherwise. An assert here aborted the whole game. */
                if (++frame->loop_count > INF_LOOP_PROTECTION) jass_looplimit(j);
                jass_charge(j, 1);
            } else {
                if (frame->type == JASS_FRAME_BLOCK) jass_charge(j, 1);
                jass_coroutine_popframe(co);
            }
            continue;
        }

        next = token->next;
        if (token->flags & TF_DEBUG) { frame->pc = next; continue; }
        switch (token->type) {
            case TT_CALL:
                frame->pc = next;
                if (jass_host.FunctionTrace && token->primary &&
                    (!strcmp(token->primary, "CampaignAI") || !strcmp(token->primary, "WaitForSignal") ||
                     !strcmp(token->primary, "CommonSuicideOnPlayer") || !strcmp(token->primary, "SuicideOnPlayer") ||
                     !strcmp(token->primary, "SuicideUnits") || !strcmp(token->primary, "InitAssaultGroup") ||
                     !strcmp(token->primary, "FormGroup") || !strcmp(token->primary, "PrepSuicideOnPlayer")))
                    jass_host.FunctionTrace(j, co, token->primary, "call");
                if (!jass_coroutine_callstatement(j, co, token)) {
                    eval_SINGLETOKEN(j, token);
                }
                break;
            case TT_IF: {
                frame->pc = next;
                jass_coroutine_schedule_if(j, co, token);
                break;
            }
            case TT_LOOP:
                frame->pc = next;
                jass_coroutine_pushframe(co, JASS_FRAME_LOOP, NULL, token->body, NULL);
                break;
            case TT_EXITWHEN:
                frame->pc = next;
                jass_dotoken(j, token->condition);
                jass_charge(j, 1);
                if (jass_popboolean(j)) {
                    /* Pop frames up to and including the enclosing LOOP frame. */
                    while (co->frames) {
                        JASSFRAMETYPE ft = co->frames->type;
                        jass_coroutine_popframe(co);
                        if (ft == JASS_FRAME_LOOP) {
                            break;
                        }
                    }
                }
                break;
            case TT_RETURN:
                frame->pc = NULL;
                if (token->body) {
                    jassCoroutineframe_t const *fn_frame = jass_coroutine_functionframe(co);
                    jass_doreturn(j, token->body, fn_frame ? fn_frame->func : NULL);
                }
                if (frame->type == JASS_FRAME_FUNCTION && frame->func &&
                    !strcmp(jass_functionname(frame->func), "PrepSuicideOnPlayer") &&
                    jass_host.FunctionTrace) {
                    bool result = token->body && jass_toboolean(j, -1);
                    jass_host.FunctionTrace(j, co, jass_functionname(frame->func),
                                            result ? "return_true" : "return_false");
                }
                jass_coroutine_return(co);
                break;
            case TT_VARDECL:
                frame->pc = next;
                eval_VARDECL(j, token);
                /* Sync the new local back into the current function frame. */
                {
                    jassCoroutineframe_t *fn_frame = jass_coroutine_functionframe(co);
                    if (fn_frame) {
                        fn_frame->locals = jass_slot(j, 0)->env.locals;
                    }
                }
                break;
            default:
                frame->pc = next;
                eval_SINGLETOKEN(j, token);
                break;
        }
    }

    co->rterror_jmp_set = false;
    if (!co->yielded && !co->frames) jass_endthread(co);
}

bool jass_coroutinedone(jasscoroutine_t const *co) {
    return !co || co->done;
}

bool jass_resume(jass_t *j, jasscoroutine_t *co) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *previous_coroutine = root->current_coroutine;
    cstring_t previous_native = root->calling_native;
    jassFunc_t const *previous_function = root->calling_function;
    uint32_t now = jass_gettime();
    player_t *previous_player;
    edict_t *previous_unit, *previous_enumunit;
    jassVar_t *loop_index = find_global(jass_root(j), "bj_forLoopAIndex");
    int32_t previous_loop_index = 0;
    bool restore_loop_index = co && co->loop_a_index_valid && loop_index && loop_index->value &&
        jass_getvarbasetype(loop_index) == jasstype_integer;

    if (!co || co->done || co->wake_time > now || co->wake_run > root->runs) {
        return false;
    }

    /* PauseTimer can run after a timer event queues its action but before the
     * action gets its first resume. Invalidate only that not-yet-started
     * coroutine; a callback that has already begun may legitimately yield. */
    if (co->state->context.timer_pending) {
        co->state->context.timer_pending = false;
        if (jass_host.TimerCoroutineValid &&
            !jass_host.TimerCoroutineValid(co->state->context.timer,
                                           co->state->context.timer_generation)) {
            jass_endthread(co);
            if (jass_host.CoroutineTrace) {
                jassCoroutineframe_t *frame = jass_coroutine_functionframe(co);
                jass_host.CoroutineTrace(root, co, co->state->context.trigger,
                                        frame && frame->func ? jass_functionname(frame->func) : NULL,
                                        "done", now, co->wake_time, false, true);
            }
            return false;
        }
    }

    previous_player = currentplayer;
    previous_unit = currentunit;
    previous_enumunit = currentenumunit;

    /* ExecuteFunc, TriggerExecute, TriggerExecuteWait, and synchronous events triggered by a
     * resumed thread all run on that same script turn. Restricting propagation to j == caller->state
     * dropped the resumed phase for TriggerExecute and synchronous event actions, waking them one
     * turn before their caller. Timers and queued frame events enter with previous_coroutine == NULL. */
    co->resuming = co->yielded || (previous_coroutine && previous_coroutine->resuming);
    root->current_coroutine = co;
    if (restore_loop_index) {
        previous_loop_index = *(int32_t *)loop_index->value;
        /* Restore the captured index while this coroutine resumes; the original shared
         * global is put back below so its caller continues with its own loop state. */
        jass_pushinteger(root, co->loop_a_index);
        jass_copy(root, loop_index, jass_topvalue(root));
        jass_discard(root, 1);
    }
    currentplayer = co->state->context.localPlayerState;
    currentunit = co->state->context.unit;
    currentenumunit = co->state->context.enumunit;
    if (jass_host.CoroutineTrace) {
        jassCoroutineframe_t *frame = jass_coroutine_functionframe(co);
        jass_host.CoroutineTrace(root, co, co->state->context.trigger,
                                frame && frame->func ? jass_functionname(frame->func) : NULL,
                                "resume", now, co->wake_time,
                                co->yielded, co->done);
    }
    jass_busyenter();
    jass_resumecoroutine(co);
    jass_freeeval(co->state);
    jass_stack_trim(co->state, co->state->num_stack);
    jass_busyleave();
    /* A coroutine can change bj_forLoopAIndex after dispatch and before it
     * yields. Keep that live value as its resume state; the dispatch-time
     * value is only a starting point. Otherwise a loop that waits between
     * iterations resumes at its original index and can repeat forever. */
    if (co->yielded) {
        /* #1922: counting through sleeps killed long-running loops even when every batch yielded.
         * Only a handoff to a later dispatch earns a fresh allowance, never a same-run timer wait. */
        if (co->wake_run > root->runs) {
            co->work = 0;
            for (jassCoroutineframe_t *f = co->frames; f; f = f->next)
                if (f->type == JASS_FRAME_LOOP) f->loop_count = 0;
        }
        if (loop_index && loop_index->value && jass_getvarbasetype(loop_index) == jasstype_integer) {
            co->loop_a_index = *(int32_t *)loop_index->value;
            co->loop_a_index_valid = true;
        }
    }
    if (jass_host.CoroutineTrace) {
        jassCoroutineframe_t *frame = jass_coroutine_functionframe(co);
        jass_host.CoroutineTrace(root, co, co->state->context.trigger,
                                frame && frame->func ? jass_functionname(frame->func) : NULL,
                                co->done ? "done" : (co->yielded ? "yield" : "return"),
                                jass_gettime(), co->wake_time,
                                co->yielded, co->done);
    }
    currentunit = previous_unit;
    currentenumunit = previous_enumunit;
    currentplayer = previous_player;
    root->current_coroutine = previous_coroutine;
    root->calling_native = previous_native;
    root->calling_function = previous_function;
    if (restore_loop_index) {
        jass_pushinteger(root, previous_loop_index);
        jass_copy(root, loop_index, jass_topvalue(root));
        jass_discard(root, 1);
    }

    return true;
}

/* Only inspect the children appended during this slice. A tied child went to sleep before its caller
 * even though the caller was created first. Other deadlines keep their existing dispatch order. */
static bool jass_childwait(jasscoroutine_t const *child, jasscoroutine_t const *co) {
    for (; child; child = child->next)
        if (child->yielded && child->wake_time == co->wake_time && child->wake_run == co->wake_run)
            return true;
    return false;
}

void jass_runevents(jass_t *j) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *prev = NULL;
    jasscoroutine_t *co = root->coroutines;

    while (co) {
        jasscoroutine_t *next, *tail = root->coroutine_tail;
        /* A second event drain in this frame must not deliver a future script turn early. */
        if (!root->wait_step || !co->timed) jass_resume(root, co);

        next = co->next;
        bool const defer = co->yielded && co->wake_run > root->runs && jass_childwait(tail->next, co);
        if (co->done || defer) {
            if (prev) {
                prev->next = next;
            } else {
                root->coroutines = next;
            }
            if (root->coroutine_tail == co) root->coroutine_tail = prev;
            if (co->done) jass_free_coroutine(co);
            else {
                /* The next-run gate keeps this caller asleep when the walk reaches it again. */
                root->coroutine_tail->next = co;
                root->coroutine_tail = co;
                co->next = NULL;
            }
        } else {
            prev = co;
        }
        if (root->halt_events) break;
        co = next;
    }
    root->runs++;
}

/* =========================================================================
 * Trigger evaluation / execution
 * ========================================================================= */

/* Run the zero-argument code function `code` on j's own state, as ForGroup runs its callback, with e's context and
 * current unit, and put the caller's context, stack and current unit back: when it returns, or from jass_rterror when
 * an error unwinds past it (the frame). Every trigger condition, unit and force filter and AI callback the engine
 * evaluates runs here. Each used to copy the whole VM (both 4096-bucket hash tables and the stack, about 80 KB) into a
 * fresh allocation, so the per-tick enumerations and events of eight computer players stuttered in malloc and memcpy;
 * an error that unwound past a copy leaked it and, from a synchronous call, left currentunit at the evaluation's unit.
 * Returns whether it returned a value of e->type, stored in e->value. */
static bool jass_evaluatecode(jass_t *j, jassFunc_t const *code, jassEvaluation_t *e) {
    jass_t *root = jass_root(j);
    jassfilterframe_t frame = { .prev = root->filters, .state = j, .boundary = jass_errorboundary(root),
        .context = j->context, .stack_base = j->stack_base, .eval_depth = j->eval_depth,
        .num_stack = j->num_stack, .unit = currentunit };
    root->filters = &frame;
    j->context = e->context, currentunit = e->unit;
    jass_pushfunction(j, code);
    bool const returned = jass_call(j, 0) == 1 && (e->type == jasstype_boolean || jass_gettype(j, -1) == e->type);
    if (returned) e->value = e->type == jasstype_boolean ? jass_toboolean(j, -1) : jass_checkinteger(j, -1);
    jass_leavefilter(&frame);
    root->filters = frame.prev;
    return returned;
}

/* Run an engine event filter or condition in its own error boundary so a runtime error in one trigger ends only
 * that evaluation without skipping sibling triggers or unwinding a synchronous caller (CreateUnit, UnitDamageTarget). */
static bool jass_evaluatecode_event(jass_t *j, jassFunc_t const *code, jassEvaluation_t *e) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *saved_co = root->current_coroutine;
    jmp_buf *saved_jmp = root->sync_rterror_jmp;
    cstring_t saved_native = root->calling_native;
    jassFunc_t const *saved_fn = root->calling_function;
    bool ok;
    root->current_coroutine = NULL, root->sync_rterror_jmp = NULL;
    ok = jass_evaluatecode(j, code, e);
    root->current_coroutine = saved_co, root->sync_rterror_jmp = saved_jmp;
    root->calling_native = saved_native, root->calling_function = saved_fn;
    return ok;
}

/* Evaluate every trigger condition in registration order and combine the results. Each sees the event's trigger,
 * unit and player over its caller's context. Engine event dispatch isolates each condition; direct TriggerEvaluate
 * shares the caller's thread. */
static bool jass_evaluatetriggercontext(jass_t *j, jassTriggerContextParams_t const *params, bool isolate) {
    /* Retail treats a null trigger as a no-op; maps with optional systems rely on it. */
    if (!params->trigger) return false;
    jassEvaluation_t e = { .context = j->context, .unit = params->unit, .type = jasstype_boolean };
    jassContext_t *ctx = &e.context;
    ctx->trigger = params->trigger, ctx->unit = params->unit, ctx->source = params->source;
    ctx->soldUnit = params->sold_unit, ctx->soldUnitSpawnTime = params->sold_unit_spawn_time;
    ctx->eventValue = params->value, ctx->eventAmount = params->amount, ctx->eventType = params->event_type;
    ctx->dialog_id = params->dialog_id, ctx->dialog_button_id = params->dialog_button_id;
    ctx->point = params->point ? *params->point : (vec2_t){ 0.0f, 0.0f }, ctx->hasPoint = params->has_point;
    ctx->eventIsAttack = params->is_attack ? 1 : 0;
    ctx->playerState = params->event_player ? params->event_player : jass_eventplayer(params->unit);
    ctx->localPlayerState = currentplayer, ctx->timer = currenttimer;
    ctx->chatString = params->chat_string, ctx->chatMatched = params->chat_matched;
    if (params->region) ctx->region = params->region;
    bool passed = true;
    FOR_EACH_LIST(gTriggerCondition_t, cond, params->trigger->conditions) {
        if (!cond->expr) continue; /* A null condition passes, as in retail. */
        bool const returned = isolate ? jass_evaluatecode_event(j, cond->expr, &e) : jass_evaluatecode(j, cond->expr, &e);
        if (!returned) return false;
        if (!e.value) passed = false;
    }
    return passed;
}

bool jass_evaluatetrigger(jass_t *j, trigger_t *trigger, edict_t *unit) {
    return jass_evaluatetriggercontext(j, &(jassTriggerContextParams_t){ .trigger = trigger, .unit = unit }, false);
}

/* An And/Or/Not boolexpr (jass_makeboolexpr): a native function object evaluating its operands for the candidate
 * of the filter that runs it. */
typedef struct {
    jassFunc_t func; /* first: the VM calls composites through this header */
    char op;
    jassFunc_t const *a, *b;
} jassBoolExpr_t;

/* The operands see what the composite sees. They got the filter unit as trigger unit where the composite had none. */
static uint32_t jass_boolexpr_native(jass_t *j) {
    jassBoolExpr_t const *expr = jass_stackvalue(j, 0)->value;
    jassEventFilter_t const same = { .unit = jass_getcontext(j)->filter_unit, .shares_thread = true };
    bool result;
    switch (expr->op) {
        case '&': result = jass_evaluateeventfilter(j, expr->a, &same) && jass_evaluateeventfilter(j, expr->b, &same); break;
        case '|': result = jass_evaluateeventfilter(j, expr->a, &same) || jass_evaluateeventfilter(j, expr->b, &same); break;
        default: result = !jass_evaluateeventfilter(j, expr->a, &same); break;
    }
    return jass_pushboolean(j, result);
}

cstring_t jass_boolexprparts(jassFunc_t const *func, jassFunc_t const *parts[2]) {
    static char const operators[][2] = { "&", "|", "!" };
    jassBoolExpr_t const *const expr = (jassBoolExpr_t const *)func;
    if (func->nativefunc != jass_boolexpr_native) return NULL;
    parts[0] = expr->a, parts[1] = expr->b;
    FOR_LOOP(i, 2) if (*operators[i] == expr->op) return operators[i];
    return operators[2];
}

/* And/Or/Not: a function object evaluating its operands in the caller's event context. */
jassFunc_t const *jass_makeboolexpr(char op, jassFunc_t const *a, jassFunc_t const *b) {
    jassBoolExpr_t *expr = jass_alloc(sizeof(*expr));
    if (!expr) return NULL;
    memset(expr, 0, sizeof(*expr));
    expr->func.name = "boolexpr";
    expr->func.nativefunc = jass_boolexpr_native;
    expr->func.native = true;
    expr->op = op;
    expr->a = a;
    expr->b = b;
    return &expr->func;
}

/* Evaluate a single boolexpr (a Condition()/Filter() code) against a candidate unit: every GroupEnum native calls
 * this once per candidate, with the unit bound as the filter unit and the current unit so GetFilterUnit() inside
 * resolves to it. Returns the filter's boolean result; a null filter passes (matches "no filter"). */
bool jass_evaluateboolexpr(jass_t *j, jassFunc_t const *expr, edict_t *unit) {
    if (!expr) return true;
    jassEvaluation_t e = { .context = j->context, .unit = unit, .type = jasstype_boolean };
    /* A filter inside a trigger action still sees that trigger's unit from
     * GetTriggerUnit, so GetFilterUnit() != GetTriggerUnit() can exclude it. */
    e.context.filter_unit = unit;
    if (!e.context.unit) e.context.unit = unit;
    return jass_evaluatecode(j, expr, &e) && e.value;
}

/* The filter of an event registration. Isolated like a trigger condition, so a failing filter on one registration never
 * aborts later registrations or a synchronous CreateUnit caller, unless it shares its caller's thread. */
bool jass_evaluateeventfilter(jass_t *j, jassFunc_t const *expr, jassEventFilter_t const *filter) {
    if (!expr) return true;
    jassEvaluation_t e = { .context = j->context, .unit = filter->unit, .type = jasstype_boolean };
    e.context.filter_unit = filter->unit;
    if (!e.context.unit) e.context.unit = filter->trigger_unit;
    return (filter->shares_thread ? jass_evaluatecode(j, expr, &e) : jass_evaluatecode_event(j, expr, &e)) && e.value;
}

/* Force filters bind each candidate as GetFilterPlayer() over the caller's context. */
bool jass_evaluateplayerexpr(jass_t *j, jassFunc_t const *expr, player_t *player) {
    if (!expr) return true;
    jassEvaluation_t e = { .context = j->context, .unit = currentunit, .type = jasstype_boolean };
    e.context.playerState = player;
    return jass_evaluatecode(j, expr, &e) && e.value;
}

/* AI hero-level callbacks are ordinary zero-argument code functions that return an ability rawcode, in the AI
 * player's context. It is the AI root state's for the call alone: a sleeping common.ai thread has a state of its own. */
bool jass_evaluateplayerinteger(jass_t *j, jassFunc_t const *expr, player_t *player, int32_t *result) {
    if (result) *result = 0;
    if (!j || !expr) return false;
    jassEvaluation_t e = { .context = j->context, .unit = currentunit, .type = jasstype_integer };
    e.context.playerState = player;
    bool const returned = jass_evaluatecode(j, expr, &e);
    if (returned && result) *result = e.value;
    return returned;
}

typedef enum {
    TRIGGER_ACTIONS_QUEUED,
    TRIGGER_ACTIONS_INLINE,
    TRIGGER_ACTIONS_SEQUENTIAL,
} jassTriggerActionMode_t;

static void jass_executetriggercontext(jass_t *j, jassTriggerContextParams_t const *params,
                                      jassTriggerActionMode_t mode) {
    jasscoroutine_t *first = NULL, *last = NULL;
    jassCoroutineframe_t **tail = NULL;
    if (!params->trigger) {
        return;
    }
    FOR_EACH_LIST(gTriggerAction_t, action, params->trigger->actions) {
        /* ExecuteWait returns to the caller but runs the trigger's actions as one saveable sequence. */
        if (mode == TRIGGER_ACTIONS_SEQUENTIAL) {
            if (!action->func) continue;
            if (tail) {
                *tail = jass_coroutine_newframe(JASS_FRAME_FUNCTION, action->func, action->func->code, NULL);
                tail = &(*tail)->next;
                continue;
            }
        }
        player_t *player = params->event_player ? params->event_player : jass_eventplayer(params->unit);
        jasscoroutine_t *co = jass_startcoroutine(j, &MAKE(jassContext_t,
                                  .trigger = params->trigger,
                                  .func = action->func,
                                  .unit = params->unit,
                                  .source = params->source,
                                  .soldUnit = params->sold_unit,
                                  .soldUnitSpawnTime = params->sold_unit_spawn_time,
                                  .eventValue = params->value,
                                  .eventAmount = params->amount,
                                  .eventType = params->event_type,
                                  .dialog_id = params->dialog_id,
                                  .dialog_button_id = params->dialog_button_id,
                                  .point = params->point ? *params->point : (vec2_t){ 0.0f, 0.0f },
                                  .hasPoint = params->has_point,
                                  .eventIsAttack = params->is_attack ? 1 : 0,
                                  .playerState = player,
                                  .localPlayerState = currentplayer,
                                  .timer = params->timer,
                                  .region = params->region,
                                  .timer_generation = params->timer ? ((gtimer_t const *)params->timer)->generation : 0,
                                  .timer_pending = params->timer_pending,
                                  .chatString = params->chat_string,
                                  .chatMatched = params->chat_matched,
                              ));
        jassVar_t *loop_index = find_global(j, "bj_forLoopAIndex");
        /* Keep queued and suspended actions on the loop index captured at dispatch. */
        if (co && loop_index && loop_index->value && jass_getvarbasetype(loop_index) == jasstype_integer) {
            co->loop_a_index = *(int32_t *)loop_index->value;
            co->loop_a_index_valid = true;
        }
        if (co) {
            if (!first) first = co;
            last = co;
            if (mode == TRIGGER_ACTIONS_SEQUENTIAL) tail = &co->frames->next;
        }
    }
    /* Run only the coroutines created for this dispatch. Callbacks can mutate
     * the trigger's action list or append coroutines through nested executes. */
    if (mode != TRIGGER_ACTIONS_QUEUED) {
        jass_t *root = jass_root(j);
        for (jasscoroutine_t *co = first; co;) {
            jasscoroutine_t *next = co->next;
            jass_resume(root, co);
            if (co == last) break;
            co = next;
        }
    }
}

static void jass_executetriggerdirect(jass_t *j, trigger_t *trigger, edict_t *unit, jassTriggerActionMode_t mode) {
    if (!trigger || trigger->destroyed) return;
    /* A direct execute counts as a dispatch even with an empty list. It bypasses conditions and the disabled flag. */
    trigger->eval_count++;
    trigger->exec_count++;
    jass_executetriggercontext(j, &(jassTriggerContextParams_t){ .trigger = trigger, .unit = unit }, mode);
}

void jass_executetrigger(jass_t *j, trigger_t *trigger, edict_t *unit) {
    jass_executetriggerdirect(j, trigger, unit, TRIGGER_ACTIONS_INLINE);
}

void jass_executetriggerwait(jass_t *j, trigger_t *trigger, edict_t *unit) {
    jass_executetriggerdirect(j, trigger, unit, TRIGGER_ACTIONS_SEQUENTIAL);
}

static bool jass_calltriggercontext_ex(jass_t *j, jassTriggerContextParams_t const *params, bool immediate) {
    /* Disabled triggers do not respond to registered events. Explicit JASS
     * evaluation/execution is separate: Blizzard.j queue helpers evaluate a
     * trigger before executing it, and maps can intentionally queue disabled
     * triggers for later scripted execution. */
    if (!params->trigger || params->trigger->disabled || params->trigger->destroyed)
        return false;
    params->trigger->eval_count++;
    if (!jass_evaluatetriggercontext(j, params, true))
        return false;
    params->trigger->exec_count++;
    jass_executetriggercontext(j, params, immediate ? TRIGGER_ACTIONS_INLINE : TRIGGER_ACTIONS_QUEUED);
    return true;
}

static bool jass_calltriggercontext(jass_t *j, jassTriggerContextParams_t const *params) {
    return jass_calltriggercontext_ex(j, params, false);
}

bool jass_calltriggerwithvalue(jass_t *j,
                               trigger_t *trigger,
                               edict_t *unit,
                               edict_t *source,
                               int32_t eventValue) {
    return jass_calltriggercontext(j, &(jassTriggerContextParams_t){
        .trigger = trigger, .unit = unit, .source = source, .value = eventValue });
}

static bool jass_calltriggerevent_ex(jass_t *j, trigger_t *trigger, gameEvent_t const *event, bool immediate) {
    if (!event) return false;
    return jass_calltriggercontext_ex(j, &(jassTriggerContextParams_t){
        .trigger = trigger, .unit = event->edict, .source = event->source, .value = event->value,
        .amount = event->amount, .event_type = (int32_t)event->type,
        .dialog_id = event->dialog_id, .dialog_button_id = event->button_id,
        .event_player = event->player
            ? jass_getplayerbyindex(event->player - 1) : NULL,
        .point = event->has_point ? &event->point : NULL, .has_point = event->has_point,
        .is_attack = event->is_attack,
        .sold_unit = event->sold_unit, .sold_unit_spawn_time = event->sold_unit_spawn_time,
        .region = event->responseTo && (event->type == EVENT_GAME_ENTER_REGION || event->type == EVENT_GAME_LEAVE_REGION)
            ? event->responseTo->region : NULL }, immediate);
}

bool jass_calltriggerevent(jass_t *j, trigger_t *trigger, gameEvent_t const *event) {
    return jass_calltriggerevent_ex(j, trigger, event, false);
}

bool jass_calltriggerevent_now(jass_t *j, trigger_t *trigger, gameEvent_t const *event) {
    return jass_calltriggerevent_ex(j, trigger, event, true);
}

/* Intern one chat event string on the VM root so every trigger context (including after TriggerSleepAction) retains
 * its own GetEventPlayerChatString* values without sharing mutable globals (#2760). */
static cstring_t jass_intern_chatstr(jass_t *j, cstring_t text) {
    jass_t *root = jass_root(j);
    size_t len;
    jassChatStr_t *node;
    if (!text) return NULL;
    FOR_EACH_LIST(jassChatStr_t, it, root->chat_strings) {
        if (!strcmp(it->text, text)) return it->text;
    }
    len = strlen(text);
    node = jass_alloc((long)(sizeof(jassChatStr_t) + len + 1));
    memcpy(node->text, text, len + 1);
    node->next = root->chat_strings;
    root->chat_strings = node;
    return node->text;
}

bool jass_callchattrigger_now(jass_t *j, trigger_t *trigger, uint32_t player, cstring_t text, cstring_t matched) {
    return jass_calltriggercontext_ex(j, &(jassTriggerContextParams_t){
        .trigger = trigger,
        .event_type = EVENT_PLAYER_CHAT,
        .event_player = jass_getplayerbyindex(player),
        .chat_string = jass_intern_chatstr(j, text ? text : ""),
        .chat_matched = jass_intern_chatstr(j, matched ? matched : ""),
    }, true);
}

/* A timer's expiry triggers run their actions now, at the expiry's own moment in the frame (G_RunTimers): 1.29.2's
 * expiries each saw their own game time (issue #811); queued, they all ran at the frame's end. */
bool jass_calltriggerwithtimer(jass_t *j, trigger_t *trigger, handle_t timer) {
    bool queued;
    jassTriggerContextParams_t params = { .trigger = trigger, .timer = timer, .timer_pending = true };
    currenttimer = timer;
    queued = jass_calltriggercontext_ex(j, &params, true);
    currenttimer = NULL;
    return queued;
}

bool jass_calltrigger(jass_t *j,
                      trigger_t *trigger,
                      edict_t *unit,
                      edict_t *source) {
    return jass_calltriggerwithvalue(j, trigger, unit, source, 0);
}

/* =========================================================================
 * Lookup helpers
 * ========================================================================= */

static jassCFunction_t find_cfunction(jass_t const *j, cstring_t name) {
    for (jassModule_t const *m = jass_operators; m->name; m++) {
        if (!strcmp(m->name, name)) {
            return m->func;
        }
    }
    if (jass_host.natives) {
        for (jassModule_t const *m = jass_host.natives; m->name; m++) {
            if (!strcmp(m->name, name)) {
                return m->func;
            }
        }
    }
    return NULL;
}

/* Root declarations use separate bucket links so list order and duplicate-name behavior stay unchanged. */
static uint32_t jass_hash(cstring_t name) {
    uint32_t hash = 0;
    while (*name) hash = (uint8_t)*name++ + (hash << 6) + (hash << 16) - hash;
    return hash & (BZ_JASS_HASH_SIZE - 1);
}

static jassFunc_t const *find_function(jass_t const *j, cstring_t name) {
    for (jassFunc_t const *func = j->function_hash[jass_hash(name)]; func; func = func->hash_next) {
        if (!strcmp(func->name, name)) {
            return func;
        }
    }
    return NULL;
}

jassFunc_t const *jass_snapshot_function(jass_t const *root, cstring_t name) { return find_function(root, name); }

/* A function the engine or ExecuteFunc names: the map script's, in whichever language it is written. */
static jassFunc_t const *jass_entry(jass_t *j, cstring_t name) {
    jass_t *root = jass_root(j);
    return root->guest.state ? root->guest.Find(root->guest.state, name) : find_function(root, name);
}

static jassVar_t *find_dict(jassdict_t *dict, cstring_t name) {
    FOR_EACH_LIST(jassdict_t, item, dict) {
        if (!strcmp(item->key, name)) {
            return &item->value;
        }
    }
    return NULL;
}

static jassVar_t *find_global(jass_t const *j, cstring_t name) {
    for (jassdict_t *item = j->global_hash[jass_hash(name)]; item; item = item->hash_next) {
        if (!strcmp(item->key, name)) return &item->value;
    }
    return NULL;
}

bool jass_hasglobal(jass_t *vm, cstring_t name) { return find_global(vm, name) != NULL; }
bool jass_hasnative(jass_t *vm, cstring_t name) { return find_cfunction(vm, name) != NULL; }

jassType_t const *jass_findtype(jass_t const *j, cstring_t name) {
    FOR_LOOP(i, sizeof(jass_types)/sizeof(*jass_types)) {
        if (!strcmp(jass_types[i].name, name)) {
            return &jass_types[i];
        }
    }
    FOR_EACH_LIST(jassType_t, type, j->types) {
        if (!strcmp(type->name, name)) {
            return type;
        }
    }
    return NULL;
}

jassType_t const *get_base_type(jassType_t const *type) {
    if (!type) return &jass_types[jasstype_handle];  /* undeclared types → opaque handle */
    while (type->inherit) {
        type = type->inherit;
    }
    return type;
}

/* =========================================================================
 * Stack: return / done flags
 * ========================================================================= */

void jass_setreturn(jass_t *j) {
    jass_stackvalue(j, 0)->env.done = true;
    jass_stackvalue(j, 0)->env.returnstack = j->num_stack;
}

bool jass_mustreturn(jass_t *j) {
    return jass_stackvalue(j, 0)->env.done;
}

uint32_t jass_top(jass_t *j) {
    return j->num_stack - 1;
}

jassVar_t *jass_topvalue(jass_t *j) {
    return jass_slot(j, jass_top(j));
}

jassVar_t *jass_stackvalue(jass_t *j, int index) {
    if (index < 0) {
        return jass_slot(j, j->num_stack + index);
    } else {
        return jass_slot(j, j->stack_base + index);
    }
}

JASSTYPEID jass_getvarbasetype(jassVar_t const *var) {
    return (JASSTYPEID)(get_base_type(var->type) - jass_types);
}

JASSTYPEID jass_gettype(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    return jass_getvarbasetype(var);
}

bool jass_checktype(jassVar_t const *var, JASSTYPEID type) {
    return get_base_type(var->type) == jass_types + type;
}

void jass_pop(jass_t *j, uint32_t count) {
    j->num_stack -= count;
}

void jass_discard(jass_t *j, uint32_t count) {
    while (count-- && j->num_stack) {
        jass_setnull(jass_topvalue(j));
        jass_pop(j, 1);
    }
}

/* =========================================================================
 * Memory: null / copy / free
 * ========================================================================= */

static void jass_deletedict(jassdict_t *dict) {
    SAFE_DELETE(dict->next, jass_deletedict);
    jass_setnull(&dict->value);
    jass_free(dict);
}

/* A returning function's arguments let go of their handles' numbers. What it declared does not: a local that was not
 * set to null keeps its object's number from every later one for the rest of the map, the leak map makers know. */
static void jass_deletelocals(jassdict_t *locals) {
    FOR_EACH_LIST(jassdict_t, local, locals) if (!local->argument) jass_countvar(&local->value, true);
    jass_deletedict(locals);
}

static void jass_deletearray(jassArrayTable_t *table) {
    for (jassArray_t *item = table->items, *next; item; item = next) {
        next = item->next;
        jass_setnull(&item->value);
        jass_free(item);
    }
    jass_free(table->buckets);
    jass_free(table);
}

/* No value holds the object any more. A light handle's record used to stay behind, one for each unit, player or trigger
 * that a native gave the script, so a map with a busy timer grew by megabytes a second. */
static void jass_freeref(jassref_t *ref, handle_t value) {
    if (ref->tracked_item) { jass_release_item(ref); return; }
    if (!ref->light) jass_free(value);
    SAFE_DELETE(ref->transient, jass_free);
    jass_free(ref);
}

void jass_setnull(jassVar_t *var) {
    if (!var || !var->type) {
        return;
    }
    /* Types are VM-owned pointers. Numeric address limits reject valid ARM64
     * tagged heap pointers and silently erase declared handle types. */
    uintptr_t typeaddr = (uintptr_t)var->type;
    if ((typeaddr & (sizeof(void *) - 1)) || typeaddr < 4096) {
        memset(var, 0, sizeof(*var));
        return;
    }
    if (var->lanes) {
        FOR_LOOP(k, BZ_JASS_LANES) jass_setnull(&var->lanes[k]);
        SAFE_DELETE(var->lanes, jass_free);
    }
    SAFE_DELETE(var->_array, jass_deletearray);
    JASSTYPEID type = jass_getvarbasetype(var);
    if (type == jasstype_code || type == jasstype_cfunction) {
        SAFE_DELETE(var->env.locals, jass_deletelocals);
    }
    switch (type) {
        case jasstype_handle:
            jass_dropnumber(var); /* first: at the last one the host may still need the object */
            if (var->ref && !--var->ref->refs) jass_freeref(var->ref, var->value);
            var->value = NULL;
            var->ref = NULL;
            break;
        case jasstype_code:
        case jasstype_cfunction:
            break;
        default:
            SAFE_DELETE(var->value, jass_free);
            break;
    }
}

bool is_handle_convertible(jassType_t const *from, jassType_t const *to) {
    if (from == to) {
        return true;
    } else if (from->inherit) {
        return is_handle_convertible(from->inherit, to);
    } else {
        return false;
    }
}

/* Exact native names also work with scripts that omit a handle type declaration. */
bool jass_handletypeis(jass_t const *j, cstring_t actual, cstring_t expected) {
    if (!strcmp(actual, expected)) return true;
    jassType_t const *from = jass_findtype(j, actual);
    jassType_t const *to = jass_findtype(j, expected);
    return from && to && is_handle_convertible(from, to);
}

static jassVar_t *ensure_array_value(jass_t *j, jassVar_t *dest, uint32_t index) {
    (void)j;
    return jass_arrayensure(dest, index);
}

static jassVar_t const *find_array_value(jassVar_t const *array, uint32_t index) {
    return jass_arrayfind(array->_array, index);
}

void jass_copy(jass_t *j, jassVar_t *var, jassVar_t const *other) {
    float fval = 0;
    jass_setnull(var);
    var->uninitialized = other->uninitialized;
    if (other->_array) {
        var->type = other->type;
        FOR_EACH_LIST(jassArray_t, srcar, other->_array->items) {
            jass_copy(j, ensure_array_value(j, var, srcar->index), &srcar->value);
        }
        return;
    } else if (other->lanes) {
        var->lanes = jass_alloc(BZ_JASS_LANES * sizeof(jassVar_t));
        FOR_LOOP(k, BZ_JASS_LANES) {
            var->lanes[k].type = var->type;
            jass_copy(j, &var->lanes[k], &other->lanes[k]);
        }
        return;
    } else if (jass_getvarbasetype(var) == jasstype_cfunction) {
        var->cfunction = other->cfunction;
    } else if (!other->value) {
        return;
    } else switch (jass_getvarbasetype(var)) {
        case jasstype_integer:
            jass_store_value(var, other->value, sizeof(int32_t));
            break;
        case jasstype_handle:
            if (var->type && other->type && !is_handle_convertible(other->type, var->type)) {
                fprintf(stderr, "Warning: Passing %s to %s type\n", other->type->name, var->type->name);
            }
            var->value = other->value;
            var->ref = other->ref;
            if (var->ref) {
                var->ref->refs++;
                jass_holdnumber(var);
            }
            break;
        case jasstype_real:
            switch (jass_getvarbasetype(other)) {
                case jasstype_real:
                    fval = *(float const *)other->value;
                    break;
                case jasstype_integer:
                    fval = *(int32_t const *)other->value;
                    break;
                default:
                    fval = 0.0f;
                    break;
            }
            jass_store_value(var, &fval, sizeof(float));
            break;
        case jasstype_boolean:
            jass_store_value(var, other->value, sizeof(bool));
            break;
        case jasstype_string:
            jass_store_value(var, other->value, strlen((char *)other->value)+1);
            break;
        case jasstype_code:
            var->value = other->value;
            break;
        default:
            /* Unknown (undeclared) type — copy as handle. */
            var->value = other->value;
            break;
    }
}

/* =========================================================================
 * Public C API — stack push / check / pop (mirrors Lua's lapi.c)
 * ========================================================================= */

uint32_t jass_pushnull(jass_t *j) {
    JASS_ADD_STACK(j, var, jasstype_handle);
    return 1;
}

uint32_t jass_pushinteger(jass_t *j, int32_t value) {
    JASS_ADD_STACK(j, var, jasstype_integer);
    jass_store_value(var, &value, sizeof(value));
    return 1;
}

uint32_t jass_pushhandle(jass_t *j, handle_t value, cstring_t type) {
    JASS_ADD_STACK(j, var, jasstype_handle);
    jass_setnull(var);
    var->type = jass_findtype(j, type);
    if (value) {
        var->value = value;
        var->ref = jass_alloc(sizeof(*var->ref));
        *var->ref = (jassref_t){ .refs = 1, .type = var->type };
    }
    return 1;
}

uint32_t jass_pushnullhandle(jass_t *j, cstring_t type) {
    return jass_pushhandle(j, 0, type);
}

handle_t jass_newhandle(jass_t *j, uint32_t size, cstring_t type) {
    handle_t data = size ? jass_alloc(size) : NULL;
    jass_pushhandle(j, data, type);
    if (data) {
        jassVar_t *var = jass_topvalue(j);
        var->ref->size = size;
        var->ref->id = ++jass_root(j)->next_handle_id;
        var->ref->number = jass_newnumber(j, type);
        jass_holdnumber(var);
    }
    return data;
}

uint32_t jass_pushlighthandle(jass_t *j, handle_t value, cstring_t type) {
    JASS_ADD_STACK(j, var, jasstype_handle);
    jass_setnull(var);
    var->type = jass_findtype(j, type);
    jassref_t ref = { .refs = 1, .serial = jass_hostserial(value, type), .number = jass_objectnumber(value, type) };
    ref.type = var->type;
    var->ref = jass_lightref(j, value, ref);
    if (!var->ref) jass_rterror(j, "cannot allocate light handle");
    var->value = value;
    jass_holdnumber(var);
    return 1;
}

/* The function itself is the object, and the host numbers it on sight like any other of its own. */
uint32_t jass_pushboolexpr(jass_t *j, jassFunc_t const *func, cstring_t type) {
    return func ? jass_pushlighthandle(j, (handle_t)func, type) : jass_pushnullhandle(j, type);
}

uint32_t jass_pushnumber(jass_t *j, float value) {
    JASS_ADD_STACK(j, var, jasstype_real);
    jass_store_value(var, &value, sizeof(value));
    return 1;
}

uint32_t jass_pushboolean(jass_t *j, bool value) {
    JASS_ADD_STACK(j, var, jasstype_boolean);
    jass_store_value(var, &value, sizeof(value));
    return 1;
}

uint32_t jass_pushstringlen(jass_t *j, cstring_t value, uint32_t len) {
    JASS_ADD_STACK(j, var, jasstype_string);
    jass_store_value(var, value, len+1);
    ((string_t)var->value)[len] = '\0';
    return 1;
}

uint32_t jass_pushstring(jass_t *j, cstring_t value) {
    /* Tolerate a NULL string from a native (several are stubs that return 0);
     * strlen(NULL) would crash.  An unset JASS string is the empty string. */
    if (!value)
        value = "";
    jass_pushstringlen(j, value, (uint32_t)strlen(value));
    return 1;
}

uint32_t jass_pushcfunction(jass_t *j, jassCFunction_t func) {
    JASS_ADD_STACK(j, var, jasstype_cfunction);
    var->cfunction = func;
    return 1;
}

/* Code values retain their declaration so native and scripted callbacks share one stable representation. */
uint32_t jass_pushfunction(jass_t *j, jassFunc_t const *func) {
    JASS_ADD_STACK(j, var, jasstype_code);
    var->value = (jassFunc_t *)func;
    return 1;
}

uint32_t jass_pushvalue(jass_t *j, jassVar_t const *other) {
    int32_t const lane = other->lanes ? jass_currentlane() : -1;
    if (lane >= 0) other = &other->lanes[lane]; /* a player's context reads that player's value */
    bool uninitialized = other->uninitialized;
    if (other->lanes) FOR_LOOP(k, BZ_JASS_LANES)
        if (jass_lanelive(k) && other->lanes[k].uninitialized) {
            uninitialized = true;
            break;
        }
    if (uninitialized) {
        cstring_t message = "read of an uninitialized local";
        if (jass_errorboundary(jass_root(j))) jass_rterror(j, message);
        jass_setruntimeerror(jass_root(j), message);
        return jass_pushnull(j);
    }
    jassType_t const *type = other->type;
    jassVar_t *var = jass_stack_push(j);
    var->type = type;
    jass_copy(j, var, other);
    return 1;
}

/* The return-bug table: H2I records each handle it turns into an id, and I2H reads the handle back by that id. The
 * table is ours and no variable of the map, so what it names does not count as holding a number (jass_countvar). */
static jassVar_t *jass_handlebucket(jass_t *root, int32_t id) {
    if (!root->handle_ids) {
        root->handle_ids = jass_alloc(BZ_JASS_HANDLE_ID_BUCKETS * sizeof(*root->handle_ids));
        FOR_LOOP(i, BZ_JASS_HANDLE_ID_BUCKETS)
            root->handle_ids[i] = (jassVar_t){ .type = &jass_types[jasstype_handle], .array = true };
    }
    return &root->handle_ids[(uint32_t)id % BZ_JASS_HANDLE_ID_BUCKETS];
}

static void jass_freehandleids(jassVar_t *table) {
    if (!table) return;
    FOR_LOOP(i, BZ_JASS_HANDLE_ID_BUCKETS) {
        jass_countvar(table + i, true);
        jass_setnull(table + i);
    }
    jass_free(table);
}

/* Evaluate a return value. Before patch 1.24 the type checker read only a function's last return statement, so
 * `return h` / `return 0` in a function returning integer handed back the handle's id (H2I), and `return i` /
 * `return null` in a function returning a handle type handed back the handle with that id (I2H). Patch 1.24 closed
 * it and 1.29.2 refuses such scripts; maps built before it (DotA 6.61c, JDay 1.99b) index handle pools and game
 * cache records by it. The VM ignored the declared type: H2I gave the handle, arithmetic read it as 0, and DotA's
 * group pool never got a group back. The id is the one GetHandleId gives, except for an enum.
 * TODO: H2I of an enum gives its handle number, not its integer as GetHandleId does (issue #836), so I2H finds the enum
 * again without colliding with a unit of that number; retail's I2H of an enum is not measured. */
static void jass_finishreturn(jass_t *j, uint32_t count, jassFunc_t const *func) {
    jass_t *const root = jass_root(j);
    jassType_t const *want;
    jassVar_t *top, *slot;
    int32_t id;
    if (count != 1 || !func || !func->returns) return;
    want = get_base_type(func->returns), top = jass_topvalue(j);
    if (want == &jass_types[jasstype_integer] && jass_getvarbasetype(top) == jasstype_handle) {
        id = top->ref && top->ref->number.id ? (int32_t)top->ref->number.id :
            top->value && jass_host.HandleId ? jass_host.HandleId(top->value) : 0;
        if (id) {
            slot = ensure_array_value(j, jass_handlebucket(root, id), (uint32_t)id);
            jass_countvar(slot, true);
            slot->type = top->type;
            jass_copy(j, slot, top);
            if (top->ref && top->ref->type) slot->type = top->ref->type; /* `takes handle h` dropped it; saves need it */
            jass_countvar(slot, false);
        }
        jass_discard(j, 1);
        jass_pushinteger(j, id);
    } else if (want == &jass_types[jasstype_handle] && jass_getvarbasetype(top) == jasstype_integer) {
        id = top->value ? *(int32_t const *)top->value : 0;
        slot = id ? (jassVar_t *)find_array_value(jass_handlebucket(root, id), (uint32_t)id) : NULL;
        if (id && !slot) fprintf(stderr, "JASS return bug: no handle has id %d (%s)\n", (int)id, func->name);
        jass_discard(j, 1);
        if (slot) jass_pushvalue(j, slot);
        else jass_pushnull(j);
    }
}

static void jass_doreturn(jass_t *j, token_t const *body, jassFunc_t const *func) {
    jass_finishreturn(j, jass_dotoken(j, body), func);
}

int32_t jass_checkinteger(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    assert_type(var, jasstype_integer);
    return var->value ? *(int32_t *)var->value : 0;
}

float jass_checknumber(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    if (!var->value) {
        return 0;
    }
    if (jass_checktype(var, jasstype_real)) {
        return *(float *)var->value;
    }
    if (jass_checktype(var, jasstype_integer)) {
        return *(int32_t *)var->value;
    }
    if (jass_checktype(var, jasstype_boolean)) {
        return *(bool *)var->value ? 1 : 0;
    }
    return 0.0f;  /* unknown numeric type reads as 0 */
}

bool jass_checkboolean(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    assert_type(var, jasstype_boolean);
    return var->value ? *(bool *)var->value : 0;
}

/* JASS truth of one value. A per-player value has none of its own (see jass_truthmask). */
static bool jass_truth(jassVar_t const *var) {
    if (var->value == NULL)
        return false;
    switch (jass_getvarbasetype(var)) {
        case jasstype_integer: return *(int32_t *)var->value != 0;
        case jasstype_real: return *(float *)var->value != 0;
        case jasstype_string: return strlen(var->value) > 0;
        case jasstype_boolean: return *(bool *)var->value != 0;
        case jasstype_handle: return true;
        case jasstype_code: return true;
        default: return false;
    }
}

/* Players (bit k = lane k) for whom the value is true; a shared value is true for all or none. Lanes with no player
 * (jass_lanelive) count as agreeing: true for every live lane is every lane. */
static uint32_t jass_truthmask(jassVar_t const *var) {
    uint32_t mask = 0, live = 0;
    if (!var->lanes) return jass_truth(var) ? BZ_JASS_ALL_LANES : 0;
    FOR_LOOP(k, BZ_JASS_LANES) {
        if (!jass_lanelive(k)) continue;
        live |= 1u << k;
        if (jass_truth(&var->lanes[k])) mask |= 1u << k;
    }
    return live && mask == live ? BZ_JASS_ALL_LANES : mask;
}

/* Callers with one answer for every player (exitwhen, a filter the engine evaluates) get "true when any player's
 * is". Retail would desync there; the limit is logged once per native. */
bool jass_toboolean(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    if (!var->lanes) return jass_truth(var);
    jass_perplayerlimit(jass_root(j)->calling_native ? jass_root(j)->calling_native : "exitwhen",
                        "has one answer for every player; a per-player condition counts as true when any player's is");
    return jass_truthmask(var) != 0;
}

/* A nullable string argument may be a bare null or a value already typed as string. */
cstring_t jass_checknullablestring(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    if ((jass_getvarbasetype(var) == jasstype_handle || jass_getvarbasetype(var) == jasstype_string) && !var->value)
        return NULL;
    assert_type(var, jasstype_string);
    return var->value;
}

/* Most string natives and Blizzard's cinematic helpers consume null as an empty C string. */
cstring_t jass_checkstring(jass_t *j, int index) {
    cstring_t value = jass_checknullablestring(j, index);
    return value ? value : "";
}

jassFunc_t const *jass_checkcode(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    assert_type(var, jasstype_code);
    return var->value;
}

bool jass_invalidateownedhandle(jass_t *j, int index, cstring_t type) {
    jassVar_t *var = jass_stackvalue(j, index);
    jassType_t const *expected = jass_findtype(j, type);
    if (!var || !var->value || !var->ref || !var->type || !expected || var->ref->invalid ||
        !is_handle_convertible(var->type, expected) || !var->ref->size || !var->ref->id) return false;
    /* All copied variables share the same ref. Retain the payload until
     * the VM releases its owners, so saved aliases cannot become UAFs. */
    var->ref->invalid = true;
    return true;
}

void jass_endhandlenumber(jass_t *j, int index) {
    if (jass_host.Numbers) jass_host.Numbers->End(jass_handlenumber(j, index));
}

void jass_destroyownedhandle(jass_t *j, int index, cstring_t type) {
    if (jass_invalidateownedhandle(j, index, type)) jass_endhandlenumber(j, index);
}

handle_t jass_ownedhandletransient(jass_t *j, int index, cstring_t type, uint32_t size) {
    jassVar_t const *var = jass_stackvalue(j, index);
    jassType_t const *expected = jass_findtype(j, type);
    if (!var || !var->value || !var->ref || !var->type || !expected ||
        !is_handle_convertible(var->type, expected) || !var->ref->size || !var->ref->id || var->ref->invalid) return NULL;
    if (!var->ref->transient && size) {
        var->ref->transient = jass_alloc(size);
        if (var->ref->transient) memset(var->ref->transient, 0, size);
    }
    return var->ref->transient;
}

handle_t jass_checkhandle(jass_t *j, int index, cstring_t type) {
    jassVar_t const *var = jass_stackvalue(j, index);
    if (!var->value || (var->ref && var->ref->invalid) || jass_handleended(var)) {
        return NULL;
    }
    /* Skip the type check for undeclared types (type == NULL). */
    if (var->type) {
        jassType_t const *expected = jass_findtype(j, type);
        if (expected && !is_handle_convertible(var->type, expected)) {
            fprintf(stderr, "Warning: jass_checkhandle type mismatch\n");
        }
    }
    return var->value;
}

handle_t jass_checkidentity(jass_t *j, int index, cstring_t type) {
    jassVar_t const *var = jass_stackvalue(j, index);
    return jass_handleended(var) ? var->value : jass_checkhandle(j, index, type);
}

/* Generic native parameters (such as widget) need the value's concrete type. */
cstring_t jass_handletypename(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    jassType_t const *type = var->ref ? var->ref->type : NULL;
    return type ? type->name : NULL;
}

int32_t const *jass_tovaluehandle(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    jassType_t const *type = jass_objecttype(var);
    bool value = type && jass_valuehandle(type->name);
    return value && var->value && var->ref && var->ref->size >= sizeof(int32_t) ? var->value : NULL;
}

int32_t jass_gethandleid(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    int32_t const *value = jass_tovaluehandle(j, index);
    if (value) return *value;
    if (var->ref && var->ref->number.id) return (int32_t)var->ref->number.id;
    return jass_host.HandleId ? jass_host.HandleId(jass_checkidentity(j, index, "handle")) : 0;
}

jassNumber_t jass_handlenumber(jass_t *j, int index) {
    jassVar_t const *var = jass_stackvalue(j, index);
    return var->ref ? var->ref->number : (jassNumber_t){ 0 };
}

bool jass_popboolean(jass_t *j) {
    bool value = jass_toboolean(j, -1);
    jass_discard(j, 1);
    return value;
}

/* The evaluator splits a per-player index into separate reads or writes. A nested write index is read as zero. */
static int32_t jass_popinteger(jass_t *j) {
    if (jass_topvalue(j)->lanes)
        jass_perplayerlimit("array index", "of a nested dimension differs per player; read as 0");
    int32_t value = jass_checkinteger(j, -1);
    jass_discard(j, 1);
    return value;
}

/* =========================================================================
 * Per-player values
 *
 * Retail runs the script on every machine, each with its own GetLocalPlayer(); this VM runs it once. A value that
 * differs per machine keeps one lane per player (jassVar_t.lanes); shared values carry no lanes and cost nothing.
 * currentplayer names the player whose context runs: there, reads give that player's lane and writes change only
 * it (jass_assign). In the shared context a native given a per-player argument runs once per player in that
 * player's context and answers per player (jass_callperplayer), and an if whose condition differs per player runs
 * its chain per player (jass_runperplayerif). Lanes that agree collapse back to one shared value.
 * ========================================================================= */

static bool jass_samevalue(jassVar_t const *a, jassVar_t const *b) {
    if (a->lanes || b->lanes || a->_array || b->_array) return false;
    if (a->uninitialized != b->uninitialized) return false;
    if (!a->value || !b->value) return a->value == b->value;
    if (get_base_type(a->type) != get_base_type(b->type)) return false;
    switch (jass_getvarbasetype(a)) {
    case jasstype_integer: return *(int32_t const *)a->value == *(int32_t const *)b->value;
    case jasstype_real: return *(float const *)a->value == *(float const *)b->value;
    case jasstype_boolean: return *(bool const *)a->value == *(bool const *)b->value;
    case jasstype_string: return !strcmp(a->value, b->value);
    case jasstype_handle:
        if ((a->ref && a->ref->number.id) || (b->ref && b->ref->number.id)) return jass_samehandle(a, b);
        return a->value == b->value;
    default: return a->value == b->value;
    }
}

/* Lanes that all hold one value become that shared value again, so per-player values do not spread needlessly.
 * Lanes with no player (jass_lanelive) hold whatever they were left and do not count. */
static void jass_collapse(jassVar_t *var) {
    jassVar_t *lanes = var->lanes, *first = NULL;
    if (!lanes) return;
    FOR_LOOP(k, BZ_JASS_LANES) {
        if (!jass_lanelive(k)) continue;
        if (!first) first = &lanes[k];
        else if (!jass_samevalue(first, &lanes[k])) return;
    }
    if (!first) return;
    var->lanes = NULL;
    var->uninitialized = first->uninitialized;
    var->value = first->value, var->ref = first->ref;
    first->value = NULL, first->ref = NULL;
    FOR_LOOP(k, BZ_JASS_LANES) jass_setnull(&lanes[k]);
    jass_free(lanes);
}

/* Move the value on top of the stack into lane k of a per-player value being built. */
static void jass_poplane(jass_t *j, jassVar_t *built, uint32_t lane) {
    jassVar_t *top = jass_topvalue(j);
    if (!built->lanes) built->lanes = jass_alloc(BZ_JASS_LANES * sizeof(jassVar_t));
    if (!built->type) built->type = top->type;
    if (top->lanes) {
        built->lanes[lane].type = top->type;
        jass_copy(j, &built->lanes[lane], &top->lanes[lane]);
        jass_discard(j, 1);
        return;
    }
    built->lanes[lane] = *top;
    memset(top, 0, sizeof(*top));
    jass_pop(j, 1);
}

/* Push a value built with jass_poplane, collapsed when every player agrees. */
static uint32_t jass_pushlanes(jass_t *j, jassVar_t *built) {
    JASS_ADD_STACK(j, var, jasstype_handle);
    *var = *built;
    memset(built, 0, sizeof(*built));
    if (!var->type) var->type = &jass_types[jasstype_handle];
    /* A lane nothing ran for (no player, or a native that answered nothing there) is a null of the value's type, so a
     * snapshot can write it. */
    FOR_LOOP(k, var->lanes ? BZ_JASS_LANES : 0) if (!var->lanes[k].type) var->lanes[k].type = var->type;
    jass_collapse(var);
    return 1;
}

/* GetLocalPlayer() in the shared context: player k's machine gets player k. */
uint32_t jass_pushlocalplayer(jass_t *j) {
    jassVar_t built = { 0 };
    FOR_LOOP(k, BZ_JASS_LANES) {
        jass_pushlighthandle(j, jass_getplayerbyindex(k), "player");
        jass_poplane(j, &built, k);
    }
    return jass_pushlanes(j, &built);
}

/* Evaluate an expression once in each player's context and gather the answers into one per-player value. */
static uint32_t jass_popmask(jass_t *j) {
    uint32_t const mask = jass_truthmask(jass_topvalue(j));
    jass_discard(j, 1);
    return mask;
}

uint32_t jass_pushmask(jass_t *j, uint32_t mask) {
    jassVar_t built = { 0 };
    if (!mask || mask == BZ_JASS_ALL_LANES) return jass_pushboolean(j, mask != 0);
    FOR_LOOP(k, BZ_JASS_LANES) {
        jass_pushboolean(j, mask >> k & 1);
        jass_poplane(j, &built, k);
    }
    return jass_pushlanes(j, &built);
}

/* A write in one player's context changes only that player's copy, as only that machine ran it. Locals of a
 * function called in that context are the player's alone and take a plain write (lanewrite false). */
void jass_assign(jass_t *j, jassVar_t *dest, jassVar_t const *src, bool lanewrite) {
    int32_t const lane = lanewrite ? jass_currentlane() : -1;
    if (lane < 0) {
        jass_copy(j, dest, src);
        return;
    }
    if (src->lanes) src = &src->lanes[lane];
    if (!dest->lanes) {
        jassVar_t *lanes;
        if (jass_samevalue(dest, src)) return;
        lanes = jass_alloc(BZ_JASS_LANES * sizeof(jassVar_t));
        FOR_LOOP(k, BZ_JASS_LANES) {
            lanes[k].type = dest->type;
            jass_copy(j, &lanes[k], dest);
        }
        jass_setnull(dest);
        dest->uninitialized = false;
        dest->lanes = lanes;
    }
    jass_copy(j, &dest->lanes[lane], src);
    jass_collapse(dest);
}

static bool jass_hasperplayerargs(jass_t *j, uint32_t args) {
    FOR_LOOP(i, args) if (jass_slot(j, j->num_stack - args + i)->lanes) return true;
    return false;
}

/* A native given a per-player argument runs once per player, in that player's context with that player's
 * arguments, as each machine runs it, and answers per player. One that answers nothing was called to change
 * something; unless a per-player argument names the player it is for or a hashtable took each player's own, that may
 * be one shared object (a multiboard title), which keeps the last player's value where retail keeps one per machine.
 * Objects it makes take one set of numbers, the same in every lane (jassLaneIds_t). */
static uint32_t jass_callperplayer(jass_t *j, uint32_t args, cstring_t name) {
    uint32_t const base = j->num_stack - args - 1;
    player_t *const previous = currentplayer;
    jassVar_t built = { 0 };
    jassLaneIds_t ids = { 0 }, *const outer = jass_root(j)->lane_ids;
    bool addressed = false;
    FOR_LOOP(i, args) {
        jassVar_t const *arg = jass_slot(j, base + 1 + i);
        if (arg->lanes && arg->type && !strcmp(arg->type->name, "player")) addressed = true;
    }
    FOR_LOOP(k, BZ_JASS_LANES) {
        if (!jass_enterlane(k)) continue;
        FOR_LOOP(i, args + 1) jass_pushvalue(j, jass_slot(j, base + i));
        jass_root(j)->lane_ids = &ids, ids.next = 0;
        uint32_t const count = jass_call(j, args);
        if (!count) continue;
        jass_poplane(j, &built, k);
        jass_discard(j, count - 1);
    }
    jass_root(j)->lane_ids = outer;
    currentplayer = previous;
    jass_discard(j, args + 1);
    if (built.lanes) return jass_pushlanes(j, &built);
    if (!addressed && !ids.kept)
        jass_perplayerlimit(name, "got a per-player argument and ran once per player; a shared object it changes "
                                  "keeps the last player's value");
    return 0;
}

/* A native that presents to one machine (camera, interface, user control, transmissions), called in the shared
 * context, is run by every machine: run it once in each player's context, where it presents to that player's client,
 * and gather a query's answers per player. The native reads its arguments from its own frame, which stays put. Its
 * objects, one per lane (GetCameraTargetPositionLoc), take one set of numbers as in jass_callperplayer. */
uint32_t jass_eachplayer(jass_t *j, jassCFunction_t native) {
    player_t *const previous = currentplayer;
    jassVar_t built = { 0 };
    jassLaneIds_t ids = { 0 }, *const outer = jass_root(j)->lane_ids;
    FOR_LOOP(k, BZ_JASS_LANES) {
        uint32_t count;
        /* A host without players would leave the shared context in place, and the native would call back here. */
        if (!(currentplayer = jass_getplayerbyindex(k))) continue;
        jass_root(j)->lane_ids = &ids, ids.next = 0;
        if (!(count = native(j))) continue;
        jass_poplane(j, &built, k);
        jass_discard(j, count - 1);
    }
    jass_root(j)->lane_ids = outer;
    currentplayer = previous;
    return built.lanes ? jass_pushlanes(j, &built) : 0;
}

/* An if whose condition differs per player runs its chain once per player, in that player's context: each takes
 * the branch its own machine would. mask holds the first condition's answers; elseif conditions are evaluated per
 * player. A wait or a return inside a branch ends the statement there, for the players after it too, as before
 * per-player values (retail would desync on the wait). */
static void jass_runperplayerif(jass_t *j, token_t const *branch, uint32_t mask) {
    player_t *const previous = currentplayer;
    FOR_LOOP(k, BZ_JASS_LANES) {
        token_t const *taken = branch;
        bool take = mask >> k & 1;
        if (!jass_enterlane(k)) continue;
        while (!take && (taken = taken->elseblock))
            take = !taken->condition || (jass_dotoken(j, taken->condition) && jass_popboolean(j));
        if (take && taken->body) eval_TOKENS(j, taken->body);
        if (jass_yielded(j)) break;
        if (jass_mustreturn(j)) {
            if (k + 1 < BZ_JASS_LANES)
                jass_perplayerlimit("return", "inside a per-player branch ends the function for every player");
            break;
        }
    }
    currentplayer = previous;
}

/* =========================================================================
 * Token evaluators — expression evaluation (jass_dotoken)
 * ========================================================================= */

uint32_t VM_EvalInteger(jass_t *j, token_t const *token) {
    cstring_t s = token->primary;
    if (s && *s == '$') return jass_pushinteger(j, (int32_t)strtol(s + 1, NULL, 16));
    return jass_pushinteger(j, (int32_t)strtol(s, NULL, 0));
}

uint32_t VM_EvalReal(jass_t *j, token_t const *token) {
    return jass_pushnumber(j, jass_real_literal(token->primary));
}

uint32_t VM_EvalString(jass_t *j, token_t const *token) {
    return jass_pushstring(j, token->primary);
}

uint32_t VM_EvalBoolean(jass_t *j, token_t const *token) {
    return jass_pushboolean(j, jass_atob(token->primary));
}

uint32_t VM_EvalIdentifier(jass_t *j, token_t const *token) {
    jassFunc_t const *f = NULL;
    jassVar_t const *v = NULL;
    if (token->flags & TF_FUNCTION) {
        if ((f = find_function(j, token->primary))) {
            return jass_pushfunction(j, f);
        } else {
            return jass_pushnull(j);
        }
    /* Locals shadow globals: optimized maps have globals like "mb" that collide with Blizzard.j parameters. */
    } else if ((v = find_dict(jass_stackvalue(j, 0)->env.locals, token->primary))) {
        return jass_pushvalue(j, v);
    } else if ((v = find_global(j, token->primary))) {
        return jass_pushvalue(j, v);
    } else {
        return jass_pushnull(j);
    }
}

/* Resolve every authored dimension through the VM's existing nested sparse-array representation. */
static void jass_push_array_default(jass_t *j, jassType_t const *type) {
    jassVar_t const value = { .type = type };
    switch (jass_getvarbasetype(&value)) {
        case jasstype_integer: jass_pushinteger(j, 0); break;
        case jasstype_real: jass_pushnumber(j, 0.0f); break;
        case jasstype_boolean: jass_pushboolean(j, false); break;
        default: jass_pushvalue(j, &value); break;
    }
}

/* Scripts hold rawcodes big-endian ('hfoo' == 0x68666F6F); the engine packs the
 * four characters little-endian. The conversion is its own inverse. */
uint32_t jass_rawcode_swap(uint32_t value) {
    return (value >> 24) | ((value >> 8) & 0xFF00u) | ((value << 8) & 0xFF0000u) | (value << 24);
}

/* Convert the masked integer arguments of a native in place before the call.
 * Stack entries own their integers, so variables are not touched. */
static void jass_rawcode_swap_var(jassVar_t *var, bool order) {
    uint32_t value;
    if (var->lanes) {
        FOR_LOOP(k, BZ_JASS_LANES) jass_rawcode_swap_var(&var->lanes[k], order);
        return;
    }
    if (!var->value || jass_getvarbasetype(var) != jasstype_integer) return;
    value = *(uint32_t *)var->value;
    if (!order || value >= 0x01000000u) *(uint32_t *)var->value = jass_rawcode_swap(value);
}

static void jass_rawcode_swap_args(jass_t *j, uint32_t base, uint32_t mask, uint32_t order_mask) {
    for (uint32_t i = 0; i < 31; i++) {
        if (!((mask | order_mask) & (1u << i))) continue;
        if (base + i >= j->num_stack) break;
        jass_rawcode_swap_var(jass_slot(j, base + i), !(mask & (1u << i)));
    }
}

static bool jass_rawcode_lookup(cstring_t name, uint32_t *mask, uint32_t *order_mask) {
    if (!jass_host.rawcodes) return false;
    for (jassRawcode_t const *rc = jass_host.rawcodes; rc->name; rc++) {
        if (strcmp(rc->name, name)) continue;
        *mask = rc->mask;
        *order_mask = rc->order_mask;
        return true;
    }
    return false;
}

uint32_t VM_EvalFourCC(jass_t *j, token_t const *token) {
    uint32_t value = 0;
    for (size_t i = 0; i < 4 && token->primary[i]; i++)
        value = (value << 8) | (unsigned char)token->primary[i];
    return jass_pushinteger(j, value);
}

/* JASS `and`/`or` short-circuit: the right operand runs only when the left one leaves the result open, so
 * `u != null and GetUnitTypeId(u) == 'hfoo'` never calls the native with null. They were __and/__or operator
 * calls before, which evaluated both operands first. A missing value reads as false, as a null argument did there.
 * Per-player operands combine per player; the right one runs once when any player's result is still open. */
static float jass_numbervalue(jassVar_t const *var) {
    if (!var || !var->value) return 0.0f;
    if (jass_getvarbasetype(var) == jasstype_real) return *(float *)var->value;
    if (jass_getvarbasetype(var) == jasstype_integer) return *(int32_t *)var->value;
    return 0.0f;
}

static jassdict_t *jass_declare(jass_t *j, token_t const *token) {
    jassdict_t *item = JASSALLOC(jassdict_t);
    item->value.constant = token->flags & TF_CONSTANT;
    item->value.array = token->flags & TF_ARRAY;
    item->value.uninitialized = token->type == TT_VARDECL && !item->value.array;
    item->value.type = jass_findtype(j, token->primary);
    item->key = token->secondary;
    return item;
}

static void jass_addglobal(jass_t *j, jassdict_t *global) {
    jassdict_t **bucket = &j->global_hash[jass_hash(global->key)];
    ADD_TO_LIST(global, j->globals);
    global->hash_next = *bucket;
    *bucket = global;
}

TOKENFUNC(TYPEDEF) {
    jassType_t *type = JASSALLOC(jassType_t);
    type->name = token->primary;
    type->inherit = jass_findtype(j, token->secondary);
    ADD_TO_LIST(type, j->types);
}

TOKENFUNC(FUNCTION) {
    jassFunc_t *func = JASSALLOC(jassFunc_t);
    jassFunc_t * *bucket;
    func->name = token->primary;
    func->code = token->body;
    func->native = token->flags & TF_NATIVE;
    func->returns = jass_findtype(j, token->secondary);
    FOR_EACH_LIST(token_t, arg, token->args) {
        jassarg_t *jarg = JASSALLOC(jassarg_t);
        jarg->name = arg->secondary;
        jarg->type = jass_findtype(j, arg->primary);
        PUSH_BACK(jassarg_t, jarg, func->args);
    }
    if (token->flags & TF_NATIVE) {
        if (jass_host.natives) {
            jassModule_t const *mod = find_in_array(jass_host.natives, sizeof(jassModule_t), func->name);
            if (mod) func->nativefunc = mod->func;
        }
        if (func->nativefunc) jass_rawcode_lookup(func->name, &func->rawcode_mask, &func->rawcode_order_mask);
    }
    bucket = &j->function_hash[jass_hash(func->name)];
    ADD_TO_LIST(func, j->functions);
    func->hash_next = *bucket;
    *bucket = func;
}

#include "jexec.inc"

/* =========================================================================
 * Buffer / file execution
 * ========================================================================= */

static void jass_remove_comments(string_t buf) {
    bool in_line = false;
    bool in_block = false;
    bool in_string = false;
    bool escaped = false;
    char *src = buf, *dst = buf;
    while (*src) {
        if (!in_line && !in_block) {
            if (in_string) {
                char const ch = *src++;
                *dst++ = ch;
                if (escaped) escaped = false;
                else if (ch == '\\') escaped = true;
                else if (ch == '"') in_string = false;
            }
            else if (*src == '"') { in_string = true; *dst++ = *src++; }
            else if (src[0] == '/' && src[1] == '/') { in_line  = true;  src += 2; }
            else if (src[0] == '/' && src[1] == '*') { in_block = true;  src += 2; }
            else { *dst++ = *src++; }
        } else if (in_line && (*src == '\n' || *src == '\r')) { in_line = false; *dst++ = *src++; }
          else if (in_block && (*src == '\n' || *src == '\r')) { *dst++ = *src++; }
          else if (in_block && src[0] == '*' && src[1] == '/')      { in_block = false; src += 2; }
          else { src++; }
    }
    *dst = '\0';
}

static void jass_remove_bom(string_t buf) {
    unsigned char *u = (unsigned char *)buf;
    if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) { memmove(buf, buf + 3, strlen(buf + 3) + 1); return; }
    if (u[0] == 0xFF && u[1] == 0xFE)                  { memmove(buf, buf + 2, strlen(buf + 2) + 1); return; }
    if (u[0] == 0xFE && u[1] == 0xFF)                  { memmove(buf, buf + 2, strlen(buf + 2) + 1); }
}

/* A script as the parser reads it, in place: comments out (their line breaks stay, so lines keep their numbers) and
 * a byte order mark. jass_check prepares its sources as the VM does. */
void jass_cleansource(string_t buf) {
    jass_remove_comments(buf);
    jass_remove_bom(buf);
}

/* Inspect the same parsed declaration the VM will evaluate, rather than
 * searching source text that may mention the name in a comment or string. */
bool jass_find_integer_call_constant(cstring_t source, uint32_t size, cstring_t name,
                                     cstring_t function, int32_t *value) {
    string_t buffer;
    wordExtractor_t parser;
    token_t *program;
    bool found = false;
    if (!source || !name || !function || !value) return false;
    buffer = jass_alloc((long)size + 4);
    if (!buffer) return false;
    memcpy(buffer, source, size);
    memset(buffer + size, 0, 4);
    jass_remove_comments(buffer);
    jass_remove_bom(buffer);
    parser = MAKE(wordExtractor_t, .buffer = buffer, .start = buffer,
                  .delimiters = jass_syntax[JASS_MODE_JASS].delimiters);
    program = JASS_ParseTokens(&parser);
    if (!parser.error) FOR_EACH_LIST(token_t, token, program) {
        token_t const *call = token->init;
        token_t const *arg = call ? call->args : NULL;
        if (token->type != TT_GLOBAL || !(token->flags & TF_CONSTANT) || !token->secondary ||
            strcmp(token->secondary, name) || !call || call->type != TT_CALL || !call->primary ||
            strcmp(call->primary, function) || !arg || arg->type != TT_INTEGER || arg->next || !arg->primary)
            continue;
        char *end;
        cstring_t text = arg->primary;
        cstring_t digits = *text == '$' ? text + 1 : text;
        long parsed = strtol(digits, &end, *text == '$' ? 16 : 0);
        if (end != digits && *end == '\0' && parsed >= INT32_MIN && parsed <= INT32_MAX) {
            *value = (int32_t)parsed;
            found = true;
        }
        break;
    }
    JASS_FreeTokens(program);
    jass_free(buffer);
    return found;
}

/* Global initializers can call natives before a script entry point establishes its call boundary. */
static void jass_evalprogram(jass_t *j, token_t const *program) {
    jass_t *root = jass_root(j);
    uint32_t base = j->num_stack;
    uint32_t const saved = j->stack_base;
    uint32_t const depth = j->eval_depth, native_depth = root->native_depth;
    jmp_buf jmp;
    if (root->current_coroutine || root->sync_rterror_jmp) { eval_TOKENS(j, program); return; }
    root->sync_work = 0;
    root->sync_rterror_jmp = &jmp;
    if (!setjmp(jmp)) eval_TOKENS(j, program);
    else {
        jass_unwindeval(j, depth);
        jass_discard(j, j->num_stack - base);
        j->stack_base = saved;
        root->native_depth = native_depth;
    }
    if (!j->eval_depth) jass_freeeval(j);
    jass_stack_trim(j, MAX(1u, j->num_stack));
    root->sync_rterror_jmp = NULL;
}

/* Unlink the top-level declarations this VM already has. A newer API description (Reforged's common.j) then adds
 * what the data set's own Scripts\common.j lacks without shadowing it: the two number some constants differently. */
static token_t *jass_dropdeclared(jass_t const *j, token_t *program) {
    token_t * *link = &program;
    while (*link) {
        token_t *t = *link;
        bool const known = (t->type == TT_TYPEDEF && jass_findtype(j, t->primary)) ||
                           (t->type == TT_GLOBAL && find_global(j, t->secondary)) ||
                           (t->type == TT_FUNCTION && find_function(j, t->primary));
        if (!known) {
            link = &t->next;
            continue;
        }
        *link = t->next;
        t->next = NULL;
        JASS_FreeTokens(t);
    }
    return program;
}

bool jass_dobuffer_ex(jass_t *j, string_t buffer, JASSMODE mode) {
    if (!buffer) {
        /* Missing mapscript used to SIGSEGV in jass_remove_comments(NULL). */
        jass_setruntimeerror(j, "null buffer");
        return false;
    }
    jass_remove_comments(buffer);
    jass_remove_bom(buffer);
    if ((uint32_t)mode >= sizeof(jass_syntax) / sizeof(jass_syntax[0])) {
        jass_t *root = jass_root(j);
        root->rterror_pending = true;
        snprintf(root->rterror_message, sizeof(root->rterror_message), "unknown syntax mode");
        return false;
    }
    jassSyntax_t const *syntax = &jass_syntax[mode];
    wordExtractor_t parser = MAKE(wordExtractor_t, .buffer = buffer, .start = buffer, .delimiters = syntax->delimiters);
    token_t *program = syntax->parse(&parser);
    if (parser.error) {
        jass_t *root = jass_root(j);
        root->rterror_pending = true;
        snprintf(root->rterror_message, sizeof(root->rterror_message), "parse error");
        return false;
    }
    if (mode == JASS_MODE_JASS_MISSING) program = jass_dropdeclared(j, program);
    /* A missing constant used to evaluate as null, so a test could quietly register no event. */
    jassCheckError_t error;
    if (mode == JASS_MODE_CHECK_NAMES && !jass_checknames(j, program, &error)) {
        char message[256];
        snprintf(message, sizeof(message), "war3map.j:%u %s %s", error.line, jass_checkname(error.code), error.name);
        JASS_FreeTokens(program);
        jass_setruntimeerror(j, message);
        return false;
    }
    jassprogram_t *owned = JASSALLOC(jassprogram_t);
    owned->tokens = program;
    ADD_TO_LIST(owned, jass_root(j)->programs);
    jassdict_t *previous = j->globals;
    if (mode == JASS_MODE_AI_RESTORE) {
        FOR_EACH_LIST(token_t const, token, program) {
            if (token->type == TT_GLOBAL) jass_addglobal(j, jass_declare(j, token));
            else eval_SINGLETOKEN(j, token);
        }
    } else jass_evalprogram(j, program);
    /* Only common.j constants are reconstructed. Keep the parsed tokens intact for program identity. */
    if (mode == JASS_MODE_AI || mode == JASS_MODE_AI_RESTORE)
        for (jassdict_t *item = j->globals; item != previous; item = item->next) item->value.constant = false;
    return !jass_rterror_pending(j);
}

bool jass_dobuffer(jass_t *j, string_t buffer) {
    return jass_dobuffer_ex(j, buffer, JASS_MODE_JASS);
}

typedef struct {
    uint32_t magic, version, identity, globals, coroutines;
} jassSnapshotHeader_t;

static uint32_t const jass_snapshot_magic = MAKEFOURCC('J', 'S', 'V', 'M');

/* Snapshot identity hashes immutable parser metadata, never process-local addresses. */
static uint32_t jass_snapshot_hashbytes(uint32_t hash, void const *data, size_t size) {
    uint8_t const *bytes = data;
    while (size--) hash = (hash ^ *bytes++) * 16777619u;
    return hash;
}

static uint32_t jass_snapshot_hashstr(uint32_t hash, cstring_t text) {
    uint32_t len = text ? (uint32_t)strlen(text) : 0;
    hash = jass_snapshot_hashbytes(hash, &len, sizeof(len));
    return len ? jass_snapshot_hashbytes(hash, text, len) : hash;
}

static uint32_t jass_snapshot_hashtokens(uint32_t hash, token_t const *token) {
    FOR_EACH_LIST(token_t const, item, token) {
        hash = jass_snapshot_hashbytes(hash, &item->type, sizeof(item->type));
        hash = jass_snapshot_hashbytes(hash, &item->flags, sizeof(item->flags));
        hash = jass_snapshot_hashstr(hash, item->primary);
        hash = jass_snapshot_hashstr(hash, item->secondary);
        hash = jass_snapshot_hashtokens(hash, item->init);
        hash = jass_snapshot_hashtokens(hash, item->body);
        hash = jass_snapshot_hashtokens(hash, item->args);
        hash = jass_snapshot_hashtokens(hash, item->condition);
        hash = jass_snapshot_hashtokens(hash, item->elseblock);
        hash = jass_snapshot_hashtokens(hash, item->index);
    }
    return hash;
}

static uint32_t jass_snapshot_identity(jass_t const *j) {
    uint32_t hash = 2166136261u;
    FOR_EACH_LIST(jassprogram_t const, program, j->programs) hash = jass_snapshot_hashtokens(hash, program->tokens);
    return hash;
}

uint32_t jass_programidentity(jass_t *j) { return jass_snapshot_identity(jass_root(j)); }

bool jass_snapshot_io(jassSnapshot_t *snapshot, void *data, size_t size) {
    return size <= UINT32_MAX && snapshot && snapshot->transfer && snapshot->transfer(snapshot->context, data, (uint32_t)size);
}

static bool jass_snapshot_writestr(jassSnapshot_t *snapshot, cstring_t text) {
    uint32_t len = text ? (uint32_t)strlen(text) + 1 : 0;
    return jass_snapshot_io(snapshot, &len, sizeof(len)) && (!len || jass_snapshot_io(snapshot, (void *)text, len));
}

/* A function by its name in saves (jsave.c). One that cannot be named fails the save. */
static bool jass_snapshot_writefunc(jass_t *j, jassSnapshot_t *snapshot, jassFunc_t const *func) {
    string_t const name = jass_savedname(j, func);
    bool const ok = (name || !func) && jass_snapshot_writestr(snapshot, name);
    if (name) jass_free(name);
    return ok;
}

static bool jass_snapshot_readstr(jassSnapshot_t *snapshot, string_t *text) {
    uint32_t len;
    string_t value = NULL;
    if (!jass_snapshot_io(snapshot, &len, sizeof(len)) || len > BZ_JASS_SNAPSHOT_MAX_STRING) return false;
    if (len) {
        value = jass_alloc(len);
        if (!value || !jass_snapshot_io(snapshot, value, len) || value[len - 1]) { SAFE_DELETE(value, jass_free); return false; }
    }
    *text = value;
    return true;
}

/* A handle's own data without the zeros at its end: a game cache has room for thousands of entries. */
static bool jass_snapshot_writeowned(jassSnapshot_t *snapshot, handle_t value, uint32_t size) {
    uint32_t used = size;
    while (used && !((uint8_t const *)value)[used - 1]) used--;
    return jass_snapshot_io(snapshot, &size, sizeof(size)) && jass_snapshot_io(snapshot, &used, sizeof(used)) &&
        (!used || jass_snapshot_io(snapshot, value, used));
}

static bool jass_snapshot_readowned(jassSnapshot_t *snapshot, handle_t value, uint32_t size) {
    uint32_t used;
    if (!jass_snapshot_io(snapshot, &used, sizeof(used)) || used > size) return false;
    memset(value, 0, size);
    return !used || jass_snapshot_io(snapshot, value, used);
}

static uint32_t jass_snapshot_arraycount(jassArrayTable_t const *table) { return table ? table->count : 0; }

typedef enum {
    JASS_SNAPSHOT_HANDLE_NULL = 0,
    JASS_SNAPSHOT_HANDLE_VALUE = 1,
    JASS_SNAPSHOT_HANDLE_HOST,
    JASS_SNAPSHOT_HANDLE_OWNED,
    JASS_SNAPSHOT_HANDLE_FUNCTION,
    JASS_SNAPSHOT_HANDLE_IDENTIFIED, /* a public number and concrete type, followed by its payload or a retired marker */
    JASS_SNAPSHOT_HANDLE_FORMER, /* the same for a value whose object is living and goes by another number, or none, now */
} jassSnapshotHandleType_t;

typedef struct jass_snapshot_handle_s {
    struct jass_snapshot_handle_s *next;
    uint32_t id, size;
    cstring_t type;
    handle_t value;
    jassref_t *ref;
} jassSnapshotHandle_t;

/* Item pools contain only inline weights/rawcodes, and an ability its rawcode; the VM codec preserves their shared
 * identity. */
static bool jass_snapshot_ownedhandle(cstring_t type) {
    static cstring_t const types[] = {
        "sound", "camerasetup", "rect", "location", "force", "gamecache", "region", "fogmodifier",
        "version", "itemtype", "attacktype", "damagetype", "weapontype", "soundtype", "pathingtype",
        "mousebuttontype", "aidifficulty", "playerscore", "itempool", "unitpool", "trackable", "defeatcondition",
        "image", "ubersplat", "ability"
    };
    FOR_LOOP(i, sizeof(types) / sizeof(*types)) if (!strcmp(type, types[i])) return true;
    return false;
}

static bool jass_snapshot_functionhandle(cstring_t type) {
    static cstring_t const types[] = { "boolexpr", "conditionfunc", "filterfunc" };
    FOR_LOOP(i, sizeof(types) / sizeof(*types)) if (!strcmp(type, types[i])) return true;
    return false;
}

/* What a VM-owned object gets at least: a damaged size must not leave a native reading past it. */
static uint32_t jass_snapshot_objectroom(cstring_t type, uint32_t size) {
    uint32_t const least = !strcmp(type, "location") ? sizeof(vec2_t) : !strcmp(type, "rect") ? sizeof(box2_t) :
                           BZ_JASS_SNAPSHOT_OBJECT_ROOM;
    return MAX(size, least);
}

/* Where the load keeps the object with this id, or will once it has read it. A hashtable can hold thousands of them. */
static jassSnapshotHandle_t **jass_snapshot_findhandle(jassSnapshot_t *snapshot, uint32_t id) {
    if (!snapshot->handles) snapshot->handles = jass_alloc(BZ_JASS_SNAPSHOT_CHAINS * sizeof(jassSnapshotHandle_t *));
    jassSnapshotHandle_t **item = (jassSnapshotHandle_t **)snapshot->handles + id % BZ_JASS_SNAPSHOT_CHAINS;
    while (*item && (*item)->id != id) item = &(*item)->next;
    return item;
}

static void jass_snapshot_freehandles(jassSnapshot_t *snapshot) {
    jassSnapshotHandle_t **const chains = snapshot->handles;
    FOR_LOOP(i, chains ? BZ_JASS_SNAPSHOT_CHAINS : 0) DELETE_LIST(jassSnapshotHandle_t, chains[i], jass_free);
    SAFE_DELETE(snapshot->handles, jass_free);
}

/* What a handle is saved as: the type its object was made with, though the variable's may be wider (`handle`). The
 * return bug can put it into a variable of another type altogether, and a load takes only that variable's then. */
static jassType_t const *jass_snapshot_handletype(jassVar_t const *var) {
    jassType_t const *const own = jass_objecttype(var);
    return is_handle_convertible(own, var->type) ? own : var->type;
}

/* False when the save has a name that no function here goes by. */
static bool jass_snapshot_readfunc(jass_t *j, jassSnapshot_t *snapshot, jassFunc_t const **func) {
    string_t name = NULL;
    if (!jass_snapshot_readstr(snapshot, &name)) return false;
    *func = name ? jass_savedfunction(j, name) : NULL;
    bool const ok = !name || *func;
    SAFE_DELETE(name, jass_free);
    return ok;
}

/* How a handle is written, and its host id. A retired value carries no payload, and neither do a renderer-only
 * terrain deformation and a host object the host no longer knows. VM-owned and function handles must bypass the host:
 * a host miss means stale only for host-owned domains. What the return bug put there is no payload of this type, but
 * the host knows its own objects: a unit that came as a widget is one. */
static bool jass_snapshot_encoding(jassVar_t const *var, cstring_t type, uint32_t *encoding, uint32_t *id) {
    bool const own = !strcmp(jass_objecttype(var)->name, type);
    *encoding = JASS_SNAPSHOT_HANDLE_NULL;
    if (!strcmp(type, "terraindeformation") || (var->ref && var->ref->invalid) || jass_handleended(var)) return true;
    if (own && jass_valuehandle(type)) *encoding = JASS_SNAPSHOT_HANDLE_VALUE;
    else if (own && jass_snapshot_ownedhandle(type) && var->ref && var->ref->size) *encoding = JASS_SNAPSHOT_HANDLE_OWNED;
    else if (own && jass_snapshot_functionhandle(type)) *encoding = JASS_SNAPSHOT_HANDLE_FUNCTION;
    else if (!jass_host.SaveHandle) {
        fprintf(stderr, "JASS snapshot: cannot encode %s handle\n", type);
        return false;
    } else if (jass_host.SaveHandle(type, var->value, id)) *encoding = JASS_SNAPSHOT_HANDLE_HOST;
    return true;
}

/* A handle's public number, which a retired one keeps too, with its own type. A load checks it against the object's
 * own, so a value whose object has another number now, or none, says so: a pool's slot freed or given to the next
 * object, or an object whose number went to another. The load refused the whole save there. Only an encoded object
 * still has a slot to read. An object without a number has its type here when the variable's is another: a lightning
 * bolt in a `handle` variable used to load as null. */
static bool jass_snapshot_writenumber(jassSnapshot_t *snapshot, jassVar_t const *var, uint32_t encoding) {
    jassNumber_t const number = var->ref ? var->ref->number : (jassNumber_t){ 0 };
    jassType_t const *const type = jass_snapshot_handletype(var);
    uint32_t tag = JASS_SNAPSHOT_HANDLE_IDENTIFIED;
    if (!number.id && type == var->type) return true;
    if (number.id && (encoding == JASS_SNAPSHOT_HANDLE_HOST || encoding == JASS_SNAPSHOT_HANDLE_FUNCTION)) {
        uint32_t const *slot = jass_host.Numbers->Slot(var->value, type->name);
        if (!slot || !jass_samenumber(number, (jassNumber_t){ *slot, jass_host.Numbers->Life(*slot) }))
            tag = JASS_SNAPSHOT_HANDLE_FORMER;
    }
    return jass_snapshot_io(snapshot, &tag, sizeof(tag)) &&
        jass_snapshot_io(snapshot, (void *)&number, sizeof(number)) && jass_snapshot_writestr(snapshot, type->name);
}

/* Handles use explicit encodings: native IDs relocate through the host, while safe VM-owned payloads carry identity+bytes. */
static bool jass_snapshot_writehandle(jass_t *j, jassSnapshot_t *snapshot, jassVar_t const *var) {
    jassref_t *ref = var->ref;
    cstring_t const type = jass_snapshot_handletype(var)->name;
    uint32_t encoding, id = 0;
    if (!jass_snapshot_encoding(var, type, &encoding, &id) || !jass_snapshot_writenumber(snapshot, var, encoding) ||
        !jass_snapshot_io(snapshot, &encoding, sizeof(encoding))) return false;
    switch (encoding) {
    case JASS_SNAPSHOT_HANDLE_VALUE: return jass_snapshot_io(snapshot, var->value, sizeof(uint32_t));
    case JASS_SNAPSHOT_HANDLE_HOST: return jass_snapshot_io(snapshot, &id, sizeof(id));
    case JASS_SNAPSHOT_HANDLE_FUNCTION: return jass_snapshot_writefunc(j, snapshot, var->value);
    case JASS_SNAPSHOT_HANDLE_OWNED:
        return jass_snapshot_io(snapshot, &ref->id, sizeof(ref->id)) && jass_snapshot_writeowned(snapshot, var->value, ref->size);
    default: return true;
    }
}

static bool jass_snapshot_identified_ok(cstring_t kind, uint32_t encoding) {
    static cstring_t const owned[] = {
        "location", "rect", "force", "sound", "camerasetup", "gamecache", "itempool", "unitpool", "trackable",
        "defeatcondition"
    };
    static cstring_t const host[] = {
        "group", "timer", "trigger", "unit", "item", "destructable", "widget", "effect", "dialog", "button",
        "multiboard", "multiboarditem", "leaderboard", "quest", "questitem", "region", "hashtable",
        "timerdialog", "event", "fogmodifier", "triggercondition", "triggeraction", "player", "minimapicon"
    };
    if (jass_snapshot_functionhandle(kind))
        return encoding == JASS_SNAPSHOT_HANDLE_NULL || encoding == JASS_SNAPSHOT_HANDLE_FUNCTION;
    FOR_LOOP(i, sizeof(owned) / sizeof(*owned))
        if (!strcmp(kind, owned[i]))
            return encoding == JASS_SNAPSHOT_HANDLE_NULL || encoding == JASS_SNAPSHOT_HANDLE_OWNED;
    FOR_LOOP(i, sizeof(host) / sizeof(*host))
        if (!strcmp(kind, host[i]))
            return encoding == JASS_SNAPSHOT_HANDLE_NULL || encoding == JASS_SNAPSHOT_HANDLE_HOST;
    return false;
}

static bool jass_snapshot_readhandle(jass_t *j, jassSnapshot_t *snapshot, jassVar_t *var) {
    uint32_t encoding, id, size, *slot;
    jassNumber_t number = { 0 };
    bool identified = false; /* the number is still its living object's own */
    jassType_t const *type = var->type;
    handle_t value;
    string_t name = NULL;
    if (!jass_snapshot_io(snapshot, &encoding, sizeof(encoding))) return false;
    if (encoding == JASS_SNAPSHOT_HANDLE_IDENTIFIED || encoding == JASS_SNAPSHOT_HANDLE_FORMER) {
        bool const former = encoding == JASS_SNAPSHOT_HANDLE_FORMER;
        if (!jass_snapshot_io(snapshot, &number, sizeof(number)) ||
            (number.id && (!jass_host.Numbers || !jass_host.Numbers->Valid(number.id))) ||
            !jass_snapshot_readstr(snapshot, &name)) return false;
        identified = number.id && !former;
        type = name ? jass_findtype(j, name) : NULL;
        SAFE_DELETE(name, jass_free);
        if (!type || !is_handle_convertible(type, var->type) ||
            !jass_snapshot_io(snapshot, &encoding, sizeof(encoding)) ||
            (number.id && !jass_snapshot_identified_ok(type->name, encoding))) return false;
    }
    if (encoding == JASS_SNAPSHOT_HANDLE_NULL) {
        if (number.id) {
            /* Keep a non-null VM value for equality and H2I; ordinary natives see an invalid handle. */
            var->value = jass_alloc(1);
            if (!var->value) return false;
            var->ref = jass_alloc(sizeof(*var->ref));
            if (!var->ref) return false;
            *var->ref = (jassref_t){ .refs = 1, .invalid = true, .number = number, .type = type };
        } else var->value = NULL;
        return true;
    }
    if (encoding == JASS_SNAPSHOT_HANDLE_VALUE) {
        if (!jass_valuehandle(type->name) || !(var->value = jass_alloc(sizeof(uint32_t))) ||
            !jass_snapshot_io(snapshot, var->value, sizeof(uint32_t))) return false;
        var->ref = jass_alloc(sizeof(*var->ref));
        if (!var->ref) return false;
        *var->ref = (jassref_t){ .refs = 1, .size = sizeof(uint32_t), .type = type };
        return true;
    }
    if (encoding == JASS_SNAPSHOT_HANDLE_HOST) {
        if (!jass_snapshot_io(snapshot, &id, sizeof(id))) return false;
        if (!jass_host.LoadHandle || !(value = jass_host.LoadHandle(type->name, id)) ||
            (identified && (!(slot = jass_host.Numbers->Slot(value, type->name)) || *slot != number.id))) {
            fprintf(stderr, "JASS snapshot: cannot resolve %s handle %u\n", type->name, id);
            return false;
        }
        jassref_t ref = { .refs = 1, .serial = jass_hostserial(value, type->name), .number = number, .type = type };
        var->ref = jass_lightref(j, value, ref);
        if (!var->ref) return false;
        var->value = value;
        return true;
    }
    if (encoding == JASS_SNAPSHOT_HANDLE_FUNCTION) {
        jassFunc_t const *func = NULL;
        if (!jass_snapshot_functionhandle(type->name) || !jass_snapshot_readfunc(j, snapshot, &func) || !func) return false;
        var->value = (handle_t)func;
        if (identified) *jass_functionnumber(var->value) = number.id;
        return (var->ref = jass_lightref(j, var->value, (jassref_t){ .refs = 1, .number = number, .type = type })) != NULL;
    }
    if (encoding != JASS_SNAPSHOT_HANDLE_OWNED || !jass_snapshot_ownedhandle(type->name) ||
        !jass_snapshot_io(snapshot, &id, sizeof(id)) || !id ||
        !jass_snapshot_io(snapshot, &size, sizeof(size)) || !size || size > BZ_JASS_SNAPSHOT_MAX_OWNED) return false;
    jassSnapshotHandle_t **const kept = jass_snapshot_findhandle(snapshot, id), *item = *kept;
    if (item) {
        if (item->size != size || !jass_samenumber(item->ref->number, number) || strcmp(item->type, type->name) ||
            !jass_snapshot_readowned(snapshot, item->value, size)) return false;
        var->value = item->value; var->ref = item->ref; var->ref->refs++;
        return true;
    }
    item = jass_alloc(sizeof(*item));
    if (!item || !(item->value = jass_alloc(jass_snapshot_objectroom(type->name, size))) || !(item->ref = jass_alloc(sizeof(*item->ref))) ||
        !jass_snapshot_readowned(snapshot, item->value, size)) {
        if (item) { SAFE_DELETE(item->value, jass_free); SAFE_DELETE(item->ref, jass_free); jass_free(item); }
        return false;
    }
    item->id = id; item->size = size; item->type = type->name;
    *item->ref = (jassref_t){ .refs = 1, .size = size, .id = id, .number = number, .type = type };
    *kept = item;
    var->value = item->value; var->ref = item->ref;
    jass_root(j)->next_handle_id = MAX(jass_root(j)->next_handle_id, id);
    return true;
}

/* Values carry their declared type. The presence tag distinguishes null, a value/array, lanes and unassigned locals. */
bool jass_snapshot_writevar(jass_t *j, jassSnapshot_t *snapshot, jassVar_t const *var) {
    uint32_t present = var->lanes ? BZ_JASS_SNAPSHOT_PERPLAYER : var->value || var->_array;
    uint32_t count = jass_snapshot_arraycount(var->_array);
    JASSTYPEID base;
    if (!var->type) { fprintf(stderr, "JASS snapshot: value has no declared type\n"); return false; }
    base = jass_getvarbasetype(var);
    if (var->uninitialized) present = BZ_JASS_SNAPSHOT_UNINITIALIZED;
    if (!jass_snapshot_writestr(snapshot, var->type ? var->type->name : NULL) ||
        !jass_snapshot_io(snapshot, &present, sizeof(present)) ||
        !jass_snapshot_io(snapshot, &count, sizeof(count))) return false;
    if (present == BZ_JASS_SNAPSHOT_UNINITIALIZED) return !count;
    if (var->_array) FOR_EACH_LIST(jassArray_t const, item, var->_array->items)
        if (!jass_snapshot_io(snapshot, (void *)&item->index, sizeof(item->index)) ||
            !jass_snapshot_writevar(j, snapshot, &item->value)) return false;
    if (present == BZ_JASS_SNAPSHOT_PERPLAYER) {
        FOR_LOOP(k, BZ_JASS_LANES) if (!jass_snapshot_writevar(j, snapshot, &var->lanes[k])) return false;
        return true;
    }
    if (!present || count) return true;
    switch (base) {
    case jasstype_integer: return jass_snapshot_io(snapshot, var->value, sizeof(int32_t));
    case jasstype_real: return jass_snapshot_io(snapshot, var->value, sizeof(float));
    case jasstype_boolean: return jass_snapshot_io(snapshot, var->value, sizeof(bool));
    case jasstype_string: return jass_snapshot_writestr(snapshot, var->value);
    case jasstype_code: return jass_snapshot_writefunc(j, snapshot, var->value);
    case jasstype_handle: return jass_snapshot_writehandle(j, snapshot, var);
    default: fprintf(stderr, "JASS snapshot: unsupported value type %s\n", var->type->name); return false;
    }
}

bool jass_snapshot_readvar(jass_t *j, jassSnapshot_t *snapshot, jassVar_t *var) {
    string_t type = NULL, text = NULL;
    uint32_t present, count;
    jassType_t const *declared;
    if (!jass_snapshot_readstr(snapshot, &type) || !type || !(declared = jass_findtype(j, type)) ||
        !jass_snapshot_io(snapshot, &present, sizeof(present)) || present > BZ_JASS_SNAPSHOT_UNINITIALIZED ||
        !jass_snapshot_io(snapshot, &count, sizeof(count)) || count > BZ_JASS_SNAPSHOT_MAX_COUNT) {
        SAFE_DELETE(type, jass_free); return false;
    }
    SAFE_DELETE(type, jass_free);
    var->type = declared;
    var->uninitialized = present == BZ_JASS_SNAPSHOT_UNINITIALIZED;
    if (var->uninitialized) return !count;
    if (present == BZ_JASS_SNAPSHOT_PERPLAYER) {
        if (count) return false;
        var->lanes = jass_alloc(BZ_JASS_LANES * sizeof(jassVar_t));
        FOR_LOOP(k, BZ_JASS_LANES)
            if (!jass_snapshot_readvar(j, snapshot, &var->lanes[k]) || var->lanes[k].lanes) return false;
        return true;
    }
    FOR_LOOP(i, count) {
        uint32_t index;
        if (!jass_snapshot_io(snapshot, &index, sizeof(index)) ||
            !jass_snapshot_readvar(j, snapshot, ensure_array_value(j, var, index))) return false;
    }
    if (!present || count) return present == !!count;
    switch (jass_getvarbasetype(var)) {
    case jasstype_integer: return (var->value = jass_alloc(sizeof(int32_t))) && jass_snapshot_io(snapshot, var->value, sizeof(int32_t));
    case jasstype_real: return (var->value = jass_alloc(sizeof(float))) && jass_snapshot_io(snapshot, var->value, sizeof(float));
    case jasstype_boolean: return (var->value = jass_alloc(sizeof(bool))) && jass_snapshot_io(snapshot, var->value, sizeof(bool));
    case jasstype_string:
        if (!jass_snapshot_readstr(snapshot, &text) || !text) return false;
        var->value = text; return true;
    case jasstype_code:
        return jass_snapshot_readfunc(j, snapshot, (jassFunc_t const **)&var->value) && var->value;
    case jasstype_handle:
        if (!jass_snapshot_readhandle(j, snapshot, var)) return false;
        jass_holdnumber(var);
        return true;
    default: fprintf(stderr, "JASS snapshot: unsupported value type %s\n", var->type->name); return false;
    }
}

static uint32_t jass_snapshot_globalcount(jass_t const *j) {
    uint32_t count = 0;
    FOR_EACH_LIST(jassdict_t const, item, j->globals) if (!item->value.constant) count++;
    return count;
}

static uint32_t jass_snapshot_coroutinecount(jass_t const *j) {
    uint32_t count = 0;
    FOR_EACH_LIST(jasscoroutine_t const, co, j->coroutines) if (!co->done) count++;
    return count;
}

static bool jass_snapshot_findtoken(token_t const *token, token_t const *wanted, uint32_t *ordinal, uint32_t *found) {
    FOR_EACH_LIST(token_t const, item, token) {
        uint32_t current = (*ordinal)++;
        if (item == wanted) { *found = current; return true; }
        if (jass_snapshot_findtoken(item->init, wanted, ordinal, found) ||
            jass_snapshot_findtoken(item->body, wanted, ordinal, found) ||
            jass_snapshot_findtoken(item->args, wanted, ordinal, found) ||
            jass_snapshot_findtoken(item->condition, wanted, ordinal, found) ||
            jass_snapshot_findtoken(item->elseblock, wanted, ordinal, found) ||
            jass_snapshot_findtoken(item->index, wanted, ordinal, found)) return true;
    }
    return false;
}

static uint32_t jass_snapshot_tokenid(jass_t const *j, token_t const *wanted) {
    uint32_t ordinal = 0, found = UINT32_MAX;
    if (!wanted) return UINT32_MAX;
    FOR_EACH_LIST(jassprogram_t const, program, j->programs)
        if (jass_snapshot_findtoken(program->tokens, wanted, &ordinal, &found)) return found;
    return UINT32_MAX;
}

static token_t const *jass_snapshot_gettoken(token_t const *token, uint32_t wanted, uint32_t *ordinal) {
    FOR_EACH_LIST(token_t const, item, token) {
        if ((*ordinal)++ == wanted) return item;
        token_t const *found = jass_snapshot_gettoken(item->init, wanted, ordinal);
        if (!found) found = jass_snapshot_gettoken(item->body, wanted, ordinal);
        if (!found) found = jass_snapshot_gettoken(item->args, wanted, ordinal);
        if (!found) found = jass_snapshot_gettoken(item->condition, wanted, ordinal);
        if (!found) found = jass_snapshot_gettoken(item->elseblock, wanted, ordinal);
        if (!found) found = jass_snapshot_gettoken(item->index, wanted, ordinal);
        if (found) return found;
    }
    return NULL;
}

static token_t const *jass_snapshot_token(jass_t const *j, uint32_t wanted) {
    uint32_t ordinal = 0;
    if (wanted == UINT32_MAX) return NULL;
    FOR_EACH_LIST(jassprogram_t const, program, j->programs) {
        token_t const *found = jass_snapshot_gettoken(program->tokens, wanted, &ordinal);
        if (found) return found;
    }
    return NULL;
}

static uint32_t jass_snapshot_dictcount(jassdict_t const *dict) {
    uint32_t count = 0;
    FOR_EACH_LIST(jassdict_t const, item, dict) count++;
    return count;
}

static bool jass_snapshot_writedict(jass_t *j, jassSnapshot_t *snapshot, jassdict_t const *dict) {
    uint32_t count = jass_snapshot_dictcount(dict);
    if (!jass_snapshot_io(snapshot, &count, sizeof(count))) return false;
    FOR_EACH_LIST(jassdict_t const, item, dict)
        if (!jass_snapshot_writestr(snapshot, item->key) || !jass_snapshot_writevar(j, snapshot, &item->value)) return false;
    return true;
}

static bool jass_snapshot_readdict(jass_t *j, jassSnapshot_t *snapshot, jassdict_t * *dict) {
    uint32_t count;
    if (!jass_snapshot_io(snapshot, &count, sizeof(count)) || count > BZ_JASS_SNAPSHOT_MAX_COUNT) return false;
    FOR_LOOP(i, count) {
        jassdict_t *item = JASSALLOC(jassdict_t);
        string_t name = NULL;
        if (!jass_snapshot_readstr(snapshot, &name) || !name || find_dict(*dict, name)) {
            SAFE_DELETE(name, jass_free); jass_free(item); return false;
        }
        item->key = name;
        if (!jass_snapshot_readvar(j, snapshot, &item->value)) { jass_deletedict(item); return false; }
        PUSH_BACK(jassdict_t, item, *dict);
    }
    return true;
}

static bool jass_snapshot_writecontext_handle(jassSnapshot_t *snapshot, cstring_t type, handle_t value) {
    uint32_t present = value != NULL, id = 0;

    if (!present) return jass_snapshot_io(snapshot, &present, sizeof(present));
    if (!jass_host.SaveHandle) {
        fprintf(stderr, "JASS snapshot: no host codec for %s context handle\n", type);
        return false;
    }
    if (!jass_host.SaveHandle(type, value, &id)) {
        /* Match global-handle semantics: host-owned objects may disappear while a yielded
         * coroutine still retains them in its event context. A stale context handle is
         * observationally null after the object has been removed, so do not make the
         * entire save fail merely because that coroutine has not resumed yet. */
        present = false;
        fprintf(stderr, "JASS snapshot: stale %s context handle %p saved as null\n", type, value);
        return jass_snapshot_io(snapshot, &present, sizeof(present));
    }

    return jass_snapshot_io(snapshot, &present, sizeof(present)) &&
        jass_snapshot_io(snapshot, &id, sizeof(id));
}

static bool jass_snapshot_writecontext(jass_t *j, jassSnapshot_t *snapshot, jassContext_t const *context) {
    struct { cstring_t type; handle_t value; } handles[] = {
        { "trigger", context->trigger }, { "unit", context->unit }, { "unit", context->enumunit },
        { "unit", context->source },
        { "unit", context->soldUnit }, { "unit", context->filter_unit },
        { "player", context->playerState }, { "player", context->localPlayerState },
        { "timer", context->timer }, { "region", context->region },
    };
    if (!jass_snapshot_writefunc(j, snapshot, context->func) ||
        !jass_snapshot_io(snapshot, (void *)&context->eventValue, sizeof(context->eventValue)) ||
        !jass_snapshot_io(snapshot, (void *)&context->eventAmount, sizeof(context->eventAmount)) ||
        !jass_snapshot_io(snapshot, (void *)&context->eventType, sizeof(context->eventType)) ||
        !jass_snapshot_io(snapshot, (void *)&context->soldUnitSpawnTime, sizeof(context->soldUnitSpawnTime)) ||
        !jass_snapshot_io(snapshot, (void *)&context->dialog_id, sizeof(context->dialog_id)) ||
        !jass_snapshot_io(snapshot, (void *)&context->dialog_button_id, sizeof(context->dialog_button_id)) ||
        !jass_snapshot_io(snapshot, (void *)&context->point, sizeof(context->point)) ||
        !jass_snapshot_io(snapshot, (void *)&context->hasPoint, sizeof(context->hasPoint)) ||
        !jass_snapshot_io(snapshot, (void *)&context->timer_generation, sizeof(context->timer_generation)) ||
        !jass_snapshot_io(snapshot, (void *)&context->timer_pending, sizeof(context->timer_pending))) return false;
    FOR_LOOP(i, sizeof(handles) / sizeof(*handles))
        if (!jass_snapshot_writecontext_handle(snapshot, handles[i].type, handles[i].value)) return false;
    return true;
}

static bool jass_snapshot_readcontext(jass_t *j, jassSnapshot_t *snapshot, jassContext_t *context) {
    struct { cstring_t type; handle_t *value; } handles[] = {
        { "trigger", (handle_t *)&context->trigger }, { "unit", (handle_t *)&context->unit },
        { "unit", (handle_t *)&context->enumunit }, { "unit", (handle_t *)&context->source },
        { "unit", (handle_t *)&context->soldUnit }, { "unit", (handle_t *)&context->filter_unit },
        { "player", (handle_t *)&context->playerState },
        { "player", (handle_t *)&context->localPlayerState }, { "timer", &context->timer },
        { "region", &context->region },
    };
    if (!jass_snapshot_readfunc(j, snapshot, &context->func) ||
        !jass_snapshot_io(snapshot, &context->eventValue, sizeof(context->eventValue)) ||
        !jass_snapshot_io(snapshot, &context->eventAmount, sizeof(context->eventAmount)) ||
        !jass_snapshot_io(snapshot, &context->eventType, sizeof(context->eventType)) ||
        !jass_snapshot_io(snapshot, &context->soldUnitSpawnTime, sizeof(context->soldUnitSpawnTime)) ||
        !jass_snapshot_io(snapshot, &context->dialog_id, sizeof(context->dialog_id)) ||
        !jass_snapshot_io(snapshot, &context->dialog_button_id, sizeof(context->dialog_button_id)) ||
        !jass_snapshot_io(snapshot, &context->point, sizeof(context->point)) ||
        !jass_snapshot_io(snapshot, &context->hasPoint, sizeof(context->hasPoint)) ||
        !jass_snapshot_io(snapshot, &context->timer_generation, sizeof(context->timer_generation)) ||
        !jass_snapshot_io(snapshot, &context->timer_pending, sizeof(context->timer_pending)) ||
        context->hasPoint > 1 || context->timer_pending > 1) return false;
    FOR_LOOP(i, sizeof(handles) / sizeof(*handles)) {
        uint32_t present, id;
        if (!jass_snapshot_io(snapshot, &present, sizeof(present)) || present > 1) return false;
        if (present && (!jass_snapshot_io(snapshot, &id, sizeof(id)) || !jass_host.LoadHandle ||
            !(*handles[i].value = jass_host.LoadHandle(handles[i].type, id)))) return false;
    }
    return true;
}

static bool jass_snapshot_writecoroutines(jass_t *j, jassSnapshot_t *snapshot) {
    uint32_t count = jass_snapshot_coroutinecount(j), now = jass_gettime();
    if (!jass_snapshot_io(snapshot, &count, sizeof(count))) return false;
    FOR_EACH_LIST(jasscoroutine_t const, co, j->coroutines) {
        uint32_t frames = 0, remaining = co->wake_time > now ? co->wake_time - now : 0;
        if (co->done) continue;
        FOR_EACH_LIST(jassCoroutineframe_t const, frame, co->frames) frames++;
        if (!jass_snapshot_writecontext(j, snapshot, &co->state->context) ||
            !jass_snapshot_io(snapshot, (void *)co->held, sizeof(co->held)) ||
            !jass_snapshot_io(snapshot, &remaining, sizeof(remaining)) ||
            !jass_snapshot_io(snapshot, &frames, sizeof(frames))) return false;
        FOR_EACH_LIST(jassCoroutineframe_t const, frame, co->frames) {
            uint32_t body = jass_snapshot_tokenid(j, frame->body), pc = jass_snapshot_tokenid(j, frame->pc);
            /* Only a loop counts its turns, so a condition's answer has that field. */
            uint32_t const count = frame->type == JASS_FRAME_IF_CONDITION ? frame->condition_mask : frame->loop_count;
            if ((frame->body && body == UINT32_MAX) || (frame->pc && pc == UINT32_MAX) ||
                !jass_snapshot_io(snapshot, (void *)&frame->type, sizeof(frame->type)) ||
                !jass_snapshot_writefunc(j, snapshot, frame->func) ||
                !jass_snapshot_io(snapshot, &body, sizeof(body)) || !jass_snapshot_io(snapshot, &pc, sizeof(pc)) ||
                !jass_snapshot_io(snapshot, (void *)&count, sizeof(count)) ||
                !jass_snapshot_writedict(j, snapshot, frame->locals)) return false;
        }
    }
    return true;
}

/* The saved program counter follows the suspending call, including at the end of a block. Only
 * TriggerSleepAction belongs to the script clock. A sound wait or AI Sleep still uses game time. */
static bool jass_snapshot_scriptwait(jassCoroutineframe_t const *frame) {
    for (token_t const *t = frame->body; t && t != frame->pc; t = t->next)
        if (t->next == frame->pc)
            return t->type == TT_CALL && t->primary && !strcmp(t->primary, "TriggerSleepAction");
    return false;
}

static bool jass_snapshot_readheld(jassSnapshot_t *snapshot, jasscoroutine_t *co) {
    jassNumber_t held[JASS_HELD_COUNT];
    if (!jass_snapshot_io(snapshot, held, sizeof(held))) return false;
    FOR_LOOP(i, JASS_HELD_COUNT) {
        if (!held[i].id) continue;
        if (!jass_host.Numbers || !jass_host.Numbers->Valid(held[i].id)) return false;
        jass_holdanswer(co, i, held[i]);
    }
    return true;
}

/* A function called as an if's condition waits above the frame that takes its answer. The save has no word of `not` or
 * of who wants the answer: the script and the frames tell. `above` is NULL when the function has returned already. */
static bool jass_snapshot_readcondition(jassCoroutineframe_t *frame, jassCoroutineframe_t *above) {
    if (frame->type != JASS_FRAME_IF_CONDITION) return true;
    if (!frame->body || !frame->body->condition || (above && above->type != JASS_FRAME_FUNCTION)) return false;
    frame->negate_condition = jass_conditionnegated(frame->body->condition);
    frame->condition_mask = frame->loop_count;
    frame->loop_count = 0;
    if (above) above->return_boolean = true;
    return true;
}

static void jass_snapshot_markarguments(jassCoroutineframe_t *frame) {
    if (!frame->func) return;
    FOR_EACH_LIST(jassarg_t const, arg, frame->func->args)
        FOR_EACH_LIST(jassdict_t, local, frame->locals) if (!strcmp(local->key, arg->name)) local->argument = true;
}

static bool jass_snapshot_readcoroutines(jass_t *j, jassSnapshot_t *snapshot, jasscoroutine_t * *list) {
    uint32_t count, now = jass_gettime();
    if (!jass_snapshot_io(snapshot, &count, sizeof(count)) || count > BZ_JASS_SNAPSHOT_MAX_COUNT) return false;
    FOR_LOOP(i, count) {
        jass_t *state = JASSALLOC(jass_t);
        jasscoroutine_t *co = JASSALLOC(jasscoroutine_t);
        jassCoroutineframe_t * *tail = &co->frames, *above = NULL;
        uint32_t remaining, frames;
        memcpy(state, j, sizeof(*state));
        jass_reset_cloned_state(state);
        memset(&state->context, 0, sizeof(state->context));
        state->root = j;
        co->state = state; co->wake_time = now; co->yielded = true;
        if (!jass_snapshot_readcontext(j, snapshot, &state->context) || !jass_snapshot_readheld(snapshot, co) ||
            !jass_snapshot_io(snapshot, &remaining, sizeof(remaining)) ||
            !jass_snapshot_io(snapshot, &frames, sizeof(frames)) || !frames || frames > BZ_JASS_SNAPSHOT_MAX_COUNT) {
            jass_free_coroutine(co); return false;
        }
        co->wake_time += remaining;
        FOR_LOOP(k, frames) {
            jassCoroutineframe_t *frame = JASSALLOC(jassCoroutineframe_t);
            uint32_t body, pc;
            memset(frame, 0, sizeof(*frame));
            if (!jass_snapshot_io(snapshot, &frame->type, sizeof(frame->type)) || frame->type > JASS_FRAME_IF_CONDITION ||
                !jass_snapshot_readfunc(j, snapshot, &frame->func) ||
                !jass_snapshot_io(snapshot, &body, sizeof(body)) || !jass_snapshot_io(snapshot, &pc, sizeof(pc)) ||
                !jass_snapshot_io(snapshot, &frame->loop_count, sizeof(frame->loop_count)) ||
                !jass_snapshot_readdict(j, snapshot, &frame->locals)) {
                jass_free_frame(co, frame); jass_free_coroutine(co); return false;
            }
            jass_snapshot_markarguments(frame);
            frame->body = jass_snapshot_token(j, body); frame->pc = jass_snapshot_token(j, pc);
            if ((body != UINT32_MAX && !frame->body) || (pc != UINT32_MAX && !frame->pc) ||
                (frame->type == JASS_FRAME_FUNCTION && !frame->func) || !jass_snapshot_readcondition(frame, above)) {
                jass_free_frame(co, frame); jass_free_coroutine(co); return false;
            }
            *tail = above = frame; tail = &frame->next;
        }
        co->timed = jass_snapshot_scriptwait(co->frames);
        PUSH_BACK(jasscoroutine_t, co, *list);
    }
    return true;
}

bool jass_writesnapshot(jass_t *j, jassSnapshot_t *snapshot) {
    jass_t *root = jass_root(j);
    jassSnapshotHeader_t header = {
        jass_snapshot_magic, BZ_JASS_SNAPSHOT_VERSION, jass_snapshot_identity(root), jass_snapshot_globalcount(root),
        jass_snapshot_coroutinecount(root)
    };
    if (root->current_coroutine || root->sync_rterror_jmp) {
        fprintf(stderr, "JASS snapshot: save requested inside an active VM frame\n"); return false;
    }
    if (!jass_snapshot_io(snapshot, &header, sizeof(header))) return false;
    FOR_EACH_LIST(jassdict_t const, item, root->globals)
        if (!item->value.constant && (!jass_snapshot_writestr(snapshot, item->key) ||
            !jass_snapshot_writevar(root, snapshot, &item->value))) {
            fprintf(stderr, "JASS snapshot: global '%s' could not be saved\n", item->key);
            return false;
        }
    if (!jass_snapshot_io(snapshot, &(uint32_t){ root->handle_ids ? BZ_JASS_HANDLE_ID_BUCKETS : 0 }, sizeof(uint32_t)))
        return false;
    if (root->handle_ids) FOR_LOOP(i, BZ_JASS_HANDLE_ID_BUCKETS)
        if (!jass_snapshot_writevar(root, snapshot, root->handle_ids + i)) {
            fprintf(stderr, "JASS snapshot: return-bug handle table could not be saved\n");
            return false;
        }
    uint32_t const guest = root->guest.state != NULL;
    return jass_snapshot_writetables(root, snapshot) && jass_snapshot_io(snapshot, (void *)&guest, sizeof(guest)) &&
        (!guest || root->guest.Write(root->guest.state, snapshot)) && jass_snapshot_writecoroutines(root, snapshot);
}

bool jass_readsnapshot(jass_t *j, jassSnapshot_t *snapshot) {
    jass_t *root = jass_root(j);
    jassSnapshotHeader_t header;
    jassdict_t *staged = NULL;
    jasscoroutine_t *coroutines = NULL;
    jassVar_t *handle_ids = NULL;
    jassTables_t tables = { 0 };
    uint32_t buckets = 0, guest = 0;
    bool ok = false;
    if (root->current_coroutine || root->sync_rterror_jmp || !jass_snapshot_io(snapshot, &header, sizeof(header)) ||
        header.magic != jass_snapshot_magic || header.version != BZ_JASS_SNAPSHOT_VERSION ||
        header.identity != jass_snapshot_identity(root) || header.globals != jass_snapshot_globalcount(root) ||
        header.globals > BZ_JASS_SNAPSHOT_MAX_COUNT || header.coroutines > BZ_JASS_SNAPSHOT_MAX_COUNT) goto done;
    FOR_LOOP(i, header.globals) {
        string_t name = NULL;
        jassdict_t *item = NULL;
        jassVar_t *live;
        if (!jass_snapshot_readstr(snapshot, &name) || !name || find_dict(staged, name) ||
            !(live = find_global(root, name)) || live->constant) { SAFE_DELETE(name, jass_free); goto done; }
        item = JASSALLOC(jassdict_t);
        item->key = name;
        if (!jass_snapshot_readvar(root, snapshot, &item->value)) { jass_deletedict(item); goto done; }
        ADD_TO_LIST(item, staged);
    }
    if (!jass_snapshot_io(snapshot, &buckets, sizeof(buckets)) || (buckets && buckets != BZ_JASS_HANDLE_ID_BUCKETS)) {
        buckets = 0; goto done;
    }
    if (buckets) {
        handle_ids = jass_alloc(buckets * sizeof(*handle_ids));
        memset(handle_ids, 0, buckets * sizeof(*handle_ids));
        FOR_LOOP(i, buckets) {
            if (!jass_snapshot_readvar(root, snapshot, handle_ids + i)) goto done;
            jass_countvar(handle_ids + i, false);
        }
    }
    if (!jass_snapshot_readtables(root, snapshot, &tables) || !jass_snapshot_io(snapshot, &guest, sizeof(guest)) ||
        guest != (root->guest.state != NULL) || (guest && !root->guest.Read(root->guest.state, snapshot)) ||
        !jass_snapshot_readcoroutines(root, snapshot, &coroutines) ||
        header.coroutines != jass_snapshot_coroutinecount(&(jass_t){ .coroutines = coroutines }) ||
        (guest && !root->guest.Attach(root->guest.state, coroutines))) goto done;
    FOR_EACH_LIST(jassdict_t, item, staged) {
        jassVar_t *live = find_global(root, item->key);
        if (live->type != item->value.type) goto done;
    }
    FOR_EACH_LIST(jassdict_t, item, staged) jass_copy(root, find_global(root, item->key), &item->value);
    while (root->coroutines) {
        jasscoroutine_t *next = root->coroutines->next;
        jass_free_coroutine(root->coroutines); root->coroutines = next;
    }
    root->coroutines = coroutines; coroutines = NULL;
    for (root->coroutine_tail = root->coroutines; root->coroutine_tail && root->coroutine_tail->next;)
        root->coroutine_tail = root->coroutine_tail->next;
    jass_freehandleids(root->handle_ids);
    root->handle_ids = handle_ids, handle_ids = NULL;
    jass_freetables(&root->tables);
    root->tables = tables, tables = (jassTables_t){ 0 };
    if (guest) root->guest.Settle(root->guest.state, true);
    ok = true;
done:
    jass_freehandleids(handle_ids);
    jass_freetables(&tables);
    SAFE_DELETE(staged, jass_deletedict);
    while (coroutines) { jasscoroutine_t *next = coroutines->next; jass_free_coroutine(coroutines); coroutines = next; }
    if (!ok && root->guest.state) root->guest.Settle(root->guest.state, false);
    jass_snapshot_freehandles(snapshot);
    return ok;
}

jass_t *jass_newstate(void) {
    jass_t *j = JASSALLOC(jass_t);
    jass_stack_push(j); /* Global declarations use the empty base environment, even before the first value. */
    j->num_stack = 0;
    j->root = j;
    return j;
}

void jass_close(jass_t *j) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *co = root->coroutines;
    while (co) {
        jasscoroutine_t *next = co->next;
        jass_free_coroutine(co);
        co = next;
    }
    root->coroutines = root->coroutine_tail = NULL;
    if (root->guest.state) root->guest.Close(root->guest.state); /* while its handles' types are still there */
    FOR_LOOP(i, root->num_stack) jass_setnull(jass_slot(root, i));
    jass_freeeval(root);
    jass_stack_trim(root, 0);
    SAFE_DELETE(root->globals, jass_deletedict);
    jass_freehandleids(root->handle_ids);
    jass_freetables(&root->tables);
    SAFE_DELETE(root->items, jass_free);
    DELETE_LIST(jassmissing_t, root->missing, jass_free);
    DELETE_LIST(jassChatStr_t, root->chat_strings, jass_free);
    while (root->functions) {
        jassFunc_t *func = root->functions, *next = func->next;
        DELETE_LIST(jassarg_t, func->args, jass_free);
        jass_free(func);
        root->functions = next;
    }
    DELETE_LIST(jassType_t, root->types, jass_free);
    while (root->programs) {
        jassprogram_t *program = root->programs, *next = program->next;
        JASS_FreeTokens(program->tokens);
        jass_free(program);
        root->programs = next;
    }
    jass_free(root);
}

bool jass_dofile_ex(jass_t *j, cstring_t fileName, JASSMODE mode) {
    uint32_t size = 0;
    string_t buffer = jass_host.ReadFile(fileName, &size);
    if (buffer) {
        string_t nul_terminated = jass_alloc(size + 1);
        memcpy(nul_terminated, buffer, size);
        nul_terminated[size] = '\0';
        jass_free(buffer);
        bool success = jass_dobuffer_ex(j, nul_terminated, mode);
        jass_free(nul_terminated);
        return success;
    } else {
        return false;
    }
}

bool jass_dofile(jass_t *j, cstring_t fileName) {
    return jass_dofile_ex(j, fileName, JASS_MODE_JASS);
}

/* =========================================================================
 * jass_call — invoke function on stack
 * ========================================================================= */

static uint32_t jass_native_call(jass_t *j, uint32_t args) {
    uint32_t const base = j->num_stack - args - 1, previous = j->stack_base;
    jassVar_t const *callable = jass_slot(j, base);
    jass_t *root = jass_root(j);
    uint32_t ret;
    if (root->native_depth >= BZ_JASS_NATIVE_DEPTH_LIMIT) jass_rterror(j, "native call nesting limit reached");
    root->native_depth++;
    j->stack_base = base;
    if (jass_getvarbasetype(callable) == jasstype_cfunction) {
        ret = callable->cfunction(j);
    } else {
        jassFunc_t const *func = callable->value;
        uint32_t const rawcodes = func->rawcode_mask | func->rawcode_order_mask;
        if (rawcodes) jass_rawcode_swap_args(j, base + 1, func->rawcode_mask, func->rawcode_order_mask);
        cstring_t const outer = root->calling_native;
        root->calling_native = func->name;
        ret = func->nativefunc(j);
        root->calling_native = outer;
        if ((rawcodes & JASS_RAWCODE_RESULT) && ret)
            jass_rawcode_swap_var(jass_slot(j, j->num_stack - ret), !(func->rawcode_mask & JASS_RAWCODE_RESULT));
    }
    root->native_depth--;
    return jass_finishcall(j, base, previous, ret);
}

static uint32_t jass_call_impl(jass_t *j, uint32_t args) {
    jassVar_t const *callable = jass_slot(j, j->num_stack - args - 1);
    if (jass_getvarbasetype(callable) == jasstype_cfunction) return jass_native_call(j, args);
    jassFunc_t const *func = callable->value;
    if (func->nativefunc) return jass_native_call(j, args);
    if (func->native) jass_missingcall(j, func->name, true);
    return jass_execute_function(j, args, func);
}

/* Synchronous native failures unwind to the outer call instead of executing later script statements. */
uint32_t jass_call(jass_t *j, uint32_t args) {
    jass_t *root = jass_root(j);
    uint32_t const previous = j->stack_base;
    uint32_t const depth = j->eval_depth, native_depth = root->native_depth;
    uint32_t stack_base = j->num_stack - args - 1;
    uint32_t ret;
    jmp_buf jmp;

    if (root->current_coroutine || root->sync_rterror_jmp) return jass_call_impl(j, args);
    root->sync_work = 0;
    root->sync_rterror_jmp = &jmp;
    jass_busyenter();
    if (setjmp(jmp) != 0) {
        jass_busyleave();
        root->sync_rterror_jmp = NULL;
        jass_unwindeval(j, depth);
        jass_discard(j, j->num_stack - stack_base);
        j->stack_base = previous;
        root->native_depth = native_depth;
        if (!j->eval_depth) jass_freeeval(j);
        jass_stack_trim(j, MAX(1u, j->num_stack));
        return 0;
    }
    ret = jass_call_impl(j, args);
    jass_busyleave();
    root->sync_rterror_jmp = NULL;
    if (!j->eval_depth) jass_freeeval(j);
    jass_stack_trim(j, MAX(1u, j->num_stack));
    return ret;
}

bool jass_guestcall(jass_t *j, uint32_t args, uint32_t *answers) {
    jass_t *root = jass_root(j);
    jasscoroutine_t *const co = root->current_coroutine;
    bool const guarded = co && co->rterror_jmp_set;
    jmp_buf *const outer = root->sync_rterror_jmp, *const outer_guest = root->guest_jmp;
    uint32_t const base = j->num_stack - args - 1, previous = j->stack_base, depth = j->eval_depth;
    uint32_t const native_depth = root->native_depth;
    cstring_t const native = root->calling_native;
    jassFunc_t const *const function = root->calling_function;
    jassLaneIds_t *const lane_ids = root->lane_ids;
    jassContext_t const context = j->context;
    player_t *const player = currentplayer, *const enumplayer = currentenumplayer;
    edict_t *const unit = currentunit, *const enumunit = currentenumunit;
    bool volatile failed = false;
    jmp_buf jmp;

    root->sync_rterror_jmp = root->guest_jmp = &jmp;
    if (co) co->rterror_jmp_set = false; /* so that jass_errorboundary finds this one */
    if (!setjmp(jmp)) *answers = jass_call_impl(j, args);
    else {
        failed = true;
        /* The natives between here and the error did not put back what they set. */
        jass_unwindeval(j, depth);
        jass_discard(j, j->num_stack - base);
        j->stack_base = previous, j->context = context;
        root->native_depth = native_depth, root->current_coroutine = co;
        root->calling_native = native, root->calling_function = function, root->lane_ids = lane_ids;
        currentplayer = player, currentenumplayer = enumplayer, currentunit = unit, currentenumunit = enumunit;
        *answers = 0;
    }
    root->sync_rterror_jmp = outer, root->guest_jmp = outer_guest;
    if (co) co->rterror_jmp_set = guarded;
    return !failed;
}

void jass_guesterror(jass_t *j, cstring_t message, bool quiet) {
    jass_t *root = jass_root(j);
    if (!quiet) { jass_setruntimeerror(root, message); return; }
    root->rterror_pending = true;
    snprintf(root->rterror_message, sizeof(root->rterror_message), "%s", message);
}

bool jass_hasfunction(jass_t *j, cstring_t name) {
    return jass_entry(j, name) != NULL;
}

void jass_callbyname(jass_t *j, cstring_t name, bool spawn_coroutine) {
    jassFunc_t const *func = jass_entry(j, name);
    if (!func) {
        jass_missingcall(j, name, false);
        return;
    }
    if (spawn_coroutine) {
        (void)jass_startcoroutinebyname(j, name);
    } else {
        jass_pushfunction(j, func);
        jass_call(j, 0);
    }
}

#undef TOKENFUNC
#undef TOKENEVAL
