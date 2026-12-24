#ifndef jstate_h
#define jstate_h

/* jstate.h — Internal VM state definitions.
 * Mirrors Lua's lstate.h: full struct layouts for the opaque types in jass.h,
 * plus the two global broadcast variables used during coroutine dispatch.
 * Private to the VM. */

#include <setjmp.h>

#include "jass.h"
#include "jparser.h"

KNOWN_AS(jass_array, jassArray_t);
KNOWN_AS(jass_arraytable, jassArrayTable_t);
KNOWN_AS(jass_dict, jassdict_t);
KNOWN_AS(jass_arg, jassarg_t);
KNOWN_AS(jass_coroutine_frame, jassCoroutineframe_t);
KNOWN_AS(jass_program, jassprogram_t);
KNOWN_AS(jass_ref, jassref_t);
KNOWN_AS(jass_item_ref, jassItemRef_t);
KNOWN_AS(jass_missing, jassmissing_t);
KNOWN_AS(jass_chatstr, jassChatStr_t);
KNOWN_AS(jass_filterframe, jassfilterframe_t);
KNOWN_AS(jass_node, jassNode_t);

struct jass_missing { jassmissing_t *next; char name[]; };
struct jass_chatstr { jassChatStr_t *next; char text[]; };

#define BZ_JASS_HASH_SIZE 4096 // buckets; keeps lookup chains near one entry; used for root globals/functions
#define BZ_JASS_LANES MAX_PLAYERS // lanes; one per player number whose machine runs the script (jass_getplayerbyindex)
#define BZ_JASS_ALL_LANES ((1u << BZ_JASS_LANES) - 1) // lane mask; every player, as a condition true for all has them

struct jass_var {
    jassType_t const *type;
    union {
        handle_t value;
        jassCFunction_t cfunction;
    };
    jassref_t *ref;
    bool constant;
    bool array;
    bool uninitialized; /* local declared without an assigned value; distinct from an explicitly assigned null */
    struct {
        jassdict_t *locals;
        uint32_t returnstack;
        bool done;
        bool break_pending;  /* set by an exitwhen inside a nested block; cleared by the enclosing loop */
        bool lane_frame;     /* function slot: called in one player's context, so its locals are that player's alone */
    } env;
    jassArrayTable_t *_array;
    /* Per-player value (BZ_JASS_LANES entries, lane k for player number k) when the value differs per local player, as
     * GetLocalPlayer() and what is computed from it do; value is then NULL. NULL for a shared value. Owned. */
    jassVar_t *lanes;
};

/* What the values that name one object share. The last of them ends it (jass_freeref), and with it a VM-owned payload. */
struct jass_ref {
    uint32_t refs; /* the values that hold it */
    uint32_t size, id;
    jassNumber_t number; /* what GetHandleId gives; {0}: the host's HandleId answers */
    bool invalid; /* explicit removed-VM-handle state; size/id still track lifetime */
    bool light; /* the payload is the host's and outlives this (jass_lightref) */
    bool tracked_item; /* light, and part of a jassItemRef_t */
    /* The host object's lifetime when the host pushed it (jassHost_t.HandleSerial): a unit's edict serial. Once the
     * object's storage holds another lifetime the handle names a removed object (jass_handleended). 0: no lifetime. */
    uint32_t serial;
    jassType_t const *type; /* the type the handle was pushed with; a copy into a `handle` variable keeps it here */
    handle_t transient; /* optional host playback or presentation state, omitted from VM saves */
};

struct jass_type {
    jassType_t const *inherit;
    jassType_t *next;
    cstring_t name;
};

struct jass_arg {
    jassarg_t *next;
    jassType_t const *type;
    cstring_t name;
};

struct jass_function {
    jassarg_t *args;
    jassType_t const *returns;
    jassFunc_t *next;
    jassFunc_t *hash_next;
    cstring_t name;
    token_t const *code;
    uint32_t (*nativefunc)(jass_t *j);
    uint32_t rawcode_mask, rawcode_order_mask; /* JASS_RAWCODE_* bits of the host table */
    uint32_t script_id; /* public GetHandleId once wrapped by Condition/Filter/And/Or/Not */
    bool constant, native;
    /* A function of the map's Lua script (lua_code.c): runs a thread's frame of it up to its end or its next wait.
     * True when it ended. With `drop` the frame goes away and gives back what it kept. NULL for a JASS function. */
    bool (*step)(jass_t *j, jassCoroutineframe_t *frame, bool drop);
};

