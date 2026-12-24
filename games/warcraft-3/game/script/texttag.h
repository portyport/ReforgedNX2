/* script/texttag.h - the text tags' clock (script/g_multiboard.c); core/g_main.c runs it once a frame. */
#ifndef SCRIPT_TEXTTAG_H
#define SCRIPT_TEXTTAG_H

/* Ages every text tag by one frame and ends each that is not permanent once its age reaches its lifespan, as 1.29.2
 * does (docs/games/warcraft-3/multiboard-and-texttag.md#text-tag-lifetime). */
void G_RunTextTags(void);

#endif
