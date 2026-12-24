/* lua_native.c: every native common.j declares as a Lua function. The declaration says how the arguments go onto the
 * JASS stack and what comes back, so no native knows which language called it. */

#include "lua_local.h"

#include <float.h>

/* =========================================================================
 * Arguments
 * ========================================================================= */

static cstring_t lua_arg_name(luaNative_t const *native, uint32_t arg) {
    return native->args[arg] ? native->args[arg]->name : "handle";
}

static int lua_arg_error(lua_State *L, luaNative_t const *native, uint32_t arg) {
    int const index = (int)arg + 1;
    luaHandle_t const *const handle = lua_tohandle(lua_vm(L), L, index);
    cstring_t got = handle && handle->type ? handle->type->name : luaL_typename(L, index);
    if (native->kinds[arg] == jasstype_integer && lua_type(L, index) == LUA_TNUMBER) got = "number without an integer value";
    return luaL_error(L, "bad argument #%d to '%s' (%s expected, got %s)", index, native->func->name,
                      lua_arg_name(native, arg), got);
}

/* A real the natives can count on: JASS arithmetic makes no infinity and no NaN, Lua's does. */
static float lua_real(lua_Number value) {
    if (value != value) return 0.0f;
    return (float)MAX(MIN(value, (lua_Number)FLT_MAX), -(lua_Number)FLT_MAX);
}

/* Push argument `arg` for the native. nil is null, zero, false or the empty callback, as a missing argument is. */
static bool lua_push_arg(luaVm_t *vm, lua_State *L, luaNative_t const *native, uint32_t arg) {
    int const index = (int)arg + 1;
    jass_t *const j = vm->j;
    JASSTYPEID const kind = native->kinds[arg];
    if (lua_isnoneornil(L, index)) {
        jass_stack_push(j)->type = native->args[arg] ? native->args[arg] : &jass_types[jasstype_handle];
        return true;
    }
    int number = 0;
    switch (kind) {
        case jasstype_integer: {
            lua_Integer const value = lua_tointegerx(L, index, &number); /* wraps at 32 bits, as JASS counts */
            if (number) jass_pushinteger(j, (int32_t)(uint32_t)(lua_Unsigned)value);
            return number;
        }
        case jasstype_real: {
            lua_Number const value = lua_tonumberx(L, index, &number);
            if (number) jass_pushnumber(j, lua_real(value));
            return number;
        }
        case jasstype_string:
            if (!lua_isstring(L, index)) return false;
            jass_pushstring(j, lua_tostring(L, index));
            return true;
        case jasstype_boolean:
            jass_pushboolean(j, lua_toboolean(L, index));
            return true;
        case jasstype_code:
            if (!lua_isfunction(L, index)) return false;
            jass_pushfunction(j, &lua_tocode(vm, L, index)->func);
            return true;
        default: break;
    }
    luaHandle_t const *const handle = lua_tohandle(vm, L, index);
    if (!handle || !lua_type_accepts(handle->type, native->args[arg])) return false;
    jassVar_t const held = { .type = handle->type, .value = handle->value, .ref = handle->ref };
    jassVar_t *const slot = jass_stack_push(j);
    slot->type = handle->type ? handle->type : &jass_types[jasstype_handle];
    if (held.value) jass_copy(j, slot, &held);
    return true;
}

/* =========================================================================
 * The call
 * ========================================================================= */

static int lua_push_default(lua_State *L, luaNative_t const *native) {
    if (!native->answers) return 0;
    switch ((JASSTYPEID)native->returns) {
        case jasstype_integer: lua_pushinteger(L, 0); break;
        case jasstype_real: lua_pushnumber(L, 0.0); break;
        case jasstype_boolean: lua_pushboolean(L, false); break;
        default: lua_pushnil(L); break;
    }
    return 1;
}

/* The callbacks among the arguments are in use until the native returns (lua_sweep_codes), whatever runs in it. */
static void lua_hold_callbacks(luaNative_t const *native, luaCode_t *const *codes, int step) {
    FOR_LOOP(i, native->num_args) if (codes[i]) codes[i]->running += step;
}

/* What the engine now has: a trigger's action for good, a timer's callback until the timer gets another. */
static void lua_keep_callbacks(luaVm_t *vm, lua_State *L, luaNative_t const *native, luaCode_t *const *codes) {
    if (native->role == LUA_NATIVE_TIMER_START) lua_timer_started(vm, L, 1, codes[3]);
    else if (native->role == LUA_NATIVE_TIMER_DESTROY) lua_timer_started(vm, L, 1, NULL);
    else if (!native->transient) FOR_LOOP(i, native->num_args) if (codes[i]) codes[i]->kept = true;
}

