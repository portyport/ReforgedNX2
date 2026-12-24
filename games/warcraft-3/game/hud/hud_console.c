/*
 * hud_console.c — ConsoleUI backdrop, minimap, resource bar.
 *
 * Draws the static chrome of the in-game HUD: the textured console
 * frame at top/bottom, the minimap viewport rect, and the gold/lumber/
 * supply/upkeep resource bar.
 *
 * Blizzard's templates supply the skin; C code handles the final
 * composition and the minimap extension.
 */

#include "hud_local.h"
#include "hud_window_state.h"
#include "upkeep_notice.h"
#include "hud_parts.h"
#include "script_console.h"

#define RESOURCE_TOOLTIP_TIP_SIZE 256
#define RESOURCE_TOOLTIP_UBERTIP_SIZE 2048
#define TIME_OF_DAY_TOOLTIP_SIZE 512

typedef struct {
    char tip[RESOURCE_TOOLTIP_TIP_SIZE];
    char ubertip[RESOURCE_TOOLTIP_UBERTIP_SIZE];
} resourceTooltipText_t;

static resourceTooltipText_t resource_tooltips[4];
static char time_of_day_tooltip[TIME_OF_DAY_TOOLTIP_SIZE];

static cstring_t UI_OptionalGlobalString(cstring_t key) {
    cstring_t value;

    if (!key || !*key) return NULL;
    value = UI_GetString(key);
    return value && strcmp(value, key) ? value : NULL;
}

static cstring_t UI_GlobalStringOrFallback(cstring_t key, cstring_t fallback) {
    cstring_t value = UI_OptionalGlobalString(key);
    return value ? value : fallback;
}

cstring_t UI_UpkeepLabel(uint32_t tier) {
    if (tier > 1) return UI_GlobalStringOrFallback("UPKEEP_HIGH", "High Upkeep");
    if (tier == 1) return UI_GlobalStringOrFallback("UPKEEP_LOW", "Low Upkeep");
    return UI_GlobalStringOrFallback("UPKEEP_NONE", "No Upkeep");
}

static void UI_FormatTimeOfDayTooltip(void) {
    cstring_t tip = UI_GlobalStringOrFallback(
        "TIME_OF_DAY_TOOLTIP", "Time of Day ( |Cfffed312%s|R )");
    cstring_t ubertip = UI_GlobalStringOrFallback(
        "TIME_OF_DAY_UBERTIP",
        "This is the current time of day.|N |NThe time of day can affect visibility of units and the use of some abilities.");
    cstring_t value = strstr(tip, "%s");

    /* Retail's GlobalStrings.fdf owns both the wording and the yellow time
     * color. Keep that markup intact, but substitute a client-side token so a
     * static svc_layout continues to show the live replicated clock value. */
    if (value) {
        size_t prefix = (size_t)(value - tip);
        snprintf(time_of_day_tooltip, sizeof(time_of_day_tooltip),
                 "%.*s{time}%s\n%s", (int)prefix, tip, value + 2, ubertip);
    } else {
        snprintf(time_of_day_tooltip, sizeof(time_of_day_tooltip),
                 "%s\n%s", tip, ubertip);
    }
}

static void UI_AppendTooltipText(string_t out, uint32_t out_size, cstring_t text) {
    uint32_t used;

    if (!out || !out_size || !text || !*text) return;
    used = (uint32_t)strlen(out);
    if (used >= out_size - 1) return;
    snprintf(out + used, out_size - used, "%s", text);
}

static bool UI_HasLumberUpkeepTax(void) {
    FOR_LOOP(i, game.constants.upkeepLumberTaxCount) {
        if (game.constants.upkeepLumberTax[i] > 0.0001f) return true;
    }
    return false;
}

static bool UI_UpkeepBodyHasTierRanges(cstring_t text) {
    uint32_t ranges = 0;

    if (!text) return false;
    for (cstring_t p = text; *p; p++) {
        cstring_t q;
        if (!isdigit((unsigned char)*p)) continue;
        q = p;
        while (isdigit((unsigned char)*q)) q++;
        if (*q == '-' && isdigit((unsigned char)q[1])) {
            ranges++;
            p = q;
        }
    }
    return ranges >= 2;
}

