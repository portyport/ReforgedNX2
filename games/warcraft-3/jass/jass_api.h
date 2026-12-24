#ifndef jass_api_h
#define jass_api_h

#include "common/shared.h"

KNOWN_AS(jass_s, jass_t);
KNOWN_AS(jass_function, jassFunc_t);
KNOWN_AS(jass_coroutine, jasscoroutine_t);
KNOWN_AS(jass_module, jassModule_t);

typedef uint32_t (*jassCFunction_t)(jass_t *);
typedef bool (*jassSnapshotIo_t)(void *context, void *data, uint32_t size);
typedef void (*jassFunctionTrace_t)(jass_t *vm, handle_t coroutine, cstring_t function,
                                   cstring_t phase);

typedef struct {
    void *context;
    jassSnapshotIo_t transfer;
    void *handles;
} jassSnapshot_t;

struct jass_module {
    cstring_t name;
    jassCFunction_t func;
};

/* Natives whose integer arguments or result are object rawcodes ('hfoo').
 * Scripts see the big-endian value (the original game's convention), the
 * engine keeps its little-endian four-character ids; the VM converts at the
 * native call boundary. Argument n (1-based) is bit n-1, the result is bit 31.
 * Order ids share an integer with rawcodes (a build or train order carries the
 * unit's rawcode): `order_mask` converts only values that cannot be a numeric
 * order id (>= 0x01000000). */
#define JASS_RAWCODE_ARG(n) (1u << ((n) - 1))
#define JASS_RAWCODE_RESULT 0x80000000u
typedef struct {
    cstring_t name;
    uint32_t mask;
    uint32_t order_mask;
} jassRawcode_t;

/* Byte-swap a rawcode between the script (big-endian) and engine (little-endian) form. */
uint32_t jass_rawcode_swap(uint32_t value);

typedef enum {
    JASS_MODE_JASS   = 0,
    JASS_MODE_JASS_MISSING, /* JASS that declares only the types, globals and functions the VM lacks */
    JASS_MODE_CHECK_NAMES, /* check map identifiers against the loaded scripts before evaluating any initializer */
    JASS_MODE_AI, /* snapshot script constants too, since their initializers can call natives */
    JASS_MODE_AI_RESTORE, /* bind declarations without running those initializers a second time */
} JASSMODE;

/* Forward-declared; the game module defines playerState_s. */
struct playerState_s;

/* A handle's public number (GetHandleId). 1.29.2 gives a number that nothing holds any more to the next object it makes
 * (#2897), so a value keeps with it which of the number's owners it means. {0} for a handle without one. */
typedef struct {
    uint32_t id;
    uint32_t life; /* the number's owners up to this one */
} jassNumber_t;

/* The host's count of what holds each number: the object itself until its end, and every variable, argument, array
 * element and hashtable entry set to it. The VM counts its values (jnumber.c), the host the rest (handle_reuse.c). */
typedef struct {
    uint32_t (*Of)(handle_t value, cstring_t type);    /* a host object's number, given on first sight; 0: it has none */
    uint32_t *(*Slot)(handle_t value, cstring_t type); /* where the object keeps it; NULL: it is not the host's to keep */
    uint32_t (*New)(jass_t *j, cstring_t type);        /* the number of a new VM-owned object */
    bool (*Valid)(uint32_t id);                        /* a number the host has given, for saves */
    uint32_t (*Life)(uint32_t id);
    void (*Hold)(jassNumber_t number);
    void (*Drop)(jassNumber_t number, handle_t value, cstring_t type); /* `value` was one that held it */
    void (*End)(jassNumber_t number);                  /* its object was destroyed */
    /* Hashtables give null for its object by now. `ended` is what the handle says, for a number without a count. */
    bool (*Gone)(jassNumber_t number, bool ended);
} jassNumbers_t;

