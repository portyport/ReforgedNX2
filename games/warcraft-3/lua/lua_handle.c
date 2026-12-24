/* lua_handle.c: JASS values as Lua values. A handle is a userdata that holds the object as a JASS variable would, so
 * its number (GetHandleId) stays taken while the script can reach it. One object has one userdata at a time: `==`
 * and table keys then work by identity, without a metamethod. */

#include "lua_local.h"

/* =========================================================================
 * Types
 * ========================================================================= */

/* The place of an enum type in vm->enum_types, all event ids at 0: GetTriggerEventId() gives an eventid, and scripts
 * compare it with constants of its subtypes. -1 for the type of an object. */
int lua_enum_type(luaVm_t const *vm, jassType_t const *type) {
    FOR_LOOP(i, vm->num_enum_types)
        if (vm->enum_types[i] == type) return jass_eventid_family(type->name) ? 0 : (int)i + 1;
    return -1;
}

/* Whether a native that wants `expected` can take `actual`. A subtype always; the other way only where natives hand
 * out the general type of something they know more about: a widget that is a unit, an eventid. Any other handle would
 * have the native read one kind of object as another. */
bool lua_type_accepts(jassType_t const *actual, jassType_t const *expected) {
    if (!actual || !expected || is_handle_convertible(actual, expected)) return true;
    if (jass_eventid_family(actual->name) && jass_eventid_family(expected->name)) return true;
    return !strcmp(actual->name, "widget") && is_handle_convertible(expected, actual);
}

/* =========================================================================
 * Holding
 * ========================================================================= */

static jassVar_t lua_handle_var(luaHandle_t const *handle) {
    return (jassVar_t){ .type = handle->type, .value = handle->value, .ref = handle->ref };
}

void lua_handle_release(luaVm_t *vm, luaHandle_t *handle) {
    jassVar_t var = lua_handle_var(handle);
    luaCode_t *const code = lua_handle_code(handle);
    if (code) lua_release_code(vm, code);
    *handle = (luaHandle_t){ 0 };
    jass_setnull(&var);
}

static void lua_handle_hold(luaVm_t *vm, luaHandle_t *handle, jassVar_t const *var, jassType_t const *type) {
    jassVar_t copy = { .type = type };
    jass_copy(vm->j, &copy, var);
    *handle = (luaHandle_t){ .type = type, .value = copy.value, .ref = copy.ref };
    luaCode_t *const code = lua_handle_code(handle);
    if (code) code->users++;
}

static int lua_handle_gc(lua_State *L) {
    luaHandle_t *const handle = (luaHandle_t *)lua_tohandle(lua_vm(L), L, 1);
    if (handle && handle->value) lua_handle_release(lua_vm(L), handle);
    return 0;
}

/* `unit: 0x00100A3F`, by the number instead of the address so that it is the same in every run. */
static int lua_handle_tostring(lua_State *L) {
    luaHandle_t const *const handle = lua_tohandle(lua_vm(L), L, 1);
    char text[128];
    if (!handle || !handle->value) { lua_pushliteral(L, "handle: 0x00000000"); return 1; }
    uint32_t number = handle->ref ? handle->ref->number.id : 0;
    if (!number) {
        jassVar_t const var = lua_handle_var(handle);
        bool const value = lua_enum_type(lua_vm(L), handle->type) >= 0 && var.ref && var.ref->size >= sizeof(uint32_t);
        number = value ? *(uint32_t const *)var.value : lua_block_serial(handle);
    }
    snprintf(text, sizeof(text), "%s: 0x%08X", handle->type ? handle->type->name : "handle", (unsigned)number);
    lua_pushstring(L, text);
    return 1;
}

/* Only this file makes userdata, and scripts have no way to make any. */
luaHandle_t const *lua_tohandle(luaVm_t *vm, lua_State *L, int index) {
    (void)vm;
    bool const ours = lua_type(L, index) == LUA_TUSERDATA && lua_rawlen(L, index) == sizeof(luaHandle_t);
    return ours ? lua_touserdata(L, index) : NULL;
}

/* =========================================================================
 * One userdata per object
 * ========================================================================= */

/* Push the userdata `table` has under `key` when it still names the object of `var`. */
luaHandle_t *lua_handle_find(luaVm_t *vm, lua_State *L, int table, lua_Integer key, jassVar_t const *var) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, table);
    lua_rawgeti(L, -1, key);
    lua_remove(L, -2);
    luaHandle_t *const handle = (luaHandle_t *)lua_tohandle(vm, L, -1);
    if (handle && handle->value) {
        jassVar_t const held = lua_handle_var(handle);
        if (!var || jass_samehandle(&held, var)) return handle;
    }
    lua_pop(L, 1);
    return NULL;
}

void lua_handle_store(lua_State *L, int table, lua_Integer key) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, table);
    lua_pushvalue(L, -2);
    lua_rawseti(L, -2, key);
    lua_pop(L, 1);
}

static luaHandle_t *lua_handle_new(luaVm_t *vm, lua_State *L, jassVar_t const *var, jassType_t const *type) {
    luaHandle_t *const handle = lua_newuserdata(L, sizeof(*handle));
    *handle = (luaHandle_t){ 0 };
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->metatable);
    lua_setmetatable(L, -2);
    lua_handle_hold(vm, handle, var, type);
    return handle;
}