static void UI_FormatUpkeepLegend(string_t out, uint32_t out_size,
                                  cstring_t info, bool use_wood_info) {
    uint32_t tier_count;

    if (!out || !out_size || !info || !*info) return;
    /* Thresholds delimit tiers; the final tier lies above the final threshold.
     * Tax arrays may be shorter, in which case gameplay clamps to their last
     * authored rate through G_GetUpkeep*RateForTier(). */
    tier_count = MIN(game.constants.upkeepUsageCount + 1, MAX_UPKEEP_TIERS + 1);

    FOR_LOOP(tier, tier_count) {
        int32_t lower = 0;
        int32_t upper;
        int32_t gold_rate = G_GetUpkeepGoldRateForTier(tier);
        int32_t lumber_rate = G_GetUpkeepLumberRateForTier(tier);
        cstring_t label = UI_UpkeepLabel(tier);
        char line[512];

        if (tier > 0 && tier - 1 < game.constants.upkeepUsageCount)
            lower = (int32_t)game.constants.upkeepUsage[tier - 1] + 1;
        if (tier < game.constants.upkeepUsageCount) {
            upper = (int32_t)game.constants.upkeepUsage[tier];
        } else if (game.constants.foodCeiling > 0) {
            upper = game.constants.foodCeiling;
        } else {
            /* Split Warcraft INFO formats require a min/max pair. If gameplay
             * has no food ceiling, keep the final reachable tier visible with
             * a compact fallback rather than silently dropping High Upkeep. */
            if (use_wood_info) {
                snprintf(line, sizeof(line), "|n%ld+ Food: %s|R (%ld%% G, %ld%% L)",
                         (long)lower, label, (long)gold_rate, (long)lumber_rate);
            } else {
                snprintf(line, sizeof(line), "|n%ld+ Food: %s|R (%ld%% income)",
                         (long)lower, label, (long)gold_rate);
            }
            UI_AppendTooltipText(out, out_size, line);
            continue;
        }

        if (upper < lower) continue;
        if (use_wood_info) {
            snprintf(line, sizeof(line), info, (int)lower, (int)upper, label,
                     (int)gold_rate, (int)lumber_rate);
        } else {
            snprintf(line, sizeof(line), info, (int)lower, (int)upper, label,
                     (int)gold_rate);
        }
        UI_AppendTooltipText(out, out_size, line);
    }
}

static void UI_FormatUpkeepUbertip(string_t out, uint32_t out_size) {
    cstring_t base = UI_OptionalGlobalString("RESOURCE_UBERTIP_UPKEEP");
    cstring_t info = NULL;
    bool wood_tax = UI_HasLumberUpkeepTax();
    bool use_wood_info = false;

    if (!out || !out_size) return;
    out[0] = '\0';
    if (base) UI_AppendTooltipText(out, out_size, base);

    /* Some data versions embed the whole tier table directly in the base
     * Ubertip. Preserve that authored/localized table. Otherwise prefer the
     * split INFO key and finally fall back to the retail row shape so older or
     * incomplete data still explains every reachable upkeep tier. */
    if (UI_UpkeepBodyHasTierRanges(base)) return;
    if (wood_tax) {
        info = UI_OptionalGlobalString("RESOURCE_UBERTIP_UPKEEP_INFO_WOOD");
        use_wood_info = info != NULL;
    }
    if (!info) info = UI_OptionalGlobalString("RESOURCE_UBERTIP_UPKEEP_INFO");
    if (!info) {
        info = UI_OptionalGlobalString("RESOURCE_UBERTIP_UPKEEP_INFO_WOOD");
        use_wood_info = info != NULL;
    }
    if (!info) {
        info = wood_tax
            ? "|n%d-%d Food: %s|R (%d%% G, %d%% L)"
            : "|n%d-%d Food: %s|R (%d%% income)";
        use_wood_info = wood_tax;
    }
    UI_FormatUpkeepLegend(out, out_size, info, use_wood_info);
}

#ifdef BZ_TESTS
bool UI_TestUpkeepBodyHasTierRanges(cstring_t text) {
    return UI_UpkeepBodyHasTierRanges(text);
}

void UI_TestFormatUpkeepLegend(string_t out, uint32_t out_size, cstring_t info, bool use_wood_info) {
    if (out && out_size) out[0] = '\0';
    UI_FormatUpkeepLegend(out, out_size, info, use_wood_info);
}

static void UI_SetResourceTooltip(frameDef_t *frame, resourceTooltipText_t *storage,
                                  cstring_t label_key, cstring_t label_fallback, cstring_t ubertip_key);

/* The gold tooltip as the wire carries it: its Tip, a newline and its Ubertip (UI_CopyFrameBase). */
cstring_t UI_TestResourceTooltip(void) {
    static char text[RESOURCE_TOOLTIP_TIP_SIZE + RESOURCE_TOOLTIP_UBERTIP_SIZE + 2];
    resourceTooltipText_t storage;
    frameDef_t frame = { 0 };
    UI_SetResourceTooltip(&frame, &storage, "COLON_GOLD", "Gold:", "RESOURCE_UBERTIP_GOLD");
    snprintf(text, sizeof(text), "%s\n%s", frame.Tip, frame.Ubertip ? frame.Ubertip : "");
    return text;
}
#endif

static void UI_SetResourceTooltip(frameDef_t *frame, resourceTooltipText_t *storage,
                                  cstring_t label_key, cstring_t label_fallback,
                                  cstring_t ubertip_key) {
    cstring_t label;
    cstring_t body;

    if (!frame || !storage) return;
    label = UI_GlobalStringOrFallback(label_key, label_fallback);
    body = UI_OptionalGlobalString(ubertip_key);
    /* {value} is expanded on the client from this frame's Stat binding. This
     * deliberately follows the same replicated playerstate used to draw the
     * resource bar instead of freezing the value into an older layout packet. */
    /* All detail: with Enhanced Tooltips off 1.29.2 shows no resource tooltip. */
    snprintf(storage->tip, sizeof(storage->tip), "%c%s {value}", UI_TOOLTIP_DETAIL_BEGIN, label);
    snprintf(storage->ubertip, sizeof(storage->ubertip), "%s", body ? body : "");
    frame->Tip = storage->tip;
    frame->Ubertip = storage->ubertip[0] ? storage->ubertip : NULL;
}

