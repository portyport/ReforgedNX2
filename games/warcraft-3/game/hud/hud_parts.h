#ifndef hud_parts_h
#define hud_parts_h

/* Pieces of HUD panels that one hud_*.c file owns and the in-engine tests drive directly. The test library compiles
 * in shards (docs/build-and-renderer-platforms.md#parallel-unity-shards), so a test reaches them through this header
 * rather than through the unity build's file scope. */

#include "hud_local.h"

/* Stock EscMenu control art (hud.c): a cloned button or checkbox child's war3skins keys, resolved by its role. */
typedef struct {
    cstring_t background;
    cstring_t edge;
} uiControlSkin_t;
bool UI_ControlBackdropSkin(cstring_t name, uiControlSkin_t *skin);
cstring_t UI_ControlHighlightSkin(cstring_t name);

void UI_WriteQuestIndicator(gameClient_t *client); /* hud_console.c */

/* The quest log's lists (hud_quests.c) */
void PopulateQuestList(frameDef_t *container, bool required, quest_t const *selected);
void PopulateQuestItems(frameDef_t *container, quest_t const *quest);

frameDef_t *MenuSaveListBox(void); /* hud_menu.c: the save list, NULL until it hangs in the Save panel */
bool MenuSavePanelReady(void);     /* hud_menu.c */

FRAMEDEF UI_MessageBox(vec2_t const *pos);  /* hud_cinematic.c: the message box moved by a message's JASS x,y */
void WriteStoredMessageLayer(edict_t *ent); /* hud_cinematic.c */

#endif /* hud_parts_h */
