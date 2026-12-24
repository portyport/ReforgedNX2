/* lua_image_save.c: writes what a Lua state holds. It first finds every object a script can reach, by kind and in the
 * order it meets them, then writes each kind on its own, so that a load can make all objects before it fills them.
 * Tables keep their places, not only their contents, which gives `pairs` the order it had. The state itself is only
 * read: no allocation in it, no collection, no script. */

#include "lua_image_local.h"

#include <stdarg.h>

typedef struct {
    void **items;
    uint32_t count, room;
} luaObjects_t;

typedef struct {
    void const *key;
    uint32_t number; /* + 1; 0: free */
} luaNumber_t;

struct luaImage {
    lua_State *L;
    luaImageHost_t const *host;
    luaObjects_t objects[LUA_KINDS];
    uint32_t scanned[LUA_KINDS];
    luaNumber_t *numbers; /* an object's address -> its number within its kind */
    uint32_t num_numbers, numbers_room;
    luaObjects_t roots; /* TValue, copied */
    uint8_t *places;    /* 1 for each upvalue that is open in a saved coroutine's stack */
    char error[200];
};

/* =========================================================================
 * Finding
 * ========================================================================= */

static void lua_image_refuse(luaImage_t *image, char const *format, ...) {
    va_list args;
    if (image->error[0]) return;
    va_start(args, format);
    vsnprintf(image->error, sizeof(image->error), format, args);
    va_end(args);
}

char const *lua_image_error(luaImage_t const *image) { return image->error[0] ? image->error : NULL; }

static bool lua_objects_add(luaImage_t *image, luaObjects_t *list, void *item) {
    if (list->count == list->room) {
        uint32_t const room = list->room * 2 + 64; // items; doubles as it fills
        void **const items = realloc(list->items, room * sizeof(*items));
        if (!items) { lua_image_refuse(image, "not enough memory"); return false; }
        list->items = items, list->room = room;
    }
    list->items[list->count++] = item;
    return true;
}

static luaNumber_t *lua_number_slot(luaNumber_t *numbers, uint32_t room, void const *key) {
    uint32_t at = (uint32_t)((uint64_t)(uintptr_t)key * 0x9E3779B97F4A7C15ull >> 32) & (room - 1); // golden ratio hash
    while (numbers[at].number && numbers[at].key != key) at = (at + 1) & (room - 1);
    return numbers + at;
}

static bool lua_numbers_grow(luaImage_t *image) {
    if (image->num_numbers * 2 < image->numbers_room) return true;
    uint32_t const room = image->numbers_room ? image->numbers_room * 2 : 4096; // a power of two; at most half full
    luaNumber_t *const numbers = calloc(room, sizeof(*numbers));
    if (!numbers) { lua_image_refuse(image, "not enough memory"); return false; }
    for (uint32_t i = 0; i < image->numbers_room; i++)
        if (image->numbers[i].number) *lua_number_slot(numbers, room, image->numbers[i].key) = image->numbers[i];
    free(image->numbers);
    image->numbers = numbers, image->numbers_room = room;
    return true;
}

static uint32_t lua_object_number(luaImage_t const *image, void const *key) {
    return image->numbers_room ? lua_number_slot(image->numbers, image->numbers_room, key)->number : 0;
}

static void lua_find_object(luaImage_t *image, LUAKIND kind, void *key) {
    if (!lua_numbers_grow(image)) return;
    luaNumber_t *const slot = lua_number_slot(image->numbers, image->numbers_room, key);
    if (slot->number || !lua_objects_add(image, image->objects + kind, key)) return;
    *slot = (luaNumber_t){ key, image->objects[kind].count };
    image->num_numbers++;
}

/* The kind of a collectable value; -1 for one that no script can hold. */
static int lua_value_kind(TValue const *value) {
    switch (ttype(value)) {
        case LUA_TSHRSTR: case LUA_TLNGSTR: return LUA_KIND_STRING;
        case LUA_TTABLE: return LUA_KIND_TABLE;
        case LUA_TLCL: return LUA_KIND_CLOSURE;
        case LUA_TCCL: return LUA_KIND_NATIVE;
        case LUA_TUSERDATA: return LUA_KIND_HANDLE;
        case LUA_TTHREAD: return LUA_KIND_THREAD;
        default: return -1;
    }
}