static void UI_SetUpkeepTooltip(frameDef_t *frame, resourceTooltipText_t *storage,
                                uint32_t tier, int32_t gold_rate) {
    cstring_t upkeep_label;
    cstring_t upkeep_prefix;
    cstring_t income_prefix;

    if (!frame || !storage) return;
    upkeep_label = UI_UpkeepLabel(tier);
    upkeep_prefix = UI_GlobalStringOrFallback("COLON_UPKEEP", "Upkeep:");
    income_prefix = UI_GlobalStringOrFallback("COLON_GOLD_INCOME_RATE", "Gold Income Rate:");

    /* UPKEEP_* strings carry their own Warcraft color prefix and intentionally
     * omit the reset. Close it before the income-rate line so the following
     * authored text does not inherit the tier color. */
    snprintf(storage->tip, sizeof(storage->tip), "%c%s %s|R|n%s %ld%%", UI_TOOLTIP_DETAIL_BEGIN,
             upkeep_prefix, upkeep_label, income_prefix, (long)gold_rate);
    UI_FormatUpkeepUbertip(storage->ubertip, sizeof(storage->ubertip));
    frame->Tip = storage->tip;
    frame->Ubertip = storage->ubertip[0] ? storage->ubertip : NULL;
}

/* Retail 1.30+ ConsoleUI.fdf hangs ConsoleTexture05/06 tiles 0.256 outside the authored 4:3 root; classic
 * archives author none.  They are hidden once at load and never sent: a window wider than 4:3 shows the world
 * beside the console instead of wall art, so their deferred images are never registered
 * (docs/architecture/ui-canvas.md). */
static void UI_HideConsoleWideChrome(void) {
    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t *it = frames + i;
        if (it->inuse && it->Parent == hud.console.ConsoleUI && it->Type == FT_TEXTURE &&
            UI_IsWideChromeKey(UI_ImageKey(it->Texture.Image)))
            UI_SetHidden(it, true);
    }
}

/* 3.x hangs the console's tiles in bars of their own, sides included, and draws it across a wide window. The bars
 * give no points, which leaves a SIMPLEFRAME on its parent's rectangle. */
static void UI_PlaceConsoleBars(void) {
    static cstring_t const bars[] = { "ConsoleTopBar", "ConsoleBottomBar", "ConsoleBottomBarOverlay" };
    FOR_LOOP(i, sizeof(bars) / sizeof(*bars)) {
        frameDef_t *bar = UI_FindFrame(bars[i]);
        if (bar && !bar->AnyPointsSet) UI_SetAllPoints(bar);
    }
}

/* 3.x's console has a frame for each bar. The four pictures of 1.29.2's each hold a piece of both and go only with both. */
static void UI_ShowConsoleBars(gameClient_t const *client) {
    static struct { cstring_t name; uint32_t part; } const bars[] = {
        { "ConsoleTopBar", CONSOLE_PART_TOP },
        { "ConsoleBottomBar", CONSOLE_PART_BOTTOM },
        { "ConsoleBottomBarOverlay", CONSOLE_PART_BOTTOM },
    };
    uint32_t const both = CONSOLE_PART_TOP | CONSOLE_PART_BOTTOM;
    bool const none = (UI_ScriptConsole(client)->hidden & both) == both;
    FOR_LOOP(i, sizeof(bars) / sizeof(*bars)) {
        frameDef_t *const bar = UI_FindFrame(bars[i].name);
        if (bar) UI_SetHidden(bar, !UI_ConsoleShows(client, bars[i].part));
    }
    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t *it = frames + i;
        if (it->inuse && it->Parent == hud.console.ConsoleUI && it->Type == FT_TEXTURE &&
            !UI_IsWideChromeKey(UI_ImageKey(it->Texture.Image)))
            UI_SetHidden(it, none);
    }
}

