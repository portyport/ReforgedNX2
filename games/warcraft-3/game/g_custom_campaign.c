#include "g_local.h"
#include "games/warcraft-3/common/w3_testmap.h"
#include "common/w3_campaign.h"

/* Custom campaigns (.w3n, #575) from the game's side: the campaign screen buttons a mission shows or hides, and the
 * next level a mission names. Both act on the campaign the current map is stored in (Campaigns\Duo.w3n\A.w3x). The
 * buttons live in the player's user folder (W3N_ButtonsFile), read and written on each call: scripts call these a
 * few times a mission, and the campaign screen reads the same file. Format: docs/games/warcraft-3/file-docs/w3n.md. */

/* The current map's campaign and its button file; false for a map stored in no campaign. */
static bool G_CustomCampaignFiles(string_t campaign, string_t path, w3nButtons_t *buttons) {
    PATHSTR name;
    if (!W3N_CampaignOfMap(level.map_path, campaign, MAX_PATHLEN) || !W3N_ButtonsFile(campaign, name, sizeof(name)))
        return false;
    path[0] = '\0';
    Game_StoragePath(&gi, GAME_STORAGE_USER, GAME_STORAGE_WRITE, name, path, MAX_PATHLEN);
    if (!path[0]) return fprintf(stderr, "Custom campaign: no user folder for %s\n", name), false;
    W3N_LoadButtons(path, buttons); /* a bad file reads as a campaign never played, and the next change rewrites it */
    return true;
}

/* SetCustomCampaignButtonVisible: button counts from 0 (Blizzard.j's ShowCustomCampaignButton from 1). Outside a
 * campaign it does nothing: what 1.29.2 does there is not measured. */
bool G_CustomCampaignSetButtonVisible(int32_t button, bool visible) {
    PATHSTR campaign, path;
    w3nButtons_t buttons;
    if (button < 0 || button >= W3N_MAX_BUTTONS)
        return fprintf(stderr, "Custom campaign: no button %ld\n", (long)button), false;
    if (!G_CustomCampaignFiles(campaign, path, &buttons)) return false;
    buttons.state[button] = visible ? W3N_BUTTON_SHOWN : W3N_BUTTON_HIDDEN;
    return W3N_SaveButtons(path, &buttons);
}

/* GetCustomCampaignButtonVisible: what a script set, else what war3campaign.w3f authored. */
bool G_CustomCampaignButtonVisible(int32_t button) {
    PATHSTR campaign, path, file;
    w3nButtons_t buttons;
    w3nInfo_t *info = NULL;
    char err[160];
    uint32_t size = 0;
    handle_t data;
    bool shown;
    if (button < 0 || !G_CustomCampaignFiles(campaign, path, &buttons) ||
        snprintf(file, sizeof(file), "%s\\%s", campaign, W3N_INFO_FILE) >= (int)sizeof(file))
        return false;
    if ((data = Game_ReadFile(file, &size))) {
        if (!(info = W3N_DecodeInfo(data, size, err, sizeof(err)))) fprintf(stderr, "Custom campaign: %s: %s\n", file, err);
        gi.MemFree(data);
    }
    shown = W3N_ButtonShown(&buttons, info, (uint32_t)button);
    W3N_FreeInfo(info);
    return shown;
}

/* A mission's next level names another map of its campaign (World Editor lists the campaign's Map Files): the
 * campaign is searched first, as 1.29.2 has the campaign archive open while its maps play. Without this, the bare
 * name would start a map outside the campaign and close the campaign's archive (FS_SetMapContainer). */
bool G_CustomCampaignLevel(cstring_t map, string_t out, uint32_t size) {
    PATHSTR campaign, inner;
    if (!map || !W3N_CampaignOfMap(level.map_path, campaign, sizeof(campaign)) ||
        W3N_CampaignOfMap(map, inner, sizeof(inner)))
        return false;
    return snprintf(out, size, "%s\\%s", campaign, map) < (int)size && Game_FileExists(out);
}

/* The difficulty a map starts at when no level transition carries one. A custom campaign's mission plays at what the
 * Custom Campaign screen set when it opened the campaign (WC3_CUSTOM_CAMPAIGN_DIFFICULTY_CVAR), which 1.29.2 keeps
 * apart from the Campaign screen's (measured, #859); a retail campaign's map at the Campaign screen's; any other at
 * Normal. */
uint32_t G_StartDifficulty(cstring_t map) {
    PATHSTR campaign;
    cstring_t const test = gi.CvarString(W3_TEST_DIFFICULTY, "");
    if (*test) return WC3_CampaignDifficultyOrNormal(test); /* the editor's Preferences > Test Map, for any map */
    if (W3N_CampaignOfMap(map, campaign, sizeof(campaign)))
        return WC3_CampaignDifficultyOrNormal(gi.CvarString(WC3_CUSTOM_CAMPAIGN_DIFFICULTY_CVAR, WC3_CAMPAIGN_DIFFICULTY_DEFAULT));
    return WC3_InitialGameDifficulty(map, WC3_IsCampaignMap(map) ? gi.CvarString(WC3_CAMPAIGN_DIFFICULTY_CVAR, WC3_CAMPAIGN_DIFFICULTY_DEFAULT) : WC3_CAMPAIGN_DIFFICULTY_DEFAULT);
}