static void lua_find_value(luaImage_t *image, TValue const *value) {
    int const kind = iscollectable(value) ? lua_value_kind(value) : -1;
    if (kind >= 0) lua_find_object(image, (LUAKIND)kind, gcvalue(value));
    else if (iscollectable(value) || ttislightuserdata(value)) lua_image_refuse(image, "a value of an unknown kind");
}

static void lua_scan_table(luaImage_t *image, Table *table) {
    if (table->metatable) lua_find_object(image, LUA_KIND_TABLE, table->metatable);
    for (uint32_t i = 0; i < table->sizearray; i++) lua_find_value(image, table->array + i);
    for (int i = 0; i < allocsizenode(table); i++) {
        Node const *const node = gnode(table, i);
        if (!ttisdeadkey(gkey(node))) lua_find_value(image, gkey(node));
        lua_find_value(image, gval(node));
    }
}

/* The chunk of a function is known by its source: the table with the loaded text, or a number of the host's, which
 * stands here as an odd address that no object has. */
static void *lua_chunk_key(Proto const *p) {
    TValue const *const source = lua_proto_source(p);
    return ttistable(source) ? (void *)hvalue(source) : (void *)((uintptr_t)ivalue(source) * 2 + 1);
}

static bool lua_chunk_loaded(void const *key) { return !((uintptr_t)key & 1); }

static void lua_scan_chunk(luaImage_t *image, void *key) {
    if (!lua_chunk_loaded(key)) return;
    lua_find_value(image, luaH_getint(key, 1));
    lua_find_value(image, luaH_getint(key, 2));
}

/* An open upvalue's value is in the stack of a coroutine that nothing else may reach. It is saved as a closed one then,
 * which it would become when that coroutine is collected. */
static void lua_scan_closure(luaImage_t *image, LClosure *closure) {
    lua_find_object(image, LUA_KIND_CHUNK, lua_chunk_key(closure->p));
    for (int i = 0; i < closure->nupvalues; i++) {
        lua_find_object(image, LUA_KIND_UPVALUE, closure->upvals[i]);
        lua_find_value(image, closure->upvals[i]->v);
    }
}

static luaNamed_t const *lua_find_named(luaImage_t *image, lua_CFunction call) {
    for (uint32_t i = 0; i < image->host->num_library; i++)
        if (image->host->library[i].call == call) return image->host->library + i;
    lua_image_refuse(image, "a C function without a name");
    return NULL;
}

static void lua_scan_native(luaImage_t *image, CClosure const *closure) {
    luaNamed_t const *const named = lua_find_named(image, closure->f);
    int const values = !named || named->form == LUA_FORM_NATIVE ? 0 : named->form == LUA_FORM_GMATCH ? 2 : closure->nupvalues;
    for (int i = 0; i < values; i++) lua_find_value(image, closure->upvalue + i);
}

static LUATHREAD lua_thread_state(lua_State const *thread) {
    if (thread->status == LUA_YIELD) return LUA_THREAD_WAITING;
    return thread->status == LUA_OK ? LUA_THREAD_READY : LUA_THREAD_FAILED;
}

static void lua_scan_thread(luaImage_t *image, lua_State *thread) {
    LUATHREAD const state = lua_thread_state(thread);
    if (state == LUA_THREAD_READY && thread->ci != &thread->base_ci) lua_image_refuse(image, "a coroutine is running");
    if (thread == G(thread)->mainthread || state == LUA_THREAD_FAILED) return;
    for (StkId at = thread->stack + 1; at < thread->top; at++) lua_find_value(image, at);
}

static void lua_scan_object(luaImage_t *image, LUAKIND kind, void *object) {
    switch (kind) {
        case LUA_KIND_CHUNK: lua_scan_chunk(image, object); break;
        case LUA_KIND_TABLE: lua_scan_table(image, object); break;
        case LUA_KIND_THREAD: lua_scan_thread(image, object); break;
        case LUA_KIND_CLOSURE: lua_scan_closure(image, object); break;
        case LUA_KIND_NATIVE: lua_scan_native(image, object); break;
        case LUA_KIND_HANDLE:
            if (((Udata *)object)->len != image->host->handle_size) lua_image_refuse(image, "userdata of an unknown kind");
            break;
        default: break;
    }
}

