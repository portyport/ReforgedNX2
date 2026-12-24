#ifndef W3_PROPS_H
#define W3_PROPS_H

#include "games/warcraft-3/common/w3_mapfiles.h"

/* war3map.w3i's map properties as World Editor 1.29.2 writes them (docs/editor/map-properties.md): the playable area
 * and camera bounds that follow the camera margins, and the texts the map keeps in war3map.wts behind TRIGSTR_
 * references. Shared by the editor's Map Properties dialog (games/warcraft-3/editor/ed_props.c) and maptool -props. */

#define W3_CAMERA_SIDE 512.0f // world units; the camera bounds lie this far inside the playable area's left and right
                              // edges in every one of the 187 1.29.2 maps (maptool -props); World Editor's code
#define W3_CAMERA_END 256.0f  // world units; and this far inside its bottom and top edges
#define W3_TRIGSTR_DIGITS 3   // digits World Editor pads a TRIGSTR_ number to (TRIGSTR_007); 2,156 of the 2,171
                              // references in the 1.29.2 maps' war3map.w3i have 3, the other 15 are past 999

/* war3map.w3i's flags common/mapinfo.h does not name, as the 187 1.29.2 maps hold them: terrain fog (the 20 maps with
 * it have fog fields off the defaults), The Frozen Throne required (all 142 of format 25), the water tint (the 7 with
 * tinted water) and, by elimination of WorldEditStrings.txt's map flags, the item classification system (TODO: no map
 * settles it). Consumers: ed_props.c. */
enum {
    W3I_TERRAIN_FOG = 0x2000,
    W3I_EXPANSION = 0x4000,
    W3I_ITEM_CLASSES = 0x8000,
    W3I_WATER_TINT = 0x10000,
};

/* One text field of war3map.w3i as World Editor's Map Properties dialog shows it: its byte offset in w3iFile_t, its
 * name for maptool -set, the format it starts in. Consumers: ed_props.c's fields and maptool -props. */
typedef enum {
    W3P_NAME, W3P_SUGGESTED, W3P_DESC, W3P_AUTHOR,
    W3P_LOAD_TITLE, W3P_LOAD_SUB, W3P_LOAD_TEXT,
    W3P_PROL_TITLE, W3P_PROL_SUB, W3P_PROL_TEXT,
    W3P_COUNT
} w3PropText_t;

typedef struct {
    cstring_t key;   /* maptool -set's name */
    size_t field;    /* offset of the char * in w3iFile_t */
} w3PropField_t;

extern w3PropField_t const w3_prop_texts[W3P_COUNT];

static inline char **W3_PropText(w3iFile_t *w3i, w3PropText_t t) {
    return (char **)((uint8_t *)w3i + w3_prop_texts[t].field);
}

/* The playable area and camera bounds that follow w3i's camera margins on a terrain of w3e's size and corner, as World
 * Editor writes them; W3_CameraFits says whether a map holds them so. */
void W3_CameraBounds(w3iFile_t *w3i, w3eFile_t const *w3e);
bool W3_CameraFits(w3iFile_t const *w3i, w3eFile_t const *w3e);
/* The playable area's edges in the camera bounds' order: what main's SetCameraBounds holds (w3_jassgen.c). */
void W3_PlayableEdges(w3iFile_t const *w3i, w3eFile_t const *w3e, float out[8]);
/* The war3map.wts entry a TRIGSTR_n reference names, -1 when value is no such reference or the file lacks it. */
int32_t W3_TrigStr(wtsFile_t const *wts, cstring_t value);
/* The text a field shows: its war3map.wts entry's for a TRIGSTR_ reference the file holds, else the value itself. */
cstring_t W3_TextOf(wtsFile_t const *wts, cstring_t value);
/* A field takes text: a TRIGSTR_ reference's entry is edited in place; an empty field given text takes a new entry
 * (the next number, TRIGSTR_%03u), as every such text of the 187 1.29.2 maps is a reference; a map without a
 * war3map.wts the codecs read keeps the text in war3map.w3i. False, nothing changed, when memory runs out. */
bool W3_SetText(char **field, wtsFile_t *wts, cstring_t text);

#endif