void UI_LoadHudConsole(void) {
    if (hud.console.ConsoleUI) return;
    /* ResourceBar.fdf references global resource/upkeep strings indirectly;
     * load that catalog explicitly instead of relying on another HUD panel to
     * have parsed it first. Missing strings degrade to descriptive fallbacks. */
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    if (!ConsoleUI_Load(&hud.console)) return;
    UI_LoadMinimapButtons();
    UI_SetAllPoints(hud.console.ConsoleUI);
    UI_HideConsoleWideChrome();
    UI_PlaceConsoleBars();
    ResourceBar_Load(&hud.res);
    UI_SetParent(hud.res.ResourceBarFrame, hud.console.ConsoleUI);
    UI_SetPoint(hud.res.ResourceBarFrame, FRAMEPOINT_TOPRIGHT, hud.console.ConsoleUI, FRAMEPOINT_TOPRIGHT, 0.0f, 0.0f);
    if (UpperButtonBar_Load(&hud.upper)) {
        /* UpperButtonBar.fdf is a separate authored root. Attach it to the
         * serialized ConsoleUI tree and bind the same server actions used by
         * the default F9-F12 bindings in share/config.cfg. */
        UI_SetParent(hud.upper.UpperButtonBarFrame, hud.console.ConsoleUI);
        UI_SetOnClick(hud.upper.UpperButtonBarQuestsButton, "quests");
        UI_SetOnClick(hud.upper.UpperButtonBarMenuButton, "menu");
        UI_SetOnClick(hud.upper.UpperButtonBarAlliesButton, "allies");
        UI_SetOnClick(hud.upper.UpperButtonBarChatButton, "log");
        snprintf(hud.upper_cmds[0], sizeof(hud.upper_cmds[0]), "%s", hud.upper.UpperButtonBarQuestsButton->OnClick);
        snprintf(hud.upper_cmds[1], sizeof(hud.upper_cmds[1]), "%s", hud.upper.UpperButtonBarMenuButton->OnClick);
        snprintf(hud.upper_cmds[2], sizeof(hud.upper_cmds[2]), "%s", hud.upper.UpperButtonBarAlliesButton->OnClick);
        snprintf(hud.upper_cmds[3], sizeof(hud.upper_cmds[3]), "%s", hud.upper.UpperButtonBarChatButton->OnClick);
    }
    UI_SetSize(hud.res.ResourceBarGoldText, hud.res.ResourceBarUpkeepText->Width, hud.res.ResourceBarGoldText->Height);
    UI_SetSize(hud.res.ResourceBarLumberText, hud.res.ResourceBarUpkeepText->Width, hud.res.ResourceBarLumberText->Height);
    UI_SetSize(hud.res.ResourceBarSupplyText, hud.res.ResourceBarUpkeepText->Width, hud.res.ResourceBarSupplyText->Height);
}

/* A player's gold, lumber and food texts are bound to its own replicated stats. An observer's bar shows another
 * player's economy, which no stat of its own holds, so its values go as text (the client draws a Stat-less frame's
 * text, its tooltip's {value} too) and the upkeep slot names that player in white: 0/0/0 under the observer's own
 * name while no player's unit is selected (1.29.2, docs/games/warcraft-3/observers.md). */
static void UI_SetResourceTexts(gameClient_t *client, int32_t food_used, int32_t food_cap) {
    frameDef_t *const texts[3] = { hud.res.ResourceBarGoldText, hud.res.ResourceBarLumberText, hud.res.ResourceBarSupplyText };
    uint32_t const stats[3] = { PLAYERSTATE_RESOURCE_GOLD, PLAYERSTATE_RESOURCE_LUMBER, PLAYERSTATE_RESOURCE_FOOD_USED };
    gameClient_t const *view = G_ResourceBarClient(client), *named = view ? view : client;
    /* The bar shows another's economy, or nobody's; a defeated observer's own is a player's bar (observers.md). */
    bool const observer = view != client;

    FOR_LOOP(i, 3) texts[i]->Stat = observer ? 0 : stats[i], UI_SetTextPointer(texts[i], NULL);
    if (!observer) return;
    FOR_LOOP(i, 2) UI_SetText(texts[i], "%d", view ? (int32_t)view->ps.stats[stats[i]] : 0);
    if (food_cap) UI_SetText(texts[2], "%d/%d", food_used, food_cap);
    else UI_SetText(texts[2], "%d", food_used);
    UI_SetTextPointer(hud.res.ResourceBarUpkeepText, named->jass.name[0] ? named->jass.name : named->ps.name);
    hud.res.ResourceBarUpkeepText->Font.Color = COLOR32_WHITE;
}

static void UI_WriteTimeOfDayIndicator(gameClient_t *client, uint32_t parent) {
    uiFrame_t frame;
    uiFrame_t listener;
    cstring_t model;

    if (!client || !gi.RegisterMedia || !parent) return;
    model = Theme_PlayerString(client, "TimeOfDayIndicator", NULL);
    if (!model || !*model) return;

    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_SPRITE;
    frame.color = COLOR32_WHITE;
    frame.tex.index = GI_ModelIndex(&gi, model);
    frame.stat = UI_PLAYERSTAT_ENV_PHASE;
    frame.flagsvalue |= UIFLAG_SPRITE_STAT_SEQUENCE;
    frame.value = (float)UI_PLAYERSTAT_ENV_VARIANT;
    frame.text = "#0";
    if (!frame.tex.index) return;

    /* Warsmash/retail-style time art is authored in model-space and anchored
     * at ConsoleUI's bottom-left; the model itself owns the clock geometry. */
    UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, 0.0f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MAX], FPP_MAX, UI_PARENT, 0.0f, true);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, parent);

    /* Retail exposes a distinct "Day Time Clock Mouse Listener" beneath the
     * clock origin frame. Mirror that separation: the model remains a passive
     * sprite while an invisible FRAME supplies the hover rect and tooltip. */
    UI_FormatTimeOfDayTooltip();
    memset(&listener, 0, sizeof(listener));
    listener.flags.type = FT_FRAME;
    listener.stat = UI_PLAYERSTAT_ENV_PHASE;
    listener.value = game.constants.gameDayHours > 0.0f
        ? game.constants.gameDayHours : 24.0f;
    listener.tooltip = time_of_day_tooltip;
    listener.size.width = TIME_OF_DAY_HOVER_W;
    listener.size.height = TIME_OF_DAY_HOVER_H;
    UI_SetFramePoint(&listener.points.x[FPP_MIN], FPP_MIN, UI_PARENT,
                     TIME_OF_DAY_HOVER_X, false);
    UI_SetFramePoint(&listener.points.y[FPP_MIN], FPP_MIN, UI_PARENT,
                     TIME_OF_DAY_HOVER_Y, true);
    UI_WriteProxyFrameToParent(&listener, NULL, 0, parent);
}

