/*
 * cl_sound.c — the player's Sound options into the mixer (docs/gameplay-and-sound-options.md#the-mix).
 *
 * Every s_* cvar is read each frame and handed over whole, so a slider applies while it moves; the mixer ramps the
 * master so a change never clicks. The output device is reopened only when s_device names another one.
 */
#include <SDL2/SDL.h>

#include "client.h"
#include "sound/s_local.h"

#define CL_MENU_AMBIENT_ENTITY 0xFFFFFFFFu // the mixer's loop key for menu.h's PlayAmbient; no entity number reaches it

/* The menu screen's looping sound (menu.h PlayAmbient), a Quake 2 loop sound the client feeds the mixer each frame
 * the menu owns presentation; `on` is whether the mixer has it, so the first frame of a world or a load stops it. */
static struct {
    PATHSTR path;
    float   volume;
    bool    on;
} cl_menu_ambient;

void CL_MenuAmbient(cstring_t path, float volume) {
    snprintf(cl_menu_ambient.path, sizeof(cl_menu_ambient.path), "%s", path ? path : "");
    cl_menu_ambient.volume = volume;
}

/* The menu has no entities, so its loop is the only one: Begin/End reap it the frame it is gone. A movie silences it
 * as it suspends the music. */
static void CL_MenuAmbientFrame(void) {
    bool const play = CL_MenuActive() && !CL_MovieActive() && cl_menu_ambient.path[0];
    if (!play && !cl_menu_ambient.on) return;
    S_BeginLoopingSounds();
    if (play) S_UpdateLoopingSound(CL_MENU_AMBIENT_ENTITY, cl_menu_ambient.path, NULL, cl_menu_ambient.volume, 0, S_BUS_AMBIENT);
    S_EndLoopingSounds();
    cl_menu_ambient.on = play;
}

/* Game-authored bus gains scale the player's chosen mix. */
static void CL_UpdateSoundMix(void) {
    bool const away = !Cvar_Integer("s_background", 1) && !SDL_GetKeyboardFocus();
    soundMix_t mix = {
        .master = away ? 0 : Cvar_Value("s_mastervolume", 1),
        .bus = {
            [S_BUS_EFFECTS] = Cvar_Value("s_volume", 1),
            [S_BUS_VOICE] = Cvar_Value("s_voicevolume", 1),
            [S_BUS_AMBIENT] = Cvar_Value("s_ambientvolume", 1),
            [S_BUS_INTERFACE] = Cvar_Value("s_uivolume", 1),
        },
        .range = (soundRange_t)Cvar_Integer("s_dynamics", S_RANGE_WIDE),
        .mono = Cvar_Integer("s_mono", 0) != 0,
        .centred = !Cvar_Integer("s_positional", 1),
    };
    FOR_LOOP(i, S_BUS_COUNT) mix.bus[i] *= 1.0f - cl.sound_bus_loss[i] / 255.0f;
    memcpy(mix.group_loss, cl.sound_bus_loss + S_BUS_COUNT, sizeof(mix.group_loss));
    S_SetMix(&mix);
    /* Silent speech is refused rather than played at zero, so a unit's portrait does not talk without a voice. */
    S_MuteSounds(Cvar_Integer("s_responses", 1) && mix.bus[S_BUS_VOICE] > 0 ? 0 : SOUND_RESPONSE);
}

void CL_SetSoundBusGain(unsigned bus, uint8_t gain) {
    cl.sound_bus_loss[bus] = UINT8_MAX - gain;
    CL_UpdateSoundMix();
}

void CL_SoundFrame(void) {
    static char device[256]; /* the device the output is open on; "" the system's default */
    cstring_t const want = Cvar_String("s_device", "");
    CL_MenuAmbientFrame();
    CL_UpdateSoundMix();
    if (!want || !strcmp(want, device)) return;
    snprintf(device, sizeof(device), "%s", want);
    S_SetDevice(device);
}
