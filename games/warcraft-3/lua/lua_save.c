/* lua_save.c: a map script's state in a save. lua_image*.c write and rebuild what Lua itself holds; here is what the
 * game adds to it: handles, the callbacks the engine has, the timers that will call them, and the coroutines of
 * sleeping JASS threads.
 *
 * The engine keeps a callback by its number (luaCode_t.id), which a load meets in triggers and timers long before the
 * script's state. A load therefore begins with a new state beside the running one (vm->loading), whose callbacks are
 * made as they are named and get their functions when the state is read. It takes the old one's place when the whole
 * script is there; until then nothing of the running game has changed. */

#include "lua_local.h"

#define BZ_LUA_SAVE_MAX (512u << 20) // bytes; no state within BZ_LUA_MEMORY_LIMIT takes more, a damaged size might
#define BZ_LUA_SAVE_STEP (1u << 20)  // bytes; a load reads this much at a time, so that a wrong size ends at the file

enum { /* a saved handle: where the running state had it */
    LUA_HANDLE_BY_NUMBER = 1,
    LUA_HANDLE_BY_ADDRESS = 2,
    LUA_HANDLE_BY_VALUE = 4,
    LUA_HANDLE_FLAGS = 7,
};

static void lua_save_failed(luaVm_t *vm, cstring_t format, ...) {
    va_list args;
    if (vm->save_error[0]) return;
    va_start(args, format);
    vsnprintf(vm->save_error, sizeof(vm->save_error), format, args);
    va_end(args);
    fprintf(stderr, "Lua: %s\n", vm->save_error);
}

cstring_t jass_lua_saveerror(jass_t *j) {
    luaVm_t *const vm = jass_islua(j) ? jass_getroot(j)->guest.state : NULL;
    return vm && vm->save_error[0] ? vm->save_error : NULL;
}

/* =========================================================================
 * Callbacks by number
 * ========================================================================= */

static uint32_t lua_code_number(jassFunc_t const *func) { return ((luaCode_t const *)func)->id; } /* 0: vm->adopted */

static luaCode_t *lua_find_code(luaVm_t const *vm, uint32_t id) {
    luaCode_t *code = vm->code_list;
    while (code && code->id != id) code = code->next;
    return code;
}

/* While a load has not read the script yet, a number makes the callback it will be. */
static luaCode_t *lua_await_code(luaVm_t *vm, uint32_t id) {
    luaCode_t *code = lua_find_code(vm, id);
    if (code || vm->filled) return code;
    if (!(code = jass_alloc(sizeof(*code)))) return NULL;
    *code = (luaCode_t){ .vm = vm, .id = id, .ref = LUA_NOREF, .next = vm->code_list };
    lua_name_code(code);
    vm->code_list = code, vm->num_codes++;
    return code;
}

static jassFunc_t const *lua_code_by_number(handle_t state, uint32_t number) {
    luaVm_t *const running = state, *const vm = running->loading ? running->loading : running;
    if (!number) return &vm->adopted.func;
    luaCode_t *const code = running->loading ? lua_await_code(vm, number) : lua_find_code(vm, number);
    return code ? &code->func : NULL;
}

/* =========================================================================
 * Handles
 * ========================================================================= */

/* What the image's callbacks get: the state being saved or built, and the save around it. */
typedef struct {
    luaVm_t *vm;
    jassSnapshot_t *snapshot;
} luaPassage_t;

static bool lua_bytes_write(void *context, void *data, uint32_t size) {
    lua_put_bytes(context, data, size);
    return !((luaBytes_t *)context)->failed;
}

static bool lua_bytes_read(void *context, void *data, uint32_t size) {
    lua_get_bytes(context, data, size);
    return !((luaBytes_t *)context)->failed;
}

static lua_Integer lua_address_key(luaHandle_t const *handle) {
    return (lua_Integer)((uintptr_t)handle->value & INT64_MAX);
}