/* Follow every reference, those of weak tables too: what they hold may still be looked up. */
static bool lua_image_scan(luaImage_t *image) {
    bool more = true;
    while (more && !image->error[0]) {
        more = false;
        for (int kind = 0; kind < LUA_KINDS; kind++) {
            for (; image->scanned[kind] < image->objects[kind].count && !image->error[0]; more = true)
                lua_scan_object(image, (LUAKIND)kind, image->objects[kind].items[image->scanned[kind]++]);
        }
    }
    return !image->error[0];
}

static void lua_find_finalized(luaImage_t *image, GCObject *list) {
    for (; list; list = list->next) lua_find_object(image, list->tt == LUA_TTABLE ? LUA_KIND_TABLE : LUA_KIND_HANDLE, list);
}

luaImage_t *lua_image_open(lua_State *L, luaImageHost_t const *host) {
    luaImage_t *const image = calloc(1, sizeof(*image));
    global_State *const g = G(L);
    if (!image) return NULL;
    image->L = g->mainthread, image->host = host;
    lua_find_object(image, LUA_KIND_THREAD, g->mainthread);
    lua_find_value(image, luaH_getint(hvalue(&g->l_registry), LUA_RIDX_GLOBALS));
    if (g->mt[LUA_TSTRING]) lua_find_object(image, LUA_KIND_TABLE, g->mt[LUA_TSTRING]);
    lua_find_finalized(image, g->tobefnz);
    lua_find_finalized(image, g->finobj);
    return image;
}

uint32_t lua_image_root(luaImage_t *image, lua_State *L) {
    TValue *const value = malloc(sizeof(*value));
    if (!value || !lua_objects_add(image, &image->roots, value)) {
        lua_image_refuse(image, "not enough memory");
        free(value);
        lua_pop(L, 1);
        return 0;
    }
    *value = *(L->top - 1);
    lua_find_value(image, value);
    lua_pop(L, 1);
    return image->roots.count;
}

void lua_image_close(luaImage_t *image) {
    if (!image) return;
    for (uint32_t i = 0; i < image->roots.count; i++) free(image->roots.items[i]);
    for (int kind = 0; kind < LUA_KINDS; kind++) free(image->objects[kind].items);
    free(image->roots.items);
    free(image->numbers);
    free(image->places);
    free(image);
}

/* =========================================================================
 * Writing
 * ========================================================================= */

static void lua_write_object(luaImage_t *image, luaBytes_t *out, void const *object) {
    uint32_t const number = lua_object_number(image, object);
    if (!number) lua_image_refuse(image, "an object changed while it was saved");
    lua_put_number(out, number - 1);
}

static void lua_write_value(luaImage_t *image, luaBytes_t *out, TValue const *value) {
    if (ttisnil(value)) lua_put_byte(out, LUA_VALUE_NIL);
    else if (ttisboolean(value)) lua_put_byte(out, bvalue(value) ? LUA_VALUE_TRUE : LUA_VALUE_FALSE);
    else if (ttisinteger(value)) lua_put_byte(out, LUA_VALUE_INTEGER), lua_put_signed(out, ivalue(value));
    else if (ttisfloat(value)) {
        lua_Number const number = fltvalue(value);
        lua_put_byte(out, LUA_VALUE_FLOAT);
        lua_put_bytes(out, &number, sizeof(number));
    } else if (ttislcf(value)) {
        luaNamed_t const *const named = lua_find_named(image, fvalue(value));
        if (named && named->form != LUA_FORM_LIGHT) lua_image_refuse(image, "a C function without its closure");
        lua_put_byte(out, LUA_VALUE_FUNCTION), lua_put_number(out, named ? (uint64_t)(named - image->host->library) : 0);
    } else if (iscollectable(value)) {
        lua_put_byte(out, (uint8_t)(LUA_VALUE_OBJECT + lua_value_kind(value)));
        lua_write_object(image, out, gcvalue(value));
    } else lua_image_refuse(image, "a value of an unknown kind");
}

static void lua_write_serial(luaBytes_t *out, void *object) { lua_put_number(out, lua_object_block(object)->serial); }

static void lua_write_names(luaImage_t const *image, luaBytes_t *out) {
    lua_put_number(out, image->host->num_library);
    for (uint32_t i = 0; i < image->host->num_library; i++)
        lua_put_bytes(out, image->host->library[i].name, BZ_LUA_NAMED_SIZE);
}

