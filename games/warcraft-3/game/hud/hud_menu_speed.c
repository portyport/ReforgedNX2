/*
 * hud_menu_speed.c — the Esc menu's Game Speed slider (docs/gameplay-and-sound-options.md#game-speed, issue #705).
 *
 * Measured in 1.29.2 (2026-12-13): in a single-player game the slider changes the game's speed, Fast to Slow taking it
 * from 10 game seconds in 10.2 real ones to 6 in 10.3; under MAP_LOCK_SPEED it still moves but the speed stays, and
 * the page shows the game's speed when it opens again. The slider is a command slider
 * (UI_WINDOW_COMMAND_SLIDER_PREFIX): the client moves it and sends wc3_game_speed with the stop it rests on, and the
 * game decides.
 */
#include "hud_local.h"

/* GameSpeedSlider's SliderMinValue 0 to SliderMaxValue 2 in steps of 1, as travel:speed stops (g_game_speed.c 0..2) */
#define WC3_GAME_SPEED_SLIDER_STOPS "0:0 0.5:1 1:2"

/* The value text beside the slider, per speed: GlobalStrings' names, as the lobby's Game Speed row shows them. */
static cstring_t const game_speed_names[] = { "SLOW", "NORMAL", "FAST" };

/* BZ_COMPAT_GUESS: only a single-player game was measured, where the slider works. A LAN game's speed is the host's
 * lobby choice for every player, so the slider stays disabled there, as it was in every game before (#705). */
static bool G_GameSpeedMenuAllowed(void) { return G_IsSinglePlayer(); }

/* The slider and its value as the Gameplay page is written: the game's own speed, live only where it may change. */
void UI_ShowGameMenuGameSpeed(EscMenuOptionsPanel_t *o) {
    bool const live = G_GameSpeedMenuAllowed();
    if (!o->GameSpeedSlider) return;
    o->GameSpeedSlider->Slider.InitialValue = (float)level.setup.speed;
    UI_SetOnClick(o->GameSpeedSlider, "%s", live ? UI_WINDOW_COMMAND_SLIDER_PREFIX "wc3_game_speed "
                                                   WC3_GAME_SPEED_SLIDER_STOPS : "");
    UI_SetEnabled(o->GameSpeedSlider, live);
    if (o->GameSpeedValue)
        UI_SetText(o->GameSpeedValue, "%s", UI_GetString(game_speed_names[MIN(level.setup.speed, 2u)]));
}

/* wc3_game_speed <0..2> from the slider: a change the game accepts writes the page again, so it reads the new speed;
 * one it refuses (MAP_LOCK_SPEED) leaves the slider where the player put it, as 1.29.2's does. */
void CMD_GameSpeed(edict_t *clent, uint32_t argc, cstring_t argv[]) {
    uint32_t const old = level.setup.speed;
    char *end;
    unsigned long speed;
    if (!clent || !clent->client || argc != 2 || !G_GameSpeedMenuAllowed()) return;
    speed = strtoul(argv[1], &end, 10);
    if (end == argv[1] || *end) return;
    G_SetGameSpeed((uint32_t)MIN(speed, 2ul), true);
    if (level.setup.speed != old) UI_ShowGameMenuOptionsGameplay(clent);
}
