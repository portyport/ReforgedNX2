/* lua_code.c: Lua functions as JASS `code`. The engine calls one at once (a filter, a condition, ForGroup) or runs it
 * as a thread (a trigger's action, a timer's callback, main), which may wait. A waiting thread is a Lua coroutine that
 * the VM's own thread keeps (jassCoroutineframe_t.slice), so waits, their order and their clock are the JASS ones. */

#include "lua_local.h"

#define BZ_LUA_SWEEP_MIN 256u // callbacks; how many there may be before the unused ones are looked for

/* =========================================================================
 * Callbacks as objects
 * ========================================================================= */

static uint32_t lua_code_call(jass_t *j);

/* The Lua function behind a conditionfunc, filterfunc or boolexpr handle; NULL for And/Or/Not and other handles. One
 * that ended before a save has a mark in place of its function since the load. */
luaCode_t *lua_handle_code(luaHandle_t const *handle) {
    if (!handle || !handle->value || !handle->type || (handle->ref && handle->ref->invalid)) return NULL;
    cstring_t const type = handle->type->name;
    if (strcmp(type, "boolexpr") && strcmp(type, "conditionfunc") && strcmp(type, "filterfunc")) return NULL;
    jassFunc_t const *const func = handle->value;
    return func->step == lua_code_step ? (luaCode_t *)func : NULL;
}

void lua_release_code(luaVm_t *vm, luaCode_t *code) {
    (void)vm;
    if (code->users) code->users--;
}

void lua_name_code(luaCode_t *code) {
    code->func = (jassFunc_t){ .name = code->name, .native = true, .nativefunc = lua_code_call, .step = lua_code_step };
}

static void lua_mark_code(jassFunc_t const *func) {
    if (func && func->step == lua_code_step) ((luaCode_t *)func)->marked = true;
}

static void lua_forget_code(luaVm_t *vm, lua_State *L, luaCode_t *code) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->codes);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
    if (lua_rawgeti(L, -1, code->ref) == LUA_TFUNCTION) {
        lua_pushnil(L);
        lua_rawset(L, -4);
    } else lua_pop(L, 1);
    luaL_unref(L, -1, code->ref);
    lua_pop(L, 2);
    vm->num_codes--;
    jass_free(code);
}

/* A map that hands TimerStart or Filter a new closure each time would keep all of them. Free those that no timer, no
 * boolexpr handle, no thread and no call under way can reach any more. */
static void lua_sweep_codes(luaVm_t *vm, lua_State *L) {
    lua_mark_code(vm->root->context.func);
    lua_mark_code(vm->j->context.func);
    FOR_EACH_LIST(jasscoroutine_t const, co, vm->root->coroutines) {
        lua_mark_code(co->state->context.func);
        FOR_EACH_LIST(jassCoroutineframe_t const, frame, co->frames) lua_mark_code(frame->func);
    }
    for (luaCode_t **link = &vm->code_list, *code; (code = *link);) {
        bool const used = code->kept || code->marked || code->users || code->running;
        code->marked = false;
        if (used) { link = &code->next; continue; }
        *link = code->next;
        lua_forget_code(vm, L, code);
    }
    vm->sweep_at = MAX(BZ_LUA_SWEEP_MIN, vm->num_codes * 2);
}

luaCode_t *lua_tocode(luaVm_t *vm, lua_State *L, int index) {
    lua_Debug at;
    luaL_checkstack(L, 6, NULL);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->codes);
    lua_pushvalue(L, index);
    lua_rawget(L, -2);
    luaCode_t *code = lua_touserdata(L, -1);
    lua_pop(L, 2);
    if (code) return code;
    if (vm->num_codes >= MAX(vm->sweep_at, BZ_LUA_SWEEP_MIN)) lua_sweep_codes(vm, L);
    lua_pushvalue(L, index);
    lua_getinfo(L, ">S", &at);
    code = jass_alloc(sizeof(*code));
    *code = (luaCode_t){ .vm = vm, .id = ++vm->last_code, .ref = LUA_NOREF, .next = vm->code_list };
    snprintf(code->name, sizeof(code->name), "%s:%d", at.short_src, at.linedefined);
    lua_name_code(code);
    vm->code_list = code, vm->num_codes++;
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
    lua_pushvalue(L, index);
    code->ref = luaL_ref(L, -2);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->codes);
    lua_pushvalue(L, index);
    lua_pushlightuserdata(L, code);
    lua_rawset(L, -3);
    lua_pop(L, 2);
    return code;
}