/* Native attention art has no FDF frame; anchor its authored model to the real button. */
void UI_WriteQuestIndicator(gameClient_t *client) {
    uint32_t parent = UI_GetWrittenFrameNumber(hud.upper.UpperButtonBarQuestsButton);
    cstring_t model;
    uiFrame_t frame = { .flags.type = FT_SPRITE, .color = COLOR32_WHITE, .text = "Stand" };
    if (!client || client->quest_until <= level.time || !parent) return;
    model = Theme_PlayerString(client, "QuestChangedParticles", NULL);
    if (!model || !*model) {
        fprintf(stderr, "WC3: missing QuestChangedParticles skin model\n");
        return;
    }
    frame.tex.index = GI_ModelIndex(&gi, model);
    if (!frame.tex.index) {
        fprintf(stderr, "WC3: unable to register quest indicator %s\n", model);
        return;
    }
    frame.flagsvalue |= UIFLAG_SPRITE_OVERLAY;
    UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, 0, false);
    UI_SetFramePoint(&frame.points.y[FPP_MIN], FPP_MAX, UI_PARENT, 0, true);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, parent);
}

/* Modern full-width HUD geometry: splits ConsoleTexture01..04 along the retail
 * pillar/endcap seams into left/center/right islands so open 3D world fills the gaps. */
typedef struct {
    cstring_t key;
    float w, h, x_off;
    float u0, u1, v0, v1;
    uiFramePointPos_t x_edge, y_edge;
    bool full_width;
} modernConsoleTile_t;

static modernConsoleTile_t const modern_console_backings[] = {
    { "Textures\\Black32.blp", 0.342f, 0.0215f,  0.000f, 0, 1, 0, 1, FPP_MIN, FPP_MIN, true  },
    { "Textures\\Black32.blp", 0.340f, 0.0215f,  0.000f, 0, 1, 0, 1, FPP_MAX, FPP_MIN, true  },
    { "Textures\\Black32.blp", 0.198f, 0.1560f,  0.004f, 0, 1, 0, 1, FPP_MIN, FPP_MAX, true  },
    { "Textures\\Black32.blp", 0.305f, 0.1280f,  0.295f, 0, 1, 0, 1, FPP_MIN, FPP_MAX, false },
    { "Textures\\Black32.blp", 0.196f, 0.1470f, -0.004f, 0, 1, 0, 1, FPP_MAX, FPP_MAX, true  },
};

static modernConsoleTile_t const modern_console_tiles[] = {
    { "ConsoleTexture01", 0.256f, 0.032f,  0.000f, 0.0f,        1.0f,        0.0f,       0.125f, FPP_MIN, FPP_MIN, true  },
    { "ConsoleTexture02", 0.087f, 0.032f,  0.256f, 0.0f,        0.33984375f, 0.0f,       0.125f, FPP_MIN, FPP_MIN, true  },
    { "ConsoleTexture02", 0.053f, 0.032f, -0.288f, 0.79296875f, 1.0f,        0.0f,       0.125f, FPP_MAX, FPP_MIN, true  },
    { "ConsoleTexture03", 0.256f, 0.032f, -0.032f, 0.0f,        1.0f,        0.0f,       0.125f, FPP_MAX, FPP_MIN, true  },
    { "ConsoleTexture04", 0.032f, 0.032f,  0.000f, 0.0f,        1.0f,        0.0f,       0.125f, FPP_MAX, FPP_MIN, true  },
    { "ConsoleTexture01", 0.208f, 0.176f,  0.000f, 0.0f,        0.8125f,     0.3125f,    1.0f,   FPP_MIN, FPP_MAX, true  },
    { "ConsoleTexture01", 0.053f, 0.150f,  0.203f, 0.79296875f, 1.0f,        0.4140625f, 1.0f,   FPP_MIN, FPP_MAX, false },
    { "ConsoleTexture02", 0.256f, 0.150f,  0.256f, 0.0f,        1.0f,        0.4140625f, 1.0f,   FPP_MIN, FPP_MAX, false },
    { "ConsoleTexture03", 0.088f, 0.150f,  0.512f, 0.0f,        0.34375f,    0.4140625f, 1.0f,   FPP_MIN, FPP_MAX, false },
    { "ConsoleTexture03", 0.173f, 0.176f, -0.032f, 0.32421875f, 1.0f,        0.3125f,    1.0f,   FPP_MAX, FPP_MAX, true  },
    { "ConsoleTexture04", 0.032f, 0.176f,  0.000f, 0.0f,        1.0f,        0.3125f,    1.0f,   FPP_MAX, FPP_MAX, true  },
};