/* The key of an enum's handle in vm->enums. False for an object's. */
static bool lua_value_key(luaVm_t const *vm, luaHandle_t const *handle, lua_Integer *key) {
    int const kind = lua_enum_type(vm, handle->type);
    if (kind < 0 || !handle->ref || handle->ref->size < sizeof(uint32_t)) return false;
    *key = ((lua_Integer)kind << 32) | *(uint32_t const *)handle->value;
    return true;
}

static bool lua_kept_under(luaVm_t *vm, int table, lua_Integer key, luaHandle_t const *handle) {
    int const top = lua_gettop(vm->L);
    bool const kept = lua_handle_find(vm, vm->L, table, key, NULL) == handle;
    lua_settop(vm->L, top);
    return kept;
}

static bool lua_save_handle(void *context, luaBytes_t *out, void *userdata) {
    luaVm_t *const vm = ((luaPassage_t const *)context)->vm;
    luaHandle_t const *const handle = userdata;
    jassVar_t const var = { .type = handle->type, .value = handle->value, .ref = handle->ref };
    jassSnapshot_t stream = { out, lua_bytes_write };
    lua_Integer const number = handle->value ? lua_number_key(handle->ref) : 0;
    lua_Integer value;
    uint8_t flags = 0;
    lua_put_byte(out, handle->value != NULL);
    if (!handle->value) return true;
    if (number && lua_kept_under(vm, vm->handles, number, handle)) flags |= LUA_HANDLE_BY_NUMBER;
    if (lua_kept_under(vm, vm->handles, lua_address_key(handle), handle)) flags |= LUA_HANDLE_BY_ADDRESS;
    if (lua_value_key(vm, handle, &value) && lua_kept_under(vm, vm->enums, value, handle)) flags |= LUA_HANDLE_BY_VALUE;
    lua_put_byte(out, flags);
    if (jass_snapshot_writevar(vm->root, &stream, &var)) return true;
    lua_save_failed(vm, "a handle of type %s cannot be saved", handle->type ? handle->type->name : "handle");
    return false;
}

/* Objects the VM owns are read once and shared, by the save's own list of them (jassSnapshot_t.handles). */
static bool lua_read_handle(luaPassage_t *load, luaBytes_t *in, luaHandle_t *handle) {
    jassVar_t var = { 0 };
    jassSnapshot_t stream = { in, lua_bytes_read, load->snapshot->handles };
    bool const ok = jass_snapshot_readvar(load->vm->root, &stream, &var) && !var.lanes && !var._array && var.type &&
                    jass_getvarbasetype(&var) == jasstype_handle;
    load->snapshot->handles = stream.handles;
    if (!ok) { jass_setnull(&var); return false; }
    if (!var.value) return true; /* its object is gone */
    *handle = (luaHandle_t){ .type = var.type, .value = var.value, .ref = var.ref };
    luaCode_t *const code = lua_handle_code(handle);
    if (code) code->users++;
    return true;
}

static void lua_load_saved_handle(void *context, luaBytes_t *in, lua_State *L) {
    luaPassage_t *const load = context;
    luaVm_t *const vm = load->vm;
    luaHandle_t *const handle = lua_touserdata(L, -1);
    lua_Integer value;
    uint8_t const full = lua_get_byte(in), flags = full ? lua_get_byte(in) : 0;
    if (in->failed || full > 1 || flags > LUA_HANDLE_FLAGS || (full && !lua_read_handle(load, in, handle)))
        luaL_error(L, "the save is damaged (a handle)");
    if (!handle->value) return;
    lua_Integer const number = lua_number_key(handle->ref);
    if ((flags & LUA_HANDLE_BY_NUMBER) && number) lua_handle_store(L, vm->handles, number);
    if (flags & LUA_HANDLE_BY_ADDRESS) lua_handle_store(L, vm->handles, lua_address_key(handle));
    if ((flags & LUA_HANDLE_BY_VALUE) && lua_value_key(vm, handle, &value)) lua_handle_store(L, vm->enums, value);
}

