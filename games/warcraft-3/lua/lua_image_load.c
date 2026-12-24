/* lua_image_load.c: fills a new Lua state from an image. The bytes come from a file, so nothing in them is believed:
 * every number is checked against what it counts or names before it is used, and what does not fit ends the load with an
 * error. Functions are compiled again from their text and never read from the file. All objects are made first, empty,
 * and filled after; the collector stands still until they hold each other. */

#include "lua_image_local.h"

typedef struct {
    lua_State *L;
    luaImageHost_t const *host;
    luaBytes_t *in;
    uint32_t count[LUA_KINDS];
    void **objects[LUA_KINDS]; /* LUA_KIND_CHUNK: its functions, a luaFunctions_t */
    luaNamed_t const **named;  /* the image's list of C functions */
    uint32_t num_named;
    uint8_t *waiting; /* upvalues that are open and have not been met in a stack yet */
} luaLoader_t;

typedef struct {
    uint32_t count;
    Proto *items[];
} luaFunctions_t;

/* =========================================================================
 * Reading
 * ========================================================================= */

static l_noret lua_load_damaged(luaLoader_t *load, char const *what) {
    luaL_error(load->L, "the save is damaged (%s)", what);
    abort(); /* luaL_error does not return */
}

static uint64_t lua_load_number(luaLoader_t *load, uint64_t limit, char const *what) {
    uint64_t const number = lua_get_number(load->in);
    if (load->in->failed || number > limit) lua_load_damaged(load, what);
    return number;
}

static int64_t lua_load_signed(luaLoader_t *load, int64_t low, int64_t high, char const *what) {
    int64_t const number = lua_get_signed(load->in);
    if (load->in->failed || number < low || number > high) lua_load_damaged(load, what);
    return number;
}

/* How many of something follow. Each takes a byte at least, so a wrong count cannot ask for more memory than some
 * multiple of the file. */
static uint32_t lua_load_count(luaLoader_t *load, char const *what) {
    size_t const left = lua_bytes_left(load->in);
    return (uint32_t)lua_load_number(load, left < INT_MAX / 2 ? left : INT_MAX / 2, what);
}

static uint32_t lua_load_index(luaLoader_t *load, uint32_t count, char const *what) {
    if (!count) lua_load_damaged(load, what);
    return (uint32_t)lua_load_number(load, count - 1, what);
}

static void *lua_load_object(luaLoader_t *load, LUAKIND kind) {
    return load->objects[kind][lua_load_index(load, load->count[kind], "an object")];
}

/* Zeroed memory that goes with the state, whatever ends the load. It stays on the stack until lua_image_read returns. */
static void *lua_load_memory(luaLoader_t *load, uint64_t count, size_t size) {
    luaL_checkstack(load->L, 4, "too many parts");
    if (count > BZ_LUA_MEMORY_LIMIT / size) luaL_error(load->L, "not enough memory");
    void *const memory = lua_newuserdata(load->L, (size_t)count * size + 1);
    memset(memory, 0, (size_t)count * size + 1);
    return memory;
}

static void lua_load_objects(luaLoader_t *load, LUAKIND kind) {
    load->count[kind] = lua_load_count(load, "a count");
    load->objects[kind] = lua_load_memory(load, load->count[kind], sizeof(void *));
}

static void lua_load_function(luaLoader_t *load, TValue *value) {
    luaNamed_t const *const named = load->named[lua_load_index(load, load->num_named, "a C function")];
    if (named->form != LUA_FORM_LIGHT) lua_load_damaged(load, "a C function");
    setfvalue(value, named->call);
}