/* One element of a JASS array (jassArrayTable_t). Owned by its table; its address stays put while the table grows. */
struct jass_array {
    jassArray_t *next;      /* the table's next element, newest first: the order copies and snapshots walk */
    jassArray_t *hash_next; /* the next element in the same bucket */
    uint32_t index;
    jassVar_t value;
};

/* A JASS array's elements (jassVar_t._array, jarray.c), allocated with its first element. The elements were a bare
 * list, so `a[i]` walked every element: DotA 6.83c's terrain scan appends to eight arrays by a counter and spent 50-65
 * ms a tick in that walk (#1268). The buckets find an index in one step; `items` keeps the list order. */
struct jass_arraytable {
    jassArray_t *items;
    jassArray_t **buckets; /* 1 << bits chains */
    uint32_t count, bits;
};

/* One table of a hashtable (jtable.c): what it holds by key, in chains. */
typedef struct {
    jassNode_t **slots; /* the chains, none before the first node */
    uint16_t count;     /* chains, a power of two */
    uint16_t load;      /* how full the chains were for the last nodes; too full doubles them */
} jassTable_t;

/* What the script saved in its hashtables, by the host's slot. The host says which slots are in use. */
typedef struct {
    ARRAY(jassTable_t, items);
} jassTables_t;

struct jass_dict {
    jassdict_t *next;
    jassdict_t *hash_next;
    cstring_t key;
    jassVar_t value;
    bool argument; /* its hold on a handle's number ends with the call, unlike a declared local's (jass_deletelocals) */
};

typedef enum {
    JASS_FRAME_FUNCTION,
    JASS_FRAME_BLOCK,
    JASS_FRAME_LOOP,
    JASS_FRAME_IF_CONDITION,
} JASSFRAMETYPE;

struct jass_coroutine_frame {
    jassCoroutineframe_t *next;
    JASSFRAMETYPE type;
    jassFunc_t const *func;
    token_t const *body;
    token_t const *pc;
    jassdict_t *locals;
    uint32_t loop_count;
    bool return_boolean;
    bool negate_condition;
    uint32_t condition_mask; /* JASS_FRAME_IF_CONDITION: players (bit k = lane k) whose condition was true */
    handle_t slice; /* what a function's `step` keeps between its waits, NULL before the first */
};

/* What a thread answers its event with, however long it sleeps: 1.29.2 keeps the number of either from the next object
 * until the thread ends, even when the object is long gone. */
enum { JASS_HELD_TRIGGER, JASS_HELD_UNIT, JASS_HELD_COUNT };

struct jass_coroutine {
    jasscoroutine_t *next;
    jass_t *state;
    jassCoroutineframe_t *frames;
    uint32_t wake_time;
    uint32_t work; /* Operations since the last dispatch break. Suspended saves start a fresh dispatch. */
    uint32_t wake_run; /* first eligible dispatch at the root's jass_runevents count */
    bool timed; /* TriggerSleepAction uses the map's script clock. Plain Sleep and sound waits keep game time. */
    uint32_t crossing; /* sleep order of a deadline crossing the opening dialog, zero for other waits */
    bool yielded;
    bool resuming; /* the current slice follows a yield, including a restored suspended coroutine */
    bool done;
    jassNumber_t held[JASS_HELD_COUNT]; /* numbers of its destroyed trigger and removed unit; {0} while they live */
    int32_t loop_a_index;
    bool loop_a_index_valid;
    /* Runtime error abort: set by jass_rterror(), caught in jass_resumecoroutine(). */
    jmp_buf rterror_jmp;
    bool rterror_jmp_set;
};

/* A map script in another language on this VM's natives (games/warcraft-3/lua). Root only; state NULL: a JASS map. */
typedef struct {
    handle_t state;
    jassFunc_t const *(*Find)(handle_t state, cstring_t name); /* the script's function of that name, NULL: none */
    void (*Close)(handle_t state);
    /* Saves (jsave.c). A function of the script has a number there: its name says nothing about which closure it is.
     * Between Begin and Settle a load builds the script beside the running one, and ByNumber gives the new functions,
     * those the state has not brought yet too. Settle puts it in the running one's place, or gives it up. */
    uint32_t (*Number)(jassFunc_t const *func);
    jassFunc_t const *(*ByNumber)(handle_t state, uint32_t number);
    bool (*Begin)(handle_t state);
    bool (*Write)(handle_t state, jassSnapshot_t *snapshot);
    bool (*Read)(handle_t state, jassSnapshot_t *snapshot);
    bool (*Attach)(handle_t state, jasscoroutine_t *coroutines); /* what the script keeps of each saved thread */
    void (*Settle)(handle_t state, bool keep);
} jassGuest_t;

struct jass_program {
    jassprogram_t *next;
    token_t *tokens;
};