static void lua_drop_saved_handle(void *context, void *userdata) {
    luaHandle_t *const handle = userdata;
    if (handle->value) lua_handle_release(((luaPassage_t const *)context)->vm, handle);
}

/* =========================================================================
 * Natives and texts
 * ========================================================================= */

static uint32_t lua_native_number(void *context, void const *native) {
    return (uint32_t)((luaNative_t const *)native - ((luaPassage_t const *)context)->vm->natives);
}

static void *lua_native_by_number(void *context, uint32_t number) {
    luaVm_t *const vm = ((luaPassage_t const *)context)->vm;
    return number < vm->num_natives ? vm->natives + number : NULL;
}

/* The running state has the texts until the new one takes its place. */
static cstring_t lua_source_text(void *context, uint32_t number, size_t *length, cstring_t *name) {
    luaVm_t const *const vm = ((luaPassage_t const *)context)->vm->parent;
    if (number >= vm->num_sources) return NULL;
    *length = vm->sources[number].length, *name = vm->sources[number].name;
    return vm->sources[number].text;
}

static luaImageHost_t lua_image_host(luaPassage_t *passage) {
    return (luaImageHost_t){
        .context = passage, .library = passage->vm->library, .num_library = passage->vm->num_library,
        .handle_size = sizeof(luaHandle_t), .handle_metatable = passage->vm->metatable,
        .SaveHandle = lua_save_handle, .LoadHandle = lua_load_saved_handle, .DropHandle = lua_drop_saved_handle,
        .NativeNumber = lua_native_number, .NativeByNumber = lua_native_by_number, .Source = lua_source_text,
    };
}

/* Functions are saved by their place in these texts and natives by their place in the list, so both must be alike. */
static uint64_t lua_script_hash(luaVm_t const *vm) {
    uint64_t hash = 14695981039346656037ull; // FNV-1a offset basis, 64 bits
    FOR_LOOP(i, vm->num_sources) hash = (hash ^ vm->sources[i].hash) * 1099511628211ull; // FNV-1a prime
    FOR_LOOP(i, vm->num_natives)
        for (cstring_t at = vm->natives[i].func->name;; at++) {
            hash = (hash ^ (uint8_t)*at) * 1099511628211ull;
            if (!*at) break;
        }
    return hash;
}

/* =========================================================================
 * Saving
 * ========================================================================= */

/* A timer without a number is known by its address, which is another after a load: its callback stays for good then. */
static uint32_t lua_count_timers(luaVm_t *vm) {
    lua_State *const L = vm->L;
    uint32_t count = 0;
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->timers);
    for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
        if (lua_tointeger(L, -2) < 0) count++;
        else ((luaCode_t *)lua_touserdata(L, -1))->kept = true;
    }
    lua_pop(L, 1);
    return count;
}

static void lua_write_timers(luaVm_t *vm, luaBytes_t *out) {
    lua_State *const L = vm->L;
    lua_put_number(out, lua_count_timers(vm));
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->timers);
    for (lua_pushnil(L); lua_next(L, -2); lua_pop(L, 1)) {
        if (lua_tointeger(L, -2) >= 0) continue;
        lua_put_signed(out, lua_tointeger(L, -2));
        lua_put_number(out, ((luaCode_t const *)lua_touserdata(L, -1))->id);
    }
    lua_pop(L, 1);
}

static void lua_write_codes(luaVm_t *vm, luaImage_t *image, luaBytes_t *out) {
    lua_State *const L = vm->L;
    uint32_t count = 0;
    FOR_EACH_LIST(luaCode_t const, code, vm->code_list) count++;
    lua_put_number(out, vm->last_code), lua_put_number(out, count);
    FOR_EACH_LIST(luaCode_t const, code, vm->code_list) {
        lua_put_number(out, code->id), lua_put_byte(out, code->kept), lua_put_number(out, code->func.script_id);
        lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
        lua_rawgeti(L, -1, code->ref);
        lua_image_root(image, L);
        lua_pop(L, 1);
    }
}

