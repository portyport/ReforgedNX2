/*
 * hud_game_timer.c — the optional elapsed-game timer under the day/night clock (issue #564). 1.29.2 has none;
 * Reforged 2.0 added one, toggled in Options or with "/time" (docs/games/warcraft-3/time-of-day.md#game-timer).
 *
 * Each player's own choice, on until they turn it off: the Options row's cl_game_timer, which the client tells the
 * game as "userinfo cl_game_timer <0|1>" before begin and at each change (CVAR_USERINFO), or "/time" typed into chat,
 * which flips it for this game. The console carries one text frame for a player who has it on, and
 * the player's UI_PLAYERSTAT_GAME_CLOCK holds the elapsed seconds, so the layout is written once and the snapshots
 * move the value. The seconds are the simulation frames run (level.framenum, which the save keeps): they follow the
 * game speed, stand still while the game is paused and come back with a loaded game.
 */
#include "hud_local.h"
#include "hud_window_state.h"
#include "player/ally_plans.h"
#include "player/quick_cast.h"

#define GAME_TIMER_CVAR "cl_game_timer" // the client's Options checkbox (common/options_controls.h) the timer follows
#define GAME_TIMER_HEIGHT 0.012f // FDF units; one line of the resource bar's font, right under the clock's listener

static uint32_t game_timer_clients; /* bit per game.clients index: the player shows the timer. A preference, never
                                     * saved: the client sends it again before each begin */

_Static_assert(MAX_CLIENTS <= 32, "game_timer_clients holds one bit per client");

static bool UI_GameTimerOn(gameClient_t const *client) {
    return client && client >= game.clients && game_timer_clients & (1u << (uint32_t)(client - game.clients));
}

/* The console is written again on the next resource-bar refresh (G_RefreshResourceBar), with or without the timer. */
static void UI_SetGameTimer(edict_t *ent, bool on) {
    uint32_t const bit = 1u << (uint32_t)(ent->client - game.clients);
    if (!!(game_timer_clients & bit) == on) return;
    game_timer_clients ^= bit;
    ent->client->resourcebar.gold = -1;
}

/* "userinfo <cvar> <value>": a preference of the player's own the client sends (CVAR_USERINFO). */
void G_UserinfoCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc < 3) return;
    if (!strcmp(argv[1], GAME_TIMER_CVAR)) UI_SetGameTimer(ent, atoi(argv[2]) != 0);
    else if (!strcmp(argv[1], "cl_subtitles")) {
        uint32_t const player = ent->client->ps.number;
        if (player >= MAX_CLIENTS) return;
        hud.subtitles[player].hidden = !atoi(argv[2]);
    } else if (!strcmp(argv[1], "cl_mine_workers")) G_SetMineWorkers(ent, atoi(argv[2]) != 0); /* hud_mine_workers.c */
    else if (!strcmp(argv[1], "cl_quick_cast")) G_SetQuickCast(ent, atoi(argv[2]) != 0); /* player/g_quick_cast.c */
    else if (!G_SetPlayerOption(ent, argv[1], atoi(argv[2])) && /* hud_player_options.c */
             !G_SetPlanOption(ent, argv[1], atoi(argv[2]) != 0)) /* player/g_ally_plans.c */
        fprintf(stderr, "userinfo: player %u sent %s, which the game does not use\n", (unsigned)ent->client->ps.number, argv[1]);
}

/* "/time" flips the timer for the player who typed it, for this game; the line reaches no one. The Options row stays
 * what each game starts with. */
bool UI_ChatGameTimer(edict_t *ent, cstring_t text) {
    if (!ent || !ent->client || strcasecmp(text, "/time")) return false;
    UI_SetGameTimer(ent, !UI_GameTimerOn(ent->client));
    return true;
}

/* Each frame: the elapsed seconds for every player who shows the timer, 0 (no snapshot traffic) for the rest. */
void UI_UpdateGameTimers(void) {
    uint32_t const seconds = (uint32_t)((uint64_t)level.framenum * FRAMETIME / 1000);
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS))
        game.clients[i].ps.stats[UI_PLAYERSTAT_GAME_CLOCK] = game_timer_clients & (1u << i) ? seconds : 0;
}

/* The h:mm:ss text, centred under the clock in the resource bar's font and shadow, where the player already looks for
 * the time (game-design interface: a non-diegetic overlay kept beside the information of the same kind). Not while a
 * window is open: the Game Menu's art is see-through, and the time stood in the middle of an Options page's title.
 * UI_HudBlockedChanged sends the console again as one opens or closes. */
void UI_WriteGameTimer(gameClient_t const *client, uint32_t parent) {
    frameDef_t const *font = hud.res.ResourceBarGoldText;
    uiFrame_t frame = { .flags.type = FT_TEXT, .color = COLOR32_WHITE, .stat = UI_STAT_GAME_CLOCK_TEXT };
    uiLabel_t label = { .textalignx = FONT_JUSTIFYCENTER, .textaligny = FONT_JUSTIFYTOP };

    if (!UI_GameTimerOn(client) || UI_HudBlocked(client) || !parent) return;
    if (!font) {
        fprintf(stderr, "WC3 HUD: no ResourceBarGoldText to take the game timer's font from\n");
        return;
    }
    label.font = UI_LiveFont(font->Font.Index);
    label.shadowx = (int16_t)(font->Font.ShadowOffset.x * UI_FRAMEPOINT_SCALE);
    label.shadowy = (int16_t)(font->Font.ShadowOffset.y * UI_FRAMEPOINT_SCALE);
    label.shadow = font->Font.ShadowColor;
    UI_SetFrameRect(&frame, TIME_OF_DAY_HOVER_X, TIME_OF_DAY_HOVER_Y + TIME_OF_DAY_HOVER_H, TIME_OF_DAY_HOVER_W, GAME_TIMER_HEIGHT);
    frame.points.x[FPP_MIN].relativeTo = frame.points.y[FPP_MIN].relativeTo = UI_PARENT;
    UI_WriteProxyFrameToParent(&frame, &label, sizeof(label), parent);
}