static void lua_write_strings(luaImage_t const *image, luaBytes_t *out) {
    luaObjects_t const *const strings = image->objects + LUA_KIND_STRING;
    lua_put_number(out, strings->count);
    for (uint32_t i = 0; i < strings->count; i++) {
        TString *const text = strings->items[i];
        lua_put_number(out, tsslen(text));
        lua_put_bytes(out, getstr(text), tsslen(text));
    }
}

/* A number of the host's + 1, or 0 and the loaded text and its name. */
static void lua_write_chunks(luaImage_t *image, luaBytes_t *out) {
    luaObjects_t const *const chunks = image->objects + LUA_KIND_CHUNK;
    lua_put_number(out, chunks->count);
    for (uint32_t i = 0; i < chunks->count; i++) {
        void *const key = chunks->items[i];
        lua_put_number(out, lua_chunk_loaded(key) ? 0 : ((uintptr_t)key >> 1) + 1);
        if (!lua_chunk_loaded(key)) continue;
        lua_write_object(image, out, tsvalue(luaH_getint(key, 1)));
        lua_write_object(image, out, tsvalue(luaH_getint(key, 2)));
    }
}

/* What a load needs to make each object, before anything is in it. */
static void lua_write_shells(luaImage_t *image, luaBytes_t *out) {
    luaObjects_t const *const objects = image->objects;
    for (int kind = LUA_KIND_TABLE; kind < LUA_KINDS; kind++) lua_put_number(out, objects[kind].count);
    for (uint32_t i = 0; i < objects[LUA_KIND_TABLE].count; i++) {
        Table *const table = objects[LUA_KIND_TABLE].items[i];
        lua_write_serial(out, table);
        lua_put_number(out, table->sizearray);
        lua_put_number(out, isdummy(table) ? 0 : table->lsizenode + 1);
    }
    for (int kind = LUA_KIND_THREAD; kind <= LUA_KIND_HANDLE; kind++)
        for (uint32_t i = 0; i < objects[kind].count; i++) lua_write_serial(out, objects[kind].items[i]);
    for (uint32_t i = 0; i < objects[LUA_KIND_CLOSURE].count; i++) {
        LClosure *const closure = objects[LUA_KIND_CLOSURE].items[i];
        lua_write_serial(out, closure);
        lua_write_object(image, out, lua_chunk_key(closure->p));
        lua_put_number(out, lua_proto_number(closure->p));
        lua_put_byte(out, closure->p->cache == closure); /* it is used again for the next one alike */
    }
    for (uint32_t i = 0; i < objects[LUA_KIND_NATIVE].count; i++) {
        CClosure *const closure = objects[LUA_KIND_NATIVE].items[i];
        luaNamed_t const *const named = lua_find_named(image, closure->f);
        lua_write_serial(out, closure);
        lua_put_number(out, named ? (uint64_t)(named - image->host->library) : 0);
    }
}

static void lua_write_table(luaImage_t *image, luaBytes_t *out, Table *table) {
    lua_put_number(out, table->metatable ? lua_object_number(image, table->metatable) : 0);
    for (uint32_t i = 0; i < table->sizearray; i++) lua_write_value(image, out, table->array + i);
    if (isdummy(table)) return;
    lua_put_number(out, (uint64_t)(table->lastfree - table->node));
    for (int i = 0; i < sizenode(table); i++) {
        Node *const node = gnode(table, i);
        if (ttisdeadkey(gkey(node))) lua_put_byte(out, LUA_VALUE_DEAD);
        else lua_write_value(image, out, gkey(node));
        lua_write_value(image, out, gval(node));
        lua_put_signed(out, gnext(node));
    }
}

static void lua_write_native(luaImage_t *image, luaBytes_t *out, CClosure const *closure) {
    luaNamed_t const *const named = lua_find_named(image, closure->f);
    size_t at, last;
    if (!named) return;
    if (named->form == LUA_FORM_NATIVE)
        lua_put_number(out, image->host->NativeNumber(image->host->context, pvalue(closure->upvalue)));
    else if (named->form == LUA_FORM_GMATCH) {
        lua_vendor_gmatch(getudatamem(uvalue(closure->upvalue + 2)), &at, &last);
        lua_write_value(image, out, closure->upvalue), lua_write_value(image, out, closure->upvalue + 1);
        lua_put_number(out, at), lua_put_number(out, last);
    } else if (named->form == LUA_FORM_LIGHT || closure->nupvalues != 1) lua_image_refuse(image, "an unknown C closure");
    else lua_write_value(image, out, closure->upvalue);
}