/* The frames of sleeping threads that belong to the script, in the order the VM writes them. */
static uint32_t lua_count_slices(jasscoroutine_t const *list) {
    uint32_t count = 0;
    FOR_EACH_LIST(jasscoroutine_t const, co, list) {
        if (co->done) continue;
        FOR_EACH_LIST(jassCoroutineframe_t const, frame, co->frames) count += frame->func && frame->func->step;
    }
    return count;
}

static void lua_write_slices(luaVm_t *vm, luaImage_t *image, luaBytes_t *out) {
    lua_put_number(out, lua_count_slices(vm->root->coroutines));
    FOR_EACH_LIST(jasscoroutine_t const, co, vm->root->coroutines) {
        if (co->done) continue;
        FOR_EACH_LIST(jassCoroutineframe_t const, frame, co->frames) {
            luaThread_t const *const thread = frame->slice;
            uint32_t root = 0;
            if (!frame->func || !frame->func->step) continue;
            if (thread) {
                lua_rawgeti(vm->L, LUA_REGISTRYINDEX, vm->threads);
                lua_rawgeti(vm->L, -1, thread->ref);
                root = lua_image_root(image, vm->L);
                lua_pop(vm->L, 1);
            }
            lua_put_number(out, root);
            lua_put_byte(out, (uint8_t)((thread && thread->started) | co->timed << 1));
        }
    }
}

static bool lua_write_state(handle_t state, jassSnapshot_t *snapshot) {
    luaVm_t *const vm = state;
    luaPassage_t save = { vm, snapshot };
    luaImageHost_t const host = lua_image_host(&save);
    luaBytes_t out = { 0 };
    luaImage_t *const image = lua_image_open(vm->L, &host);
    uint64_t const hash = lua_script_hash(vm);
    vm->save_error[0] = '\0';
    if (!image || vm->running) lua_save_failed(vm, image ? "the script is running" : "not enough memory");
    if (vm->save_error[0]) { lua_image_close(image); return false; }
    lua_put_bytes(&out, &hash, sizeof(hash));
    lua_put_number(&out, vm->random), lua_put_byte(&out, vm->random_seeded), lua_put_byte(&out, vm->wait_warned);
    lua_put_number(&out, vm->num_errors);
    lua_put_bytes(&out, vm->errors, vm->num_errors * sizeof(*vm->errors));
    lua_write_timers(vm, &out); /* first: it decides which callbacks stay */
    lua_write_codes(vm, image, &out);
    lua_write_slices(vm, image, &out);
    bool ok = lua_image_write(image, &out);
    if (!ok) lua_save_failed(vm, "%s", lua_image_error(image));
    lua_image_close(image);
    if (ok && out.size > BZ_LUA_SAVE_MAX) lua_save_failed(vm, "the script's state is too large"), ok = false;
    uint32_t const size = (uint32_t)out.size;
    ok = ok && jass_snapshot_io(snapshot, (void *)&size, sizeof(size)) && jass_snapshot_io(snapshot, out.data, size);
    lua_bytes_free(&out);
    return ok;
}

/* =========================================================================
 * Loading
 * ========================================================================= */

typedef struct {
    luaPassage_t passage;
    luaBytes_t *in;
    lua_Integer *timers;
    luaCode_t **timer_codes, **codes;
    uint32_t num_timers, num_codes;
} luaLoading_t;

static uint32_t lua_read_limit(lua_State *L, luaBytes_t *in, uint64_t limit) {
    uint64_t const number = lua_get_number(in);
    if (in->failed || number > limit) luaL_error(L, "the save is damaged (the callbacks)");
    return (uint32_t)number;
}

