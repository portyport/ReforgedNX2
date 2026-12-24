#ifndef hud_unit_art_h
#define hud_unit_art_h

#include "hud_local.h"

/* Resolve a unit/building/hero icon through its authored UnitProfile (including war3map.w3u uico overrides
 * and TRIGSTR_ references) before falling back to stock profile text, then skin/theme normalization. */
cstring_t G_UnitArtPath(edict_t const *unit, uint32_t class_id);

#endif /* hud_unit_art_h */