/* What names an object in a table of integers: its number and life, or its address when it has none. A removed unit is
 * pushed without its number, so vm->handles has every object by its address as well (jass_samehandle). */
lua_Integer lua_number_key(jassref_t const *ref) {
    jassNumber_t const number = ref ? ref->number : (jassNumber_t){ 0 };
    return number.id ? -(lua_Integer)(((uint64_t)(number.life & 0x3FFFFFFF) << 32) | number.id) : 0;
}

lua_Integer lua_handle_key(luaHandle_t const *handle) {
    lua_Integer const key = lua_number_key(handle->ref);
    return key ? key : (lua_Integer)((uintptr_t)handle->value & INT64_MAX);
}

void lua_pushhandle(luaVm_t *vm, lua_State *L, jassVar_t const *var) {
    if (!var->value) { lua_pushnil(L); return; }
    jassType_t const *const type = var->ref && var->ref->type ? var->ref->type : var->type;
    int const kind = type ? lua_enum_type(vm, type) : -1;
    if (kind >= 0 && var->ref && var->ref->size >= sizeof(uint32_t)) {
        lua_Integer const key = ((lua_Integer)kind << 32) | *(uint32_t const *)var->value;
        if (lua_handle_find(vm, L, vm->enums, key, NULL)) return;
        lua_handle_new(vm, L, var, type);
        lua_handle_store(L, vm->enums, key);
        return;
    }
    lua_Integer const by_number = lua_number_key(var->ref);
    lua_Integer const by_address = (lua_Integer)((uintptr_t)var->value & INT64_MAX);
    luaHandle_t *handle = by_number ? lua_handle_find(vm, L, vm->handles, by_number, var) : NULL;
    if (!handle) handle = lua_handle_find(vm, L, vm->handles, by_address, var);
    if (handle) {
        /* First seen as a widget, now as the unit it is. */
        if (type && handle->type && type != handle->type && is_handle_convertible(type, handle->type)) {
            luaHandle_t old = *handle;
            lua_handle_hold(vm, handle, var, type);
            lua_handle_release(vm, &old);
        }
        return;
    }
    lua_handle_new(vm, L, var, type);
    if (by_number) lua_handle_store(L, vm->handles, by_number);
    lua_handle_store(L, vm->handles, by_address);
}

void lua_pushjass(luaVm_t *vm, lua_State *L, jassVar_t const *var) {
    if (var->lanes) var = &var->lanes[lua_lane() % BZ_JASS_LANES];
    if (!var->type || var->_array) { lua_pushnil(L); return; }
    switch (jass_getvarbasetype(var)) {
        case jasstype_integer: lua_pushinteger(L, var->value ? *(int32_t const *)var->value : 0); break;
        case jasstype_real: lua_pushnumber(L, var->value ? *(float const *)var->value : 0.0f); break;
        case jasstype_boolean: lua_pushboolean(L, var->value && *(bool const *)var->value); break;
        case jasstype_string: lua_pushstring(L, var->value); break; /* NULL gives nil */
        case jasstype_handle: lua_pushhandle(vm, L, var); break;
        default: lua_pushnil(L); break;
    }
}

/* =========================================================================
 * Setup
 * ========================================================================= */

static int lua_new_weak(lua_State *L) {
    lua_newtable(L);
    lua_newtable(L);
    lua_pushliteral(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

/* An enum type: a Convert* native makes one from an integer. The VM compares only the types it lists by value. */
static bool lua_makes_enum(jassFunc_t const *func, jassType_t const *type) {
    return func->native && func->returns == type && !strncmp(func->name, "Convert", 7) && func->args &&
           !func->args->next && func->args->type == &jass_types[jasstype_integer];
}

static void lua_find_enum_types(luaVm_t *vm) {
    uint32_t count = 0;
    FOR_EACH_LIST(jassType_t const, type, vm->root->types) count++;
    vm->enum_types = jass_alloc((long)((count + 1) * sizeof(*vm->enum_types)));
    FOR_EACH_LIST(jassType_t const, type, vm->root->types) {
        bool found = jass_valuehandle(type->name);
        FOR_EACH_LIST(jassFunc_t const, func, vm->root->functions) if (found || (found = lua_makes_enum(func, type))) break;
        if (found) vm->enum_types[vm->num_enum_types++] = type;
    }
}

static int lua_new_table(lua_State *L) {
    lua_newtable(L);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

void lua_open_handles(luaVm_t *vm, lua_State *L) {
    static luaL_Reg const methods[] = {
        { "__gc", lua_handle_gc }, { "__tostring", lua_handle_tostring }, { NULL, NULL }
    };
    lua_find_enum_types(vm);
    vm->handles = lua_new_weak(L);
    vm->enums = lua_new_weak(L);
    vm->functions = lua_new_table(L), vm->codes = lua_new_table(L);
    vm->threads = lua_new_table(L), vm->timers = lua_new_table(L);
    luaL_newlib(L, methods);
    lua_pushliteral(L, "handle");
    lua_setfield(L, -2, "__name");
    lua_pushboolean(L, false); /* what getmetatable gives, so that no script calls __gc */
    lua_setfield(L, -2, "__metatable");
    vm->metatable = luaL_ref(L, LUA_REGISTRYINDEX);
}