int lua_call_native(lua_State *L) {
    luaVm_t *const vm = lua_vm(L);
    luaNative_t const *const native = lua_touserdata(L, lua_upvalueindex(1));
    jass_t *const root = vm->root;
    if (vm->closing) return lua_push_default(L, native);
    if (native->func->native && !native->func->nativefunc) {
        if (jass_notemissing(root, native->func->name))
            fprintf(stderr, "WC3: Lua map script: unimplemented native %s does nothing\n", native->func->name);
        return lua_push_default(L, native);
    }
    jass_t *const j = vm->j;
    lua_State *const outer = vm->running, *const base = vm->base;
    luaCode_t *codes[BZ_LUA_MAX_ARGS] = { 0 };
    uint32_t const values = j->num_stack;
    uint32_t answers = 0;
    vm->work += BZ_LUA_NATIVE_COST;
    /* jass_stack_push ends a JASS thread that fills the stack, which must not unwind the script's own calls. */
    if (values + BZ_LUA_MAX_ARGS + 1 >= BZ_JASS_STACK_LIMIT) return luaL_error(L, "stack overflow");
    jass_pushfunction(j, native->func);
    FOR_LOOP(i, native->num_args) {
        if (!lua_push_arg(vm, L, native, i)) {
            jass_discard(j, j->num_stack - values);
            return lua_arg_error(L, native, i);
        }
        if (native->kinds[i] == jasstype_code) codes[i] = (luaCode_t *)jass_stackvalue(j, -1)->value;
        else codes[i] = lua_handle_code(lua_tohandle(vm, L, (int)i + 1));
    }
    lua_hold_callbacks(native, codes, 1);
    vm->running = L;
    bool const ok = jass_guestcall(j, native->num_args, &answers);
    vm->running = outer, vm->base = base, vm->j = j;
    lua_hold_callbacks(native, codes, -1);
    if (!ok) return luaL_error(L, "%s", root->guest_error);
    lua_keep_callbacks(vm, L, native, codes);
    if (answers && native->answers) lua_pushjass(vm, L, jass_stackvalue(j, -1));
    else lua_push_default(L, native);
    jass_discard(j, j->num_stack - values);
    if (root->current_coroutine && root->current_coroutine->yielded) return lua_wait(vm, L, native->func->name);
    return native->answers ? 1 : 0;
}

/* =========================================================================
 * Setup
 * ========================================================================= */

/* The natives that are done with a callback or a boolexpr when they return. Any other may have stored it. */
static bool lua_native_transient(cstring_t name) {
    static cstring_t const names[] = { "Condition", "Filter", "ForGroup", "ForForce", "GetHandleId",
                                       "DestroyBoolExpr", "DestroyCondition", "DestroyFilter" };
    FOR_LOOP(i, sizeof(names) / sizeof(*names)) if (!strcmp(name, names[i])) return true;
    return !strncmp(name, "GroupEnum", 9) || !strncmp(name, "ForceEnum", 9) || !strncmp(name, "Enum", 4);
}

static bool lua_describe_native(luaNative_t *native, jassFunc_t const *func) {
    *native = (luaNative_t){ .func = func, .transient = lua_native_transient(func->name) };
    FOR_EACH_LIST(jassarg_t const, arg, func->args) {
        if (native->num_args == BZ_LUA_MAX_ARGS) return false;
        jassVar_t const typed = { .type = arg->type };
        native->args[native->num_args] = arg->type;
        native->kinds[native->num_args++] = (uint8_t)jass_getvarbasetype(&typed);
    }
    jassVar_t const answer = { .type = func->returns };
    native->answers = func->returns != NULL;
    native->returns = (uint8_t)jass_getvarbasetype(&answer);
    if (!strcmp(func->name, "TimerStart") && native->num_args == 4) native->role = LUA_NATIVE_TIMER_START;
    if (!strcmp(func->name, "DestroyTimer") && native->num_args == 1) native->role = LUA_NATIVE_TIMER_DESTROY;
    return true;
}

/* The lists run from the newest declaration to the oldest, and the newest of a name is the one that counts. */
void lua_open_natives(luaVm_t *vm, lua_State *L) {
    jass_t *const root = vm->root;
    uint32_t count = 0;
    FOR_EACH_LIST(jassFunc_t const, func, root->functions) count++;
    vm->natives = jass_alloc((long)((count + 1) * sizeof(*vm->natives)));
    lua_newtable(L);
    lua_pushvalue(L, -1);
    vm->declared = luaL_ref(L, LUA_REGISTRYINDEX);
    int const declared = lua_gettop(L);
    lua_pushglobaltable(L);
    int const globals = lua_gettop(L);
    FOR_EACH_LIST(jassFunc_t const, func, root->functions) {
        luaNative_t *const native = vm->natives + vm->num_natives;
        lua_pushstring(L, func->name);
        lua_pushvalue(L, -1);
        bool const taken = lua_rawget(L, globals) != LUA_TNIL;
        lua_pop(L, 1);
        if (taken) { lua_pop(L, 1); continue; }
        if (!lua_describe_native(native, func)) {
            fprintf(stderr, "Lua: native %s takes too many arguments\n", func->name);
            lua_pop(L, 1);
            continue;
        }
        vm->num_natives++;
        lua_pushinteger(L, native->returns);
        lua_setfield(L, declared, func->name);
        lua_pushlightuserdata(L, native);
        lua_pushcclosure(L, lua_call_native, 1);
        lua_rawset(L, globals);
    }
    /* A load brings the constants with the script's other globals, and their handles as the script had them. */
    if (vm->parent) { lua_settop(L, declared - 1); return; }
    FOR_EACH_LIST(jassdict_t const, item, root->globals) {
        lua_pushstring(L, item->key);
        lua_pushvalue(L, -1);
        if (lua_rawget(L, globals) != LUA_TNIL || item->value._array) { lua_pop(L, 2); continue; }
        lua_pop(L, 1);
        lua_pushinteger(L, jass_getvarbasetype(&item->value));
        lua_setfield(L, declared, item->key);
        lua_pushjass(vm, L, &item->value);
        lua_rawset(L, globals);
    }
    lua_settop(L, declared - 1);
}
