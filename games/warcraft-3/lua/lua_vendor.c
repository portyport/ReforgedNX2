/* lua_vendor.c: the Lua 5.3.6 library as one unit of its own, compiled apart from the files beside it (game.mk). The
 * vendored sources stay unchanged. Between them, macros take every address out of what a script can observe: the
 * string seed, the hash of tables, functions and userdata used as keys, and the identity tostring prints. Two runs
 * with the same input then walk `pairs` in the same order, which replays and network games need.
 *
 * The files keep the library's own layers. io, os, package, debug and bit32 are not vendored (vendor/lua/README.md). */

#define LUA_COMPAT_MATHLIB /* math.pow and its like, as the 5.3 makefile builds the library by default */

#include "vendor/lua/lprefix.h"

#include <stddef.h>
#include <stdint.h>

#include "vendor/lua/lua.h"
#include "vendor/lua/lauxlib.h"
#include "vendor/lua/lualib.h"
#include "vendor/lua/lobject.h"
#include "vendor/lua/lstate.h"
#include "vendor/lua/lstring.h"

#include "lua_image.h"
#include "lua_memory.h"

/* A thread's header sits inside its block, after the space LUA_EXTRASPACE leaves; every other object starts one. */
static unsigned int lua_object_serial(GCObject const *object) {
    if (!object) return 0;
    char const *const at = (char const *)object;
    return lua_block_serial(object->tt == LUA_TTHREAD ? at - LUA_EXTRASPACE : at);
}

/* Light C functions and light userdata have no block. They share one bucket, and hardly any script uses one as a key. */
#undef point2uint
#define point2uint(p) _Generic((p), GCObject *: lua_object_serial((GCObject const *)(void const *)(p)), default: 0u)

#include "vendor/lua/lzio.c"
#include "vendor/lua/lctype.c"
#include "vendor/lua/lopcodes.c"
#include "vendor/lua/lmem.c"
#include "vendor/lua/lobject.c"
#include "vendor/lua/ltm.c"
#include "vendor/lua/lfunc.c"
#include "vendor/lua/lstring.c"
#include "vendor/lua/ltable.c"

/* makeseed mixes the time with four addresses; it is the only caller of luaS_hash in lstate.c. */
#define luai_makeseed() 0u
#define luaS_hash(text, length, seed) ((void)(text), (void)(seed), 0x57AFF3EDu) // any constant; seed of string hashes
#include "vendor/lua/lstate.c"
#undef luaS_hash

#include "vendor/lua/lgc.c"
#include "vendor/lua/ldebug.c"
#define strcoll strcmp /* `<` on strings: the same order whatever locale the machine runs */
#include "vendor/lua/lvm.c"
#undef strcoll
#include "vendor/lua/ldo.c"
#include "vendor/lua/llex.c"
#include "vendor/lua/lcode.c"
#include "vendor/lua/lparser.c"
#include "vendor/lua/lundump.c"
#include "vendor/lua/lapi.c"

/* string.dump: the dumper is not vendored, and `load` takes no binary chunk that it could feed. */
int luaU_dump(lua_State *L, Proto const *f, lua_Writer w, void *data, int strip) {
    (void)L, (void)f, (void)w, (void)data, (void)strip;
    return 1; /* str_dump reports "unable to dump given function" */
}

/* What tostring shows for a value without a name of its own: `table: 0x2a0`. */
static void const *lua_printed_identity(lua_State *L, int index) {
    TValue const *const value = index2addr(L, index);
    return (void const *)(uintptr_t)(iscollectable(value) ? lua_object_serial(gcvalue(value)) * 16u : 0u);
}
#define lua_topointer(L, index) lua_printed_identity(L, index)

#include "vendor/lua/lauxlib.c"
#include "vendor/lua/lbaselib.c"
#include "vendor/lua/lcorolib.c"
#include "vendor/lua/lstrlib.c"
#define l_randomizePivot() 0u /* table.sort: the clock chose the pivot, and with it the order of equal elements */
#include "vendor/lua/ltablib.c"
#include "vendor/lua/lmathlib.c"
#include "vendor/lua/lutf8lib.c"

/* =========================================================================
 * For the saves (lua_image_local.h)
 * ========================================================================= */

lua_CFunction const lua_vendor_pcall = luaB_pcall, lua_vendor_xpcall = luaB_xpcall;
lua_KFunction const lua_vendor_finishpcall = finishpcall;
luaNamed_t const lua_vendor_library[] = {
    { "ipairs.next", ipairsaux, LUA_FORM_LIGHT },
    { "gmatch.next", gmatch_aux, LUA_FORM_GMATCH },
    { "coroutine.wrapped", luaB_auxwrap, LUA_FORM_THREAD },
};
uint32_t const lua_vendor_library_count = sizeof(lua_vendor_library) / sizeof(*lua_vendor_library);

uint32_t lua_vendor_position(Table const *table, TValue const *key) {
    return (uint32_t)(mainposition(table, key) - table->node);
}

void lua_vendor_gmatch(void const *state, size_t *at, size_t *last) {
    GMatchState const *const gmatch_state = state;
    *at = (size_t)(gmatch_state->src - gmatch_state->ms.src_init);
    *last = gmatch_state->lastmatch ? (size_t)(gmatch_state->lastmatch - gmatch_state->ms.src_init) + 1 : 0;
}

void lua_vendor_newgmatch(lua_State *L, size_t at, size_t last) {
    size_t text_length, pattern_length;
    char const *const text = lua_tolstring(L, -2, &text_length), *const pattern = lua_tolstring(L, -1, &pattern_length);
    if (at > text_length || last > text_length + 1) luaL_error(L, "damaged");
    GMatchState *const gmatch_state = lua_newuserdata(L, sizeof(*gmatch_state));
    memset(gmatch_state, 0, sizeof(*gmatch_state));
    prepstate(&gmatch_state->ms, L, text, text_length, pattern, pattern_length);
    gmatch_state->src = text + at, gmatch_state->p = pattern;
    gmatch_state->lastmatch = last ? text + last - 1 : NULL;
}