/* A value goes to its place at once: the collector stands still, and no script runs before all are there. */
static void lua_load_value(luaLoader_t *load, TValue *value) {
    uint8_t const tag = lua_get_byte(load->in);
    lua_Number number;
    if (load->in->failed) lua_load_damaged(load, "a value");
    switch (tag) {
        case LUA_VALUE_NIL: setnilvalue(value); return;
        case LUA_VALUE_FALSE: case LUA_VALUE_TRUE: setbvalue(value, tag == LUA_VALUE_TRUE); return;
        case LUA_VALUE_INTEGER: setivalue(value, lua_load_signed(load, INT64_MIN, INT64_MAX, "a value")); return;
        case LUA_VALUE_FLOAT:
            lua_get_bytes(load->in, &number, sizeof(number));
            setfltvalue(value, number);
            return;
        case LUA_VALUE_FUNCTION: lua_load_function(load, value); return;
        case LUA_VALUE_OBJECT + LUA_KIND_STRING: setsvalue(load->L, value, lua_load_object(load, LUA_KIND_STRING)); return;
        case LUA_VALUE_OBJECT + LUA_KIND_TABLE: sethvalue(load->L, value, lua_load_object(load, LUA_KIND_TABLE)); return;
        case LUA_VALUE_OBJECT + LUA_KIND_THREAD: setthvalue(load->L, value, lua_load_object(load, LUA_KIND_THREAD)); return;
        case LUA_VALUE_OBJECT + LUA_KIND_HANDLE: setuvalue(load->L, value, lua_load_object(load, LUA_KIND_HANDLE)); return;
        case LUA_VALUE_OBJECT + LUA_KIND_CLOSURE: setclLvalue(load->L, value, lua_load_object(load, LUA_KIND_CLOSURE)); return;
        case LUA_VALUE_OBJECT + LUA_KIND_NATIVE: setclCvalue(load->L, value, lua_load_object(load, LUA_KIND_NATIVE)); return;
        default: lua_load_damaged(load, "a value");
    }
}

/* =========================================================================
 * Names, strings and functions
 * ========================================================================= */

static void lua_load_names(luaLoader_t *load) {
    load->num_named = lua_load_count(load, "a count");
    load->named = lua_load_memory(load, load->num_named, sizeof(*load->named));
    for (uint32_t i = 0; i < load->num_named; i++) {
        char name[BZ_LUA_NAMED_SIZE];
        lua_get_bytes(load->in, name, sizeof(name));
        name[sizeof(name) - 1] = '\0';
        for (uint32_t k = 0; k < load->host->num_library && !load->named[i]; k++)
            if (!strcmp(load->host->library[k].name, name)) load->named[i] = load->host->library + k;
        if (!load->named[i]) lua_load_damaged(load, "a name");
    }
}

static void lua_load_strings(luaLoader_t *load) {
    lua_load_objects(load, LUA_KIND_STRING);
    for (uint32_t i = 0; i < load->count[LUA_KIND_STRING]; i++) {
        size_t const length = lua_load_count(load, "a string");
        uint8_t const *const text = lua_get_block(load->in, length);
        if (!text) lua_load_damaged(load, "a string");
        load->objects[LUA_KIND_STRING][i] = luaS_newlstr(load->L, (char const *)text, length);
    }
}

static uint32_t lua_count_functions(Proto const *p) {
    uint32_t count = 1;
    for (int i = 0; i < p->sizep; i++) count += lua_count_functions(p->p[i]);
    return count;
}

static void lua_list_functions(luaFunctions_t *functions, Proto *p) {
    functions->items[functions->count++] = p;
    for (int i = 0; i < p->sizep; i++) lua_list_functions(functions, p->p[i]);
}

/* Text the script had given to `load`: as it was then, as text only. */
static void lua_load_chunk_text(luaLoader_t *load) {
    lua_State *const L = load->L;
    TString *const text = lua_load_object(load, LUA_KIND_STRING), *const name = lua_load_object(load, LUA_KIND_STRING);
    int const status = luaL_loadbufferx(L, getstr(text), tsslen(text), getstr(name), "t");
    if (status != LUA_OK) lua_error(L);
    lua_createtable(L, 2, 0); /* its text and its name */
    Table *const source = hvalue(L->top - 1);
    setsvalue(L, source->array, text);
    setsvalue(L, source->array + 1, name);
}