#define BZ_JASS_STACK_PAGE 64u
#define BZ_JASS_STACK_LIMIT (1u << 18)
#define BZ_JASS_HANDLE_ID_BUCKETS 256 // buckets; keeps each return-bug id lookup to a short list; used by handle_ids
#define BZ_JASS_LANE_OBJECT_IDS 8 // objects one per-player native call numbers alike in every lane; used by jassLaneIds_t

/* The numbers the first player's run of a per-player native call gave the objects it made. Every machine runs the call
 * once and numbers what it makes from the same count, so each later player's run gives its objects of the same type
 * the same numbers in the same order (#2897). Lives on the C stack of the call; the root points at it, never saved. */
typedef struct {
    cstring_t type[BZ_JASS_LANE_OBJECT_IDS];
    uint32_t id[BZ_JASS_LANE_OBJECT_IDS];
    uint32_t count; /* numbered by the first lane that ran */
    uint32_t next;  /* the next one this lane's run reuses */
    bool kept;      /* the call changed what is kept per player (jtable.c), so every lane's change stands */
} jassLaneIds_t;

/* A code function the engine evaluates on its caller's state (jass_evaluatecode: a trigger condition, a unit or force
 * filter, an AI callback) and what it puts back there: when the function returns, and from jass_rterror when a
 * runtime error unwinds past it. Lives on the evaluation's C stack; the root chains the live ones, innermost first. */
struct jass_filterframe {
    jassfilterframe_t *prev;
    jass_t *state;
    jmp_buf *boundary;        /* where an error raised inside it unwinds to; NULL when its own jass_call is that */
    jassContext_t context;    /* the caller's */
    uint32_t stack_base; /* the caller's frame */
    uint32_t eval_depth;
    uint32_t num_stack;
    edict_t *unit;            /* currentunit */
};

struct jass_s {
    jassdict_t *globals;
    jassdict_t *global_hash[BZ_JASS_HASH_SIZE];
    jassType_t *types;
    jassFunc_t *functions;
    jassFunc_t *function_hash[BZ_JASS_HASH_SIZE];
    jassprogram_t *programs;
    jassVar_t **stack_pages;
    uint32_t stack_pages_used, stack_pages_capacity;
    uint32_t num_stack, stack_base;
    struct jass_eval_page *eval_page;
    uint32_t eval_depth;
    uint32_t native_depth; /* root only: actual C/native re-entry */
    uint32_t sync_work; /* Outermost synchronous entry, when no coroutine owns the work. */
    jassContext_t context;
    jass_t *root;
    jasscoroutine_t *coroutines;
    /* Root only: last of `coroutines`, so a trigger action is queued without walking every sleeping thread. */
    jasscoroutine_t *coroutine_tail;
    jasscoroutine_t *current_coroutine;
    bool halt_events;
    uint32_t runs; /* jass_runevents calls completed on this root; see jass_coroutine.wake_run */
    uint32_t wait_step; /* game milliseconds per script turn, zero until the host drives the clock */
    uint32_t wait_phase; /* turn offset from the game clock, modulo wait_step */
    /* Runtime error state — owned by root, written by jass_rterror(). */
    jassmissing_t *missing;
    jassChatStr_t *chat_strings; /* root only: interned chat event strings, freed in jass_close (#2760) */
    bool rterror_pending;
    char rterror_message[512];
    cstring_t calling_native; /* native running now, for argument errors; NULL between calls, never saved */
    jassFunc_t const *calling_function; /* innermost synchronous JASS call, for the same messages */
    jmp_buf *sync_rterror_jmp; /* active synchronous error boundary on C stack; NULL outside synchronous calls */
    jassfilterframe_t *filters; /* root only: the evaluations running now, innermost first; never saved */
    uint32_t next_handle_id;
    jassLaneIds_t *lane_ids; /* root only: the per-player native call running now; NULL otherwise, never saved */
    /* Return-bug table (jass_doreturn): BZ_JASS_HANDLE_ID_BUCKETS sparse arrays of handles indexed by handle id.
     * Root-owned, allocated on the first H2I, saved in the snapshot after the globals. */
    jassVar_t *handle_ids;
    jassItemRef_t **items; /* root only, rebuilt by restoring light handles */
    jassTables_t tables; /* root only: the contents of the script's hashtables, saved after handle_ids */
    jassGuest_t guest;
    jmp_buf *guest_jmp;    /* root only: the boundary of the guest's native call running now (jass_guestcall) */
    char guest_error[256]; /* the error that call ended with, for the guest to raise in its own way */
};

jassref_t *jass_lightref(jass_t *j, handle_t value, jassref_t ref);
void jass_release_item(jassref_t *ref);