static void *lua_read_list(lua_State *L, size_t count, size_t size) {
    void *const list = lua_newuserdata(L, count * size + 1);
    memset(list, 0, count * size + 1);
    return list;
}

static luaCode_t *lua_read_code(luaLoading_t *load, lua_State *L) {
    luaCode_t *const code = lua_await_code(load->passage.vm, lua_read_limit(L, load->in, UINT32_MAX));
    if (!code || !code->id) luaL_error(L, "the save is damaged (the callbacks)");
    return code;
}

static void lua_read_timers(luaLoading_t *load, lua_State *L) {
    load->num_timers = lua_read_limit(L, load->in, lua_bytes_left(load->in));
    load->timers = lua_read_list(L, load->num_timers, sizeof(*load->timers));
    load->timer_codes = lua_read_list(L, load->num_timers, sizeof(*load->timer_codes));
    FOR_LOOP(i, load->num_timers) load->timers[i] = lua_get_signed(load->in), load->timer_codes[i] = lua_read_code(load, L);
}

static void lua_read_codes(luaLoading_t *load, lua_State *L) {
    luaVm_t *const vm = load->passage.vm;
    vm->last_code = lua_read_limit(L, load->in, UINT32_MAX);
    load->num_codes = lua_read_limit(L, load->in, lua_bytes_left(load->in));
    load->codes = lua_read_list(L, load->num_codes, sizeof(*load->codes));
    FOR_LOOP(i, load->num_codes) {
        luaCode_t *const code = load->codes[i] = lua_read_code(load, L);
        code->kept = lua_get_byte(load->in) != 0;
        uint32_t const number = lua_read_limit(L, load->in, UINT32_MAX);
        bool const known = jass_host.Numbers && jass_host.Numbers->Valid(number);
        if (code->id > vm->last_code || (number && !known)) luaL_error(L, "the save is damaged (the callbacks)");
        code->func.script_id = number;
    }
}

static void lua_read_slices(luaLoading_t *load, lua_State *L) {
    luaVm_t *const vm = load->passage.vm;
    vm->num_slices = lua_read_limit(L, load->in, lua_bytes_left(load->in));
    vm->slices = jass_alloc((long)(vm->num_slices + 1) * (long)sizeof(*vm->slices));
    if (!vm->slices) luaL_error(L, "not enough memory");
    FOR_LOOP(i, vm->num_slices) {
        uint32_t const root = lua_read_limit(L, load->in, UINT32_MAX);
        uint8_t const flags = lua_get_byte(load->in);
        vm->slices[i] = (luaSlice_t){ .root = root, .started = flags & 1, .timed = flags & 2 };
    }
}

/* The roots are on top of the stack, the callbacks' functions first. */
static void lua_bind_codes(luaLoading_t *load, lua_State *L) {
    luaVm_t *const vm = load->passage.vm;
    int const roots = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->functions);
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->codes);
    FOR_LOOP(i, load->num_codes) {
        luaCode_t *const code = load->codes[i];
        lua_Debug at;
        if (lua_rawgeti(L, roots, (int)i + 1) != LUA_TFUNCTION || code->ref != LUA_NOREF)
            luaL_error(L, "the save is damaged (the callbacks)");
        lua_pushvalue(L, -1);
        lua_getinfo(L, ">S", &at);
        snprintf(code->name, sizeof(code->name), "%s:%d", at.short_src, at.linedefined);
        lua_pushvalue(L, -1);
        code->ref = luaL_ref(L, roots + 1);
        lua_pushlightuserdata(L, code);
        lua_rawset(L, roots + 2);
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->timers);
    FOR_LOOP(i, load->num_timers) {
        load->timer_codes[i]->users++;
        lua_pushlightuserdata(L, load->timer_codes[i]);
        lua_rawseti(L, -2, load->timers[i]);
    }
    lua_settop(L, roots);
    /* Whatever named a callback so far, a trigger, a timer or a handle, has one with a function now. */
    FOR_EACH_LIST(luaCode_t const, code, vm->code_list)
        if (code->ref == LUA_NOREF) luaL_error(L, "the save is damaged (a callback is missing)");
    vm->filled = true;
}

