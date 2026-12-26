#ifndef cl_movie_files_h
#define cl_movie_files_h

/* What belongs to one pre-rendered movie on disk (docs/games/warcraft-3/pre-rendered-movies.md, "3.0.1's movies"). */

#include "common/common.h"

#define CL_CAPTION_TEXT 256 // bytes of one caption, its end included; the longest of 3.0.1 has about 100

typedef struct {
    uint32_t from, to; /* ms since the movie's start */
    char text[CL_CAPTION_TEXT];
} clCaption_t;

/* The video `path` stands for, for a window `width` pixels wide: `path` itself where it exists, else 3.0.1's
 * <name>_<width>.avi, the smallest that fills the window or the largest there is. False when there is none. */
bool CL_MovieVideoFile(cstring_t path, uint32_t width, string_t out, size_t size);
/* 3.0.1's file beside it, the language's own where it has one: ("Movies\X.mpq", "Audio", ".ogg") is Movies\Audio\X.ogg. */
void CL_MovieSideFile(cstring_t path, cstring_t folder, cstring_t ending, string_t out, size_t size);
/* The captions of SubRip text, to be freed by the caller; NULL and *count 0 when there are none. */
clCaption_t *CL_ParseCaptions(cstring_t text, uint32_t *count);
/* The one to show at `ms`, NULL between two. */
clCaption_t const *CL_CaptionAt(clCaption_t const *captions, uint32_t count, uint32_t ms);
/* Takes the first name off a list separated by ';'; false when none is left. */
bool CL_MovieTakeName(string_t list, string_t out, size_t size);

#endif
