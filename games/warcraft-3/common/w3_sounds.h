#ifndef W3_SOUNDS_H
#define W3_SOUNDS_H

#include "games/warcraft-3/common/w3_jassdata.h"

/* A sound of war3map.w3s as World Editor 1.29.2's Sound Editor makes it from a sound file (Use As Sound, Use As
 * Music), read off the 773 sounds of the 1.29.2 install's maps (w3_sounds.c, docs/editor/sound-editor.md). The editor
 * makes its sounds with these and maptool -imports does the same; w3_jassgen_places.c writes InitSounds from them. */

#define W3S_LOOPING 1u  // war3map.w3s flag: the sound loops
#define W3S_3D 2u       // war3map.w3s flag: a 3D sound, with distances and a cone
#define W3S_STOP 4u     // war3map.w3s flag: it stops when out of range
#define W3S_MUSIC 8u    // war3map.w3s flag: music, which the script keeps as its path in a string
#define W3S_CUSTOM 16u  // war3map.w3s flag: the sound holds parameters of its own, as every sound of a file no
                        // UI\SoundInfo table lists does (63 of the install's, all imported files or unlisted ones)
#define W3S_UNSET (-1)  // war3map.w3s volume and channel: the sound label's, no call is written
#define W3S_UNSET_F 4294967296.0f // war3map.w3s pitch, distances, cutoff and cone angles: the same, as a float (2^32)
#define W3S_FADE 10     // war3map.w3s fade in and fade out rates of every new sound (741 of the install's 773)
#define W3S_VOLUME 127  // a custom sound's volume and cone outside volume: the loudest
#define W3S_PRIORITY 8  // a custom sound's priority, in all 63 custom sounds of the install
#define W3S_MAX_DIST 10000.0f // world units; a custom sound's maximum distance, in all 63
#define W3S_CUTOFF 3000.0f    // world units; a custom sound's distance cutoff, in all 63
#define W3S_PREFIX "gg_snd_"  /* a sound's name in war3map.w3s is its variable's, prefix and all */
#define W3S_NAME 128    // bytes; a sound variable's name with its prefix: the install's longest has 47 characters
#define W3S_SUFFIX 99u  // the last two-digit suffix a name in use is tried with before it is given up (logged)

/* The sound's variable for a file: the prefix and the file's name without its folders and extension, every character
 * but letters and digits as '_' (W3_VarName), then two digits from 01 while a sound of the map has that name.
 * TODO: what World Editor 1.29.2 appends to a name in use is not compared; no map of the install shows it. */
void W3_SoundName(w3sFile_t const *w3s, cstring_t path, char *out, size_t size);
/* Whether a variable name (with its prefix) is free in the map: no other sound than the one at except has it. */
bool W3_SoundNameFree(w3sFile_t const *w3s, cstring_t name, int32_t except);
/* A new sound of a file: music is only its path; a file a UI\SoundInfo table lists (row) takes the label's EAX
 * setting and, for a label that wants 3D, the 3D and stop flags, and leaves every parameter to the label; any other
 * file gets World Editor's own parameters (W3S_CUSTOM). False when memory runs out; out is then released. */
bool W3_NewSound(w3sFile_t const *w3s, cstring_t path, bool music, w3SoundRow_t const *row, w3sSound_t *out);
bool W3_CopySound(w3sSound_t const *from, w3sSound_t *out);
void W3_ReleaseSound(w3sSound_t *s);
/* Regions whose ambient sound is the variable old get now ("" for none, when the sound is deleted); how many. With
 * w3r NULL or now NULL nothing changes and they are only counted. */
uint32_t W3_SoundRegions(w3rFile_t *w3r, cstring_t old, cstring_t now);

#endif
