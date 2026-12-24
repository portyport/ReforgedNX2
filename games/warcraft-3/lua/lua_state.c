/* lua_state.c: the Lua state of a map script: its memory, its life beside the JASS VM, how text gets into it, and what
 * an error or an endless loop in it does. The VM keeps its natives, handles and sleeping threads; docs/nx/lua.md. */

#include "lua_local.h"

void *lua_script_alloc(void *context, void *block, size_t osize, size_t nsize) {
    luaMemory_t *const memory = context;
    luaBlock_t *const old = block ? (luaBlock_t *)block - 1 : NULL;
    if (!old) osize = 0; /* the library passes the kind of object here */
    if (!nsize) {
        if (old) jass_free(old);
        memory->used -= osize;
        return NULL;
    }
    /* Shrinking must not fail, so it only moves a block when that gives a good part of it back. */
    if (old && nsize <= osize && nsize >= osize / 2) {
        memory->used -= osize - nsize;
        return block;
    }
    if (nsize > osize && nsize - osize > memory->limit - MIN(memory->used, memory->limit)) return NULL;
    luaBlock_t *const fresh = jass_alloc((long)(sizeof(*fresh) + nsize));
    if (!fresh) return old && nsize <= osize ? block : NULL;
    fresh->serial = ++memory->serial;
    if (old) {
        memcpy(fresh + 1, block, MIN(osize, nsize));
        jass_free(old);
    }
    memory->used += nsize - osize;
    return fresh + 1;
}

/* =========================================================================
 * Errors and the instruction limit
 * ========================================================================= */

static uint32_t lua_text_hash(cstring_t text) {
    uint32_t hash = 2166136261u; // FNV-1a offset basis
    while (*text) hash = (hash ^ (uint8_t)*text++) * 16777619u; // FNV-1a prime
    return hash;
}

/* A callback that fails does so every time it runs, so each message is shown once. `text` may go on with a traceback
 * after its first line. */
void lua_show_error(luaVm_t *vm, cstring_t text) {
    char line[400]; // bytes; a message in front of its traceback, within jass_t.rterror_message
    size_t const length = strcspn(text, "\n");
    snprintf(line, sizeof(line), "%.*s", (int)MIN(length, sizeof(line) - 1), text);
    uint32_t const hash = lua_text_hash(line);
    bool known = vm->num_errors >= BZ_LUA_ERROR_KINDS;
    FOR_LOOP(i, vm->num_errors) known |= vm->errors[i] == hash;
    if (!known) vm->errors[vm->num_errors++] = hash;
    jass_guesterror(vm->root, line, known);
    if (!known && text[length]) fprintf(stderr, "%s\n", text + length + 1);
}

/* Message handler: the error and where it came from. */
int lua_traceback(lua_State *L) {
    luaL_traceback(L, L, luaL_tolstring(L, 1, NULL), 1);
    return 1;
}

static int lua_thread_traceback(lua_State *L) {
    lua_State *const thread = lua_touserdata(L, 1);
    if (lua_checkstack(thread, 1)) lua_pushvalue(thread, -1), lua_xmove(thread, L, 1);
    else lua_pushliteral(L, "stack overflow");
    luaL_traceback(L, thread, luaL_tolstring(L, -1, NULL), 0);
    return 1;
}

/* Show the error a coroutine ended with, which is on top of its stack. */
void lua_report(luaVm_t *vm, lua_State *thread) {
    lua_State *const L = lua_scratch(vm);
    if (!lua_checkstack(L, 4)) { lua_show_error(vm, "stack overflow"); return; }
    int const top = lua_gettop(L);
    lua_pushcfunction(L, lua_thread_traceback);
    lua_pushlightuserdata(L, thread);
    cstring_t text = lua_pcall(L, 1, 1, 0) == LUA_OK ? lua_tostring(L, -1) : NULL;
    if (!text) text = lua_type(thread, -1) == LUA_TSTRING ? lua_tostring(thread, -1) : NULL;
    lua_show_error(vm, text ? text : "error without a message");
    lua_settop(L, top);
}