static uint32_t UI_TilePart(modernConsoleTile_t const *tile) {
    return tile->y_edge == FPP_MIN ? CONSOLE_PART_TOP : CONSOLE_PART_BOTTOM;
}

static void UI_WriteModernConsoleTile(frameDef_t *frame, modernConsoleTile_t const *tile,
                                      frameDef_t const *wide_root, color32_t color, uint8_t alpha_mode) {
    frameDef_t const *rel = tile->full_width ? wide_root : NULL;
    UI_InitFrame(frame, FT_TEXTURE);
    frame->Parent = rel;
    frame->AlphaMode = alpha_mode;
    frame->Color = color;
    frame->Width = tile->w;
    frame->Height = tile->h;
    frame->Texture.Image = GI_ImageIndex(&gi, UI_ThemeImagePath(tile->key));
    frame->Texture.TexCoord = (box2_t){ { tile->u0, tile->v0 }, { tile->u1, tile->v1 } };
    frame->Points.x[tile->x_edge] = (framePoint_t){ .used = true, .relativeTo = rel, .targetPos = tile->x_edge, .offset = tile->x_off };
    frame->Points.y[tile->y_edge] = (framePoint_t){ .used = true, .relativeTo = rel, .targetPos = tile->y_edge, .offset = 0.0f };
    frame->AnyPointsSet = true;
    UI_WriteFrame(frame);
}

/* Shows, hides and moves one of the bars the console carries as the player's script has it. What the FDF and
 * UI_LoadHudConsole gave it comes back for the next player. */
static frameDef_t UI_ScriptedBar(gameClient_t const *client, frameDef_t *bar, uint32_t part, consolePlace_t const *place) {
    frameDef_t const own = *bar;
    if (!UI_ConsoleShows(client, part)) bar->hidden = true;
    if (!place->moved) return own;
    memset(&bar->Points, 0, sizeof(bar->Points));
    FOR_LOOP(i, FPP_COUNT) { /* on the whole 4:3 screen, whichever stock frame it was hung on (script-frames.md) */
        if (place->x[i].used)
            bar->Points.x[i] = (framePoint_t){ .used = true, .targetPos = place->x[i].at, .offset = place->x[i].offset };
        if (place->y[i].used)
            bar->Points.y[i] = (framePoint_t){ .used = true, .targetPos = place->y[i].at, .offset = place->y[i].offset };
    }
    return own;
}

static void UI_WriteModernConsole(gameClient_t *client) {
    consoleLook_t const *const look = UI_ScriptConsole(client);
    static FRAMEDEF wide_root, center_root;
    static FRAMEDEF backing_frames[sizeof(modern_console_backings) / sizeof(*modern_console_backings)];
    static FRAMEDEF tile_frames[sizeof(modern_console_tiles) / sizeof(*modern_console_tiles)];
    uint32_t wide_num, center_num;

    UI_InitFrame(&wide_root, FT_SIMPLEFRAME);
    wide_root.ui_flags = UIFLAG_EXTEND_WIDESCREEN_X;
    UI_SetAllPoints(&wide_root);
    UI_WriteFrame(&wide_root);
    wide_num = UI_GetWrittenFrameNumber(&wide_root);
    UI_SetWideRootNumber(wide_num);

    UI_InitFrame(&center_root, FT_SIMPLEFRAME);
    UI_SetAllPoints(&center_root);
    UI_WriteFrame(&center_root);
    center_num = UI_GetWrittenFrameNumber(&center_root);

    FOR_LOOP(i, sizeof(modern_console_backings) / sizeof(*modern_console_backings))
        if (UI_ConsoleShows(client, UI_TilePart(modern_console_backings + i))) UI_WriteModernConsoleTile(backing_frames + i, modern_console_backings + i, &wide_root,
                                  MAKE(color32_t, 0, 0, 0, 235), BLEND_MODE_BLEND);
    FOR_LOOP(i, sizeof(modern_console_tiles) / sizeof(*modern_console_tiles))
        if (UI_ConsoleShows(client, UI_TilePart(modern_console_tiles + i))) UI_WriteModernConsoleTile(tile_frames + i, modern_console_tiles + i, &wide_root,
                                  COLOR32_WHITE, BLEND_MODE_ALPHAKEY);

    if (hud.upper.UpperButtonBarFrame && !hud.upper.UpperButtonBarFrame->hidden)
        UI_WriteFrameWithChildren(hud.upper.UpperButtonBarFrame, look->menu_buttons.moved ? &center_root : &wide_root);
    if (hud.res.ResourceBarFrame && !hud.res.ResourceBarFrame->hidden)
        UI_WriteFrameWithChildren(hud.res.ResourceBarFrame, look->resources.moved ? &center_root : &wide_root);
    if (UI_ConsoleShows(client, CONSOLE_PART_CLOCK)) {
        UI_WriteTimeOfDayIndicator(client, center_num);
        UI_WriteGameTimer(client, center_num);
    }
    UI_WriteQuestIndicator(client);
    UI_WriteMinimapButtons(client);
}

