/* Serializes the stock Loading.fdf tree before gameplay UI exists. */
#include "hud_local.h"
#include "hud_utils.h"
#include "../generated/loading_slot.h"

#define LOADING_TEXT_LINES 12 // lines; 1.29.2 draws no more of LoadingText, wrapped lines counted (probe maps, #516)

/* WC3 has twelve playable slots; engine MAX_CLIENTS exceeds the W3I player array. */
static LoadingSlot_t loadslot[PLAYER_NEUTRAL_AGGRESSIVE];
static cstring_t const loadrace[] = { "RANDOM", "HUMAN", "ORC", "UNDEAD", "NIGHT_ELF" };

/* The native zero-size loading bar gets its geometry from its MDX, not a portrait viewport. */
void UI_LoadHudLoading(void) {
    if (!LoadingScreen_Load(&hud.loading)) {
        fprintf(stderr, "UI_LoadHudLoading: missing Loading.fdf\n");
        return;
    }
    LoadingSlot_t tmpl;
    memset(loadslot, 0, sizeof(loadslot));
    if (!LoadingSlot_Load(&tmpl)) return;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        frameDef_t *row = UI_CloneFrameTree(tmpl.LoadingPlayerSlot, hud.loading.LoadingMeleePlayerContainer);
        if (!LoadingSlot_Bind(&loadslot[i], row)) return;
        UI_SetHidden(row, true);
        UI_SetHidden(loadslot[i].LoadingPlayerSlotLevel, true);
        UI_SetHidden(loadslot[i].LoadingPlayerSlotReadyHighlight, true);
    }
    /* Loading.fdf has no key for it: the cap is the native frame's, measured (docs/games/warcraft-3/loading-screen.md). */
    if (hud.loading.LoadingText) hud.loading.LoadingText->Font.LabelFlags |= UILABEL_MAX_LINES(LOADING_TEXT_LINES);
    if (hud.loading.LoadingBar) {
        hud.loading.LoadingBar->Portrait.model = UI_LoadModel("LoadingProgressBar", true);
        hud.loading.LoadingBar->Stat = UI_STAT_LOADING_PROGRESS;
        UI_SetText(hud.loading.LoadingBar, "#0");
    }
    if (hud.loading.LoadingBarText) {
        hud.loading.LoadingBarText->Stat = UI_STAT_LOADING_STATUS_TEXT;
        hud.loading.LoadingBarText->Tip = UI_GetString("LOADING_PRESS_A_KEY");
    }
}

/* The humans in this game, not the map's human slots (#519). SV_ApplyLobbySettings resolves a lobby's roster before
 * the layout is written: a human slot a client took stays human, an open or unoccupied one becomes no player. A game
 * started without a lobby (`map` from the command line, like 1.29.2's -loadfile) has only the local player; a client
 * that connects to it later joins a game already running and never waits for anyone. */
static uint32_t loading_humans(mapInfo_t const *info) {
    uint32_t humans = 0;
    bool lobby = false;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        lobby |= info && info->players[i].lobbyResolved;
        humans += info && info->players[i].used && info->players[i].playerType == kPlayerTypeHuman;
    }
    return lobby ? humans : MIN(humans, 1);
}

static cstring_t loading_text(mapInfo_t const *info, cstring_t text) { return text && *text ? G_MapString(info, text) : " "; }

/* The row's ready highlight (Loading.fdf: a half-transparent green SHADE) becomes a bar that fills with that
 * player's loading progress and stays full once they are in (CS_LOADING_PROGRESS, UI_STAT_LOADING_PLAYER_PROGRESS).
 * Green team colour is the solid green the highlight was authored with. */
static void loading_progress_bar(frameDef_t *bar, uint32_t player, bool computer) {
    if (!bar || player >= UI_LOADING_PLAYERS) return;
    /* A computer player has nothing to load: its row is ready from the start, as in the original. */
    bar->Type = computer ? FT_TEXTURE : FT_SIMPLESTATUSBAR;
    bar->Stat = computer ? 0 : UI_STAT_LOADING_PLAYER_PROGRESS + player;
    UI_SetTexture(bar, "ReplaceableTextures\\TeamColor\\TeamColor06.blp", false);
    bar->Color = (color32_t){ 255, 255, 255, 128 };
    UI_SetHidden(bar, false);
}

