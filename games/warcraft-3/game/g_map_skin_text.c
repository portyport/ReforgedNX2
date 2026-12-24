/* A map's Game Interface texts. World Editor's Advanced > Game Interface writes them into war3mapSkin.txt
 * (UI\SkinMetaData.slk): [FrameDef] replaces a GlobalStrings.fdf StringList entry (UPKEEP_NONE, DAMAGETIP_*, QUESTS)
 * and [Errors] a Units\CommandStrings.txt error (Nofood). A value may be a TRIGSTR_nnn of war3map.wts.
 * See docs/editor/gameplay-constants.md#what-the-game-reads. */
#include "g_local.h"

/* The map's text for one skin key, or NULL when the map has none and the stock text stays. */
cstring_t G_MapSkinText(cstring_t section, cstring_t key) {
    cstring_t value = game.config.map_skin.source && key ? Stb_IniCacheFind(&game.config.map_skin, section, key) : NULL;
    return value ? G_LevelString(value) : NULL;
}

static cstring_t G_MapFrameDefText(cstring_t key) { return G_MapSkinText("FrameDef", key); }

/* Every StringList lookup of the game module (HUD, tooltips, dialogs) asks the map first, as retail does. */
void G_InitMapSkinTexts(void) { UI_SetStringOverride(G_MapFrameDefText); }
