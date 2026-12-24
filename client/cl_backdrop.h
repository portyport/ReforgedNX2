#ifndef CL_BACKDROP_H
#define CL_BACKDROP_H

#include "client.h"

/* A menu's background video: looped, silent, covering `screen`. False when there is nothing to show (no decoder in this
 * build, no such file, not a video), which is said once; the menu draws its own scene then. */
bool CL_DrawBackdrop(cstring_t path, rect_t const *screen);
void CL_BackdropClose(void);

#endif