static void lua_load_chunks(luaLoader_t *load) {
    lua_State *const L = load->L;
    lua_load_objects(load, LUA_KIND_CHUNK);
    for (uint32_t i = 0; i < load->count[LUA_KIND_CHUNK]; i++) {
        uint32_t const number = (uint32_t)lua_load_number(load, INT_MAX, "a script");
        size_t length = 0;
        char const *name = NULL, *text = number ? load->host->Source(load->host->context, number - 1, &length, &name) : NULL;
        if (number && !text) lua_load_damaged(load, "a script");
        if (!number) lua_load_chunk_text(load);
        else if (luaL_loadbufferx(L, text, length, name, "t") != LUA_OK) lua_error(L);
        else lua_pushinteger(L, number - 1);
        lua_image_tag(L);
        Proto *const main = clLvalue(L->top - 1)->p;
        luaFunctions_t *const functions =
            lua_load_memory(load, 1, sizeof(*functions) + lua_count_functions(main) * sizeof(*functions->items));
        lua_list_functions(functions, main);
        load->objects[LUA_KIND_CHUNK][i] = functions;
        lua_pop(L, 2); /* nothing is collected before the end */
    }
}

/* Two constants at the end of a function's own, which no instruction names. */
static uint32_t lua_tag_function(lua_State *L, Proto *p, TValue const *source, uint32_t number) {
    int const size = p->sizek;
    luaM_reallocvector(L, p->k, size, size + BZ_LUA_CHUNK_TAGS, TValue);
    p->sizek = size + BZ_LUA_CHUNK_TAGS;
    setobj(L, p->k + size, source);
    setivalue(p->k + size + 1, number);
    luaC_barrier(L, p, source);
    number++;
    for (int i = 0; i < p->sizep; i++) number = lua_tag_function(L, p->p[i], source, number);
    return number;
}

void lua_image_tag(lua_State *L) {
    lua_tag_function(L, clLvalue(L->top - 2)->p, L->top - 1, 0);
    lua_pop(L, 1);
}

/* =========================================================================
 * Empty objects
 * ========================================================================= */

/* The number that hashes and tostring know an object by goes with it. */
static void lua_load_serial(luaLoader_t *load, void *object) {
    lua_object_block(object)->serial = (uint32_t)lua_load_number(load, UINT32_MAX, "a serial");
}

static Table *lua_load_new_table(luaLoader_t *load) {
    lua_State *const L = load->L;
    Table *const table = luaH_new(L);
    lua_load_serial(load, table);
    uint32_t const places = lua_load_count(load, "a table");
    uint32_t const bits = (uint32_t)lua_load_number(load, 28, "a table"); // log2 + 1; more could not fit the file
    if (bits && (size_t)1 << (bits - 1) > lua_bytes_left(load->in)) lua_load_damaged(load, "a table");
    if (places || bits) luaH_resize(L, table, places, bits ? 1u << (bits - 1) : 0);
    return table;
}

static LClosure *lua_load_new_closure(luaLoader_t *load) {
    uint32_t const serial = (uint32_t)lua_load_number(load, UINT32_MAX, "a serial");
    luaFunctions_t const *const functions = lua_load_object(load, LUA_KIND_CHUNK);
    Proto *const p = functions->items[lua_load_index(load, functions->count, "a function")];
    LClosure *const closure = luaF_newLclosure(load->L, p->sizeupvalues);
    closure->p = p;
    lua_object_block(obj2gco(closure))->serial = serial;
    if (!lua_load_number(load, 1, "a function")) return closure;
    if (p->cache) lua_load_damaged(load, "a function");
    p->cache = closure;
    return closure;
}

static CClosure *lua_load_new_native(luaLoader_t *load) {
    static uint8_t const values[] = {
        [LUA_FORM_LIGHT] = 0, [LUA_FORM_VALUE] = 1, [LUA_FORM_THREAD] = 1, [LUA_FORM_GMATCH] = 3, [LUA_FORM_NATIVE] = 1
    };
    uint32_t const serial = (uint32_t)lua_load_number(load, UINT32_MAX, "a serial");
    luaNamed_t const *const named = load->named[lua_load_index(load, load->num_named, "a C function")];
    if (named->form == LUA_FORM_LIGHT) lua_load_damaged(load, "a C function");
    CClosure *const closure = luaF_newCclosure(load->L, values[named->form]);
    closure->f = named->call;
    for (int i = 0; i < closure->nupvalues; i++) setnilvalue(closure->upvalue + i);
    lua_object_block(obj2gco(closure))->serial = serial;
    return closure;
}

