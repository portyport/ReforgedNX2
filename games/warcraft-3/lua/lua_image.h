#ifndef lua_image_h
#define lua_image_h

/* lua_image.h: everything a Lua state holds as bytes, and a new state built from them. lua_image*.c know the library's
 * own structures and nothing of the game, and are compiled apart from the bridge as the library is (game.mk);
 * lua_save.c knows the game and only these functions. docs/nx/lua.md describes what a save has. */

#include "lua_bytes.h"
#include "vendor/lua/lua.h"

#define BZ_LUA_NAMED_SIZE 32 // bytes; the longest name of a library function is "coroutine.isyieldable"

/* What the closure of a C function holds, which a load checks: the function itself trusts it. */
typedef enum {
    LUA_FORM_LIGHT,  /* nothing: a plain function */
    LUA_FORM_VALUE,  /* one value of any kind */
    LUA_FORM_THREAD, /* one coroutine (coroutine.wrap) */
    LUA_FORM_GMATCH, /* two strings and the state of string.gmatch */
    LUA_FORM_NATIVE, /* a native, by the host's number */
} LUAFORM;

/* A C function a script can hold. Its name stands for it in a save, never its address. */
typedef struct {
    char name[BZ_LUA_NAMED_SIZE];
    lua_CFunction call;
    LUAFORM form;
} luaNamed_t;

/* The host's part. Those of the loading side raise a Lua error when the bytes make no sense. */
typedef struct {
    void *context;
    luaNamed_t const *library;
    uint32_t num_library;
    size_t handle_size;   /* bytes of the one kind of userdata a script can hold */
    int handle_metatable; /* its metatable, in the registry */
    bool (*SaveHandle)(void *context, luaBytes_t *out, void *handle);
    void (*LoadHandle)(void *context, luaBytes_t *in, lua_State *L); /* the empty userdata is on top of the stack */
    void (*DropHandle)(void *context, void *handle);                 /* give back what LoadHandle took */
    uint32_t (*NativeNumber)(void *context, void const *native);
    void *(*NativeByNumber)(void *context, uint32_t number); /* NULL: none */
    /* The text of a script the host ran, by its number, and the name it was compiled under. */
    char const *(*Source)(void *context, uint32_t number, size_t *length, char const **name);
} luaImageHost_t;

typedef struct luaImage luaImage_t;

/* Saving. Nothing here allocates in the script's state or runs any of it: a game goes on after a save as if there had
 * been none. NULL without memory. */
luaImage_t *lua_image_open(lua_State *L, luaImageHost_t const *host);
uint32_t lua_image_root(luaImage_t *image, lua_State *L); /* takes the value on top of L's stack; its number from 1 */
bool lua_image_write(luaImage_t *image, luaBytes_t *out);
char const *lua_image_error(luaImage_t const *image); /* why it cannot be saved */
void lua_image_close(luaImage_t *image);

/* Loading, in a protected call of a state that has run no script. Pushes a table with the roots. */
void lua_image_read(lua_State *L, luaImageHost_t const *host, luaBytes_t *in);
/* Before lua_close of a state whose load failed: its finalizers do not run, its handles are given back. */
void lua_image_discard(lua_State *L, luaImageHost_t const *host);

/* Takes a source from the top of the stack, above a chunk just compiled, and has every function in it remember it: a
 * number of the host's or, for text the script loaded, a table { text, name }, which lives as long as they do. */
void lua_image_tag(lua_State *L);

/* lua_vendor.c: the library's functions that no table of it names. */
extern luaNamed_t const lua_vendor_library[];
extern uint32_t const lua_vendor_library_count;

#endif /* lua_image_h */
