#include "g_local.h"
#include "common/campaign_progress.h"
#include "common/edition.h"

static wc3CampaignProgress_t campaign_progress;
static bool campaign_progress_loaded;

static uint32_t G_CampaignProgressEdition(void) {
    cstring_t expansion = gi.CvarString ? gi.CvarString("fs_expansion", "0") : "0";
    return expansion && atoi(expansion) != 0 ? WC3_CAMPAIGN_EDITION_TFT : WC3_CAMPAIGN_EDITION_ROC;
}

/* 1.29's Blizzard.j numbers each game's campaigns from 0, so the edition being played names the game. 3.0's numbers both
 * in one row: Reign of Chaos 0 to 4, The Frozen Throne from 5. The last Reign of Chaos mission opens the first of the
 * other game there, so the number decides and not the edition. False for a number neither has. */
static bool G_CampaignProgressKey(int32_t campaign, wc3CampaignProgressKey_t *key) {
    uint32_t edition = G_CampaignProgressEdition();
    if (campaign >= 0 && gi.CvarString && atoi(gi.CvarString(WC3_SINGLE_STORAGE_CVAR, "0"))) {
        edition = campaign < WC3_CAMPAIGN_PROGRESS_CAMPAIGNS ? WC3_CAMPAIGN_EDITION_ROC : WC3_CAMPAIGN_EDITION_TFT;
        if (edition == WC3_CAMPAIGN_EDITION_TFT) campaign -= WC3_CAMPAIGN_PROGRESS_CAMPAIGNS;
    }
    if (campaign < 0 || campaign >= WC3_CAMPAIGN_PROGRESS_CAMPAIGNS) return false;
    *key = MAKE(wc3CampaignProgressKey_t, .edition = edition, .campaign = (uint32_t)campaign);
    return true;
}

static bool G_CampaignProgressPath(string_t path, uint32_t path_size) {
    if (!path || !path_size) return false;
    path[0] = '\0';
    Game_StoragePath(&gi, GAME_STORAGE_USER, GAME_STORAGE_WRITE, WC3_CAMPAIGN_PROGRESS_FILENAME, path, path_size);
    return path[0] != '\0';
}

static void G_CampaignProgressEnsureLoaded(void) {
    PATHSTR path;

    if (campaign_progress_loaded) return;
    wc3_campaign_progress_init(&campaign_progress);
    if (G_CampaignProgressPath(path, sizeof(path))) {
        wc3_campaign_progress_load(path, &campaign_progress);
    }
    campaign_progress_loaded = true;
}

static bool G_CampaignProgressCommit(void) {
    PATHSTR path;

    if (!G_CampaignProgressPath(path, sizeof(path))) {
        fprintf(stderr, "Campaign progress: writable user path is unavailable\n");
        return false;
    }
    return wc3_campaign_progress_save(path, &campaign_progress);
}

void G_CampaignProgressResetRuntime(void) {
    wc3_campaign_progress_init(&campaign_progress);
    campaign_progress_loaded = false;
}

bool G_CampaignProgressSetTutorialCleared(bool cleared) {
    uint32_t const edition = G_CampaignProgressEdition();

    G_CampaignProgressEnsureLoaded();
    if (!wc3_campaign_progress_set_tutorial(&campaign_progress, edition, cleared)) return false;
    return G_CampaignProgressCommit();
}

bool G_CampaignProgressSetCampaignAvailable(int32_t campaign, bool available) {
    wc3CampaignProgressKey_t key;

    if (!G_CampaignProgressKey(campaign, &key)) {
        fprintf(stderr, "Campaign progress: invalid campaign index %ld\n", (long)campaign);
        return false;
    }
    G_CampaignProgressEnsureLoaded();
    if (!wc3_campaign_progress_set_campaign(&campaign_progress, key, available)) return false;
    return G_CampaignProgressCommit();
}

bool G_CampaignProgressSetMissionAvailable(int32_t campaign, int32_t mission, bool available) {
    wc3CampaignProgressKey_t key;

    if (!G_CampaignProgressKey(campaign, &key) || mission < 0 || mission >= WC3_CAMPAIGN_PROGRESS_MISSIONS) {
        fprintf(stderr, "Campaign progress: invalid campaign/mission index %ld/%ld\n",
                (long)campaign, (long)mission);
        return false;
    }
    key.mission = (uint32_t)mission;
    G_CampaignProgressEnsureLoaded();
    if (!wc3_campaign_progress_set_mission(&campaign_progress, key, available)) return false;
    return G_CampaignProgressCommit();
}

