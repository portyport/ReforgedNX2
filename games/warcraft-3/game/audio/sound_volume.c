#include "audio/sound_handle.h"

/* Measured Legacy 1.29.2 SetSoundVolume peaks relative to 127, rounded to the packet's 0..255 gain scale.
 * Fresh and reused handles gave the same ladder. The game converts script levels before emitting a sound. */
static struct { uint8_t level, gain; } const jass_sound_gains[] = {
    {0, 0},
    {1, 0},
    {4, 2},
    {8, 4},
    {12, 8},
    {16, 12},
    {20, 14},
    {24, 18},
    {32, 24},
    {40, 31},
    {48, 40},
    {56, 49},
    {64, 60},
    {72, 71},
    {80, 83},
    {90, 101},
    {96, 114},
    {99, 123},
    {100, 125},
    {101, 127},
    {112, 161},
    {126, 241},
    {127, 255},
};

/* Interpolate script levels between measured points before the transport quantizes the amplitude. */
float G_JassSoundGainForVolume(int32_t volume) {
    uint32_t upper = 1;
    volume = MAX(0, MIN(volume, 127));
    while (jass_sound_gains[upper].level < volume) upper++;
    float const distance = volume - jass_sound_gains[upper - 1].level;
    float const span = jass_sound_gains[upper].level - jass_sound_gains[upper - 1].level;
    float const gain_delta = jass_sound_gains[upper].gain - jass_sound_gains[upper - 1].gain;
    return (jass_sound_gains[upper - 1].gain + distance * gain_delta / span) / 255.0f;
}
