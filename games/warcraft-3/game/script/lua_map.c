/* lua_map.c: maps whose script is war3map.lua. The game's side of the bridge in games/warcraft-3/lua: which scripts a
 * Lua map gets, whose GetLocalPlayer() it sees, and what the player hears when it cannot be saved (docs/nx/lua.md). */

#include "game/g_local.h"
#include "script/lua_map.h"
#include "jass/jass.h"
#include "lua/jass_lua.h"

#define BZ_LUA_SAVE_NOTE_SECONDS 10.0f // seconds; how long the reason for a missing save stays on screen

/* Retail's Lua has the natives that common.ai declares as well (stock maps call UnitAlive), but not its functions. */
static void G_DeclareAiNatives(void) {
    static cstring_t const word = "native ";
    uint32_t size = 0;
    string_t const data = Game_ReadFile("Scripts\\common.ai", &size);
    if (!data) return;
    string_t const kept = gi.MemAlloc((long)size + 2);
    uint32_t length = 0;
    for (uint32_t start = 0, end; start < size; start = end) {
        for (end = start; end < size && data[end] != '\n';) end++;
        end = MIN(end + 1, size);
        if (end - start <= strlen(word) || strncmp(data + start, word, strlen(word))) continue;
        memcpy(kept + length, data + start, end - start);
        length += end - start;
    }
    kept[length] = '\n';
    kept[length + 1] = '\0';
    if (!jass_dobuffer(level.vm, kept)) fprintf(stderr, "WC3: the natives of Scripts\\common.ai did not load\n");
    gi.MemFree(kept);
    gi.MemFree(data);
}

/* Blizzard.j becomes Lua too: maps replace and wait in its functions. Those scripts have run when this returns. */
bool G_LoadLuaMapScript(cstring_t source, mapLoadYield_t yield) {
    G_DeclareAiNatives();
    if (!jass_openlua(level.vm)) {
        fprintf(stderr, "WC3: no memory for the map's Lua script\n");
        return false;
    }
    if (!jass_lua_dojassfile(level.vm, "Scripts\\Blizzard.j", false))
        fprintf(stderr, "WC3: Scripts\\Blizzard.j did not load for the map's Lua script\n");
    if (!jass_lua_dojassfile(level.vm, "Scripts\\ReforgedBlizzard.j", true))
        fprintf(stderr, "WC3: Scripts\\ReforgedBlizzard.j (share) did not load for the map's Lua script\n");
    yield();
    return jass_lua_dobuffer(level.vm, source, "war3map.lua");
}

/* Retail runs a Lua script on every machine, each with its own GetLocalPlayer(). This one runs once and has one value
 * where a JASS script has one per player: the first human's, which is right in a game with one. */
uint32_t G_LuaLocalLane(void) {
    uint32_t human = MAX_PLAYERS;
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *const client = game.clients + i;
        mapPlayer_t const *const player = client->mapplayer;
        if (!player || !player->used || player->playerType != kPlayerTypeHuman) continue;
        if (client->connected) return client->ps.number;
        human = MIN(human, client->ps.number);
    }
    return human < MAX_PLAYERS ? human : 0;
}

/* A script can be in a state that no save has a form for (docs/nx/lua.md). The player hears why there is no save. */
void G_ShowLuaSaveError(void) {
    cstring_t const reason = level.vm ? jass_lua_saveerror(level.vm) : NULL;
    char text[320]; // bytes; the sentence around BZ_LUA_SAVE_ERROR
    if (!reason) return;
    snprintf(text, sizeof(text), "The game was not saved. The map's script: %s.", reason);
    fprintf(stderr, "WC3 SaveGame: %s\n", text);
    FOR_LOOP(i, game.max_clients) {
        edict_t *const ent = g_edicts + i;
        if (ent->client && ent->client->connected) UI_ShowText(ent, &(vec2_t){ 0, 0 }, text, BZ_LUA_SAVE_NOTE_SECONDS);
    }
}