/* Dark well behind the portrait cutout in LAYER_PORTRAIT so the 3D portrait and
 * HP/MP bars paint above it while an empty selection still masks the 3D world. */
void UI_WriteModernPortraitBacking(gameClient_t const *client) {
    uiFrame_t frame = { .flags.type = FT_TEXTURE, .flags.alphaMode = BLEND_MODE_BLEND,
                        .color = MAKE(color32_t, 0, 0, 0, 235) };
    if (!UI_ClientModernHud(client)) return;
    frame.tex.index = GI_ImageIndex(&gi, "Textures\\Black32.blp");
    frame.tex.coord[1] = 0xff;
    frame.tex.coord[3] = 0xff;
    UI_SetFrameRect(&frame, 0.207f, 0.472f, 0.090f, 0.128f);
    UI_WriteProxyFrame(&frame, NULL, 0);
}

void UI_WriteMinimapFrame(void) {
    uiFrame_t frame;
    uint32_t wide_root = UI_WideRootNumber();
    memset(&frame, 0, sizeof(frame));
    frame.flags.type = FT_MINIMAP;
    frame.color = COLOR32_WHITE;
    frame.tex.index = level.minimap_terrain_image;
    if (ui_current_client && !G_MinimapTerrainShown(ui_current_client->ps.number))
        frame.tex.index = GI_ImageIndex(&gi, "Textures\\Black32.blp");
    frame.tex.coord[1] = 0xff;
    frame.tex.coord[3] = 0xff;
    /* The console opening is 223 by 221 at (15, 728) on a 1280 by 960 canvas.
     * The picture and click mapping share this slightly wider frame (#1126). */
    UI_SetFrameRect(&frame, 0.009375f, 0.455f, 0.139375f, 0.138125f);
    if (wide_root) {
        frame.parent = wide_root;
        frame.points.x[FPP_MIN].relativeTo = UI_PARENT;
        frame.points.y[FPP_MIN].relativeTo = UI_PARENT;
    }
    UI_WriteProxyFrame(&frame, NULL, 0);
}

