/*
 * g_game_speed.c — Warcraft III game speed (Slow 0.6x, Normal 0.8x, Fast 1.0x) and CS_TICK_MSEC publication.
 *
 * Retail 1.29.2 (Warcraft III.exe 0x4a8790, 0x4c2450, 0x5ae760, table 0x10dc4fc / 5.0f) exposes three active
 * speeds matching the 0..2 lobby/options sliders: 0 = 3/5 (0.6x Slow), 1 = 4/5 (0.8x Normal), 2 = 5/5 (1.0x Fast).
 * SetGameSpeed ignores changes while MAP_LOCK_SPEED (0x4000) is set and clamps values >= 2 to 2. The game publishes
 * the resulting real-time tick interval in CS_TICK_MSEC so the server scheduler and client interpolation scale
 * immediately while simulation ticks remain FRAMETIME (100 ms) of game time.
 */
#include "g_local.h"

#define WC3_GAME_SPEED_MAX 2u // speed index; retail 1.29.2 clamps SetGameSpeed to 0..2 (0x4c2450)

static uint32_t const wc3_speed_tick_msec[WC3_GAME_SPEED_MAX + 1] = {
    167u, // ms; speed 0 (Slow / MAP_SPEED_SLOWEST): 3/5 = 0.6x -> round(100 * 5 / 3)
    125u, // ms; speed 1 (Normal / MAP_SPEED_SLOW): 4/5 = 0.8x -> 100 * 5 / 4
    100u, // ms; speed 2 (Fast / MAP_SPEED_NORMAL+): 5/5 = 1.0x -> 100 * 5 / 5
};

uint32_t G_GameSpeedTickMsec(uint32_t speed) {
    return wc3_speed_tick_msec[MIN(speed, WC3_GAME_SPEED_MAX)];
}

/* Publish the real-time milliseconds between ticks through the generic CS_TICK_MSEC configstring. */
void G_GameSpeedPublish(void) {
    char value[16];
    snprintf(value, sizeof(value), "%u", (unsigned)G_GameSpeedTickMsec(level.setup.speed));
    gi.configstring(CS_TICK_MSEC, value);
}

/* Apply a speed change immediately; respect_lock enforces MAP_LOCK_SPEED for JASS SetGameSpeed. */
void G_SetGameSpeed(uint32_t speed, bool respect_lock) {
    if (respect_lock && (level.setup.map_flags & WC3_MAP_LOCK_SPEED)) return;
    level.setup.speed = MIN(speed, WC3_GAME_SPEED_MAX);
    G_GameSpeedPublish();
}

void G_GameSpeedInitMap(void) {
    cstring_t raw = gi.CvarString ? gi.CvarString("sv_game_speed", "2") : "2";
    int parsed = raw && *raw ? atoi(raw) : (int)WC3_GAME_SPEED_MAX;
    G_SetGameSpeed(parsed < 0 ? 0u : (uint32_t)parsed, false);
}
