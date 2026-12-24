#ifndef tr_marks_h
#define tr_marks_h

/*
 * Another player's mark around an entity of the scene (viewDef_t.marks): a broken ring in that player's colour, so it is
 * told from the viewer's own unbroken selection ring without the colour, and outside it, so both show on one entity.
 */

#include "../common/common.h"

typedef struct {
    uint32_t entity; /* index into viewDef_t.entities */
    uint32_t ring;   /* 0 lies next to the entity's own ring; each further mark on the same entity one step outside */
    color32_t color;
} renderMark_t;

#endif
