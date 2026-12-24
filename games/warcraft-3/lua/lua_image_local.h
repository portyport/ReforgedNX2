#ifndef lua_image_local_h
#define lua_image_local_h

/* lua_image_local.h: what lua_image*.c share: the library's internals and the numbers objects have in an image. */

#include "vendor/lua/lprefix.h"

#include <limits.h>
#include <stdio.h>

#include "vendor/lua/lua.h"
#include "vendor/lua/lauxlib.h"
#include "vendor/lua/lobject.h"
#include "vendor/lua/lstate.h"
#include "vendor/lua/lopcodes.h"
#include "vendor/lua/lfunc.h"
#include "vendor/lua/lstring.h"
#include "vendor/lua/ltable.h"
#include "vendor/lua/lmem.h"
#include "vendor/lua/lgc.h"
#include "vendor/lua/ldo.h"

#include "lua_image.h"
#include "lua_memory.h"

#define BZ_LUA_IMAGE_MAGIC 0x4155494Cu // "LIUA" as bytes; the start of an image
#define BZ_LUA_IMAGE_VERSION 1u        // format version; a save's own version changes with it
#define BZ_LUA_CHUNK_TAGS 2            // constants lua_image_tag adds to each function: its source and its number

/* Objects have numbers from 0 within their kind. */
typedef enum {
    LUA_KIND_STRING,
    LUA_KIND_CHUNK, /* what was compiled at once; the key is its source */
    LUA_KIND_TABLE,
    LUA_KIND_THREAD, /* 0: the main one */
    LUA_KIND_HANDLE,
    LUA_KIND_CLOSURE,
    LUA_KIND_NATIVE, /* closures of C functions */
    LUA_KIND_UPVALUE,
    LUA_KINDS
} LUAKIND;

/* How a value is written: this byte, then a number, eight bytes of a float, or nothing. */
typedef enum {
    LUA_VALUE_NIL,
    LUA_VALUE_FALSE,
    LUA_VALUE_TRUE,
    LUA_VALUE_INTEGER,
    LUA_VALUE_FLOAT,
    LUA_VALUE_FUNCTION, /* a plain C function, by its place in the image's list of names */
    LUA_VALUE_DEAD,     /* only as a key: what a cleared table entry was, which nothing can name any more */
    LUA_VALUE_OBJECT,   /* + LUAKIND */
    LUA_VALUES = LUA_VALUE_OBJECT + LUA_KINDS
} LUAVALUE;

/* What a coroutine is doing. One that failed keeps nothing but that. */
typedef enum { LUA_THREAD_READY, LUA_THREAD_WAITING, LUA_THREAD_FAILED } LUATHREAD;

typedef enum {
    LUA_FRAME_SCRIPT,
    LUA_FRAME_PCALL,
    LUA_FRAME_XPCALL,
    LUA_FRAME_LEAF, /* the C function that made the coroutine wait; always the last */
} LUAFRAME;

/* One call of a waiting coroutine. Places count from the bottom of its stack. Only the first five are saved; the
 * others follow from them, and lua_image_frames refuses frames that do not fit each other. */
typedef struct {
    uint32_t func;
    uint32_t base;    /* of a script function's registers */
    uint32_t pc;      /* the next instruction */
    uint8_t kind;     /* LUAFRAME */
    uint8_t flags;    /* CIST_TAIL, CIST_LEQ */
    uint32_t top;     /* one past the last place it may use */
    int32_t results;  /* how many its caller takes, -1: all */
    uint32_t handler; /* the error handler while it runs, 0: none */
} luaFrame_t;

/* The calls of one coroutine and the places its open upvalues are at, highest first. */
typedef struct {
    lua_State *thread;
    luaFrame_t *frames;
    uint32_t num_frames;
    uint32_t *open;
    uint32_t num_open;
} luaCalls_t;

/* Why these calls cannot go on, or NULL when they can; fills in what follows from the saved part. The stack must have
 * its values. Whatever it lets through, the interpreter can run without leaving the state's memory. */
char const *lua_image_calls(luaCalls_t *calls);

/* A loaded function's source and number, which lua_image_tag gave it. */
static inline TValue const *lua_proto_source(Proto const *p) { return p->k + p->sizek - BZ_LUA_CHUNK_TAGS; }
static inline uint32_t lua_proto_number(Proto const *p) { return (uint32_t)ivalue(p->k + p->sizek - 1); }

static inline luaBlock_t *lua_object_block(GCObject *object) {
    char *const at = (char *)object;
    return (luaBlock_t *)(void *)(object->tt == LUA_TTHREAD ? at - LUA_EXTRASPACE : at) - 1;
}

/* lua_vendor.c: what the library keeps to its own files. */
extern lua_CFunction const lua_vendor_pcall, lua_vendor_xpcall;
extern lua_KFunction const lua_vendor_finishpcall; /* what both go on with after a wait */
uint32_t lua_vendor_position(Table const *table, TValue const *key); /* the node a key belongs in */
void lua_vendor_gmatch(void const *state, size_t *at, size_t *last); /* where string.gmatch is; last + 1, or 0 */
/* The state string.gmatch has for the text and pattern on top of the stack, pushed after them. */
void lua_vendor_newgmatch(lua_State *L, size_t at, size_t last);

#endif /* lua_image_local_h */
