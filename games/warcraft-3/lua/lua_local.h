#ifndef lua_local_h
#define lua_local_h

/* lua_local.h: what the files of the Lua map script bridge share. Private to this folder. */

#include "jass/jstate.h"
#include "jass_lua.h"
#include "lua_image.h"
#include "lua_memory.h"
#include "vendor/lua/lua.h"
#include "vendor/lua/lauxlib.h"

#define BZ_LUA_SLICE_LIMIT 300000000u // instructions; one callback or one stretch between waits, a few seconds. The
                                      // first step of the stock map Silverpine Sprint needs more than 50 million
#define BZ_LUA_HOOK_STEP 1000 // instructions; how often a running script is counted
#define BZ_LUA_NATIVE_COST 100u // instructions; what one native call counts as, so that 3 million calls end a slice
#define BZ_LUA_ERROR_KINDS 128u // messages; different script errors shown before the rest are only counted
#define BZ_LUA_MAX_ARGS 16 // parameters; the longest native of common.j has 12
#define BZ_LUA_SAVE_ERROR 256 // bytes; one line about a save that could not be made or loaded
#define BZ_LUA_NAME_SIZE 64 // bytes; a callback's "file:line" in the engine's logs

KNOWN_AS(luaVm, luaVm_t);
KNOWN_AS(luaCode, luaCode_t);

/* A native as the script calls it: upvalue 1 of its closure. */
typedef struct {
    jassFunc_t const *func;
    jassType_t const *args[BZ_LUA_MAX_ARGS];
    uint8_t kinds[BZ_LUA_MAX_ARGS]; /* JASSTYPEID of each */
    uint8_t num_args, returns;      /* JASSTYPEID; num_args counts what common.j declares */
    bool answers;                   /* it returns something */
    bool transient;                 /* it keeps neither a callback nor a filter past the call (lua_native_transient) */
    enum { LUA_NATIVE_PLAIN, LUA_NATIVE_TIMER_START, LUA_NATIVE_TIMER_DESTROY } role;
} luaNative_t;

/* A Lua function where the engine takes a JASS `code`. One per function, so the same function gives the same
 * Condition() again. */
struct luaCode {
    jassFunc_t func; /* first: the VM and the engine know it by this header */
    luaVm_t *vm;
    luaCode_t *next;
    uint32_t id;      /* names it in a save; counts from 1 in each map */
    int ref;          /* its function in vm->functions; LUA_NOREF: of a script that a load replaced, does nothing */
    uint32_t users;   /* timers that will call it and live boolexpr handles over it */
    uint32_t running; /* calls of it that have not returned */
    bool kept;        /* the engine has it for good: a trigger's action or condition, an event's filter */
    bool marked;      /* lua_sweep_codes */
    char name[BZ_LUA_NAME_SIZE];
};

/* A script the engine ran. A save names its functions by their place in the text and a load compiles it again. */
typedef struct {
    string_t text;
    size_t length;
    char name[LUA_IDSIZE]; /* as the compiler takes it, with its '@' or '=' */
    uint64_t hash;         /* of both, which a save has to tell a changed script */
} luaSource_t;

/* One frame of a JASS thread that runs a Lua function (jassCoroutineframe_t.slice). */
typedef struct {
    lua_State *L;
    int ref; /* keeps L, in vm->threads */
    bool started;
} luaThread_t;

/* What a save has of it. */
typedef struct {
    uint32_t root; /* its coroutine's place in the image's roots, 0: it has not begun */
    bool started, timed; /* timed: jasscoroutine_t.timed */
} luaSlice_t;

/* Userdata: one hold on a JASS handle, what a jassVar_t of it would have. */
typedef struct {
    jassType_t const *type;
    handle_t value;
    jassref_t *ref;
} luaHandle_t;