/* The timer at `timer` calls `code` from now on, or nothing any more. The one it had may be running right now. */
void lua_timer_started(luaVm_t *vm, lua_State *L, int timer, luaCode_t *code) {
    luaHandle_t const *const handle = lua_tohandle(vm, L, timer);
    if (!handle || !handle->value) return;
    lua_Integer const key = lua_handle_key(handle);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->timers);
    lua_rawgeti(L, -1, key);
    luaCode_t *const old = lua_touserdata(L, -1);
    lua_pop(L, 1);
    if (code) lua_pushlightuserdata(L, code);
    else lua_pushnil(L);
    lua_rawseti(L, -2, key);
    lua_pop(L, 1);
    if (code) code->users++;
    if (old) lua_release_code(vm, old);
}

void lua_free_codes(luaVm_t *vm) {
    DELETE_LIST(luaCode_t, vm->code_list, jass_free);
    DELETE_LIST(luaCode_t, vm->retired, jass_free);
    vm->code_list = vm->retired = NULL;
}

/* =========================================================================
 * Calls
 * ========================================================================= */

/* What the script was doing when the engine came into it, put back when the engine leaves. */
typedef struct {
    lua_State *running, *base;
    jass_t *j;
    uint64_t work;
    uint32_t values;
} luaEntry_t;

static luaEntry_t lua_enter(luaVm_t *vm, jass_t *j, lua_State *base) {
    luaEntry_t const entry = { vm->running, vm->base, vm->j, vm->work, j->num_stack };
    vm->j = j, vm->base = base;
    return entry;
}

static void lua_leave(luaVm_t *vm, luaEntry_t const *entry) {
    jass_discard(vm->j, vm->j->num_stack - entry->values);
    vm->running = entry->running, vm->base = entry->base, vm->j = entry->j, vm->work = entry->work;
}

/* jass_call of a callback: it runs to its end on the thread that is there, and answers with its truth. */
static uint32_t lua_code_call(jass_t *j) {
    luaCode_t *const code = jass_stackvalue(j, 0)->value;
    luaVm_t *const vm = code->vm;
    lua_State *const L = lua_scratch(vm);
    if (vm->closing || code->ref == LUA_NOREF || !lua_checkstack(L, LUA_MINSTACK)) return 0;
    int const top = lua_gettop(L);
    luaEntry_t const entry = lua_enter(vm, j, NULL);
    if (!vm->running) lua_enter_slice(vm, L);
    code->running++;
    lua_pushcfunction(L, lua_traceback);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
    lua_rawgeti(L, -1, code->ref);
    lua_remove(L, -2);
    bool const ok = lua_pcall(L, 0, 1, top + 1) == LUA_OK;
    bool const answered = ok && !lua_isnil(L, -1), truth = answered && lua_toboolean(L, -1);
    if (!ok) lua_show_error(vm, lua_tostring(L, -1));
    lua_settop(L, top);
    code->running--;
    uint64_t const work = vm->work;
    lua_leave(vm, &entry);
    if (vm->running) vm->work = work; /* a callback of a native counts for the script that called the native */
    return answered ? jass_pushboolean(j, truth) : 0;
}

/* =========================================================================
 * Threads
 * ========================================================================= */

typedef struct { luaCode_t const *code; luaThread_t *thread; } luaStart_t;

static int lua_start_thread(lua_State *L) {
    luaStart_t const *const start = lua_touserdata(L, 1);
    luaVm_t *const vm = lua_vm(L);
    lua_State *const thread = lua_newthread(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
    lua_rawgeti(L, -1, start->code->ref);
    lua_xmove(L, thread, 1);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->threads);
    lua_pushvalue(L, 2);
    start->thread->ref = luaL_ref(L, -2);
    start->thread->L = thread;
    return 0;
}

