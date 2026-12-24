#ifndef W3_CAMPAIGN_H
#define W3_CAMPAIGN_H

#include "games/warcraft-3/common/w3_codec.h"

/* A custom campaign (.w3n): an MPQ archive with its maps, war3campaign.w3f (the campaign screen), the campaign's
 * object data (war3campaign.w3u, .w3t, .w3a, .w3b, .w3d, .w3q), its strings (war3campaign.wts) and imports. The
 * grammar of war3campaign.w3f is a schema table in w3_campaign.c, read and written by the same walk. Consumers: the
 * custom campaign screens (menu), the game's custom campaign progress and the test fixtures that build a .w3n.
 * Format: docs/games/warcraft-3/file-docs/w3n.md. */

#define W3N_INFO_FILE "war3campaign.w3f"     // the campaign screen inside a .w3n
#define W3N_STRINGS_FILE "war3campaign.wts"  // TRIGSTR_ texts of war3campaign.w3f and the campaign's object data
#define W3N_CAMPAIGNS_DIR "Campaigns"        // folder of the game and of the user that holds .w3n files
#define W3N_INFO_VERSION 1 // war3campaign.w3f format; the one layout wc3libs reads, matching the Campaign Editor's fields

/* war3campaign.w3f flags. */
enum {
    W3N_VARIABLE_DIFFICULTY = 1, /* the player picks the difficulty on the custom campaign screen */
    W3N_EXPANSION_MAPS = 2,      /* the campaign holds The Frozen Throne maps (.w3x) */
};

/* One button on the campaign screen. */
typedef struct {
    uint32_t visible;      /* 1: shown the first time the campaign is loaded; scripts show the rest */
    char *chapter, *title; /* may be TRIGSTR_ references into war3campaign.wts */
    char *path;            /* the map the button starts, a file inside the .w3n */
} w3nButton_t;

/* One entry of World Editor's Map Files list: a map the campaign archive holds. */
typedef struct {
    char *unknown; /* written empty by World Editor */
    char *path;
} w3nMap_t;

typedef struct {
    ARRAY(uint8_t, tail); /* bytes after the last field, written back as read */
    uint32_t version, saves, editor;
    char *name, *difficulty, *author, *description;
    uint32_t flags;      /* W3N_VARIABLE_DIFFICULTY, W3N_EXPANSION_MAPS */
    int32_t background;  /* campaign screen background preset, -1 for none or bgpath */
    char *bgpath;        /* custom background model, or empty */
    char *minimap;       /* picture on the custom campaign screen, or empty */
    int32_t ambient;     /* -1 the imported sound, otherwise the zero-based AmbientSounds row */
    char *sound;         /* imported ambient sound, or empty */
    uint32_t fog;        /* fog style: 0 and 3 linear, 1 and 2 exponential; any fogs the scene (measured #857) */
    float fogz[2], density;
    uint8_t fogcolor[4]; /* blue, green, red, alpha (measured #857) */
    uint32_t race;       /* cursor and interface race: 0 human, 1 orc, 2 undead, 3 night elf */
    ARRAY(w3nButton_t, buttons);
    ARRAY(w3nMap_t, maps);
} w3nInfo_t;

#define W3N_MAX_BUTTONS 256 // buttons; campaign screen buttons whose shown state a player's file keeps
#define W3N_BUTTONS_HEADER "OWW custom campaign buttons 1" // first line of a campaign's button file

/* The campaign screen buttons a script showed or hid (SetCustomCampaignButtonVisible), per campaign and player:
 * kept in the user folder as W3N_ButtonsFile names it, read by the game and the campaign screen. A button nobody
 * changed shows as war3campaign.w3f's visible flag says. */
typedef enum { W3N_BUTTON_AUTHORED, W3N_BUTTON_HIDDEN, W3N_BUTTON_SHOWN } w3nButtonState_t;
typedef struct {
    uint8_t state[W3N_MAX_BUTTONS]; /* w3nButtonState_t */
} w3nButtons_t;

/* "Campaigns\Duo.w3n" of a map stored in a campaign ("Campaigns\Duo.w3n\A.w3x"); false for any other map. */
bool W3N_CampaignOfMap(cstring_t map, string_t out, uint32_t size);
/* A user-folder file name of a campaign: "campaign-Duo.w3n" and `suffix` for "Campaigns\Duo.w3n". */
bool W3N_UserFile(cstring_t campaign, cstring_t suffix, string_t out, uint32_t size);
/* The user-folder file name of a campaign's buttons: "campaign-Duo.w3n.txt" for "Campaigns\Duo.w3n". */
bool W3N_ButtonsFile(cstring_t campaign, string_t out, uint32_t size);
/* A missing file is a campaign never played: every button as authored, and true. False, logged, for a bad file. */
bool W3N_LoadButtons(cstring_t path, w3nButtons_t *buttons);
bool W3N_SaveButtons(cstring_t path, w3nButtons_t const *buttons);
bool W3N_ButtonShown(w3nButtons_t const *buttons, w3nInfo_t const *info, uint32_t button);

/* Reads war3campaign.w3f; NULL with the reason in err when the bytes are not a version 1 campaign info file. */
w3nInfo_t *W3N_DecodeInfo(uint8_t const *data, uint32_t size, char *err, size_t errsz);
bool W3N_EncodeInfo(w3nInfo_t const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz);
void W3N_FreeInfo(w3nInfo_t *file);

#endif