/* =========================================================================
 * Coroutines
 * ========================================================================= */

/* Its calls as they are, for lua_image_calls to judge. */
static bool lua_collect_calls(luaImage_t *image, luaCalls_t *calls) {
    lua_State *const thread = calls->thread;
    uint32_t frames = 0, open = 0;
    for (CallInfo const *ci = &thread->base_ci; ci != thread->ci; ci = ci->next) frames++;
    for (UpVal const *up = thread->openupval; up; up = up->u.open.next) open += lua_object_number(image, up) != 0;
    calls->frames = calloc(frames + 1, sizeof(*calls->frames));
    calls->open = calloc(open + 1, sizeof(*calls->open));
    if (!calls->frames || !calls->open) { lua_image_refuse(image, "not enough memory"); return false; }
    for (CallInfo const *ci = &thread->base_ci; ci != thread->ci;) {
        luaFrame_t *const frame = calls->frames + calls->num_frames++;
        ci = ci->next;
        StkId const func = ci == thread->ci ? restorestack(thread, ci->extra) : ci->func;
        frame->func = (uint32_t)(func - thread->stack);
        frame->flags = (uint8_t)(ci->callstatus & (CIST_TAIL | CIST_LEQ));
        if (ci->callstatus & (CIST_HOOKED | CIST_HOOKYIELD | CIST_FIN)) {
            lua_image_refuse(image, "a coroutine waits inside the interpreter");
            return false;
        }
        if (isLua(ci)) {
            frame->base = (uint32_t)(ci->u.l.base - thread->stack);
            frame->pc = (uint32_t)(ci->u.l.savedpc - clLvalue(func)->p->code);
        } else if (ci == thread->ci) frame->kind = LUA_FRAME_LEAF;
        else frame->kind = ttislcf(func) && fvalue(func) == lua_vendor_xpcall ? LUA_FRAME_XPCALL : LUA_FRAME_PCALL;
    }
    for (UpVal const *up = thread->openupval; up; up = up->u.open.next)
        if (lua_object_number(image, up)) calls->open[calls->num_open++] = (uint32_t)(up->v - thread->stack);
    return true;
}

static void lua_write_calls(luaImage_t *image, luaBytes_t *out, luaCalls_t const *calls) {
    lua_put_number(out, calls->num_frames);
    for (uint32_t i = 0; i < calls->num_frames; i++) {
        luaFrame_t const *const frame = calls->frames + i;
        lua_put_byte(out, frame->kind);
        lua_put_number(out, frame->func);
        if (frame->kind == LUA_FRAME_SCRIPT)
            lua_put_byte(out, frame->flags), lua_put_number(out, frame->base), lua_put_number(out, frame->pc);
    }
    lua_put_number(out, calls->num_open);
    uint32_t i = 0;
    for (UpVal const *up = calls->thread->openupval; up; up = up->u.open.next) {
        if (!lua_object_number(image, up)) continue;
        lua_put_number(out, calls->open[i++]);
        lua_write_object(image, out, up);
        image->places[lua_object_number(image, up) - 1] = 1;
    }
}

static void lua_write_thread(luaImage_t *image, luaBytes_t *out, lua_State *thread) {
    LUATHREAD const state = lua_thread_state(thread);
    luaCalls_t calls = { .thread = thread };
    lua_put_byte(out, (uint8_t)state);
    if (state == LUA_THREAD_FAILED) return;
    lua_put_byte(out, thread->basehookcount == 1); /* it ran into the instruction limit */
    lua_put_number(out, (uint64_t)(thread->hookcount > 0 ? thread->hookcount : 1));
    lua_put_number(out, (uint64_t)(thread->top - thread->stack));
    for (StkId at = thread->stack + 1; at < thread->top; at++) lua_write_value(image, out, at);
    if (state == LUA_THREAD_READY) return;
    char const *error = lua_collect_calls(image, &calls) ? lua_image_calls(&calls) : NULL;
    if (error) lua_image_refuse(image, "a coroutine cannot be saved: %s", error);
    if (!image->error[0]) lua_write_calls(image, out, &calls);
    free(calls.frames);
    free(calls.open);
}

