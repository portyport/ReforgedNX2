#ifndef jass_lua_h
#define jass_lua_h

/* jass_lua.h: a map script in Lua (war3map.lua) on a JASS VM's natives, for the game. docs/nx/lua.md describes it. */

#include "jass/jass_api.h"

/* Give a VM that has run common.j (and the declarations beside it) a Lua state: its natives and constants become Lua
 * globals. From then on the functions the engine and ExecuteFunc name are the Lua script's. False without memory. */
bool jass_openlua(jass_t *j);
bool jass_islua(jass_t *j);

/* Run a JASS file (Blizzard.j) as Lua, so that the map can read, replace and sleep in its functions. With `missing`
 * only what the natives and the scripts before it do not declare. False, with a runtime error, when it failed. */
bool jass_lua_dojassfile(jass_t *j, cstring_t file_name, bool missing);
bool jass_lua_dojass(jass_t *j, cstring_t source, cstring_t name, bool missing);

/* Run Lua text; `name` stands in its error messages. False, with a runtime error, when it failed. */
bool jass_lua_dobuffer(jass_t *j, cstring_t source, cstring_t name);

/* Why the last save or load of the script's state failed, NULL when it did not. */
cstring_t jass_lua_saveerror(jass_t *j);

/* Tests: how many instructions one callback gets (BZ_LUA_SLICE_LIMIT). */
void jass_lua_setlimit(jass_t *j, uint64_t instructions);

/* Bytes the script holds now, for the tests and the log. */
size_t jass_lua_memory(jass_t *j);

#endif /* jass_lua_h */