static inline jassVar_t *jass_slot(jass_t const *j, uint32_t index) {
    return j->stack_pages[index / BZ_JASS_STACK_PAGE] + index % BZ_JASS_STACK_PAGE;
}

jassVar_t *jass_stack_push(jass_t *j);
void jass_stack_trim(jass_t *j, uint32_t keep);
void jass_free_coroutine(jasscoroutine_t *co);

/* jarray.c: an array's element at index, NULL when it has none; and the element, made when missing. */
jassVar_t *jass_arrayfind(jassArrayTable_t const *table, uint32_t index);
jassVar_t *jass_arrayensure(jassVar_t *array, uint32_t index);

/* jtable.c: the hashtables' contents over a VM's life and its saves. jass.h has what the natives call. */
void jass_freetables(jassTables_t *tables);
bool jass_snapshot_writetables(jass_t *root, jassSnapshot_t *snapshot);
bool jass_snapshot_readtables(jass_t *root, jassSnapshot_t *snapshot, jassTables_t *tables);

/* jdo.c: values, types and players for the files beside it. */
void jass_setnull(jassVar_t *var);
void jass_assign(jass_t *j, jassVar_t *dest, jassVar_t const *src, bool lanewrite);
jassVar_t *jass_stackvalue(jass_t *j, int index);
uint32_t jass_pushvalue(jass_t *j, jassVar_t const *other);
uint32_t jass_pushmask(jass_t *j, uint32_t mask);
int32_t jass_currentlane(void);
bool jass_valuehandle(cstring_t type);
bool jass_eventid_family(cstring_t type);
bool jass_samehandle(jassVar_t const *a, jassVar_t const *b);
void jass_discard(jass_t *j, uint32_t count);
void jass_copy(jass_t *j, jassVar_t *var, jassVar_t const *other);
bool is_handle_convertible(jassType_t const *from, jassType_t const *to);
/* Whether `name` is new to the list of missing calls (jass_missingcount). */
bool jass_notemissing(jass_t *root, cstring_t name);
/* A guest's native call: the function and its arguments are on the stack, their answers replace them. False when it
 * raised an error, left in guest_error, with everything as before the arguments were pushed. */
bool jass_guestcall(jass_t *j, uint32_t args, uint32_t *answers);
/* An error of the guest's script, kept like a runtime error; quiet: without telling the host. */
void jass_guesterror(jass_t *j, cstring_t message, bool quiet);
JASSTYPEID jass_getvarbasetype(jassVar_t const *var);
jassType_t const *jass_findtype(jass_t const *j, cstring_t name);
bool jass_handleended(jassVar_t const *var);
bool jass_snapshot_io(jassSnapshot_t *snapshot, void *data, size_t size);
/* The operator of what And, Or or Not made ("&", "|", "!") and its operands. NULL: another function. */
cstring_t jass_boolexprparts(jassFunc_t const *func, jassFunc_t const *parts[2]);
jassFunc_t const *jass_snapshot_function(jass_t const *root, cstring_t name); /* by the name of a JASS function */
bool jass_snapshot_writevar(jass_t *j, jassSnapshot_t *snapshot, jassVar_t const *var);
bool jass_snapshot_readvar(jass_t *j, jassSnapshot_t *snapshot, jassVar_t *var);

static inline bool jass_samenumber(jassNumber_t a, jassNumber_t b) { return a.id == b.id && a.life == b.life; }

/* jnumber.c: what the VM holds of the numbers GetHandleId gives (jassNumbers_t, #2897). */
jassNumber_t jass_objectnumber(handle_t value, cstring_t type);
jassNumber_t jass_newnumber(jass_t *j, cstring_t type);
void jass_holdnumber(jassVar_t const *var);
void jass_dropnumber(jassVar_t const *var);
void jass_countvar(jassVar_t const *var, bool hold);
bool jass_objectgone(jassVar_t const *var); /* a hashtable gives null for it */
void jass_holdanswer(jasscoroutine_t *co, uint32_t what, jassNumber_t number);
void jass_inheritholds(jasscoroutine_t *co, jasscoroutine_t const *outer);
void jass_endthread(jasscoroutine_t *co);

extern jassHost_t jass_host; /* what jass_sethost was given. Defined in jdo.c. */

/* Primitive type table — indexed by JASSTYPEID. Defined in jdo.c. */
extern jassType_t jass_types[];

/* Current local-player selector/unit set during coroutine dispatch. Defined in jdo.c. */
extern player_t *currentplayer;
extern edict_t *currentunit;
extern edict_t *currentenumunit;

#endif /* jstate_h */
