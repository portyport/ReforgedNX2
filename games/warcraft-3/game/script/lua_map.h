#ifndef lua_map_h
#define lua_map_h

/* lua_map.h: maps whose script is war3map.lua (lua_map.c). */

#include "game/g_local.h"

/* Run Blizzard.j and the map's script as Lua on level.vm, which has common.j. False when the script failed. */
bool G_LoadLuaMapScript(cstring_t source, mapLoadYield_t yield);
/* jassHost_t.LocalLane */
uint32_t G_LuaLocalLane(void);
/* Tell the players why the map's script could not be saved, when that is what a save failed at. */
void G_ShowLuaSaveError(void);

#endif /* lua_map_h */
