#include "hud_local.h"
#include "replay_console.h"
#include "script_console.h"

void UI_WritePlayerConsole(edict_t *ent, int32_t food_used, int32_t food_cap) {
    UI_WriteStart(LAYER_CONSOLE);
    UI_WriteConsoleBackdrop(ent->client, food_used, food_cap);
    if (UI_ConsoleShows(ent->client, CONSOLE_PART_MINIMAP)) UI_WriteMinimapFrame();
    UI_WriteEnd(ent);
}

/* A computer has no ClientBegin. Seed its replay even when the economy cache is already current. */
void G_RecordPlayer(edict_t *ent, bool recorded) {
    gameClient_t *client = ent->client;
    G_FowRecordPlayer(ent, recorded);
    if (recorded && client->ps.number < MAX_PLAYERS)
        UI_WritePlayerConsole(ent, client->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED], G_GetEffectiveFoodCap(client));
}
