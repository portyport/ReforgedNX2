#ifndef AUDIO_SPOKEN_FACE_H
#define AUDIO_SPOKEN_FACE_H

#include "games/warcraft-3/common/sound_labels.h"
#include "jass/jass.h"

/* spoken_face.c: which line of which file moves the face of who says a sound (docs/nx/faces.md#which-line). */
void G_SetSpokenLines(w3SoundLines_t *lines); /* takes them; NULL at the end */
void G_ResetSpokenFace(void);
void G_SpeakScriptSound(gsound_t const *sound, edict_t const *speaker); /* whom it is attached to, or NULL */
int G_SpokenScriptSound(void); /* the last one a script started that has a face, or 0 */
/* An animation's name as a portrait frame has it, with the face of `sound` for the client behind it. */
cstring_t G_SpokenAnimation(cstring_t animation, int sound);

#endif