static Udata *lua_load_new_handle(luaLoader_t *load) {
    lua_State *const L = load->L;
    Udata *const handle = luaS_newudata(L, load->host->handle_size);
    memset(getudatamem(handle), 0, load->host->handle_size);
    handle->metatable = hvalue(luaH_getint(hvalue(&G(L)->l_registry), load->host->handle_metatable));
    lua_load_serial(load, handle);
    return handle;
}

static lua_State *lua_load_new_thread(luaLoader_t *load, uint32_t number) {
    lua_State *const thread = number ? lua_newthread(load->L) : G(load->L)->mainthread;
    if (number) lua_pop(load->L, 1);
    lua_load_serial(load, thread);
    return thread;
}

static void lua_load_shells(luaLoader_t *load) {
    for (int kind = LUA_KIND_TABLE; kind < LUA_KINDS; kind++) lua_load_objects(load, (LUAKIND)kind);
    if (!load->count[LUA_KIND_THREAD]) lua_load_damaged(load, "the main thread");
    for (uint32_t i = 0; i < load->count[LUA_KIND_TABLE]; i++) load->objects[LUA_KIND_TABLE][i] = lua_load_new_table(load);
    for (uint32_t i = 0; i < load->count[LUA_KIND_THREAD]; i++)
        load->objects[LUA_KIND_THREAD][i] = lua_load_new_thread(load, i);
    for (uint32_t i = 0; i < load->count[LUA_KIND_HANDLE]; i++) load->objects[LUA_KIND_HANDLE][i] = lua_load_new_handle(load);
    for (uint32_t i = 0; i < load->count[LUA_KIND_CLOSURE]; i++)
        load->objects[LUA_KIND_CLOSURE][i] = lua_load_new_closure(load);
    for (uint32_t i = 0; i < load->count[LUA_KIND_NATIVE]; i++) load->objects[LUA_KIND_NATIVE][i] = lua_load_new_native(load);
}

/* =========================================================================
 * Tables
 * ========================================================================= */

typedef struct {
    uint32_t chain, place; /* which chain a node is in, + 1, and how far down; 0: none yet */
    bool follows;          /* another node leads to it */
} luaLink_t;

/* A search goes from a key's main position down the links until they end, and an insertion looks for the node before
 * another in the same way. Both end only if the links make chains that do not meet or turn back, and an insertion
 * finds what it looks for only if every entry is on the chain of its main position. */
static void lua_check_links(luaLoader_t *load, Table const *table) {
    int const size = sizenode(table);
    lua_State *const L = load->L;
    int const top = lua_gettop(L);
    luaLink_t *const links = lua_load_memory(load, (uint64_t)size, sizeof(*links));
    for (int i = 0; i < size; i++) {
        Node const *const node = gnode(table, i);
        int const next = gnext(node);
        if (!next) continue;
        if (ttisnil(gkey(node)) || next < -i || next >= size - i || links[i + next].follows) lua_load_damaged(load, "a table");
        links[i + next].follows = true;
    }
    int met = 0;
    for (int i = 0; i < size; i++) {
        if (links[i].follows) continue;
        for (int at = i, place = 0;; at += gnext(gnode(table, at))) {
            links[at].chain = (uint32_t)i + 1, links[at].place = (uint32_t)place++, met++;
            if (!gnext(gnode(table, at))) break;
        }
    }
    if (met != size) lua_load_damaged(load, "a table"); /* the rest lead in a circle */
    for (int i = 0; i < size; i++) {
        Node const *const node = gnode(table, i);
        if (ttisnil(gkey(node)) && links[i].follows) lua_load_damaged(load, "a table");
        if (ttisnil(gval(node))) continue;
        if (ttisnil(gkey(node)) || ttisdeadkey(gkey(node))) lua_load_damaged(load, "a table");
        luaLink_t const *const home = links + lua_vendor_position(table, gkey(node));
        if (home->chain != links[i].chain || home->place > links[i].place) lua_load_damaged(load, "a table");
    }
    lua_settop(L, top);
}

