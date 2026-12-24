#ifndef WC3_DIFFICULTY_H
#define WC3_DIFFICULTY_H

#include "common/edition.h"

#define WC3_CAMPAIGN_DIFFICULTY_CVAR "wc3_campaign_difficulty"
#define WC3_CAMPAIGN_DIFFICULTY_DEFAULT "1"
#define WC3_CAMPAIGN_LAUNCH_CVAR "wc3_campaign_launch"
/* The difficulty a custom campaign's missions (Campaigns\X.w3n\Map.w3x) start at, which the Custom Campaign screen sets
 * when it opens a campaign: its own pop-up's pick for a campaign of variable difficulty, Normal for any other, apart
 * from the Campaign screen's (1.29.2, measured #859). Not archived: the screen opens at Normal every time. */
#define WC3_CUSTOM_CAMPAIGN_DIFFICULTY_CVAR "wc3_custom_campaign_difficulty"

enum {
    WC3_CAMPAIGN_DIFFICULTY_EASY = 0,
    WC3_CAMPAIGN_DIFFICULTY_NORMAL = 1,
    WC3_CAMPAIGN_DIFFICULTY_HARD = 2,
};

/* A computer player's AI level: common.j's aidifficulty (AI_DIFFICULTY_NEWBIE/NORMAL/INSANE), which the Custom Game
 * and LAN name popups choose (GlobalStrings COMPUTER_NEWBIE/NORMAL/INSANE), lobbySlot_t.difficulty carries and the
 * game hands to GetAIDifficulty; common.ai's MeleeDifficulty() counts the same levels from 1 (MELEE_NEWBIE). */
typedef enum {
    WC3_AI_DIFFICULTY_NEWBIE,
    WC3_AI_DIFFICULTY_NORMAL,
    WC3_AI_DIFFICULTY_INSANE,
    WC3_AI_DIFFICULTY_COUNT,
} wc3AiDifficulty_t;

/* The campaign selector has three choices; Insane (3) remains valid as a
 * gamedifficulty handle, but is not an archived campaign-menu preference. */
static inline bool WC3_ParseCampaignDifficulty(cstring_t text, uint32_t *out) {
    uint32_t difficulty = 0;
    if (!text || !*text || !out) return false;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return false;
        difficulty = difficulty * 10 + (uint32_t)(*text - '0');
        if (difficulty > WC3_CAMPAIGN_DIFFICULTY_HARD) return false;
    }
    *out = difficulty;
    return true;
}

static inline uint32_t WC3_CampaignDifficultyOrNormal(cstring_t text) {
    uint32_t difficulty;
    return WC3_ParseCampaignDifficulty(text, &difficulty)
        ? difficulty : WC3_CAMPAIGN_DIFFICULTY_NORMAL;
}

static inline bool WC3_IsCampaignMap(cstring_t path) {
    return WC3_CampaignMapsOf(path, NULL) != WC3_CAMPAIGN_MAPS_NONE;
}

/* Only fresh map creation uses this preference. Restart overrides, scripted
 * level transitions, and saved-game state belong to separate lifecycle paths. */
static inline uint32_t WC3_InitialGameDifficulty(cstring_t path, cstring_t preference) {
    return WC3_IsCampaignMap(path) ? WC3_CampaignDifficultyOrNormal(preference)
                                   : WC3_CAMPAIGN_DIFFICULTY_NORMAL;
}

#endif
