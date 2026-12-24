/*
 * hud_minimap_buttons.c -- the five native buttons right of the minimap.
 *
 * Minimap Signal, Terrain, Ally Color Mode, Creep Display and Formation Movement are native frames in 1.29.2:
 * no FDF in War3.mpq or War3x.mpq authors them. Their art is the MiniMap*Button* family of war3skins.txt,
 * resolved for the recipient's race, and their tooltips are GlobalStrings.fdf's MINIMAP*TOOLTIP keys. The
 * console art behind them supplies the square and round sockets they sit in
 * (docs/games/warcraft-3/minimap-buttons.md).
 */
#include "hud_local.h"
#include "hud_utils.h"
#include "script_console.h"
#include "../g_minimap_markers.h"

#define MINIMAP_BUTTON_COUNT 5 // buttons; Signal, Terrain, Ally Color Mode, Creep Display, Formation, top to bottom
#define MINIMAP_TOOLTIP_SIZE 1024 // bytes; the longest retail tip plus its _UBER body (Ally Color Mode, ~400)

/* One button as the recipient sees it now: the war3skins.txt key stem of its current state and its command.
 * Built per console write in UI_WriteMinimapButtons, consumed by UI_WriteMinimapButton. */
typedef struct {
    cstring_t stem;    /* key before Enabled/Pushed/Disabled, e.g. "MiniMapAllyButtonInactive" */
    cstring_t pushed;  /* pushed-key suffix: "Pushed", or "EnabledPushed" in the formation family */
    cstring_t command; /* server command on click; NULL draws the Disabled art and takes no click */
} minimapButtonArt_t;

static cstring_t const minimap_tooltip_keys[MINIMAP_BUTTON_COUNT] = {
    "MINIMAPSIGNALTOOLTIP",
    "MINIMAPTERRAINTOOLTIP",
    "MINIMAPALLYCOLORTOOLTIP",
    "MINIMAPCREEPCOLORTOOLTIP",
    "FORMATION_TOOLTIP",
};
/* Tops in UI units from a 2560x1440 retail capture (2400 px per unit); the formation socket is round and lower. */
static float const minimap_button_top[MINIMAP_BUTTON_COUNT] = { 0.4567f, 0.4788f, 0.5008f, 0.5229f, 0.5504f };
/* The ally filter's three modes, as 1.29.2 drew them after SetAllyColorFilterState 0, 1 and 2 (#824): player colours
 * the crossed axes (Off), minimap ally colours, the state a game starts in, the handshake (Inactive), minimap and world
 * the handshake under a magnifier (Active). Inactive was taken for player colours while the start state was 0. */
static cstring_t const minimap_ally_stem[] = {
    [WC3_MINIMAP_ALLY_COLOR_PLAYERS] = "MiniMapAllyButtonOff",
    [WC3_MINIMAP_ALLY_COLOR_MINIMAP] = "MiniMapAllyButtonInactive",
    [WC3_MINIMAP_ALLY_COLOR_WORLD] = "MiniMapAllyButtonActive",
};
static char minimap_tooltips[MINIMAP_BUTTON_COUNT][MINIMAP_TOOLTIP_SIZE];

/* Tooltips are "tip\nubertip" from GlobalStrings.fdf, built once per HUD load so a missing key is reported once. */
void UI_LoadMinimapButtons(void) {
    FOR_LOOP(i, MINIMAP_BUTTON_COUNT) {
        char uber_key[64];
        cstring_t key = minimap_tooltip_keys[i], tip = UI_GetString(key), uber;
        snprintf(uber_key, sizeof(uber_key), "%s_UBER", key);
        uber = UI_GetString(uber_key);
        minimap_tooltips[i][0] = '\0';
        if (!tip || !strcmp(tip, key)) {
            fprintf(stderr, "WC3 HUD: GlobalStrings has no %s; that minimap button has no tooltip\n", key);
            continue;
        }
        bool body = uber && strcmp(uber, uber_key);
        snprintf(minimap_tooltips[i], sizeof(minimap_tooltips[i]), "%s%s%s", tip, body ? "\n" : "", body ? uber : "");
    }
}

static uint32_t UI_MinimapButtonImage(gameClient_t *client, cstring_t stem, cstring_t state) {
    char key[96];
    cstring_t path;
    snprintf(key, sizeof(key), "%s%s", stem, state);
    path = Theme_PlayerString(client, key, NULL);
    if (!path || !*path) {
        fprintf(stderr, "WC3 HUD: war3skins.txt has no %s\n", key);
        return 0;
    }
    return GI_ImageIndex(&gi, UI_ResolveTextureAlias(path));
}

static void UI_WriteMinimapButton(gameClient_t *client, uint32_t slot, minimapButtonArt_t const *art) {
    uiSimpleButton_t data = {
        .normal = { .texture = UI_MinimapButtonImage(client, art->stem, "Enabled"), .texcoord = { 0, 0xff, 0, 0xff } },
        .pushed = { .texture = UI_MinimapButtonImage(client, art->stem, art->pushed), .texcoord = { 0, 0xff, 0, 0xff } },
        .disabled = { .texture = UI_MinimapButtonImage(client, art->stem, "Disabled"), .texcoord = { 0, 0xff, 0, 0xff } },
    };
    uiFrame_t frame = { .flags.type = FT_SIMPLEBUTTON, .onclick = art->command };
    uint32_t wide_root = UI_WideRootNumber();
    frame.tooltip = minimap_tooltips[slot][0] ? minimap_tooltips[slot] : NULL;
    UI_SetFrameRect(&frame, 0.1548f, minimap_button_top[slot], 0.0225f, 0.0204f);
    if (wide_root) {
        frame.parent = wide_root;
        frame.points.x[FPP_MIN].relativeTo = UI_PARENT;
        frame.points.y[FPP_MIN].relativeTo = UI_PARENT;
    }
    UI_WriteProxyFrame(&frame, &data, sizeof(data));
}

/* Written with the console layer, so the ally art follows the filter whenever the console is re-sent. */
void UI_WriteMinimapButtons(gameClient_t *client) {
    uint32_t mode = MIN(client->ps.stats[WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR], WC3_MINIMAP_ALLY_COLOR_WORLD);
    minimapButtonArt_t const art[MINIMAP_BUTTON_COUNT] = {
        { "MiniMapSignalButton", "Pushed", "signal" },
        { G_MinimapTerrainShown(client->ps.number) ? "MiniMapTerrainButtonActive" : "MiniMapTerrainButtonInactive",
          "Pushed", "minimapterrain" },
        { minimap_ally_stem[mode], "Pushed", "allycolors" },
        { G_CreepCampMarkersShown(client->ps.number) ? "MiniMapCreepButtonActive" : "MiniMapCreepButtonInactive",
          "Pushed", "creepcamps" },
        { G_FormationOn(client->ps.number) ? "MiniMapFormationOnButton" : "MiniMapFormationOffButton", "EnabledPushed",
          "formation" },
    };
    FOR_LOOP(i, MINIMAP_BUTTON_COUNT)
        if (UI_ConsoleShows(client, CONSOLE_PART_MINIMAP_BUTTON << i)) UI_WriteMinimapButton(client, i, &art[i]);
}