static void lua_load_key(luaLoader_t *load, Node *node) {
    TValue key;
    if (lua_bytes_left(load->in) && load->in->data[load->in->at] == LUA_VALUE_DEAD) {
        lua_get_byte(load->in);
        node->i_key.nk.tt_ = LUA_TDEADKEY, node->i_key.nk.value_.gc = NULL;
        return;
    }
    lua_load_value(load, &key);
    if (ttisfloat(&key) && fltvalue(&key) != fltvalue(&key)) lua_load_damaged(load, "a table"); /* not a number */
    setnodekey(load->L, &node->i_key, &key);
}

static void lua_load_table(luaLoader_t *load, Table *table) {
    uint32_t const metatable = (uint32_t)lua_load_number(load, load->count[LUA_KIND_TABLE], "a metatable");
    table->flags = 0; /* a new table is marked as one without any metamethod; let them be looked for */
    if (metatable) table->metatable = load->objects[LUA_KIND_TABLE][metatable - 1];
    for (uint32_t i = 0; i < table->sizearray; i++) lua_load_value(load, table->array + i);
    if (isdummy(table)) return;
    int const size = sizenode(table);
    table->lastfree = table->node + lua_load_number(load, (uint64_t)size, "a table");
    for (int i = 0; i < size; i++) {
        Node *const node = gnode(table, i);
        lua_load_key(load, node);
        lua_load_value(load, gval(node));
        gnext(node) = (int)lua_load_signed(load, -size, size, "a table");
    }
    lua_check_links(load, table);
}

/* =========================================================================
 * Closures
 * ========================================================================= */

static void lua_load_native(luaLoader_t *load, CClosure *closure) {
    lua_State *const L = load->L;
    int form = -1;
    for (uint32_t i = 0; i < load->host->num_library; i++)
        if (load->host->library[i].call == closure->f) { form = load->host->library[i].form; break; }
    if (form == LUA_FORM_NATIVE) {
        void *const native = load->host->NativeByNumber(load->host->context,
                                                        (uint32_t)lua_load_number(load, UINT32_MAX, "a native"));
        if (!native) lua_load_damaged(load, "a native");
        setpvalue(closure->upvalue, native);
        return;
    }
    lua_load_value(load, closure->upvalue);
    if (form == LUA_FORM_THREAD && !ttisthread(closure->upvalue)) lua_load_damaged(load, "a coroutine");
    if (form != LUA_FORM_GMATCH) return;
    lua_load_value(load, closure->upvalue + 1);
    if (!ttisstring(closure->upvalue) || !ttisstring(closure->upvalue + 1)) lua_load_damaged(load, "a search");
    for (int i = 0; i < 2; i++) {
        setobj2s(L, L->top, closure->upvalue + i);
        L->top++;
    }
    size_t const at = (size_t)lua_load_number(load, INT_MAX, "a search");
    size_t const last = (size_t)lua_load_number(load, INT_MAX, "a search");
    if (at > vslen(closure->upvalue) || last > vslen(closure->upvalue) + 1) lua_load_damaged(load, "a search");
    lua_vendor_newgmatch(L, at, last);
    setobj2n(L, closure->upvalue + 2, L->top - 1);
    lua_pop(L, 3);
}

/* An upvalue is made for the first closure that has it and counts the others, as the interpreter does. */
static void lua_load_closure(luaLoader_t *load, LClosure *closure) {
    for (int i = 0; i < closure->nupvalues; i++) {
        uint32_t const number = lua_load_index(load, load->count[LUA_KIND_UPVALUE], "an upvalue");
        UpVal *up = load->objects[LUA_KIND_UPVALUE][number];
        if (!up) {
            up = luaM_new(load->L, UpVal);
            up->refcount = 0, up->v = &up->u.value;
            setnilvalue(up->v);
            load->objects[LUA_KIND_UPVALUE][number] = up;
        }
        up->refcount++;
        closure->upvals[i] = up;
    }
}