/* =========================================================================
 * The whole
 * ========================================================================= */

static void lua_write_contents(luaImage_t *image, luaBytes_t *out) {
    luaObjects_t const *const objects = image->objects;
    for (uint32_t i = 0; i < objects[LUA_KIND_TABLE].count; i++) lua_write_table(image, out, objects[LUA_KIND_TABLE].items[i]);
    for (uint32_t i = 0; i < objects[LUA_KIND_NATIVE].count; i++) lua_write_native(image, out, objects[LUA_KIND_NATIVE].items[i]);
    for (uint32_t i = 0; i < objects[LUA_KIND_CLOSURE].count; i++) {
        LClosure const *const closure = objects[LUA_KIND_CLOSURE].items[i];
        for (int k = 0; k < closure->nupvalues; k++) lua_write_object(image, out, closure->upvals[k]);
    }
    for (uint32_t i = 0; i < objects[LUA_KIND_HANDLE].count; i++) {
        if (image->error[0]) return;
        if (!image->host->SaveHandle(image->host->context, out, getudatamem((Udata *)objects[LUA_KIND_HANDLE].items[i])))
            lua_image_refuse(image, "a handle cannot be saved");
    }
    for (uint32_t i = 1; i < objects[LUA_KIND_THREAD].count; i++) lua_write_thread(image, out, objects[LUA_KIND_THREAD].items[i]);
    for (uint32_t i = 0; i < objects[LUA_KIND_UPVALUE].count; i++) {
        lua_put_byte(out, image->places[i] != 0);
        if (!image->places[i]) lua_write_value(image, out, ((UpVal *)objects[LUA_KIND_UPVALUE].items[i])->v);
    }
}

static uint32_t lua_count_finalized(GCObject const *list) {
    uint32_t count = 0;
    for (; list; list = list->next) count++;
    return count;
}

static void lua_write_finalized(luaImage_t *image, luaBytes_t *out, GCObject const *list) {
    for (; list; list = list->next) {
        lua_put_byte(out, list->tt == LUA_TTABLE);
        lua_write_object(image, out, list);
    }
}

/* Those whose finalizer is due come first, as the collector would take them. */
static void lua_write_rest(luaImage_t *image, luaBytes_t *out) {
    global_State *const g = G(image->L);
    lua_put_number(out, lua_count_finalized(g->tobefnz) + lua_count_finalized(g->finobj));
    lua_write_finalized(image, out, g->tobefnz);
    lua_write_finalized(image, out, g->finobj);
    lua_write_object(image, out, hvalue(luaH_getint(hvalue(&g->l_registry), LUA_RIDX_GLOBALS)));
    lua_put_number(out, g->mt[LUA_TSTRING] ? lua_object_number(image, g->mt[LUA_TSTRING]) : 0);
    lua_put_number(out, image->roots.count);
    for (uint32_t i = 0; i < image->roots.count; i++) lua_write_value(image, out, image->roots.items[i]);
    lua_put_byte(out, g->gcrunning);
    lua_put_signed(out, g->gcpause), lua_put_signed(out, g->gcstepmul);
    lua_put_number(out, ((luaMemory_t *)g->ud)->serial);
}

bool lua_image_write(luaImage_t *image, luaBytes_t *out) {
    global_State const *const g = G(image->L);
    if (g->mainthread->ci != &g->mainthread->base_ci) lua_image_refuse(image, "the script is running");
    if (!lua_image_scan(image)) return false;
    if (!(image->places = calloc(image->objects[LUA_KIND_UPVALUE].count + 1, sizeof(*image->places))))
        lua_image_refuse(image, "not enough memory");
    if (image->error[0]) return false;
    lua_put_number(out, BZ_LUA_IMAGE_MAGIC), lua_put_number(out, BZ_LUA_IMAGE_VERSION);
    lua_write_names(image, out);
    lua_write_strings(image, out);
    lua_write_chunks(image, out);
    lua_write_shells(image, out);
    lua_write_contents(image, out);
    lua_write_rest(image, out);
    if (out->failed) lua_image_refuse(image, "not enough memory");
    return !image->error[0];
}