static int lua_read_state_body(lua_State *L) {
    luaLoading_t *const load = lua_touserdata(L, 1);
    luaVm_t *const vm = load->passage.vm;
    luaBytes_t *const in = load->in;
    luaImageHost_t const host = lua_image_host(&load->passage);
    uint64_t hash;
    luaL_checkstack(L, 64, "too many parts"); // slots; more than reading any part takes
    lua_get_bytes(in, &hash, sizeof(hash));
    if (hash != lua_script_hash(vm->parent))
        return luaL_error(L, "the map's script or the game's own (Blizzard.j) is not the one this game was saved with");
    vm->random = lua_get_number(in);
    vm->random_seeded = lua_get_byte(in) != 0, vm->wait_warned = lua_get_byte(in) != 0;
    vm->num_errors = lua_read_limit(L, in, BZ_LUA_ERROR_KINDS);
    lua_get_bytes(in, vm->errors, vm->num_errors * sizeof(*vm->errors));
    lua_read_timers(load, L);
    lua_read_codes(load, L);
    lua_read_slices(load, L);
    lua_image_read(L, &host, in);
    if (in->failed || lua_bytes_left(in)) return luaL_error(L, "the save is damaged (its end)");
    lua_bind_codes(load, L);
    vm->roots = luaL_ref(L, LUA_REGISTRYINDEX);
    return 0;
}

static bool lua_read_block(jassSnapshot_t *snapshot, luaBytes_t *in) {
    uint32_t size;
    if (!jass_snapshot_io(snapshot, &size, sizeof(size)) || size > BZ_LUA_SAVE_MAX) return false;
    while (in->size < size) {
        uint32_t const part = MIN(size - (uint32_t)in->size, BZ_LUA_SAVE_STEP);
        if (!lua_bytes_reserve(in, part) || !jass_snapshot_io(snapshot, in->data + in->size, part)) return false;
        in->size += part;
    }
    return true;
}

static bool lua_begin_state(handle_t state) {
    luaVm_t *const vm = state;
    lua_drop_loading(vm);
    vm->save_error[0] = '\0';
    vm->loading = lua_new_vm(vm->root, vm);
    if (!vm->loading) lua_save_failed(vm, "not enough memory");
    return vm->loading != NULL;
}

static bool lua_read_state(handle_t state, jassSnapshot_t *snapshot) {
    luaVm_t *const vm = state;
    luaBytes_t in = { 0 };
    if (!vm->loading && !lua_begin_state(state)) return false;
    luaLoading_t load = { .passage = { vm->loading, snapshot }, .in = &in };
    lua_State *const L = vm->loading->L;
    bool ok = !vm->loading->filled && lua_read_block(snapshot, &in);
    if (!ok) lua_save_failed(vm, "the save is damaged (its size)");
    if (ok) {
        lua_pushcfunction(L, lua_read_state_body);
        lua_pushlightuserdata(L, &load);
        ok = lua_pcall(L, 1, 0, 0) == LUA_OK;
        if (!ok) lua_save_failed(vm, "%s", lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "not enough memory");
        lua_settop(L, 0);
    }
    lua_bytes_free(&in);
    return ok;
}

/* =========================================================================
 * The exchange
 * ========================================================================= */

