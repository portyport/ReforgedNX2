/*
 * menu_look.c - the look of the menu: Theme, its video, and the campaign screen's videos
 * (docs/gameplay-and-sound-options.md#the-menus-look). Nothing here touches a game's rules.
 *
 * The storage's 3D scenes are the Classic ones under every graphics set; under Reforged and Definitive the game shows
 * videos in their place, which this engine plays when it was built with a decoder.
 */
#include <stdlib.h>

#include "menu_look.h"
#include "common/edition.h"
#include "common/options_look.h"

static cstring_t const theme_videos[] = {
    [WC3_THEME_ROC] = "webui\\webms\\mainmenu.webm",
    [WC3_THEME_TFT] = "webui\\webms\\mainmenu_tft.webm",
    [WC3_THEME_ROC_SD] = "webui\\webms\\mainmenu_sd.webm",
    [WC3_THEME_TFT_SD] = "webui\\webms\\mainmenu_tft_sd.webm",
    [WC3_THEME_FK] = "webui\\webms\\mainmenu_fk.webm",
    [WC3_THEME_BOTH] = "webui\\webms\\mainmenu.webm",
};

/* The campaign screen's video for each backdrop the campaigns name. */
static struct { cstring_t backdrop, video; } const campaign_videos[] = {
    { "TutorialBackdrop", "roc_prologue" },
    { "HumanBackdrop", "roc_human" },
    { "UndeadBackdrop", "roc_undead" },
    { "OrcBackdrop", "roc_orc" },
    { "NightElfBackdrop", "roc_nightelf" },
    { "NightElfExBackdrop", "tft_nightelf" },
    { "HumanExBackdrop", "tft_human" },
    { "UndeadExBackdrop", "tft_undead" },
    { "OrcExBackdrop", "tft_orc" },
    { "HumanREBackdrop", "fk_human" },
    { "UndeadREBackdrop", "fk_undead" },
};

static int UI_LookCvar(cstring_t name, int fallback) {
    cstring_t const text = mi.Cvar_String ? mi.Cvar_String(name, NULL) : NULL;
    return text && *text ? atoi(text) : fallback;
}

int UI_Theme(void) {
    return Options_Theme(UI_LookCvar("cl_menu_theme", 0), UI_LookCvar("fs_graphics", 0), UI_LookCvar("fs_expansion", 0),
                         UI_LookCvar(WC3_SINGLE_STORAGE_CVAR, 0));
}

uint32_t UI_ThemeVersion(void) {
    int const theme = UI_Theme();
    return theme != WC3_THEME_ROC && theme != WC3_THEME_ROC_SD && theme != WC3_THEME_BOTH;
}

#define LOGO_WIDTH 0.21f /* the art comes out as wide as the editions' logos; the texture is 2:1 */
#define LOGO_HEIGHT 0.105f

/* The logo of a theme. An edition's is a model whose origin is its middle, placed by code since the FDF's offset leaves it
 * off the screen (retail and Warsmash do the same). The one that names no edition is a picture on that frame. */
void UI_PlaceMenuLogo(frameDef_t *sprite, frameDef_t *parent, UIFRAMEPOINT corner, float x, float y) {
    if (!sprite) return;
    bool const neutral = UI_Theme() == WC3_THEME_BOTH;
    frameDef_t *picture = UI_FindChildFrame(sprite, "OpenWorkWorkLogo");
    uint32_t const model = neutral ? 0 : UI_LoadModel("MainMenuLogo", true);
    UI_SetPoint(sprite, corner, parent, corner, x, y);
    if (neutral || model) sprite->Portrait.model = model;
    else mi.Printf("The logo 'MainMenuLogo' did not load\n");
    if (neutral && !picture && (picture = UI_Spawn(FT_TEXTURE, sprite))) {
        strlcpy(picture->Name, "OpenWorkWorkLogo", sizeof(picture->Name));
        UI_SetTexture(picture, "ReplaceableTextures\\WorldEditUI\\WarcraftIIIReforgedLogo.blp", false);
        UI_SetSize(picture, LOGO_WIDTH, LOGO_HEIGHT);
    }
    if (!picture) return;
    UI_SetPoint(picture, FRAMEPOINT_CENTER, parent, corner, x, y);
    UI_SetHidden(picture, !neutral);
}

/* Forsaken Kingdom's theme has its own music and The Frozen Throne's everything else. */
cstring_t UI_ThemeMusic(cstring_t key) {
    if (UI_Theme() == WC3_THEME_FK && !strcmp(key, "GlueMusic")) {
        cstring_t const own = Theme_String("Music", "Forsaken");
        if (own && strcmp(own, "Music")) return own;
    }
    return Theme_String(key, "Default");
}

static bool UI_DrawVideo(cstring_t path) {
    refExport_t *renderer = mi.GetRenderer ? mi.GetRenderer() : NULL;
    if (!mi.DrawBackdrop || !renderer || !renderer->GetUISceneRect || UI_LookCvar("fs_graphics", 0) == 0) return false;
    rect_t const screen = renderer->GetUISceneRect();
    return mi.DrawBackdrop(path, &screen);
}

bool UI_DrawMenuVideo(void) {
    return UI_LookCvar("cl_menu_movie", 1) && UI_DrawVideo(theme_videos[UI_Theme()]);
}

bool UI_DrawCampaignVideo(cstring_t backdrop) {
    if (!backdrop || UI_LookCvar("cl_classic_campaign", 0)) return false;
    FOR_LOOP(i, sizeof(campaign_videos) / sizeof(*campaign_videos)) {
        char path[96];
        if (strcasecmp(campaign_videos[i].backdrop, backdrop)) continue;
        snprintf(path, sizeof(path), "webui\\webms\\%s.webm", campaign_videos[i].video);
        return UI_DrawVideo(path);
    }
    return false;
}

void UI_LookFrame(void) {
    static int shown;
    int const theme = UI_Theme();
    if (shown && shown != theme) {
        UI_ReloadGlueSceneModels();
        UI_RestartMenuMusic();
    }
    shown = theme;
}
