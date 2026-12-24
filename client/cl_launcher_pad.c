/*
 * cl_launcher_pad.c - Steam Deck Game Mode power-saving and left-stick directional repeat for the launcher
 * (docs/first-run-setup.md, docs/flatpak-steam-deck.md).
 */

#include "client.h"
#include "client/cl_launcher.h"

#define LN_STICK_DEADZONE 16384 // axis units (~50% deflection); prevents stick drift from moving launcher focus
#define LN_STICK_REPEAT_MS 180  // milliseconds; repeat cadence while holding the left stick in one direction
#define LN_DEFAULT_HZ 60        // Hz; fallback display refresh rate when SDL cannot report the active monitor mode
#define LN_MIN_HZ 30            // Hz; lower clamp so malformed display modes never stall the launcher loop
#define LN_MAX_HZ 360           // Hz; upper clamp covering 60/120/144/165/240/360 Hz high-refresh panels

/* launcher_button's press, through SDL's own event queue, so a scripted run takes a real controller's path. */
void CL_LauncherPressButton(cstring_t name) {
    static struct { cstring_t name; SDL_GameControllerButton button; } const names[] = {
        { "a", SDL_CONTROLLER_BUTTON_A },
        { "b", SDL_CONTROLLER_BUTTON_B },
        { "x", SDL_CONTROLLER_BUTTON_X },
        { "y", SDL_CONTROLLER_BUTTON_Y },
        { "start", SDL_CONTROLLER_BUTTON_START },
        { "up", SDL_CONTROLLER_BUTTON_DPAD_UP },
        { "down", SDL_CONTROLLER_BUTTON_DPAD_DOWN },
        { "left", SDL_CONTROLLER_BUTTON_DPAD_LEFT },
        { "right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); i++) {
        if (strcasecmp(name, names[i].name)) continue;
        SDL_PushEvent(&(SDL_Event){ .cbutton = { .type = SDL_CONTROLLERBUTTONDOWN, .button = (uint8_t)names[i].button,
                                                 .state = SDL_PRESSED } });
        return;
    }
    fprintf(stderr, "launcher_button: a, b, x, y, start, up, down, left or right\n");
}

bool CL_LauncherShouldSkipDraw(bool hidden, bool idle, bool game_mode, bool child_running) {
    return hidden || (idle && game_mode && child_running);
}

int CL_LauncherClampHz(int hz) { return hz <= 0 ? LN_DEFAULT_HZ : MAX(LN_MIN_HZ, MIN(LN_MAX_HZ, hz)); }

/* Active monitor's refresh rate for the launcher window's current display; 60 Hz when headless or unknown. */
static int CL_LauncherDisplayHz(void) {
    SDL_Window *const win = SDL_GL_GetCurrentWindow();
    int const idx = win ? SDL_GetWindowDisplayIndex(win) : -1;
    SDL_DisplayMode mode = { 0 };
    if (idx >= 0 && SDL_GetCurrentDisplayMode(idx, &mode) == 0 && mode.refresh_rate > 0)
        return CL_LauncherClampHz(mode.refresh_rate);
    return LN_DEFAULT_HZ;
}

static bool CL_LauncherVsyncActive(void) { return SDL_GL_GetCurrentWindow() && SDL_GL_GetSwapInterval() != 0; }

/* Active-frame sleep budget in whole milliseconds: yields to SDL_GL_SwapWindow when VSync is active (avoiding the
 * 144->48 Hz / 60->30 Hz frame-halving of sleeping on top of VSync), and tracks fractional sub-millisecond deadlines
 * when VSync is off so high-refresh monitors hit their exact Hz without busy-spinning. */
uint32_t CL_LauncherPaceDelayMs(clLauncherPace_t *pace, clLauncherPaceSample_t const *s) {
    if (!pace || !s || s->vsync || !s->freq) {
        if (pace) pace->next_tick = 0;
        return 0;
    }
    uint64_t const period = s->freq / (uint64_t)CL_LauncherClampHz(s->hz);
    if (!period) return pace->next_tick = 0, 0;
    if (!pace->next_tick || s->frame_start >= pace->next_tick + period || s->now >= pace->next_tick + period * 2u)
        pace->next_tick = s->frame_start + period;
    else pace->next_tick += period;
    if (s->now >= pace->next_tick) {
        if (s->now >= pace->next_tick + period) pace->next_tick = s->now;
        return 0;
    }
    return (uint32_t)(((pace->next_tick - s->now) * 1000ULL) / s->freq);
}

void CL_LauncherPaceBegin(clLauncherPace_t *pace) {
    pace->frame_start = SDL_GetTicks(), pace->perf_start = SDL_GetPerformanceCounter();
}

/* Sleep the remainder of a launcher frame: idle_target_ms > 0 throttles unfocused/minimized windows; 0 paces active
 * frames to the active monitor's refresh rate (or skips sleeping when VSync already paces SDL_GL_SwapWindow). */
void CL_LauncherPaceEnd(clLauncherPace_t *pace, uint32_t idle_target_ms) {
    if (idle_target_ms) {
        pace->next_tick = 0;
        uint32_t const spent = SDL_GetTicks() - pace->frame_start;
        if (spent < idle_target_ms) SDL_Delay(idle_target_ms - spent);
        return;
    }
    int const vsync_cvar = Cvar_Integer("r_vsync", 0);
    if (!pace->refresh_hz || vsync_cvar != pace->vsync_cvar) {
        pace->refresh_hz = CL_LauncherDisplayHz(), pace->vsync_cvar = vsync_cvar;
        pace->vsync = CL_LauncherVsyncActive();
    }
    clLauncherPaceSample_t const sample = { pace->perf_start, SDL_GetPerformanceCounter(), SDL_GetPerformanceFrequency(), pace->refresh_hz, pace->vsync };
    uint32_t const delay = CL_LauncherPaceDelayMs(pace, &sample);
    if (delay) SDL_Delay(delay);
}

void CL_LauncherStickReset(clLauncherStick_t *stick) {
    stick->x = stick->y = 0;
    stick->dir = -1;
    stick->next_ms = 0;
}

static int CL_LauncherStickButton(int16_t x, int16_t y) {
    int const ax = x < 0 ? -(int)x : (int)x, ay = y < 0 ? -(int)y : (int)y;
    if (MAX(ax, ay) < LN_STICK_DEADZONE) return -1;
    return ax > ay ? (x > 0 ? SDL_CONTROLLER_BUTTON_DPAD_RIGHT : SDL_CONTROLLER_BUTTON_DPAD_LEFT)
                   : (y > 0 ? SDL_CONTROLLER_BUTTON_DPAD_DOWN : SDL_CONTROLLER_BUTTON_DPAD_UP);
}

/* Translate left-stick tilt into D-pad presses so Steam Deck players can navigate every launcher screen with either. */
void CL_LauncherStickStep(clLauncherStick_t *stick, uint32_t now) {
    int const dir = CL_LauncherStickButton(stick->x, stick->y);
    if (dir < 0) {
        stick->dir = -1;
        stick->next_ms = 0;
        return;
    }
    if (dir != stick->dir || (int32_t)(now - stick->next_ms) >= 0) {
        stick->dir = dir;
        stick->next_ms = now + LN_STICK_REPEAT_MS;
        SDL_Event ev = { .cbutton = { .type = SDL_CONTROLLERBUTTONDOWN, .timestamp = now, .button = (uint8_t)dir,
                                      .state = SDL_PRESSED } };
        CL_LauncherEvent(&ev);
    }
}

bool CL_LauncherStickAxis(clLauncherStick_t *stick, SDL_ControllerAxisEvent const *axis) {
    if (axis->axis == SDL_CONTROLLER_AXIS_LEFTX) stick->x = axis->value;
    else if (axis->axis == SDL_CONTROLLER_AXIS_LEFTY) stick->y = axis->value;
    else return false;
    CL_LauncherStickStep(stick, axis->timestamp ? axis->timestamp : SDL_GetTicks());
    return true;
}

/* Open an attached controller only when not already open: SDL_InitSubSystem queues SDL_CONTROLLERDEVICEADDED for
 * already-connected pads, so opening blindly in both post-init and the event handler double-opened every pad. */
void CL_LauncherOpenController(int index) {
    if (!SDL_IsGameController(index)) return;
    SDL_JoystickID const id = SDL_JoystickGetDeviceInstanceID(index);
    if (id >= 0 && SDL_GameControllerFromInstanceID(id)) {
        look.have_controller = true;
        return;
    }
    if (SDL_GameControllerOpen(index)) look.have_controller = true;
}

static void CL_LauncherInitControllers(void) {
#ifdef _WIN32
    /* On classic SDL2 on Windows, move joystick hotplug and raw-input polling onto SDL's background thread so HID
     * enumeration does not stall the launcher's message loop (already default in sdl2-compat / SDL3). */
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
#endif
    SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
    for (int i = 0; i < SDL_NumJoysticks(); i++) CL_LauncherOpenController(i);
}

/* Run one startup subsystem per frame after frame 1 presents and frame 2 pumps initial OS events, so the window
 * stays responsive while "Checking..." is visible and Windows DLL loads never contend on the loader lock. */
void CL_LauncherPostInitStep(launcherPostInit_t *stage) {
    switch (*stage) {
    case LN_POST_YIELD:
        *stage = LN_POST_CONTROLLERS;
        break;
    case LN_POST_CONTROLLERS:
        CL_LauncherInitControllers();
        *stage = LN_POST_AUDIO;
        break;
    case LN_POST_AUDIO:
        CL_SkinInitAudio();
        *stage = LN_POST_UPDATE;
        break;
    case LN_POST_UPDATE:
        CL_UpdateStartPending();
        *stage = LN_POST_STATS;
        break;
    case LN_POST_STATS:
        CL_StatsStartPending();
        *stage = LN_POST_DONE;
        break;
    case LN_POST_DONE:
        CL_SkinInitAudio(); /* a folder picked mid-session opens audio right away */
        CL_UpdateStartPending();
        CL_StatsStartPending();
        break;
    }
}
