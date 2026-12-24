/*
 * hud_hover.c — Server-authored world-hover nameplate and resource bars.
 *
 * Retail creates these frames at runtime rather than loading an FDF template.
 * The client only projects the hovered snapshot entity and evaluates bindings.
 */

#include "hud_local.h"

/* Measured in 1.29.2 (docs/games/warcraft-3/hover-label.md#height-and-size), in FDF units. The label stands on the
 * projected point over the thing, the bar hangs below it; one opaque black frame runs around all bars, without gaps. */
#define HOVER_BAR_HEIGHT 0.004f
#define HOVER_BAR_MARGIN 0.001f // what the black frame adds on every side
#define HOVER_BAR_PER_RADIUS 0.001f // bar width for one world unit of selection radius: a Footman's 36 give 0.036
#define HOVER_MANA_COLOR MAKE(color32_t, 24, 166, 235, 255) // 3.0.1's light blue; 1.29.2 had 0, 0, 255
#define HOVER_CARGO_HEIGHT 0.005f
#define HOVER_CARGO_GAP 0.002f // between two places of a transport
#define HOVER_LABEL_OVER_BAR 0.00225f // how much higher the label stands over a bar

static void UI_FillHoverRow(uiFrame_t *frame, float margin, float top, float bottom) {
    UI_SetFramePoint(&frame->points.x[FPP_MIN], FPP_MIN, UI_PARENT, -margin, false);
    UI_SetFramePoint(&frame->points.x[FPP_MAX], FPP_MAX, UI_PARENT, margin, false);
    UI_SetFramePoint(&frame->points.y[FPP_MIN], FPP_MIN, UI_PARENT, -top, true);
    UI_SetFramePoint(&frame->points.y[FPP_MAX], FPP_MAX, UI_PARENT, bottom, true);
}

/* The black frame of one row. Every row's comes before the first bar, or a row would cut into the bar beside it. */
static void UI_WriteHoverFrame(uint32_t row, uint32_t stat) {
    uiFrame_t frame = { 0 };

    frame.flags.type = FT_TEXTURE; frame.tex.index = GI_ImageIndex(&gi, "Textures\\Black32.blp"); frame.stat = stat;
    UI_FillHoverRow(&frame, HOVER_BAR_MARGIN, HOVER_BAR_MARGIN, HOVER_BAR_MARGIN);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, row);
}

/* A fill bar over its whole row; its fraction is resolved from the hovered snapshot entity. */
static void UI_WriteHoverBar(uint32_t row, cstring_t art, uint32_t stat, color32_t color) {
    uiFrame_t frame = { 0 };

    frame.flags.type = FT_SIMPLESTATUSBAR; frame.tex.index = GI_ImageIndex(&gi, art); frame.stat = stat; frame.color = color;
    if (stat == UI_STAT_CONTEXT_HEALTH) frame.flagsvalue |= UIFLAG_HEALTH_GRADIENT;
    UI_FillHoverRow(&frame, 0, 0, 0);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, row);
}

/* A row takes its width from the entity under the cursor and its height only while that entity has the stat: the shared
 * layout solver collapses it otherwise. It stands on the frame `below`, or `drop` under the point when that is 0. */
static uint32_t UI_WriteHoverRow(uint32_t stat, uint32_t below, float drop, float height) {
    uiFrame_t frame = { 0 };
    uint32_t const number = ui_next_frame_number;

    frame.flags.type = FT_FRAME; frame.stat = stat;
    frame.value = HOVER_BAR_PER_RADIUS; frame.size.height = height;
    UI_SetFramePoint(&frame.points.x[FPP_MID], FPP_MID, 0, 0.0f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MAX], FPP_MIN, below, drop, true);
    UI_WriteProxyFrame(&frame, NULL, 0);
    return number;
}

/* One strip over all places of the cargo row: `full` for the taken ones, `empty` for the rest. */
static void UI_WriteHoverCargo(uint32_t row, cstring_t art, float margin, float gap, color32_t full, color32_t empty) {
    uiFrame_t frame = { 0 };

    frame.flags.type = FT_SEGMENTED_STATUSBAR; frame.stat = ENT_CARGO;
    frame.tex.index = frame.tex.index2 = GI_ImageIndex(&gi, art);
    frame.color = full; frame.value = gap;
    frame.tex.coord[0] = empty.r; frame.tex.coord[1] = empty.g; frame.tex.coord[2] = empty.b; frame.tex.coord[3] = empty.a;
    UI_FillHoverRow(&frame, margin, 0, margin);
    UI_WriteProxyFrameToParent(&frame, NULL, 0, row);
}

/* Retail COccupUI: the places of a transport hang below the bars and leave them where they are. The game publishes them
 * to the owner of a holder with someone inside only. */