static void lua_load_upvalues(luaLoader_t *load) {
    for (uint32_t i = 0; i < load->count[LUA_KIND_UPVALUE]; i++) {
        UpVal *const up = load->objects[LUA_KIND_UPVALUE][i];
        if (!up) lua_load_damaged(load, "an upvalue");
        bool const open = lua_load_number(load, 1, "an upvalue") != 0;
        if (open != (load->waiting[i] != 0)) lua_load_damaged(load, "an upvalue");
        if (!open) lua_load_value(load, up->v);
    }
}

/* =========================================================================
 * Coroutines
 * ========================================================================= */

static void lua_load_calls(luaLoader_t *load, luaCalls_t *calls, UpVal ***ups) {
    calls->num_frames = lua_load_count(load, "a coroutine");
    calls->frames = lua_load_memory(load, calls->num_frames, sizeof(*calls->frames));
    for (uint32_t i = 0; i < calls->num_frames; i++) {
        luaFrame_t *const frame = calls->frames + i;
        frame->kind = (uint8_t)lua_load_number(load, LUA_FRAME_LEAF, "a coroutine");
        frame->func = (uint32_t)lua_load_number(load, LUAI_MAXSTACK, "a coroutine");
        if (frame->kind != LUA_FRAME_SCRIPT) continue;
        frame->flags = lua_get_byte(load->in);
        frame->base = (uint32_t)lua_load_number(load, LUAI_MAXSTACK, "a coroutine");
        frame->pc = (uint32_t)lua_load_number(load, INT_MAX, "a coroutine");
    }
    calls->num_open = lua_load_count(load, "a coroutine");
    calls->open = lua_load_memory(load, calls->num_open, sizeof(*calls->open));
    *ups = lua_load_memory(load, calls->num_open, sizeof(**ups));
    for (uint32_t i = 0; i < calls->num_open; i++) {
        calls->open[i] = (uint32_t)lua_load_number(load, LUAI_MAXSTACK, "a coroutine");
        uint32_t const number = lua_load_index(load, load->count[LUA_KIND_UPVALUE], "an upvalue");
        (*ups)[i] = load->objects[LUA_KIND_UPVALUE][number];
        if (!(*ups)[i] || load->waiting[number]) lua_load_damaged(load, "an upvalue");
        load->waiting[number] = 1;
    }
}

/* The interpreter's own records of the calls, which lua_image_calls has found sound. */
static void lua_load_frames(luaLoader_t *load, luaCalls_t const *calls) {
    lua_State *const thread = calls->thread;
    uint32_t top = 0, handler = 0;
    for (uint32_t i = 0; i < calls->num_frames; i++) top = calls->frames[i].top > top ? calls->frames[i].top : top;
    if (top + EXTRA_STACK > (uint32_t)thread->stacksize) luaD_reallocstack(thread, (int)top + EXTRA_STACK);
    for (uint32_t i = 0; i < calls->num_frames; i++) {
        luaFrame_t const *const frame = calls->frames + i;
        CallInfo *const ci = thread->ci->next ? thread->ci->next : luaE_extendCI(thread);
        memset(&ci->u, 0, sizeof(ci->u));
        ci->func = thread->stack + frame->func;
        ci->top = thread->stack + frame->top;
        ci->nresults = (short)frame->results;
        ci->extra = 0;
        ci->callstatus = frame->flags;
        thread->ci = ci;
        handler = frame->handler;
        if (frame->kind == LUA_FRAME_SCRIPT) {
            ci->callstatus |= CIST_LUA;
            ci->u.l.base = thread->stack + frame->base;
            ci->u.l.savedpc = clLvalue(ci->func)->p->code + frame->pc;
        } else if (frame->kind == LUA_FRAME_LEAF) {
            ci->extra = savestack(thread, ci->func);
            ci->func = thread->top - 1; /* as lua_yield leaves it, with no values under way */
        } else {
            /* lua_pcallk with finishpcall, which skips the values below the results: none, or two of xpcall */
            ci->callstatus |= CIST_YPCALL | CIST_OAH;
            ci->u.c.k = lua_vendor_finishpcall;
            ci->u.c.ctx = frame->kind == LUA_FRAME_XPCALL ? 2 : 0;
            ci->u.c.old_errfunc = frame->handler ? savestack(thread, thread->stack + frame->handler) : 0;
            ci->extra = savestack(thread, thread->stack + frame[1].func);
        }
    }
    thread->errfunc = handler ? savestack(thread, thread->stack + handler) : 0;
    thread->status = LUA_YIELD;
    (void)load;
}