void UI_WriteConsoleBackdrop(gameClient_t *client, int32_t food_used, int32_t food_cap) {
    uint32_t upkeep_tier;
    cstring_t upkeep_text;
    int32_t gold_rate;
    gameClient_t *view;

    /* Keep symbolic DecorateFileNames keys in the payload; the local WC3 UI
     * resolves them for the recipient's race when the image configstring loads. */
    UI_SetCurrentClient(client);
    if (!hud.console.ConsoleUI) {
        UI_SetCurrentClient(NULL);
        return;
    }

    if (hud.upper.UpperButtonBarFrame) {
        frameDef_t *buttons[] = {
            hud.upper.UpperButtonBarQuestsButton,
            hud.upper.UpperButtonBarMenuButton,
            hud.upper.UpperButtonBarAlliesButton,
            hud.upper.UpperButtonBarChatButton,
        };
        bool const single = G_IsSinglePlayer(), observer = client->ps.stats[PLAYERSTATE_OBSERVER];
        bool const blocked = UI_HudBlocked(client);
        /* 1.29.2 greys Quests while the log is empty and Allies when no other human plays (an empty OnClick
         * writes the FDF's DisabledText), both always for an observer (observers.md), and alone F12 opens the
         * message log, so it reads KEY_LOG, not KEY_CHAT. */
        bool const live[4] = { UI_QuestsAvailable() && !observer, true, !single && !observer, true };
        /* Hovering each button shows GlobalStrings' UPPER_BUTTON_*_TIP over its _UBER line in 1.29.2, and maps
         * rename them through war3mapSkin.txt [FrameDef]; the buttons used to be sent with no tooltip at all. */
        cstring_t const tips[4][2] = {
            { "UPPER_BUTTON_QUEST_TIP", "UPPER_BUTTON_QUEST_UBER" },
            { "UPPER_BUTTON_MENU_TIP", "UPPER_BUTTON_MENU_UBER" },
            { "UPPER_BUTTON_ALLY_TIP", "UPPER_BUTTON_ALLY_UBER" },
            { single ? "UPPER_BUTTON_LOG_TIP" : "UPPER_BUTTON_CHAT_TIP", single ? "UPPER_BUTTON_LOG_UBER" : "UPPER_BUTTON_CHAT_UBER" },
        };
        FOR_LOOP(i, 4) {
            UI_SetOnClick(buttons[i], "%s", !blocked && live[i] ? hud.upper_cmds[i] : "");
            buttons[i]->Tip = UI_OptionalGlobalString(tips[i][0]);
            buttons[i]->Ubertip = UI_OptionalGlobalString(tips[i][1]);
        }
        /* F12 shares the Chat frame. Its disabled label needs the plain Log key in single player (#537). */
        buttonText_t *disabled = &buttons[3]->Button.DisabledText;
        strlcpy(disabled->text, single ? "LOG" : "CHAT", sizeof(disabled->text));
        FOR_LOOP(i, 2) {
            buttonText_t *text = i ? &buttons[3]->Button.HighlightText : &buttons[3]->Button.NormalText;
            strlcpy(text->text, single ? "KEY_LOG" : "KEY_CHAT", sizeof(text->text));
        }
    }

    /* The upkeep tooltip follows the player the bar shows (observers.md: what retail's observer hovers is not
     * measured); an observer with nobody's unit selected owns nothing, so its own reads No Upkeep. */
    view = G_ResourceBarClient(client);
    view = view ? view : client;
    gold_rate = (int32_t)view->ps.stats[PLAYERSTATE_GOLD_UPKEEP_RATE];

    upkeep_tier = G_GetPlayerUpkeepTier(view);
    upkeep_text = UI_UpkeepLabel(upkeep_tier);
    UI_SetText(hud.res.ResourceBarUpkeepText, "%s", upkeep_text);
    /* The string carries its colour (GlobalStrings.fdf's UPKEEP_NONE "|Cff00ff00No Upkeep") and ResourceBar.fdf
     * sets none, so the text is white under it: DotA v6.83c's UPKEEP_NONE=v6.83c is white in 1.29.2. It was tinted
     * by tier here, which turned a map's uncoloured text green. */
    hud.res.ResourceBarUpkeepText->Font.Color = COLOR32_WHITE;
    /* With no food provided 1.29.2 shows the food used alone, in white (a retail probe map with one Footman drew a
     * white "2"); red marks food used over a real cap only. Every map without supply showed red before. */
    hud.res.ResourceBarSupplyText->Font.Color = food_cap > 0 && food_used > food_cap
        ? MAKE(color32_t, 255, 64, 64, 255)
        : COLOR32_WHITE;
    UI_SetResourceTexts(client, food_used, food_cap);

    /* Resource-bar tooltip listeners follow these named value frames. Their
     * headings contain a client-side {value} token so hover text always uses
     * the same current Stat value as the visible resource bar. */
    UI_SetResourceTooltip(hud.res.ResourceBarGoldText, &resource_tooltips[0],
                          "COLON_GOLD", "Gold:", "RESOURCE_UBERTIP_GOLD");
    UI_SetResourceTooltip(hud.res.ResourceBarLumberText, &resource_tooltips[1],
                          "COLON_LUMBER", "Lumber:", "RESOURCE_UBERTIP_LUMBER");
    UI_SetResourceTooltip(hud.res.ResourceBarSupplyText, &resource_tooltips[2],
                          "COLON_FOOD", "Food:", "RESOURCE_UBERTIP_SUPPLY");
    UI_SetUpkeepTooltip(hud.res.ResourceBarUpkeepText, &resource_tooltips[3],
                        upkeep_tier, gold_rate);

    consoleLook_t const *const look = UI_ScriptConsole(client);
    frameDef_t const stock_upper = hud.upper.UpperButtonBarFrame
        ? UI_ScriptedBar(client, hud.upper.UpperButtonBarFrame, CONSOLE_PART_MENU_BUTTONS, &look->menu_buttons) : (frameDef_t){ 0 };
    frameDef_t const stock_res = hud.res.ResourceBarFrame
        ? UI_ScriptedBar(client, hud.res.ResourceBarFrame, CONSOLE_PART_RESOURCES, &look->resources) : (frameDef_t){ 0 };
    if (UI_ClientModernHud(client)) {
        UI_WriteModernConsole(client);
    } else {
        UI_ShowConsoleBars(client);
        UI_WriteFrameWithChildren(hud.console.ConsoleUI, NULL);
        if (UI_ConsoleShows(client, CONSOLE_PART_CLOCK)) {
            UI_WriteTimeOfDayIndicator(client, UI_GetWrittenFrameNumber(hud.console.ConsoleUI));
            UI_WriteGameTimer(client, UI_GetWrittenFrameNumber(hud.console.ConsoleUI));
        }
        UI_WriteQuestIndicator(client);
        UI_WriteMinimapButtons(client);
    }
    if (hud.upper.UpperButtonBarFrame) *hud.upper.UpperButtonBarFrame = stock_upper;
    if (hud.res.ResourceBarFrame) *hud.res.ResourceBarFrame = stock_res;
    /* Resource-bar fields are present even with no unit selected, so the
     * console layer must carry its own standard tooltip presentation frame. */
    UI_WriteTooltipFrame();
    UI_WriteUpkeepNotice(client);
    UI_SetCurrentClient(NULL);
}
