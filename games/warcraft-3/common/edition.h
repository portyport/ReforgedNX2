#ifndef WC3_EDITION_H
#define WC3_EDITION_H

/* Which edition a game plays on a single CASC storage, where Reign of Chaos and The Frozen Throne are one program, and
 * what a campaign map's path says. Pure functions; docs/games/warcraft-3/campaign-progress.md has the rules. */

#include "common/shared.h"
#include <ctype.h>
#ifndef _WIN32
#include <strings.h>
#endif

#define WC3_SKIRMISH_EDITION_CVAR "wc3_skirmish_edition" /* "1" The Frozen Throne (default), "0" Reign of Chaos */
#define WC3_CAMPAIGN_MAPS_CVAR "wc3_campaign_maps"       /* 0 follow r_graphics, 1 classic, 2 reforged */
#define WC3_FORCED_EDITION_CVAR "fs_expansion_forced"    /* "0"/"1" once -roc/-tft was on the command line */
#define WC3_SINGLE_STORAGE_CVAR "fs_single_storage"      /* "1": both editions live in one mounted storage */

#define WC3_EDITION_NONE -1 /* otherwise 0 Reign of Chaos, 1 The Frozen Throne, as fs_expansion */

typedef enum {
    WC3_CAMPAIGN_MAPS_NONE, /* not a campaign map */
    WC3_CAMPAIGN_MAPS_OLD,  /* Maps\Campaign\ and Maps\FrozenThrone\Campaign\, which the storage resolves to classic */
    WC3_CAMPAIGN_MAPS_CLASSIC,
    WC3_CAMPAIGN_MAPS_REFORGED,
} wc3CampaignMaps_t;

/* `path` past `prefix` (written with backslashes), matching either slash and any case; NULL when it starts otherwise. */
static inline cstring_t WC3_PathAfter(cstring_t path, cstring_t prefix) {
    for (; *prefix; path++, prefix++) {
        int const c = *path == '/' ? '\\' : tolower((unsigned char)*path);
        if (c != tolower((unsigned char)*prefix)) return NULL;
    }
    return path;
}

/* The folder a campaign map lies in: which set of files, and whose edition. */
static inline wc3CampaignMaps_t WC3_CampaignMapsOf(cstring_t path, int *edition) {
    static struct { cstring_t prefix; wc3CampaignMaps_t maps; int edition; } const folders[] = {
        { "Maps\\Campaign\\", WC3_CAMPAIGN_MAPS_OLD, 0 },
        { "Maps\\FrozenThrone\\Campaign\\", WC3_CAMPAIGN_MAPS_OLD, 1 },
        { "Campaign\\Classic\\ROC\\", WC3_CAMPAIGN_MAPS_CLASSIC, 0 },
        { "Campaign\\Classic\\TFT\\", WC3_CAMPAIGN_MAPS_CLASSIC, 1 },
        { "Campaign\\Reforged\\ROC\\", WC3_CAMPAIGN_MAPS_REFORGED, 0 },
        { "Campaign\\Reforged\\TFT\\", WC3_CAMPAIGN_MAPS_REFORGED, 1 },
    };
    if (edition) *edition = WC3_EDITION_NONE;
    if (!path) return WC3_CAMPAIGN_MAPS_NONE;
    FOR_LOOP(i, sizeof(folders) / sizeof(folders[0])) {
        if (!WC3_PathAfter(path, folders[i].prefix)) continue;
        if (edition) *edition = folders[i].edition;
        return folders[i].maps;
    }
    return WC3_CAMPAIGN_MAPS_NONE;
}

/* The map's file name without folders, as [*start, *start + length); the extension is left off. */
static inline size_t WC3_MapStem(cstring_t path, cstring_t *start) {
    cstring_t name = path, dot;
    for (cstring_t p = path; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
    dot = strrchr(name, '.');
    *start = name;
    return dot ? (size_t)(dot - name) : strlen(name);
}

/* Which set of campaign maps the campaign screen lists: the cvar, or with 0 the one the graphics belong to. */
static inline wc3CampaignMaps_t WC3_PreferredCampaignMaps(int cvar, int graphics) {
    if (cvar == 1) return WC3_CAMPAIGN_MAPS_CLASSIC;
    if (cvar == 2) return WC3_CAMPAIGN_MAPS_REFORGED;
    return graphics ? WC3_CAMPAIGN_MAPS_REFORGED : WC3_CAMPAIGN_MAPS_CLASSIC;
}

/* A campaign section's Expansion value; NONE when it says none (1.29's CampaignStrings) or one that is neither. */
static inline int WC3_ExpansionKey(cstring_t value) {
    if (value && !strcasecmp(value, "ROC")) return 0;
    if (value && !strcasecmp(value, "TFT")) return 1;
    return WC3_EDITION_NONE;
}

typedef struct {
    cstring_t map;         /* the map about to start */
    int forced;            /* -roc / -tft on the command line, else WC3_EDITION_NONE */
    int saved;             /* the edition a save being loaded was played in, or a restarted game's, else NONE */
    uint32_t format;       /* W3I file format; 0 when the map's info could not be read */
    uint32_t data_version; /* W3I game data version (format 31+): 0 Reign of Chaos, 1 and up The Frozen Throne */
    bool melee;            /* W3I's melee flag */
    int skirmish;          /* the player's choice in the game setup */
} wc3EditionChoice_t;

/* The one place that decides, first rule that applies:
 * the command line, then the save or restarted game, then the campaign folder; a melee map is a skirmish, where
 * a .w3m takes the player's choice and a .w3x, which Reign of Chaos cannot open, plays The Frozen Throne;
 * then what the W3I says; a map that says nothing is The Frozen Throne as .w3x and Reign of Chaos as .w3m. */
static inline int WC3_ChooseEdition(wc3EditionChoice_t const *in) {
    int campaign;
    cstring_t const dot = in->map ? strrchr(in->map, '.') : NULL;
    bool const expansion_map = dot && !strcasecmp(dot, ".w3x");

    if (in->forced != WC3_EDITION_NONE) return in->forced;
    if (in->saved != WC3_EDITION_NONE) return in->saved;
    if (WC3_CampaignMapsOf(in->map, &campaign) != WC3_CAMPAIGN_MAPS_NONE) return campaign;
    if (in->melee) return expansion_map || in->skirmish != 0;
    if (in->format >= 31) return in->data_version != 0;
    return expansion_map;
}

/* The graphics (r_graphics) a map needs whatever the player chose, from its W3I's list of modes (1 Classic, 2 Reforged,
 * 4 Definitive), else -1. Only for Forsaken Kingdom's scenarios, which are made for Definitive Edition's light and are
 * nearly black without it. The two sets of campaign maps name one mode as well, but play in any. */
static inline int WC3_ForcedGraphics(uint32_t supported_modes) { return supported_modes == 4 ? 2 : -1; }

#endif