/* Each upvalue stops having a value of its own and stands for its place in the stack. */
static void lua_load_open(luaLoader_t *load, luaCalls_t const *calls, UpVal *const *ups) {
    lua_State *const thread = calls->thread;
    UpVal **link = &thread->openupval;
    for (uint32_t i = 0; i < calls->num_open; i++) {
        ups[i]->v = thread->stack + calls->open[i];
        ups[i]->u.open.next = NULL, ups[i]->u.open.touched = 1;
        *link = ups[i], link = &ups[i]->u.open.next;
    }
    if (!calls->num_open) return;
    thread->twups = G(load->L)->twups;
    G(load->L)->twups = thread;
}

static void lua_load_thread(luaLoader_t *load, lua_State *thread) {
    lua_State *const L = load->L;
    int const top = lua_gettop(L);
    luaCalls_t calls = { .thread = thread };
    UpVal **ups;
    LUATHREAD const state = (LUATHREAD)lua_load_number(load, LUA_THREAD_FAILED, "a coroutine");
    if (state == LUA_THREAD_FAILED) { thread->status = LUA_ERRRUN; return; }
    if (lua_load_number(load, 1, "a coroutine")) thread->basehookcount = 1;
    thread->hookcount = (int)lua_load_number(load, (uint64_t)(thread->basehookcount > 0 ? thread->basehookcount : 1),
                                             "a coroutine");
    uint32_t const size = (uint32_t)lua_load_number(load, LUAI_MAXSTACK - LUA_MINSTACK, "a coroutine");
    if (!size || size - 1 > lua_bytes_left(load->in)) lua_load_damaged(load, "a coroutine");
    if (size + EXTRA_STACK + LUA_MINSTACK > (uint32_t)thread->stacksize)
        luaD_reallocstack(thread, (int)size + EXTRA_STACK + LUA_MINSTACK);
    for (uint32_t i = 1; i < size; i++, thread->top++) lua_load_value(load, thread->top);
    thread->base_ci.top = thread->top + LUA_MINSTACK;
    if (state == LUA_THREAD_READY) return;
    lua_load_calls(load, &calls, &ups);
    char const *const error = lua_image_calls(&calls);
    if (error) lua_load_damaged(load, error);
    lua_load_frames(load, &calls);
    lua_load_open(load, &calls, ups);
    lua_settop(L, top);
}

/* =========================================================================
 * The whole
 * ========================================================================= */

static void lua_load_handle(luaLoader_t *load, Udata *handle) {
    lua_State *const L = load->L;
    setuvalue(L, L->top, handle);
    L->top++;
    load->host->LoadHandle(load->host->context, load->in, L);
    lua_pop(L, 1);
}

static void lua_load_contents(luaLoader_t *load) {
    void **const *const objects = load->objects;
    load->waiting = lua_load_memory(load, load->count[LUA_KIND_UPVALUE], 1);
    for (uint32_t i = 0; i < load->count[LUA_KIND_TABLE]; i++) lua_load_table(load, objects[LUA_KIND_TABLE][i]);
    for (uint32_t i = 0; i < load->count[LUA_KIND_NATIVE]; i++) lua_load_native(load, objects[LUA_KIND_NATIVE][i]);
    for (uint32_t i = 0; i < load->count[LUA_KIND_CLOSURE]; i++) lua_load_closure(load, objects[LUA_KIND_CLOSURE][i]);
    for (uint32_t i = 0; i < load->count[LUA_KIND_HANDLE]; i++) lua_load_handle(load, objects[LUA_KIND_HANDLE][i]);
    for (uint32_t i = 1; i < load->count[LUA_KIND_THREAD]; i++) lua_load_thread(load, objects[LUA_KIND_THREAD][i]);
    lua_load_upvalues(load);
}