/* A script that caught the error would go on with its loop: from here on each of its instructions raises it again. */
void lua_count_hook(lua_State *L, lua_Debug *ar) {
    luaVm_t *const vm = lua_vm(L);
    (void)ar;
    vm->work += BZ_LUA_HOOK_STEP;
    if (vm->work <= vm->work_limit) return;
    lua_sethook(L, lua_count_hook, LUA_MASKCOUNT, 1);
    luaL_where(L, 0);
    lua_pushliteral(L, "instruction limit reached; an endless loop was ended");
    lua_concat(L, 2);
    lua_error(L);
}

void lua_enter_slice(luaVm_t *vm, lua_State *L) {
    vm->work = 0;
    lua_sethook(L, lua_count_hook, LUA_MASKCOUNT, BZ_LUA_HOOK_STEP);
}

/* Run a C function on the script's side, its errors shown and contained. */
bool lua_protect(luaVm_t *vm, jass_t *j, lua_CFunction body, void *argument) {
    lua_State *const L = lua_scratch(vm), *const base = vm->base;
    jass_t *const outer = vm->j;
    uint32_t const values = j->num_stack;
    if (!lua_checkstack(L, 4)) { lua_show_error(vm, "stack overflow"); return false; }
    int const top = lua_gettop(L);
    vm->j = j, vm->base = NULL;
    if (!vm->running) lua_enter_slice(vm, L);
    lua_pushcfunction(L, lua_traceback);
    lua_pushcfunction(L, body);
    lua_pushlightuserdata(L, argument);
    bool const ok = lua_pcall(L, 1, 0, top + 1) == LUA_OK;
    if (!ok) {
        cstring_t const text = lua_tostring(L, -1);
        lua_show_error(vm, text ? text : "error without a message");
    }
    lua_settop(L, top);
    vm->j = outer, vm->base = base;
    jass_discard(j, j->num_stack - values);
    return ok;
}

/* =========================================================================
 * Text
 * ========================================================================= */

/* A string `+`: null adds nothing, and null + null stays null. */
int lua_jass_concat(lua_State *L) {
    if (lua_isnil(L, 1) || lua_isnil(L, 2)) lua_pushvalue(L, lua_isnil(L, 1) ? 2 : 1);
    else {
        lua_settop(L, 2);
        lua_concat(L, 2);
    }
    return 1;
}

/* JASS divides integers towards zero, Lua's // towards minus infinity. */
int lua_jass_divide(lua_State *L) {
    lua_Integer const a = luaL_checkinteger(L, 1), b = luaL_checkinteger(L, 2);
    if (!b) return luaL_error(L, "attempt to divide by zero");
    lua_pushinteger(L, b == -1 ? (lua_Integer)(0u - (lua_Unsigned)a) : a / b);
    return 1;
}

static uint64_t lua_source_hash(luaSource_t const *source) {
    uint64_t hash = 14695981039346656037ull; // FNV-1a offset basis, 64 bits
    FOR_LOOP(i, source->length) hash = (hash ^ (uint8_t)source->text[i]) * 1099511628211ull; // FNV-1a prime
    for (cstring_t at = source->name; *at; at++) hash = (hash ^ (uint8_t)*at) * 1099511628211ull;
    return hash;
}

/* Keep a script's text for as long as the map runs: a load compiles it again. NULL without memory. */
luaSource_t const *lua_add_source(luaVm_t *vm, cstring_t text, cstring_t name) {
    size_t const length = strlen(text);
    luaSource_t *sources = jass_alloc((long)((vm->num_sources + 1) * sizeof(*sources)));
    string_t copy = jass_alloc((long)length + 1);
    if (!sources || !copy) { SAFE_DELETE(sources, jass_free); SAFE_DELETE(copy, jass_free); return NULL; }
    if (vm->sources) memcpy(sources, vm->sources, vm->num_sources * sizeof(*sources));
    memcpy(copy, text, length + 1);
    SAFE_DELETE(vm->sources, jass_free);
    vm->sources = sources;
    luaSource_t *const source = sources + vm->num_sources++;
    *source = (luaSource_t){ .text = copy, .length = length };
    strlcpy(source->name, name, sizeof(source->name));
    source->hash = lua_source_hash(source);
    return source;
}