typedef struct {
    handle_t (*MemAlloc)(long size);
    void   (*MemFree)(handle_t ptr);
    uint32_t  (*GetTime)(void);
    handle_t (*ReadFile)(cstring_t filename, uint32_t *size);
    jassModule_t const *natives;
    jassRawcode_t const *rawcodes; /* terminated by a NULL name */
    /* Lane `number`'s player; NULL for a number the map has no player for, whose lane then runs nothing. */
    struct playerState_s *(*GetPlayerByNumber)(uint32_t number);
    void (*RuntimeError)(cstring_t message);
    bool (*SaveHandle)(cstring_t type, handle_t value, uint32_t *id);
    handle_t (*LoadHandle)(cstring_t type, uint32_t id);
    /* The id GetHandleId gives; the return bug turns a handle returned from an integer function into it. */
    int32_t (*HandleId)(handle_t value);
    /* A live host slot with public ID zero can compare equal to null without losing its identity. */
    bool (*IsZeroHandle)(handle_t value);
    jassNumbers_t const *Numbers; /* public numbers of host and VM-owned objects; NULL: handles have none */
    /* Which lifetime of a host object `value` points at: a serial that changes when its storage is given to another
     * object (an edict slot to the next unit), 0 for an object without lifetimes. The VM records it when the host
     * pushes a light handle; jass_checkhandle gives NULL once it changed, so a removed unit's handle never reaches
     * the unit that took its slot. `type` is the JASS type the handle was pushed with: some light handles are
     * encoded values, not pointers (an event id, a region token), so the host must not read through one blindly. */
    uint32_t (*HandleSerial)(handle_t value, cstring_t type);
    /* Optional host-side diagnostics for coroutine wake/resume. The VM passes
     * borrowed VM/coroutine handles and the host-owned trigger context. */
    void (*CoroutineTrace)(jass_t *vm, handle_t coroutine, handle_t trigger,
                           cstring_t function, cstring_t phase, uint32_t now,
                           uint32_t wake_time, bool yielded, bool done);
    bool (*TimerCoroutineValid)(handle_t timer, uint32_t generation);
    void (*VariableChanged)(cstring_t name, float before, float after);
    jassFunctionTrace_t FunctionTrace;
    /* Optional real-time clock in milliseconds, read while jass_profile is on and by a Lua script's os.clock. */
    double (*Clock)(void);
    /* The lane whose answers a Lua script gets where they differ per player: it has one value, not one per lane.
     * NULL: lane 0. */
    uint32_t (*LocalLane)(void);
} jassHost_t;

/* jass_check (jcheck.c): a script checked as World Editor checks it before it saves, against the declarations of the
 * scripts before it (common.j, Blizzard.j), without running it. Each code is one of World Editor's compile errors, its
 * text WESTRING_SCRIPTERR_<name> in UI\WorldEditGameStrings.txt; the map editor's ScriptErrorDialog shows them and
 * maptool -script checks the retail maps with it (docs/editor/script.md). */
typedef enum {
    JASS_ERR_SYNTAX,        /* SYNTAX: no other code fits, such as a top-level line that is no declaration */
    JASS_ERR_EXP_THEN,      /* EXP_THEN */
    JASS_ERR_EXP_ENDIF,     /* EXP_ENDIF: the function or the script ends inside an if */
    JASS_ERR_EXP_ENDLOOP,   /* EXP_ENDLOOP */
    JASS_ERR_EXP_EXTENDS,   /* EXP_EXTENDS: a type without its parent */
    JASS_ERR_EXP_FUNCTION,  /* EXP_FUNCTION: constant before something other than native or function */
    JASS_ERR_EXP_STATEMENT, /* EXP_STATEMENT: a line in a function that is no statement */
    JASS_ERR_EXP_VAR_NAME,  /* EXP_VAR_NAME: a declaration or set without its variable's name */
    JASS_ERR_EXP_FUNC_NAME, /* EXP_FUNC_NAME: a function or native without its name */
    JASS_ERR_EXP_TYPE,      /* EXP_TYPE: a type no declaration names */
    JASS_ERR_UNDECLARED,    /* UNDECLARED_IDENTIFIER: a name used before (or without) its declaration */
    JASS_ERR_REDEFINITION,  /* REDEFINITION: a type, global or function declared twice */
    JASS_ERR_ARG_COUNT,     /* ARG_COUNT: a call with more or fewer arguments than the function takes */
    JASS_ERR_UNKNOWN,       /* UNKNOWN: the check could not run (out of memory); never a pass */
    JASS_ERR_COUNT
} jassCheckCode_t;

