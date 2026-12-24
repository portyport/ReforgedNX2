#ifndef audio_name_h
#define audio_name_h
/* The other names of a sound file. 3.0's maps and tables say .flac for every one, whatever the file is: a map's own
 * imports and most of the storage are .ogg, and 1.29's archives have the same paths as .wav or .mp3. */
#include "shared.h"
#include <stdio.h>
#include <string.h>

/* The n-th other name of `path` into `out`; false past the last, or when the path names no .flac. */
static inline bool Audio_OtherName(cstring_t path, uint32_t n, char *out, size_t out_size) {
    static cstring_t const endings[] = { ".ogg", ".wav", ".mp3" };
    size_t const length = path ? strlen(path) : 0;
    if (n >= sizeof(endings) / sizeof(*endings) || length < 5 || length >= out_size || strcasecmp(path + length - 5, ".flac")) return false;
    snprintf(out, out_size, "%.*s%s", (int)length - 5, path, endings[n]);
    return true;
}

#endif