/* Compile and run one with the `args` values on top of the stack. */
void lua_run_source(luaVm_t *vm, lua_State *L, luaSource_t const *source, int args) {
    if (luaL_loadbufferx(L, source->text, source->length, source->name, "t") != LUA_OK) lua_error(L);
    lua_pushinteger(L, source - vm->sources);
    lua_image_tag(L);
    lua_insert(L, -args - 1);
    lua_call(L, args, 0);
}

static int lua_run_script(lua_State *L) {
    lua_run_source(lua_vm(L), L, lua_touserdata(L, 1), 0);
    return 0;
}

/* Text made by lua_from_jass takes its operators as arguments. */
static int lua_run_jass(lua_State *L) {
    lua_pushcfunction(L, lua_jass_concat);
    lua_pushcfunction(L, lua_jass_divide);
    lua_pushcfunction(L, lua_new_array);
    lua_run_source(lua_vm(L), L, lua_touserdata(L, 1), 3);
    return 0;
}

static luaVm_t *lua_of(jass_t *j) { return jass_getroot(j)->guest.state; }

static bool lua_run_text(jass_t *j, cstring_t text, cstring_t name, lua_CFunction body) {
    char chunk_name[LUA_IDSIZE];
    luaVm_t *const vm = lua_of(j);
    if (!vm) return false;
    snprintf(chunk_name, sizeof(chunk_name), "@%s", name);
    luaSource_t const *const source = lua_add_source(vm, text, chunk_name);
    return source && lua_protect(vm, j, body, (void *)source);
}

bool jass_lua_dobuffer(jass_t *j, cstring_t source, cstring_t name) {
    if (!source) { jass_guesterror(j, "null buffer", false); return false; }
    if (!strncmp(source, "\xEF\xBB\xBF", 3)) source += 3;
    return lua_run_text(j, source, name, lua_run_script);
}

bool jass_lua_dojass(jass_t *j, cstring_t source, cstring_t name, bool missing) {
    luaVm_t *const vm = lua_of(j);
    if (!vm || !source) return false;
    string_t const text = lua_from_jass(vm, source, missing);
    if (!text) return false;
    bool const ok = lua_run_text(j, text, name, lua_run_jass);
    jass_free(text);
    return ok;
}

bool jass_lua_dojassfile(jass_t *j, cstring_t file_name, bool missing) {
    uint32_t size = 0;
    cstring_t const slash = strrchr(file_name, '\\');
    string_t const data = jass_host.ReadFile(file_name, &size);
    if (!data) return false;
    string_t const source = jass_alloc((long)size + 1);
    memcpy(source, data, size);
    source[size] = '\0';
    jass_free(data);
    bool const ok = jass_lua_dojass(j, source, slash ? slash + 1 : file_name, missing);
    jass_free(source);
    return ok;
}

/* =========================================================================
 * Life
 * ========================================================================= */

static int lua_find_body(lua_State *L) {
    lua_pushglobaltable(L);
    lua_pushstring(L, lua_touserdata(L, 1));
    lua_rawget(L, -2); /* past any __index a map's library gave _G */
    if (!lua_isfunction(L, -1)) return 0;
    lua_pushlightuserdata(L, lua_tocode(lua_vm(L), L, lua_gettop(L)));
    return 1;
}