/* Give one frame of a saved thread its coroutine. */
static void lua_attach_slice(luaVm_t *vm, lua_State *L, jassCoroutineframe_t *frame, luaSlice_t const *slice) {
    if (!slice->root) {
        if (frame->func == &vm->adopted.func) luaL_error(L, "the save is damaged (a thread)");
        return;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->roots);
    lua_rawgeti(L, -1, slice->root);
    lua_State *const thread = lua_tothread(L, -1);
    if (!thread || thread == vm->L) luaL_error(L, "the save is damaged (a thread)");
    lua_rawgeti(L, LUA_REGISTRYINDEX, vm->threads);
    lua_insert(L, -2);
    int const ref = luaL_ref(L, -2);
    lua_pop(L, 2);
    luaThread_t *const kept = jass_alloc(sizeof(*kept));
    if (!kept) luaL_error(L, "not enough memory");
    *kept = (luaThread_t){ .L = thread, .ref = ref, .started = slice->started };
    frame->slice = kept;
}

static int lua_attach_body(lua_State *L) {
    luaVm_t *const vm = lua_vm(L);
    jasscoroutine_t *const list = lua_touserdata(L, 1);
    uint32_t met = 0;
    if (lua_count_slices(list) != vm->num_slices) return luaL_error(L, "the save is damaged (the threads)");
    FOR_EACH_LIST(jasscoroutine_t, co, list) {
        FOR_EACH_LIST(jassCoroutineframe_t, frame, co->frames) {
            if (!frame->func || !frame->func->step) continue;
            if (frame == co->frames) co->timed = vm->slices[met].timed;
            lua_attach_slice(vm, L, frame, vm->slices + met++);
        }
    }
    luaL_unref(L, LUA_REGISTRYINDEX, vm->roots);
    vm->roots = LUA_NOREF, vm->num_slices = 0;
    SAFE_DELETE(vm->slices, jass_free);
    return 0;
}

static bool lua_attach_threads(handle_t state, jasscoroutine_t *coroutines) {
    luaVm_t *const vm = state;
    lua_State *const L = vm->loading->L;
    lua_pushcfunction(L, lua_attach_body);
    lua_pushlightuserdata(L, coroutines);
    bool const ok = lua_pcall(L, 1, 0, 0) == LUA_OK;
    if (!ok) lua_save_failed(vm, "%s", lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "not enough memory");
    lua_settop(L, 0);
    return ok;
}

/* The engine may still point at callbacks of a state that goes. They do nothing from now on and stay until the map
 * ends, as a JASS function does. */
static void lua_retire_codes(luaVm_t *vm, luaVm_t *keeper) {
    luaCode_t *lists[] = { vm->code_list, vm->retired };
    vm->code_list = vm->retired = NULL;
    FOR_LOOP(i, 2) {
        for (luaCode_t *code = lists[i], *next; code; code = next) {
            next = code->next;
            code->vm = keeper, code->ref = LUA_NOREF;
            code->next = keeper->retired, keeper->retired = code;
        }
    }
}

/* Give up what a load has built so far. None of its finalizers may run: what they would find is half made. */
void lua_drop_loading(luaVm_t *vm) {
    luaVm_t *const loading = vm->loading;
    if (!loading) return;
    luaPassage_t passage = { loading };
    luaImageHost_t const host = lua_image_host(&passage);
    vm->loading = NULL;
    lua_image_discard(loading->L, &host);
    lua_retire_codes(loading, vm);
    lua_free_vm(loading);
}

/* The load is whole: its state takes the running one's place, which ends as at the end of a map. */
static void lua_settle_state(handle_t state, bool keep) {
    luaVm_t *const vm = state, *const loaded = vm->loading;
    if (!keep) { lua_drop_loading(vm); return; }
    vm->loading = loaded->parent = NULL;
    loaded->sources = vm->sources, loaded->num_sources = vm->num_sources;
    vm->sources = NULL, vm->num_sources = 0;
    lua_retire_codes(vm, loaded);
    loaded->root->guest.state = loaded;
    lua_free_vm(vm);
}

jassGuest_t const lua_guest_saves = {
    .Number = lua_code_number, .ByNumber = lua_code_by_number, .Begin = lua_begin_state, .Write = lua_write_state,
    .Read = lua_read_state, .Attach = lua_attach_threads, .Settle = lua_settle_state,
};