struct luaVm {
    lua_State *L; /* the main thread: the script's chunk, config, and callbacks that come from the engine itself */
    jass_t *root;
    luaMemory_t memory;
    luaNative_t *natives;
    uint32_t num_natives;
    /* Which Lua thread and which JASS state run now. Every way into Lua sets them and puts them back. */
    lua_State *running; /* the thread whose native call is under way, NULL when no script runs */
    lua_State *base;    /* the thread that belongs to the running JASS thread's frame, NULL in a plain callback */
    jass_t *j;          /* its state carries the event answers (GetTriggerUnit) */
    uint64_t work;      /* instructions of the running slice */
    uint64_t work_limit;
    bool closing;       /* finalizers run, natives do not */
    /* Tables in the registry. */
    int handles;   /* number or address -> its userdata, weak */
    int enums;     /* type and value of a Convert* handle -> its userdata */
    int metatable; /* of every handle */
    int functions; /* luaCode_t.ref -> function */
    int codes;     /* function -> luaCode_t */
    int threads;   /* luaThread_t.ref -> thread */
    int timers;    /* a timer's key (lua_handle_key) -> the luaCode_t it will call */
    int declared;  /* name -> the type a JASS file declared it with (lua_jass.c) */
    jassType_t const **enum_types; /* the types some Convert* native makes of an integer */
    uint32_t num_enum_types;
    luaCode_t *code_list;
    uint32_t num_codes, sweep_at; /* codes there are, and at how many the unused ones are looked for */
    luaCode_t adopted; /* stands for the function of a script's own coroutine that waits (lua_adopt) */
    uint64_t random;   /* math.random's state */
    bool random_seeded, wait_warned;
    uint32_t errors[BZ_LUA_ERROR_KINDS]; /* hashes of the messages shown so far */
    uint32_t num_errors;
    /* Saves (lua_save.c). */
    luaNamed_t *library; /* every C function a script can hold */
    uint32_t num_library;
    luaSource_t *sources;
    uint32_t num_sources;
    uint32_t last_code;  /* luaCode_t.id */
    luaCode_t *retired;  /* callbacks of a state that a load replaced or gave up; the engine may still point at them */
    luaVm_t *loading;    /* the state a load is building beside this one */
    luaVm_t *parent;     /* the other way round */
    bool filled;         /* it has all its callbacks: another number is a mistake */
    luaSlice_t *slices;  /* what the saved JASS threads' frames had, until they are there */
    uint32_t num_slices;
    int roots;           /* the coroutines of those */
    char save_error[BZ_LUA_SAVE_ERROR];
};

static inline luaVm_t *lua_vm(lua_State *L) { return *(luaVm_t **)lua_getextraspace(L); }
/* A thread to push on from the engine's side: the one that called into it, else the main one. */
static inline lua_State *lua_scratch(luaVm_t const *vm) { return vm->running ? vm->running : vm->L; }
static inline uint32_t lua_lane(void) { return jass_host.LocalLane ? jass_host.LocalLane() : 0; }

/* lua_state.c */
luaVm_t *lua_new_vm(jass_t *root, luaVm_t *parent);
void lua_free_vm(luaVm_t *vm);
void lua_run_source(luaVm_t *vm, lua_State *L, luaSource_t const *source, int args);
luaSource_t const *lua_add_source(luaVm_t *vm, cstring_t text, cstring_t name);
int lua_jass_concat(lua_State *L);
int lua_jass_divide(lua_State *L);
void lua_show_error(luaVm_t *vm, cstring_t text);
void lua_report(luaVm_t *vm, lua_State *thread);
int lua_traceback(lua_State *L);
bool lua_protect(luaVm_t *vm, jass_t *j, lua_CFunction body, void *argument);
void lua_count_hook(lua_State *L, lua_Debug *ar);
void lua_enter_slice(luaVm_t *vm, lua_State *L);

/* lua_handle.c */
void lua_open_handles(luaVm_t *vm, lua_State *L);
int lua_enum_type(luaVm_t const *vm, jassType_t const *type);
void lua_handle_release(luaVm_t *vm, luaHandle_t *handle);
luaHandle_t *lua_handle_find(luaVm_t *vm, lua_State *L, int table, lua_Integer key, jassVar_t const *var);
void lua_handle_store(lua_State *L, int table, lua_Integer key);
lua_Integer lua_number_key(jassref_t const *ref);
void lua_pushhandle(luaVm_t *vm, lua_State *L, jassVar_t const *var);
luaHandle_t const *lua_tohandle(luaVm_t *vm, lua_State *L, int index);
void lua_pushjass(luaVm_t *vm, lua_State *L, jassVar_t const *var);
bool lua_type_accepts(jassType_t const *actual, jassType_t const *expected);

/* lua_native.c */
void lua_open_natives(luaVm_t *vm, lua_State *L);
int lua_call_native(lua_State *L);

/* lua_code.c */
luaCode_t *lua_tocode(luaVm_t *vm, lua_State *L, int index);
bool lua_code_step(jass_t *j, jassCoroutineframe_t *frame, bool drop);
luaCode_t *lua_handle_code(luaHandle_t const *handle);
void lua_name_code(luaCode_t *code);
void lua_release_code(luaVm_t *vm, luaCode_t *code);
void lua_timer_started(luaVm_t *vm, lua_State *L, int timer, luaCode_t *code);
void lua_free_codes(luaVm_t *vm);
int lua_wait(luaVm_t *vm, lua_State *L, cstring_t native);
lua_Integer lua_handle_key(luaHandle_t const *handle);

/* lua_library.c */
void lua_open_library(luaVm_t *vm, lua_State *L);
int lua_new_array(lua_State *L);

/* lua_save.c */
extern jassGuest_t const lua_guest_saves; /* the part of a guest's functions that saves and loads it */
void lua_drop_loading(luaVm_t *vm);

/* lua_jass.c: a JASS script's text as Lua, on the memory of jass_alloc. NULL when it failed, which has been reported. */
string_t lua_from_jass(luaVm_t *vm, cstring_t source, bool missing);

#endif /* lua_local_h */