#define JASS_CHECK_NAME 64 // bytes; the name an error is about, cut to this for the log and maptool's report

/* One error: its code, which of the checked scripts and which line of it (from 1), and the name it is about. */
typedef struct {
    jassCheckCode_t code;
    uint32_t source, line;
    char name[JASS_CHECK_NAME];
} jassCheckError_t;

/* A script as bytes, not necessarily terminated. */
typedef struct {
    cstring_t text;
    uint32_t size;
} jassSource_t;

/* Checks every source in order, each against the declarations of those before it and its own up to that point, and
 * keeps the first max errors; returns how many it found. A source that does not parse stops at its first error and
 * declares nothing. Needs jass_sethost's MemAlloc and MemFree; not thread-safe (the parser keeps static state). */
uint32_t jass_check(jassSource_t const *sources, uint32_t count, jassCheckError_t *errors, uint32_t max);
/* A code's World Editor name, the part after WESTRING_SCRIPTERR_ ("EXP_THEN"); NULL past JASS_ERR_COUNT. */
cstring_t jass_checkname(jassCheckCode_t code);

/* VM lifecycle */
void   jass_sethost(jassHost_t const *host);
jass_t *jass_newstate(void);
void   jass_close(jass_t *j);
bool   jass_dofile(jass_t *j, cstring_t fileName);
bool   jass_dofile_ex(jass_t *j, cstring_t fileName, JASSMODE mode);
bool   jass_dobuffer(jass_t *j, string_t buffer);
bool   jass_dobuffer_ex(jass_t *j, string_t buffer, JASSMODE mode);
bool   jass_hasfunction(jass_t *j, cstring_t name);
void   jass_callbyname(jass_t *j, cstring_t name, bool spawn_coroutine);
void   jass_runevents(jass_t *j);
/* The map advances script waits independently of timers and ordinary event delivery. */
uint32_t jass_waitframe(jass_t *j, uint32_t start, uint32_t step, uint32_t answer);
uint32_t jass_waitstep(jass_t *j);
bool   jass_runwaits(jass_t *j, uint32_t at, uint32_t paused, uint32_t opening);
void   jass_waitboundary(jass_t *j, uint32_t at);
void   jass_freezewaits(jass_t *j, uint32_t unused);
/* Milliseconds the VM's outermost calls and resumes took since the last call (natives they call included), and keep
 * timing them while `on`: the JASS share of a tick, wherever in the frame a script runs. 0 without a host Clock. */
double jass_profile(bool on);
/* What a save calls a function, on jass_alloc's memory, and that function: one of the map's script, in whichever
 * language, or what And, Or and Not made. NULL: it cannot be named, or there is none. (jsave.c) */
string_t jass_savedname(jass_t *j, jassFunc_t const *func);
jassFunc_t const *jass_savedfunction(jass_t *j, cstring_t name);
/* Before the first saved name of a load is looked up. False when it cannot be done. */
bool   jass_beginload(jass_t *j);
bool   jass_writesnapshot(jass_t *j, jassSnapshot_t *snapshot);
bool   jass_readsnapshot(jass_t *j, jassSnapshot_t *snapshot);
uint32_t  jass_programidentity(jass_t *j);

/* Heap allocation (via jass_host.MemAlloc/MemFree) */
handle_t jass_alloc(long size);
void   jass_free(handle_t ptr);

/* Return the root VM state (coroutine states share globals with the root). */
jass_t *jass_getroot(jass_t *j);
bool jass_isrunning(jass_t *j);
void jass_haltevents(jass_t *j);