static luaThread_t *lua_new_thread(luaVm_t *vm, luaCode_t const *code) {
    lua_State *const L = lua_scratch(vm);
    luaThread_t *const thread = jass_alloc(sizeof(*thread));
    *thread = (luaThread_t){ .ref = LUA_NOREF };
    if (!lua_checkstack(L, LUA_MINSTACK)) { jass_free(thread); return NULL; }
    lua_pushcfunction(L, lua_start_thread);
    lua_pushlightuserdata(L, &(luaStart_t){ code, thread });
    if (lua_pcall(L, 1, 0, 0) == LUA_OK) return thread;
    lua_show_error(vm, lua_tostring(L, -1));
    lua_pop(L, 1);
    jass_free(thread);
    return NULL;
}

static void lua_drop_thread(luaVm_t *vm, luaThread_t *thread) {
    lua_State *const L = lua_scratch(vm);
    if (lua_checkstack(L, LUA_MINSTACK)) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, vm->threads);
        luaL_unref(L, -1, thread->ref);
        lua_pop(L, 1);
    }
    jass_free(thread);
}

/* jassFunc_t.step: run the frame's coroutine until it ends or a native it called made the JASS thread wait. */
bool lua_code_step(jass_t *j, jassCoroutineframe_t *frame, bool drop) {
    luaCode_t *const code = (luaCode_t *)frame->func;
    luaVm_t *const vm = code->vm;
    jasscoroutine_t *const co = vm->root->current_coroutine;
    luaThread_t *thread = frame->slice;
    if (drop) {
        if (thread) lua_drop_thread(vm, thread);
        frame->slice = NULL;
        return true;
    }
    if (!thread && code->ref == LUA_NOREF) return true;
    if (!thread && !(thread = frame->slice = lua_new_thread(vm, code))) return true;
    lua_State *const L = thread->L;
    /* A script's own coroutine that waited (lua_adopt) may have been resumed by the script meanwhile. */
    if (thread->started ? lua_status(L) != LUA_YIELD : lua_status(L) != LUA_OK || !lua_gettop(L)) return true;
    luaEntry_t const entry = lua_enter(vm, j, L);
    thread->started = true;
    lua_enter_slice(vm, L);
    int const status = lua_resume(L, lua_scratch(vm), 0);
    vm->running = entry.running;
    bool const waits = status == LUA_YIELD && co && co->yielded;
    if (status == LUA_YIELD) lua_settop(L, 0); /* what a coroutine.yield passed to nobody */
    else if (status != LUA_OK) lua_report(vm, L);
    if (!waits && co) co->yielded = false;
    lua_leave(vm, &entry);
    return !waits;
}

/* =========================================================================
 * Waiting
 * ========================================================================= */

/* A coroutine the script made itself waits: it leaves to whoever resumed it, and gets a JASS thread of its own that
 * goes on with it after the wait. The running thread does not wait. */
static void lua_adopt(luaVm_t *vm, lua_State *L, jasscoroutine_t *co) {
    int ref;
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->threads);
    lua_pushthread(L);
    ref = luaL_ref(L, -2);
    lua_pop(L, 1);
    luaThread_t *const thread = jass_alloc(sizeof(*thread));
    *thread = (luaThread_t){ .L = L, .ref = ref, .started = true };
    jassContext_t context = vm->j->context;
    context.func = &vm->adopted.func, context.timer_pending = false;
    jasscoroutine_t *const own = jass_startcoroutine(vm->j, &context);
    own->frames->slice = thread;
    own->wake_time = co->wake_time, own->wake_run = co->wake_run;
    own->timed = co->timed, own->crossing = co->crossing;
    own->yielded = true;
    co->yielded = false, co->wake_time = 0, co->wake_run = 0;
}

/* A native made the running JASS thread wait. Where the script cannot leave (a filter, a ForGroup callback, the
 * comparison of table.sort) it goes on at once, as a JASS callback does. */
int lua_wait(luaVm_t *vm, lua_State *L, cstring_t native) {
    jasscoroutine_t *const co = vm->root->current_coroutine;
    if (!lua_isyieldable(L)) {
        co->yielded = false;
        if (!vm->wait_warned) fprintf(stderr, "Lua: %s in a callback that cannot wait does nothing\n", native);
        vm->wait_warned = true;
        return 0;
    }
    if (L != vm->base) lua_adopt(vm, L, co);
    return lua_yield(L, 0);
}
