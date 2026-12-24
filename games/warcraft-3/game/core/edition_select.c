/*
 * edition_select.c - which edition the next map plays on a single CASC storage, where Reign of Chaos and The Frozen
 * Throne are one program. The server asks before anything reads the map's data (game_export.MapEdition) and sets
 * fs_expansion to the answer. The rules are WC3_ChooseEdition's (common/edition.h). MPQ installs keep the edition
 * they were started with.
 */
#include "../g_local.h"
#include "common/edition.h"

static int edition_kept = WC3_EDITION_NONE; /* a restart plays the game it restarts, not what the setup says now */

static int G_EditionCvar(cstring_t name, cstring_t fallback) {
    cstring_t const value = gi.CvarString(name, fallback);
    return value && *value ? atoi(value) != 0 : WC3_EDITION_NONE;
}

bool G_SingleStorage(void) { return G_EditionCvar(WC3_SINGLE_STORAGE_CVAR, "0") == 1; }

static int G_CurrentEdition(void) {
    return G_EditionCvar("fs_expansion", "0");
}

void G_KeepEditionForRestart(void) {
    edition_kept = G_CurrentEdition();
}

int G_MapEdition(cstring_t map, cstring_t save_path) {
    int const forced = G_EditionCvar(WC3_FORCED_EDITION_CVAR, "");
    int const skirmish = G_EditionCvar(WC3_SKIRMISH_EDITION_CVAR, "1");
    mapInfo_t info = { 0 };
    bool read;
    int edition;

    if (!G_SingleStorage()) return WC3_EDITION_NONE;
    if (!map) { /* back at the menu, which is The Frozen Throne's whatever was played */
        edition_kept = WC3_EDITION_NONE;
        return forced != WC3_EDITION_NONE ? forced : 1;
    }
    read = CM_ReadMapInfo(map, &info);
    edition = WC3_ChooseEdition(&MAKE(wc3EditionChoice_t,
        .map = map,
        .forced = forced,
        .saved = save_path ? G_GetSaveEdition(save_path) : edition_kept,
        .format = read ? info.fileFormat : 0,
        .data_version = read ? info.gameDataVersion : 0,
        .melee = read && (info.flags & melee_map) != 0,
        .skirmish = skirmish == WC3_EDITION_NONE ? 1 : skirmish));
    fprintf(stderr, "WC3 edition: %s for %s (%s, W3I format %u data version %u%s)\n",
            edition ? "The Frozen Throne" : "Reign of Chaos", map, save_path ? "a saved game" : edition_kept >= 0 ? "restart" :
            "new game", read ? (unsigned)info.fileFormat : 0u, read ? (unsigned)info.gameDataVersion : 0u,
            read && (info.flags & melee_map) ? ", melee" : "");
    if (read) CM_FreeMapInfo(&info);
    edition_kept = WC3_EDITION_NONE;
    return edition;
}

int G_MapGraphics(cstring_t map) {
    mapInfo_t info = { 0 };
    if (!G_SingleStorage() || !map || !CM_ReadMapInfo(map, &info)) return -1;
    int const mode = WC3_ForcedGraphics(info.supportedModes);
    if (mode >= 0) fprintf(stderr, "WC3 graphics: %s is made for mode %d alone\n", map, mode);
    CM_FreeMapInfo(&info);
    return mode;
}