static void UI_WriteHoverCargoRow(cstring_t art) {
    uiFrame_t frame = { 0 };
    uint32_t const row = ui_next_frame_number;
    color32_t const shade = { 0, 0, 0, 178 }; /* the ground shows through at 0.3 */

    frame.flags.type = FT_FRAME;
    frame.value = HOVER_BAR_PER_RADIUS; frame.size.height = HOVER_CARGO_HEIGHT;
    UI_SetFramePoint(&frame.points.x[FPP_MID], FPP_MID, 0, 0.0f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MIN], FPP_MIN, 0, HOVER_BAR_HEIGHT, true);
    UI_WriteProxyFrame(&frame, NULL, 0);
    UI_WriteHoverCargo(row, "Textures\\Black32.blp", HOVER_BAR_MARGIN, 0, shade, shade);
    UI_WriteHoverCargo(row, art, 0, HOVER_CARGO_GAP, MAKE(color32_t, 255, 230, 0, 255), MAKE(color32_t, 255, 230, 0, 38));
}

static cstring_t UI_HoverResourceLabel(void) {
    static bool warned;
    cstring_t label = UI_GetString("COLON_GOLD");

    if (label && strcmp(label, "COLON_GOLD")) return label;
    if (!warned) {
        fprintf(stderr, "UI_WC3: missing GlobalStrings entry COLON_GOLD; using Gold: fallback\n");
        warned = true;
    }
    return "Gold:";
}

/* The server owns the complete widget; only its declared context changes at draw time. */
void UI_WriteHoverLayout(edict_t *ent) {
    uiFrame_t frame = { 0 };
    cstring_t hp = "SimpleHpBarConsoleSmall";
    uint32_t mana_row, health_row, label_base;

    if (!ent || !ent->client || !ent->client->connected) return;
    UI_WriteStart(LAYER_WORLD_HOVER);

    /* Missing context rows collapse to zero client-side, so every remaining element stays adjacent without a hover-time
     * layout RPC. */
    mana_row = UI_WriteHoverRow(UI_STAT_CONTEXT_MANA, 0, HOVER_BAR_HEIGHT, HOVER_BAR_HEIGHT);
    health_row = UI_WriteHoverRow(UI_STAT_CONTEXT_HEALTH, mana_row, 0, HOVER_BAR_HEIGHT);
    label_base = UI_WriteHoverRow(UI_STAT_CONTEXT_HEALTH, 0, 0, HOVER_LABEL_OVER_BAR);
    UI_WriteHoverFrame(mana_row, UI_STAT_CONTEXT_MANA);
    UI_WriteHoverFrame(health_row, UI_STAT_CONTEXT_HEALTH);
    UI_WriteHoverCargoRow(hp);
    UI_WriteHoverBar(mana_row, "SimpleManaBarConsole", UI_STAT_CONTEXT_MANA, HOVER_MANA_COLOR);
    UI_WriteHoverBar(health_row, hp, UI_STAT_CONTEXT_HEALTH, COLOR32_WHITE);

    frame.flags.type = FT_NAMETAG; frame.flagsvalue |= UIFLAG_SIZE_TO_CONTENT; frame.stat = UI_STAT_CONTEXT_NAME;
    frame.color = COLOR32_WHITE;
    /* Let the measured label determine both dimensions; a fixed width clips
     * longer names inside the otherwise content-sized backdrop. */
    frame.size.width = 0.0f;
    frame.size.height = 0.0f;
    frame.text = UI_HoverResourceLabel();
    { cstring_t level = UI_GetString("LEVEL");
      frame.tooltip = level && strcmp(level, "LEVEL") ? level : "Level"; }
    uiNameTag_t data = MAKE(uiNameTag_t,
        .background = MAKE(uiBackdrop_t,
            .Background = GI_ImageIndex(&gi, "ToolTipBackground"),
            .EdgeFile = GI_ImageIndex(&gi, "ToolTipBorder"),
            .CornerFlags = 0x1ff,
            .CornerSize = 0.010f,
            .BackgroundSize = 0.036f,
            .BackgroundInsets = { 0.0019f, 0.0019f, 0.0019f, 0.0019f },
            .TileBackground = true),
        .text = MAKE(uiLabel_t,
            .font = GI_FontIndex(&gi, Theme_String("MasterFont", "Fonts\\FRIZQT__.TTF"), HUD_FONT_SIZE),
            .textalignx = FONT_JUSTIFYLEFT, /* 1.29.2 starts an owner, a Hero's name and its level at one edge */
            .textaligny = FONT_JUSTIFYMIDDLE),
        .padding_x = 0.008f,
        .padding_y = 0.006f);
    UI_SetFramePoint(&frame.points.x[FPP_MID], FPP_MID, 0, 0.0f, false);
    UI_SetFramePoint(&frame.points.y[FPP_MAX], FPP_MIN, label_base, 0.0f, true);
    UI_WriteProxyFrame(&frame, &data, sizeof(data));

    UI_WriteEnd(ent);
}