/* Runtime error boundary */
void   jass_rterror(jass_t *j, cstring_t message);
bool   jass_rterror_pending(jass_t *j);
cstring_t jass_rterror_message(jass_t *j);
void   jass_rterror_clear(jass_t *j);
/* Unique missing calls persist until VM close, independently of the latest error. */
uint32_t  jass_missingcount(jass_t *j);
cstring_t jass_missingname(jass_t *j, uint32_t index);

/* Stack / value API */
int32_t   jass_checkinteger(jass_t *j, int index);
float  jass_checknumber(jass_t *j, int index);
bool   jass_checkboolean(jass_t *j, int index);
cstring_t jass_checkstring(jass_t *j, int index);
handle_t jass_checkhandle(jass_t *j, int index, cstring_t type);
/* The payload's type survives copying into a variable declared as an ancestor. */
cstring_t jass_handletypename(jass_t *j, int index);
bool jass_handletypeis(jass_t const *j, cstring_t actual, cstring_t expected);
/* The object a handle names even after its lifetime ended (a removed unit): its identity, which retail keeps, for
 * GetHandleId. Every native that acts on the object uses jass_checkhandle, which gives NULL then. */
handle_t jass_checkidentity(jass_t *j, int index, cstring_t type);
/* An enum handle's integer (a Convert* native's gamespeed, playercolor, eventid, ...): GetHandleId answers it, as
 * 1.29.2 does. NULL for any other handle. */
int32_t const *jass_tovaluehandle(jass_t *j, int index);
int32_t jass_gethandleid(jass_t *j, int index);
/* The public number the handle has carried since it was made, which stays with it when its object is gone. */
jassNumber_t jass_handlenumber(jass_t *j, int index);
/* The argument's object is destroyed: another gets its number once nothing holds it. */
void jass_endhandlenumber(jass_t *j, int index);
/* Mark a VM-owned, correctly typed handle unusable across all aliases; false for one that is not or already was. */
bool jass_invalidateownedhandle(jass_t *j, int index, cstring_t type);
/* The same for a type whose number 1.29.2 gives to another object after it, which a sound's never is. */
void jass_destroyownedhandle(jass_t *j, int index, cstring_t type);
/* Where a condition's or filter's function keeps its number; 0 there makes the next Condition() of it a new object. */
uint32_t *jass_functionnumber(jassFunc_t const *func);
/* A trigger or unit is gone: threads that still answer it keep its number until they end. */
void jass_holdthreads(jass_t *j, handle_t object, jassNumber_t number);
/* Shared by aliases of an owned handle; allocate on first use when size is nonzero. */
handle_t jass_ownedhandletransient(jass_t *j, int index, cstring_t type, uint32_t size);
uint32_t  jass_pushnull(jass_t *j);
uint32_t  jass_pushnullhandle(jass_t *j, cstring_t type);
uint32_t  jass_pushinteger(jass_t *j, int32_t value);
uint32_t  jass_pushnumber(jass_t *j, float value);
uint32_t  jass_pushboolean(jass_t *j, bool value);
uint32_t  jass_pushstring(jass_t *j, cstring_t value);
uint32_t  jass_pushstringlen(jass_t *j, cstring_t value, uint32_t len);
uint32_t  jass_pushlighthandle(jass_t *j, handle_t value, cstring_t type);
uint32_t  jass_pushboolexpr(jass_t *j, struct jass_function const *func, cstring_t type);
jasscoroutine_t *jass_startcoroutinebyname(jass_t *j, cstring_t name);
jasscoroutine_t *jass_startcoroutinebynameforplayer(jass_t *j, cstring_t name, struct playerState_s *player);
bool   jass_callcoroutinebyname(jass_t *j, cstring_t name);
void   jass_sleep(jass_t *j, uint32_t msec);
/* A timer expiry inside a frame can target that frame's upcoming script dispatch. */
void   jass_sleepuntil(jass_t *j, uint32_t deadline, bool next_run);
bool   jass_resuming(jass_t *j);
void   jass_settimercontext(handle_t timer);

#endif
