#ifndef SESSION_SAVE_STRINGS_H
#define SESSION_SAVE_STRINGS_H

#include "g_local.h"

#define MAX_SAVE_STRING (1u << 20) // bytes; bounds quest-string allocations from corrupt saves

/* A text in a save: its length with the ending zero, then the text. NULL has the length 0. */
bool WriteString(FILE *f, cstring_t text);
bool ReadString(FILE *f, string_t *text); /* frees what *text held */

/* The model and the attachment point of every special effect, by name. In the save they follow the edicts. */
bool G_WriteEffectMedia(FILE *f);
bool G_ReadEffectMedia(FILE *f);

#endif