/* Repeat native rows using their authored stride; only participating lobby slots enter this list. */
static void loading_players(mapInfo_t const *info) {
    frameDef_t *pane = hud.loading.LoadingMeleePlayerContainer;
    uint32_t count = 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE)
        if (info->players[i].used && (info->players[i].playerType == kPlayerTypeHuman ||
            info->players[i].playerType == kPlayerTypeComputer)) count++;
    uint32_t rows = (count + 1) / 2, n = 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) UI_SetHidden(loadslot[i].LoadingPlayerSlot, true);
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        mapPlayer_t const *player = &info->players[i];
        if (!player->used || (player->playerType != kPlayerTypeHuman && player->playerType != kPlayerTypeComputer)) continue;
        LoadingSlot_t *slot = &loadslot[n];
        frameDef_t *row = slot->LoadingPlayerSlot;
        /* The container supplies the first column; the template supplies row and column spacing. */
        UI_SetPoint(row, FRAMEPOINT_TOPLEFT, pane, FRAMEPOINT_LEFT, (n / rows) * pane->Width, (rows * 0.5f - n % rows) * row->Height);
        UI_SetText(slot->LoadingPlayerSlotName, "%s", loading_text(info, player->playerName));
        UI_SetText(slot->LoadingPlayerSlotRace, "%s", UI_GetString(loadrace[player->playerRace]));
        loading_progress_bar(slot->LoadingPlayerSlotReadyHighlight, (uint32_t)i,
                             player->playerType == kPlayerTypeComputer);
        UI_SetHidden(row, false);
        n++;
    }
}

/* Resolve W3I presentation before the server publishes the loading-only media table. */
void UI_WriteLoadingLayout(edict_t *ent, mapInfo_t const *info) {
    cstring_t title = info && info->loadingScreenTitle && *info->loadingScreenTitle ? info->loadingScreenTitle :
                   info ? info->mapName : NULL;
    uint32_t model = 0, seq = 0;
    bool melee = info && info->campaignBackgroundNumber == (uint32_t)-1 &&
                 (!info->loadingScreenModel || !*info->loadingScreenModel);

    if (!hud.loading.Loading) return;
    /* Shown once this player has loaded: retail's text while the others are still loading, or the single-player
     * "press a key" prompt (cl_loading_wait). It was "Continue playing" (CONTINUE_PLAYING), which 1.29.2 never shows
     * here, and the map's human slots chose between them, so a custom map with several said WAITING FOR OTHER
     * PLAYERS in single player (#519). */
    if (hud.loading.LoadingBarText)
        hud.loading.LoadingBarText->Tip = UI_GetString(loading_humans(info) > 1 ? "LOADING_WAITING_FOR_PLAYERS"
                                                                                  : "LOADING_PRESS_A_KEY");
    /* The custom panel anchors its title on the right; stock melee art requires the other FDF panel. */
    UI_SetHidden(hud.loading.LoadingCustomPanel, melee);
    UI_SetHidden(hud.loading.LoadingMeleePanel, !melee);
    if (melee) {
        UI_SetText(hud.loading.LoadingMeleeMapName, "%s", loading_text(info, info->mapName));
        UI_SetHidden(hud.loading.LoadingMeleeGameTypeLabel, true);
        UI_SetHidden(hud.loading.LoadingMeleeGameTypeValue, true);
        hud.loading.MinimapImage->Type = FT_MINIMAP;
        hud.loading.MinimapImage->ui_flags |= UIFLAG_MINIMAP_PREVIEW;
        UI_SetText(hud.loading.MinimapImage, "%s", gi.GetConfigstring(CS_ASSET_SCOPE));
        UI_SetHidden(hud.loading.MinimapImage, info->flags & hide_minimap_in_preview_screens);
        loading_players(info);
    }
    if (hud.loading.LoadingTitleText)
        UI_SetText(hud.loading.LoadingTitleText, "%s", loading_text(info, title));
    if (hud.loading.LoadingSubtitleText)
        UI_SetText(hud.loading.LoadingSubtitleText, "%s", loading_text(info, info ? info->loadingScreenSubtitle : NULL));
    if (hud.loading.LoadingText)
        UI_SetText(hud.loading.LoadingText, "%s", loading_text(info, info ? info->loadingScreenText : NULL));
    /* Loading.fdf authors screen-space sprites; portrait conversion discarded their native geometry. */
    if (info && info->loadingScreenModel && *info->loadingScreenModel) {
        model = UI_LoadModel(info->loadingScreenModel, false);
    } else if (info && info->campaignBackgroundNumber != (uint32_t)-1) {
        stbIniCache_t data = { 0 };
        PATHSTR path;
        char key[16];
        Stb_IniCacheLoad(&data, "UI\\WorldEditData.txt");
        snprintf(key, sizeof(key), "%02u", (unsigned)info->campaignBackgroundNumber);
        cstring_t row = Stb_IniCacheFind(&data, "LoadingScreens", key);
        if (UI_ParseLoadingRow(row, &seq, path)) model = UI_LoadModel(path, false);
        else fprintf(stderr, "UI_WriteLoadingLayout: invalid LoadingScreens[%s]: %s\n", key, row ? row : "(missing)");
        Stb_IniCacheFree(&data);
    } else {
        model = UI_LoadModel("LoadingMeleeBackground", true);
    }
    if (hud.loading.LoadingBackground) {
        hud.loading.LoadingBackground->Portrait.model = model;
        UI_SetText(hud.loading.LoadingBackground, "#!%u", (unsigned)seq);
    }
    UI_WriteLayout(ent, hud.loading.Loading, LAYER_LOADING);
}