/* ExecuteFunc and the engine's own calls (config, main, CustomVictoryOkBJ) name a global function of the script. */
static jassFunc_t const *lua_find_function(handle_t state, cstring_t name) {
    luaVm_t *const vm = state;
    lua_State *const L = lua_scratch(vm);
    luaCode_t *code = NULL;
    if (!name || !lua_checkstack(L, LUA_MINSTACK)) return NULL;
    int const top = lua_gettop(L);
    lua_pushcfunction(L, lua_find_body);
    lua_pushlightuserdata(L, (void *)name);
    if (lua_pcall(L, 1, 1, 0) == LUA_OK) code = lua_touserdata(L, -1);
    lua_settop(L, top);
    return code ? &code->func : NULL;
}

static int lua_panic(lua_State *L) {
    cstring_t const text = lua_tostring(L, -1);
    fprintf(stderr, "Lua: unprotected error: %s\n", text ? text : "(no message)");
    return 0;
}

static int lua_open_all(lua_State *L) {
    luaVm_t *const vm = lua_touserdata(L, 1);
    lua_open_library(vm, L);
    lua_open_handles(vm, L);
    lua_open_natives(vm, L);
    return 0;
}

void lua_free_vm(luaVm_t *vm) {
    vm->closing = true;
    lua_enter_slice(vm, vm->L);
    lua_close(vm->L);
    lua_free_codes(vm);
    FOR_LOOP(i, vm->num_sources) jass_free(vm->sources[i].text);
    SAFE_DELETE(vm->sources, jass_free);
    SAFE_DELETE(vm->library, jass_free);
    SAFE_DELETE(vm->slices, jass_free);
    SAFE_DELETE(vm->natives, jass_free);
    SAFE_DELETE(vm->enum_types, jass_free);
    jass_free(vm);
}

static void lua_close_vm(handle_t state) {
    luaVm_t *const vm = state;
    jass_t *const root = vm->root;
    lua_drop_loading(vm);
    lua_free_vm(vm);
    root->guest = (jassGuest_t){ 0 };
}

/* A state with the library and the natives; with a `parent`, one that a load fills. NULL when it failed, which has been
 * reported. */
luaVm_t *lua_new_vm(jass_t *root, luaVm_t *parent) {
    luaVm_t *const vm = jass_alloc(sizeof(*vm));
    if (!vm) return NULL;
    memset(vm, 0, sizeof(*vm));
    vm->root = vm->j = root;
    vm->parent = parent;
    vm->memory.limit = parent ? parent->memory.limit : BZ_LUA_MEMORY_LIMIT;
    vm->work_limit = parent ? parent->work_limit : BZ_LUA_SLICE_LIMIT;
    vm->roots = LUA_NOREF;
    vm->adopted.vm = vm, vm->adopted.ref = LUA_NOREF;
    vm->adopted.func = (jassFunc_t){ .name = "coroutine", .native = true, .step = lua_code_step };
    if (!(vm->L = lua_newstate(lua_script_alloc, &vm->memory))) { jass_free(vm); return NULL; }
    *(luaVm_t **)lua_getextraspace(vm->L) = vm;
    lua_atpanic(vm->L, lua_panic);
    if (lua_protect(vm, root, lua_open_all, vm)) return vm;
    lua_free_vm(vm);
    return NULL;
}

bool jass_openlua(jass_t *j) {
    jass_t *const root = jass_getroot(j);
    if (root->guest.state) return true;
    luaVm_t *const vm = lua_new_vm(root, NULL);
    if (!vm) return false;
    root->guest = lua_guest_saves;
    root->guest.state = vm, root->guest.Find = lua_find_function, root->guest.Close = lua_close_vm;
    return true;
}

bool jass_islua(jass_t *j) { return j && lua_of(j) != NULL; }

void jass_lua_setlimit(jass_t *j, uint64_t instructions) {
    if (jass_islua(j)) lua_of(j)->work_limit = instructions;
}

size_t jass_lua_memory(jass_t *j) { return jass_islua(j) ? lua_of(j)->memory.used : 0; }
