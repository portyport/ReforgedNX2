/*
 * campaign_files.c - which campaign file of a 3.0.1 storage the campaign screen reads
 * (docs/games/warcraft-3/campaign-progress.md).
 */
#include "campaign_files.h"

#define CAMPAIGN_FILE_CLASSIC "UI\\CampaignInfoClassic.txt"
#define CAMPAIGN_FILE_REFORGED "UI\\CampaignInfoReforged.txt"
#define CAMPAIGN_FILE_FORSAKEN "UI\\CampaignInfoDLC01.txt"

static cstring_t const maps_labels[] = { "Classic Maps", "Reforged Maps" };

static bool CampaignFiles_Exists(cstring_t name) {
    void *data = NULL;
    int const size = mi.FS_ReadFile(name, &data);
    if (data) mi.FS_FreeFile(data);
    return size > 0;
}

static wc3CampaignMaps_t CampaignFiles_Maps(void) {
    return WC3_PreferredCampaignMaps(atoi(mi.Cvar_String(WC3_CAMPAIGN_MAPS_CVAR, "0")),
                                     atoi(mi.Cvar_String("r_graphics", "0")));
}

cstring_t CampaignFiles_Name(void) {
    static bool said;
    cstring_t name;

    if (!mi.FS_ReadFile || !mi.Cvar_String) return NULL; /* a test's reduced import table */
    name = CampaignFiles_Maps() == WC3_CAMPAIGN_MAPS_REFORGED ? CAMPAIGN_FILE_REFORGED : CAMPAIGN_FILE_CLASSIC;
    if (!CampaignFiles_Exists(name)) return NULL;
    /* Its maps are encrypted, and this program does not read around that. */
    if (!said && CampaignFiles_Exists(CAMPAIGN_FILE_FORSAKEN)) {
        fprintf(stderr, "Campaign screen: the Forsaken Kingdom campaigns are not listed: their maps are encrypted.\n");
        said = true;
    }
    return name;
}

void CampaignFiles_Localize(string_t text, size_t size) {
    cstring_t const value = text && *text ? UI_GetString(text) : NULL;
    if (value && value != text) snprintf(text, size, "%s", value);
}

bool CampaignFiles_Playable(cstring_t path) {
    cstring_t const dot = path ? strrchr(path, '.') : NULL;
    return dot && (!strcasecmp(dot, ".w3m") || !strcasecmp(dot, ".w3x"));
}

bool CampaignFiles_Cinematic(cstring_t path) {
    cstring_t const dot = path ? strrchr(path, '.') : NULL;
#ifdef BZ_FFMPEG
    if (dot && !strcasecmp(dot, ".avi")) return true;
#endif
    return dot && (!strcasecmp(dot, ".mdl") || !strcasecmp(dot, ".mdx"));
}

void CampaignFiles_MoviePath(cstring_t names, string_t out, size_t size) {
    size_t used = 0;
    out[0] = '\0';
    for (cstring_t at = names; at && *at;) {
        int const length = (int)strcspn(at, ";");
        PATHSTR name, path;
        snprintf(name, sizeof(name), "%.*s", length, at);
        bool const folder = strpbrk(name, "\\/") != NULL;
        snprintf(path, sizeof(path), "%s%.200s%s", folder ? "" : "Movies\\", name, folder || strchr(name, '.') ? "" : ".mpq");
        if (length && used + strlen(path) + 2 <= size)
            used += (size_t)snprintf(out + used, size - used, "%s%s", used ? ";" : "", path);
        at += length + (at[length] == ';');
    }
}

void CampaignFiles_CreateMapsMenu(frameDef_t *parent, frameDef_t const *look, frameDef_t *below) {
    frameDef_t *select, *menu, *title;

    if (!parent || !look || !below) return;
    select = UI_FindChildFrame(parent, "CampaignMapsSelect");
    if (!CampaignFiles_Name()) {
        if (select) UI_SetHidden(select, true);
        return;
    }
    if (!select) {
        if (!(select = UI_CloneFrameTree(look, parent))) return;
        snprintf(select->Name, sizeof(select->Name), "CampaignMapsSelect");
        select->AnyPointsSet = false; /* the clone kept the Difficulty backdrop's anchor */
        UI_SetSize(select, 0.19f, 0.036f);
        UI_SetPoint(select, FRAMEPOINT_BOTTOMRIGHT, below, FRAMEPOINT_TOPRIGHT, 0, 0.008f);
    }
    menu = UI_FindChildFrame(select, "CampaignPopupMenuMenu");
    title = UI_FindChildFrame(select, "CampaignPopupMenuTitleTextTemplate");
    if (!menu || !title) {
        fprintf(stderr, "UI: campaign screen: the maps pop-up could not be built from DifficultySelect\n");
        UI_SetHidden(select, true);
        return;
    }
    UI_SetHidden(select, false);
    UI_MenuClearItems(menu);
    FOR_LOOP(i, sizeof(maps_labels) / sizeof(maps_labels[0])) UI_MenuAddItem(menu, maps_labels[i], i);
    UI_SetOnClick(menu, "%s", "menu_single_player_maps %u");
    UI_SetHidden(menu, true);
    UI_SetText(title, "%s", maps_labels[CampaignFiles_Maps() == WC3_CAMPAIGN_MAPS_REFORGED]);
}