/* Objects with a finalizer are in a list of their own, newest first. */
static void lua_load_finalized(luaLoader_t *load) {
    global_State *const g = G(load->L);
    uint32_t const count = lua_load_count(load, "a count");
    GCObject **const list = lua_load_memory(load, count, sizeof(*list));
    for (uint32_t i = 0; i < count; i++) {
        bool const table = lua_load_number(load, 1, "a finalizer") != 0;
        list[i] = lua_load_object(load, table ? LUA_KIND_TABLE : LUA_KIND_HANDLE);
        if (tofinalize(list[i])) lua_load_damaged(load, "a finalizer");
        l_setbit(list[i]->marked, FINALIZEDBIT);
    }
    for (GCObject **link = &g->allgc; *link;) {
        if (tofinalize(*link)) *link = (*link)->next;
        else link = &(*link)->next;
    }
    for (uint32_t i = count; i--;) list[i]->next = g->finobj, g->finobj = list[i];
}

static void lua_load_roots(luaLoader_t *load) {
    lua_State *const L = load->L;
    uint32_t const count = lua_load_count(load, "a count");
    lua_createtable(L, (int)count, 0);
    for (uint32_t i = 0; i < count; i++) lua_load_value(load, hvalue(L->top - 1)->array + i);
}

void lua_image_read(lua_State *L, luaImageHost_t const *host, luaBytes_t *in) {
    global_State *const g = G(L);
    luaLoader_t load = { .L = L, .host = host, .in = in };
    int const bottom = lua_gettop(L);
    TValue globals;
    luaC_fullgc(L, 0);
    /* Until all is in place no collection may look at it, not even the one an allocation that fails would ask for:
     * without a version the library takes its state for one that is still being made. */
    g->gcrunning = 0;
    g->version = NULL;
    if (lua_get_number(in) != BZ_LUA_IMAGE_MAGIC || lua_get_number(in) != BZ_LUA_IMAGE_VERSION)
        lua_load_damaged(&load, "its start");
    lua_load_names(&load);
    lua_load_strings(&load);
    lua_load_chunks(&load);
    lua_load_shells(&load);
    lua_load_contents(&load);
    lua_load_finalized(&load);
    sethvalue(L, &globals, lua_load_object(&load, LUA_KIND_TABLE));
    uint32_t const strings = (uint32_t)lua_load_number(&load, load.count[LUA_KIND_TABLE], "a metatable");
    lua_load_roots(&load);
    int const running = (int)lua_load_number(&load, 1, "the collector");
    int const pause = (int)lua_load_signed(&load, 0, INT_MAX, "the collector");
    int const step = (int)lua_load_signed(&load, 40, INT_MAX, "the collector"); // the least lua_gc takes
    uint32_t const serial = (uint32_t)lua_load_number(&load, UINT32_MAX, "a serial");
    luaH_setint(L, hvalue(&g->l_registry), LUA_RIDX_GLOBALS, &globals);
    g->mt[LUA_TSTRING] = strings ? load.objects[LUA_KIND_TABLE][strings - 1] : NULL;
    lua_replace(L, bottom + 1);
    lua_settop(L, bottom + 1);
    ((luaMemory_t *)g->ud)->serial = serial;
    g->version = lua_version(NULL);
    g->gcpause = pause, g->gcstepmul = step;
    luaE_setdebt(g, -(l_mem)gettotalbytes(g)); /* the next collection when it has doubled, as after a full one */
    g->gcrunning = (lu_byte)running;
}

void lua_image_discard(lua_State *L, luaImageHost_t const *host) {
    global_State *const g = G(L);
    GCObject **const lists[] = { &g->finobj, &g->tobefnz };
    for (int i = 0; i < 2; i++) {
        while (*lists[i]) {
            GCObject *const object = *lists[i];
            *lists[i] = object->next;
            object->next = g->allgc, g->allgc = object;
            resetbit(object->marked, FINALIZEDBIT);
        }
    }
    for (GCObject *object = g->allgc; object; object = object->next)
        if (object->tt == LUA_TUSERDATA && gco2u(object)->metatable && gco2u(object)->len == host->handle_size)
            host->DropHandle(host->context, getudatamem(gco2u(object)));
}