/* 3.0's file of the map set `map` is from; a map outside both folders follows the cvar, as the campaign screen does.
 * The old Maps\Campaign\ paths resolve to the classic files (casc_reader.inc). */
static cstring_t G_CampaignInfoFile(cstring_t map) {
    wc3CampaignMaps_t maps = WC3_CampaignMapsOf(map, NULL);
    if (maps == WC3_CAMPAIGN_MAPS_NONE)
        maps = WC3_PreferredCampaignMaps(atoi(gi.CvarString(WC3_CAMPAIGN_MAPS_CVAR, "0")),
                                         atoi(gi.CvarString("r_graphics", "0")));
    return maps == WC3_CAMPAIGN_MAPS_REFORGED ? "UI\\CampaignInfoReforged.txt" : "UI\\CampaignInfoClassic.txt";
}

/* A loaded custom CampaignFile is authoritative for both a jump and a victory. */
static handle_t G_CampaignStrings(uint32_t edition, cstring_t map, uint32_t *size) {
    cstring_t file = Theme_String("CampaignFile", "Default");
    handle_t data = NULL;
    if (file && strcmp(file, "CampaignFile") && strcmp(file, "Default")) data = Game_ReadFile(file, size);
    if (!data) data = Game_ReadFile(G_CampaignInfoFile(map), size);
    if (!data && edition == WC3_CAMPAIGN_EDITION_TFT) data = Game_ReadFile("UI\\CampaignStrings_exp.txt", size);
    return data ? data : Game_ReadFile("UI\\CampaignStrings.txt", size);
}

/* 1.29.2 counts every MissionN, including secrets and interludes. Jump without awarding a victory (#623). */
void G_CampaignJump(cstring_t args) {
    char race[16], number[4], extra[2];
    PATHSTR target;
    uint32_t size = 0;
    if (!level.setup.campaign_session || !WC3_IsCampaignMap(level.map_path) ||
        sscanf(args, "%15s %3[0-9] %1s", race, number, extra) != 2) return;
    uint32_t edition = G_CampaignProgressEdition();
    int32_t campaign = wc3_campaign_progress_campaign_index(edition, race);
    uint32_t mission = (uint32_t)atoi(number);
    if (campaign < 0 || !mission || mission > WC3_CAMPAIGN_PROGRESS_MISSIONS) return;
    wc3CampaignProgressKey_t key = { edition, (uint32_t)campaign, mission - 1 };
    handle_t data = G_CampaignStrings(edition, level.map_path, &size);
    if (!data) {
        fprintf(stderr, "motherland: cannot read campaign strings\n");
        return;
    }
    bool found = wc3_campaign_mission_map(key, data, size, target);
    gi.MemFree(data);
    if (found) G_RequestChangeLevel(target, false);
}

/* Only an accepted authored victory for a human-controlled, map-backed stock
 * campaign mission awards progress. The developer win command does not call
 * this entry point; it uses G_RemovePlayerWithResult directly. */
bool G_CampaignProgressRecordVictory(uint32_t player_num) {
    wc3CampaignProgressKey_t key;
    uint32_t edition, size = 0;
    handle_t data = NULL;
    gameClient_t *client;
    bool found = false;

    if (!level.mapinfo || !level.map_path[0] || player_num >= game.max_clients ||
        player_num >= MAX_PLAYERS || level.setup.difficulty > 3 ||
        !level.mapinfo->players[player_num].used ||
        level.mapinfo->players[player_num].playerType != kPlayerTypeHuman ||
        !(client = G_GetPlayerClientByNumber(player_num)) || !client->connected ||
        !client->jass.removed || client->ps.stats[PLAYERSTATE_GAME_RESULT] != 0 ||
        !gi.AccessAsset || !gi.MemFree) return false;

    /* This is profile completion for single-player missions, not multiplayer
     * sessions run against campaign maps. */
    FOR_LOOP(i, game.max_clients) {
        gameClient_t const *other = game.clients + i;
        if (other != client && other->connected && other->ps.number != player_num) return false;
    }

    edition = G_CampaignProgressEdition();
    data = G_CampaignStrings(edition, level.map_path, &size);
    if (!data) return false;
    found = wc3_campaign_progress_resolve_map(edition, level.map_path, data, size, &key);
    gi.MemFree(data);
    if (!found) return false;
    G_CampaignProgressEnsureLoaded();
    if (!wc3_campaign_progress_complete_mission(&campaign_progress, key, level.setup.difficulty)) return false;
    return G_CampaignProgressCommit();
}
