/* Server-authored multiboard and Team Resources presentation on the stock MultiBoard.fdf chrome
 * (docs/games/warcraft-3/multiboard-and-texttag.md#hud). */
#include "hud_local.h"

/* MultiBoard.fdf authors no cell frames and no body height: Warcraft III.exe 1.29.2 sets them in code. The board's
 * list (set up at 0x65e8fc) has 0.013 rows, a 0.001 gap below each, and insets of 0.001 above and 0 below, and the
 * layout at 0x65dff0 makes MultiboardBackdrop rows * 0.014 + 0.001 + 0 + 0.011 tall (#515). A cell
 * MultiboardSetItemWidth never sized is BZ_WC3_MB_DEFAULT_ITEM_WIDTH wide. */
#define BZ_WC3_MB_ROW_HEIGHT 0.013f // FDF units; one cell row, Warcraft III.exe 0x65e93f; was 1.25 title fonts, 0.01375
#define BZ_WC3_MB_ROW_GAP 0.001f // FDF units; below each row, Warcraft III.exe 0x65e94e; a 0.014 pitch with the row
#define BZ_WC3_MB_LIST_TOP 0.001f // FDF units; the list's top inset in MultiboardListContainer, Warcraft III.exe 0x65e924
#define BZ_WC3_MB_BODY_PAD 0.011f // FDF units; added to the rows and list insets for the body's height, 0x65e042
#define BZ_WC3_MB_SIDE 0.012f // FDF units per side; mb1's 9 px margin plus 3 px of border art at 800x600 (#531)
#define BZ_WC3_MB_DEFAULT_ITEM_WIDTH 0.03f // FDF units; an unsized cell, 30 px steps on 1.29.2 probe boards at 962 px a unit
#define BZ_WC3_MB_ICON_INSET 0.001f // FDF units; keeps a cell icon inside its row above and below
#define BZ_WC3_MB_ICON_GAP 0.001f // FDF units; between a cell icon and its text
#define BZ_WC3_MB_NAME_MIN_WIDTH 0.105f // FDF units; Team Resources name column floor, aligns the resource columns
#define BZ_WC3_MB_NAME_CHAR_WIDTH 0.0058f // FDF units per byte; Team Resources name column estimate before measuring
#define BZ_WC3_MB_NAME_MAX_WIDTH 0.300f // FDF units; caps a long player name so the resource columns stay on screen
#define BZ_WC3_MB_RESOURCE_WIDTH 0.056f // FDF units; Team Resources gold and lumber columns, icon plus five digits
#define BZ_WC3_MB_FOOD_WIDTH 0.068f // FDF units; Team Resources food column, icon plus "used/cap"
#define BZ_WC3_MB_TEAM_COLS 4 // columns; Team Resources: name, gold, lumber, food

/* One board as the HUD draws it: a map multiboard's cells, or the Team Resources rows built for one viewer. */
typedef struct {
    struct gmultiboardcell_s const *cells; /* rows * cols, row-major; widths in MultiboardSetItemWidth units */
    uint32_t rows, cols;
    cstring_t title;
    color32_t title_color; /* alpha 0: the FDF's */
    bool minimized;
} multiboardView_t;

/* Board geometry in FDF units, from the FDF anchors and the cells; pure so the stacking offset can reuse it. */
typedef struct {
    float row;      /* one cell row's height; rows step BZ_WC3_MB_ROW_GAP further */
    float list;     /* width of row 0 */
    float body;     /* MultiboardBackdrop's height, border and list insets included */
    float strip;    /* MultiboardTitleBackdrop's least width, so the backdrop below spans the cells */
    float cell_x;   /* left offset inside MultiboardListContainer to clear MultiboardBackdrop's left border inset */
    float cell_y;   /* top offset inside MultiboardListContainer: the list's top inset */
} multiboardMetrics_t;

static struct gmultiboardcell_s team_cells[PLAYER_NEUTRAL_AGGRESSIVE * BZ_WC3_MB_TEAM_COLS];

static bool MultiboardBound(void) {
    MultiBoard_t const *mb = &hud.multiboard;
    return mb->Multiboard && mb->MultiboardMinimizeButton && mb->MultiboardTitleBackdrop && mb->MultiboardTitle &&
           mb->MultiboardBackdrop && mb->MultiboardListContainer;
}

static uint32_t MultiboardFont(void) {
    uint32_t font = UI_LiveFont(hud.multiboard.MultiboardTitle->Font.Index);
    return font ? font : GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
}

/* A cell's width in FDF units. MultiboardSetItemWidth's value is FDF units as it stands, though TriggerStrings calls
 * it "% of the total screen width": 0.10, 0.06 and 0.02 cells measured 97, 58 and 20 px on a 1.29.2 board at 962 px a
 * unit. It was multiplied by the 0.8-wide 4:3 screen, which shortened every sized cell by a fifth. */
static float MultiboardItemWidth(struct gmultiboardcell_s const *cell) {
    return cell->width > 0.0f ? cell->width : BZ_WC3_MB_DEFAULT_ITEM_WIDTH;
}

/* The list's FDF anchor already covers part of the measured margin. Taking only the backdrop art's 0.005 inset
 * left just 2 px inside the gold border and made mb1's body 14 px too narrow at 800x600 (#531). */
static multiboardMetrics_t MultiboardMeasure(multiboardView_t const *view) {
    MultiBoard_t const *mb = &hud.multiboard;
    float const left = mb->MultiboardListContainer->Points.x[FPP_MIN].offset;
    multiboardMetrics_t m = { .row = BZ_WC3_MB_ROW_HEIGHT, .cell_x = BZ_WC3_MB_SIDE - left,
                              .cell_y = BZ_WC3_MB_LIST_TOP };
    /* Row 0 alone sizes the board, as in 1.29.2: a 0.10 cell in row 0 widened a probe board by 0.07 while 0.10 and
     * 0.08 cells further down ran past its border. The widest row sized it before, so Castle Fight's "Round Time"
     * row of 7% + 4 x 2% + 3% stretched a board its other rows draw at 6 x 0.03. */
    if (view->rows) FOR_LOOP(c, view->cols) m.list += MultiboardItemWidth(&view->cells[c]);
    m.body = view->rows * (BZ_WC3_MB_ROW_HEIGHT + BZ_WC3_MB_ROW_GAP) + BZ_WC3_MB_LIST_TOP + BZ_WC3_MB_BODY_PAD;
    m.strip = MAX(0.0f, m.list + 2.0f * BZ_WC3_MB_SIDE - mb->Multiboard->Width +
                        mb->MultiboardTitleBackdrop->Points.x[FPP_MAX].offset);
    return m;
}

/* One cell: its icon (MultiboardDefaultIcon when the style shows one the map never set), then its text; a hidden or
 * empty part writes no frame. The text is the first line it wraps to in the rest of the cell's width
 * (UILABEL_CUT_AT_WRAP), as 1.29.2 drew "Free Time Before Waves:" in a 0.10 cell as "Free Time Before", the last
 * column too (#974); a word wider than that is cut pixel by pixel at the cell's right edge (UILABEL_CLIP), a letter
 * across it drawn in part, as 1.29.2 drew "Inactive" with the "v"'s left stroke only (#1345). Ours used to send no
 * width, so a long label ran over the next cells, and then dropped the crossing letter whole ("Inactiv"). The client keeps at most MAX_LAYOUT_OBJECTS frames
 * per layer (cl_layout.c drops higher numbers, and camera-event keys pack the number in 10 bits), so a cell whose
 * frames would number past it is not written and false tells the caller the layer is full. */
static bool MultiboardCell(uint32_t list, float x, float y, float row, struct gmultiboardcell_s const *cell) {
    bool const icon = cell->show_icon, text = cell->show_value && cell->value[0];
    float const right = x + MultiboardItemWidth(cell);
    if (ui_next_frame_number + icon + text > MAX_LAYOUT_OBJECTS) return false;
    if (icon) {
        float const size = row - 2.0f * BZ_WC3_MB_ICON_INSET;
        uiFrame_t frame = { .flags.type = FT_TEXTURE, .parent = list };
        frame.flagsvalue |= UIFLAG_TEXTURE_OVERLAY;
        frame.tex.index = cell->icon[0] ? GI_ImageIndex(&gi, cell->icon)
                                        : UI_LoadTexture("MultiboardDefaultIcon", true);
        UI_SetFrameRect(&frame, x, y + BZ_WC3_MB_ICON_INSET, size, size);
        frame.points.x[FPP_MIN].relativeTo = frame.points.y[FPP_MIN].relativeTo = UI_PARENT;
        UI_WriteProxyFrame(&frame, NULL, 0);
        x += size + BZ_WC3_MB_ICON_GAP;
    }
    if (text) {
        uiFrame_t frame = { .flags.type = FT_STRING, .parent = list, .text = cell->value };
        uiLabel_t label = { .font = MultiboardFont(), .textalignx = FONT_JUSTIFYLEFT,
                            .textaligny = FONT_JUSTIFYMIDDLE, .flags = UILABEL_CUT_AT_WRAP | UILABEL_CLIP };
        frame.color = cell->value_color_set && cell->value_color.a ? cell->value_color : COLOR32_WHITE;
        if (cell->value_team_color) frame.flagsvalue |= UIFLAG_TEAM_COLOR;
        UI_SetFrameRect(&frame, x, y, MAX(0.0f, right - x), row);
        frame.points.x[FPP_MIN].relativeTo = frame.points.y[FPP_MIN].relativeTo = UI_PARENT;
        UI_WriteProxyFrame(&frame, &label, sizeof(label));
    }
    return true;
}

/* A board too large for one layer draws its first cells; say so once per board size, not every rewrite.
 * TODO: drawing the rest needs a larger client layer table (and a wider camera-event key), a client contract change. */
static void MultiboardReportFull(multiboardView_t const *view, uint32_t row, uint32_t col) {
    static uint32_t rows, cols;
    if (view->rows == rows && view->cols == cols) return;
    rows = view->rows;
    cols = view->cols;
    fprintf(stderr, "WC3 multiboard: %u x %u board needs more than the %u frames a layout layer holds; "
            "cells from row %u column %u are not drawn\n", (unsigned)rows, (unsigned)cols,
            (unsigned)MAX_LAYOUT_OBJECTS, (unsigned)row, (unsigned)col);
}

/* The minimize button shows the up arrow while the board is open and the down arrow while it is minimized
 * (war3skins.txt [Default] MultiboardMinimizeButton* and MultiboardMaximizeButton*); the disabled backdrop keeps
 * the EscMenu art MultiBoard.fdf gives it. */
static void MultiboardButtonArt(bool minimized) {
    MultiBoard_t const *mb = &hud.multiboard;
    struct { frameDef_t *part; cstring_t open, closed; } const art[] = {
        { mb->ButtonBackdropTemplate, "MultiboardMinimizeButtonEnabled", "MultiboardMaximizeButtonEnabled" },
        { mb->ButtonPushedBackdropTemplate, "MultiboardMinimizeButtonPushed", "MultiboardMaximizeButtonPushed" },
        { mb->ButtonDisabledPushedBackdropTemplate, "MultiboardMinimizeButtonDisabled",
          "MultiboardMaximizeButtonDisabled" },
    };
    FOR_LOOP(i, sizeof(art) / sizeof(art[0]))
        if (art[i].part)
            art[i].part->Backdrop.Background = UI_LoadTexture(minimized ? art[i].closed : art[i].open, true);
}

/* The Multiboard frame's top: right under the resource bar, or below the timer dialog row when the boards were laid
 * out while a dialog showed (UI_BoardsBelowTimerOffset). */
static float MultiboardTop(gameClient_t const *client) {
    float const timer = UI_BoardsBelowTimerOffset(client);
    return timer > 0.0f ? HUD_HERO_SHORTCUT_TOP_Y + timer : HUD_MULTIBOARD_TOP_Y;
}

/* The board's height from the Multiboard frame's top: the button square, then (open) the cells' backdrop, which
 * MultiBoard.fdf tucks up into the button (its top point's offset, 0.0057 in retail). */
static float MultiboardHeight(multiboardView_t const *view) {
    MultiBoard_t const *mb = &hud.multiboard;
    float const tuck = mb->MultiboardBackdrop->Points.y[FPP_MIN].offset;
    return view->minimized ? mb->Multiboard->Height : mb->Multiboard->Height - tuck + MultiboardMeasure(view).body;
}

/* Retail places the board in game code: the Multiboard frame (the minimize button's square) hangs from the board
 * column flush with the resource bar's right edge; MultiBoard.fdf lays the title strip, backdrop and list around it. */
static void MultiboardWrite(edict_t *ent, multiboardView_t const *view, uint32_t layer) {
    MultiBoard_t *mb = &hud.multiboard;
    multiboardMetrics_t const m = MultiboardMeasure(view);
    float const top = MultiboardTop(ent->client);
    frameDef_t *body = mb->MultiboardBackdrop, *list = mb->MultiboardListContainer;
    uint32_t list_number;

    memset(&mb->Multiboard->Points, 0, sizeof(mb->Multiboard->Points));
    mb->Multiboard->AnyPointsSet = false;
    UI_SetPoint(mb->Multiboard, FRAMEPOINT_TOPRIGHT, &hud.boards, FRAMEPOINT_TOPRIGHT, 0.0f, -top);
    MultiboardButtonArt(view->minimized);
    /* The title is the map's text, not a string-table key. */
    UI_SetTextPointer(mb->MultiboardTitle, view->title[0] ? view->title : " ");
    body->Height = m.body;

    UI_WriteStart(layer);
    UI_WriteBoardColumn(ent->client);
    UI_WriteFrame(mb->Multiboard);
    UI_WriteFrame(mb->MultiboardMinimizeButton);
    /* The strip's width is the client-measured title or, open, the cells' width, whichever is wider; the title text
     * centers in it clear of the backdrop's corner art. Folded, 1.29.2 fits the strip to the title alone (probe
     * mb.w3m: "AB" in a strip of its own size over three 0.06 cells); ours kept the cells' width. */
    UI_WriteFrameWithChildrenSizedToText(&(uiSizeToTextParams_t){
        .frame = &hud.multiboard_width, .measure_text = mb->MultiboardTitle->Text, .font = MultiboardFont(),
        .padding_x = mb->MultiboardTitleBackdrop->Backdrop.CornerSize, .min_width = view->minimized ? 0.0f : m.strip,
    });
    UI_WriteFrame(mb->MultiboardTitleBackdrop);
    {
        /* The script's title colour over the FDF's FontColor for this write only: the frame is every board's (#1408). */
        color32_t const fdf = mb->MultiboardTitle->Font.Color;
        if (view->title_color.a) mb->MultiboardTitle->Font.Color = view->title_color;
        UI_WriteFrame(mb->MultiboardTitle);
        mb->MultiboardTitle->Font.Color = fdf;
    }
    if (!view->minimized) {
        UI_WriteFrame(body);
        UI_WriteFrame(list);
        list_number = UI_GetWrittenFrameNumber(list);
        for (uint32_t r = 0; r < view->rows; r++) {
            float x = m.cell_x;
            for (uint32_t c = 0; c < view->cols; c++) {
                struct gmultiboardcell_s const *cell = &view->cells[r * view->cols + c];
                float const w = MultiboardItemWidth(cell);
                if (!MultiboardCell(list_number, x, m.cell_y + r * (m.row + BZ_WC3_MB_ROW_GAP), m.row, cell)) {
                    MultiboardReportFull(view, r, c);
                    r = view->rows;
                    break;
                }
                x += w;
            }
        }
    }
    UI_WriteEnd(ent);
}

static gameClient_t *MultiboardOwner(uint32_t player) {
    FOR_LOOP(slot, (uint32_t)game.max_clients) if (game.clients[slot].ps.number == player) return &game.clients[slot];
    return NULL;
}

static void TeamCell(struct gmultiboardcell_s *cell, float width, cstring_t icon, color32_t color, cstring_t fmt, ...) {
    va_list args;
    *cell = (struct gmultiboardcell_s){ .width = width, .show_value = true, .show_icon = icon != NULL,
                                       .value_color_set = true, .value_color = color };
    if (icon) strlcpy(cell->icon, UI_ThemeImagePath(icon), sizeof(cell->icon));
    va_start(args, fmt);
    vsnprintf(cell->value, sizeof(cell->value), fmt, args);
    va_end(args);
}

/* Team Resources is the engine's own multiboard: one row per player whose resources the viewer may spend, with the
 * owner's gold, lumber and used/cap food; zero rows when advanced control reveals no one. */
static uint32_t TeamResourcesRows(uint32_t viewer) {
    color32_t const item = hud.leaderboard_default_item_color;
    float name_width = BZ_WC3_MB_NAME_MIN_WIDTH;
    uint32_t rows = 0;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        gameClient_t *owner = G_CanViewTeamResources(viewer, i) ? MultiboardOwner(i) : NULL;
        if (owner && owner->ps.name)
            name_width = MAX(name_width, strlen(owner->ps.name) * BZ_WC3_MB_NAME_CHAR_WIDTH + BZ_WC3_MB_ICON_GAP * 6);
    }
    name_width = MIN(name_width, BZ_WC3_MB_NAME_MAX_WIDTH);
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        gameClient_t *owner = G_CanViewTeamResources(viewer, i) ? MultiboardOwner(i) : NULL;
        struct gmultiboardcell_s *row = &team_cells[rows * BZ_WC3_MB_TEAM_COLS];
        int32_t used, cap;
        if (!owner) continue;
        used = owner->ps.stats[PLAYERSTATE_RESOURCE_FOOD_USED];
        cap = G_GetEffectiveFoodCap(owner);
        /* The owner's colour ID: each viewer draws it in the palette they chose. */
        TeamCell(&row[0], name_width, NULL, MAKE(color32_t, (uint8_t)owner->ps.color, 0, 0, 255), "%s",
                 owner->ps.name ? owner->ps.name : "");
        row[0].value_team_color = true;
        TeamCell(&row[1], BZ_WC3_MB_RESOURCE_WIDTH, "GoldIcon", item, "%ld",
                 (long)owner->ps.stats[PLAYERSTATE_RESOURCE_GOLD]);
        TeamCell(&row[2], BZ_WC3_MB_RESOURCE_WIDTH, "LumberIcon", item, "%ld",
                 (long)owner->ps.stats[PLAYERSTATE_RESOURCE_LUMBER]);
        TeamCell(&row[3], BZ_WC3_MB_FOOD_WIDTH, "SupplyIcon",
                 used >= cap ? MAKE(color32_t, 255, 64, 64, 255) : MAKE(color32_t, 96, 255, 96, 255), "%ld/%ld",
                 (long)used, (long)cap);
        rows++;
    }
    return rows;
}

void UI_LoadHudMultiboard(void) {
    MultiBoard_t *mb = &hud.multiboard;
    frameDef_t *strip;
    if (!MultiBoard_Load(mb) || !MultiboardBound()) {
        fprintf(stderr, "WC3 HUD: MultiBoard.fdf is missing or incomplete; multiboards are not drawn\n");
        memset(mb, 0, sizeof(*mb));
        return;
    }
    strip = mb->MultiboardTitleBackdrop;
    UI_SetParent(mb->Multiboard, &hud.boards);
    UI_SetOnClick(mb->MultiboardMinimizeButton, "multiboard_minimize");
    /* Retail's board sizes the title strip in code. The carrier takes the strip's FDF right edge (0.0057 into the
     * minimize button) and height; the strip's left edge, which SetAllPoints left on the 0.024 button square, follows
     * the carrier, so MultiboardBackdrop (anchored to the strip's bottom-left) spans the cells too. */
    UI_InitFrame(&hud.multiboard_width, FT_FRAME);
    UI_SetParent(&hud.multiboard_width, mb->Multiboard);
    hud.multiboard_width.Points.x[FPP_MAX] = strip->Points.x[FPP_MAX];
    hud.multiboard_width.Points.y[FPP_MIN] = strip->Points.y[FPP_MIN];
    hud.multiboard_width.Points.y[FPP_MAX] = strip->Points.y[FPP_MAX];
    hud.multiboard_width.AnyPointsSet = true;
    strip->Points.x[FPP_MIN] = MAKE(framePoint_t, .used = true, .relativeTo = &hud.multiboard_width,
                                    .targetPos = FPP_MIN);
}

/* The board a viewer sees: its map's multiboard, else Team Resources when that shows anyone (filling team_cells);
 * false for none. Skin keys resolve for ui_current_client, which the caller sets to the viewer. */
static bool MultiboardViewFor(gameClient_t *client, multiboardView_t *view) {
    uint32_t const index = (uint32_t)(client - game.clients);
    multiboard_t *board = MultiboardBound() ? G_VisibleMultiboard(index) : NULL;
    uint32_t rows;
    /* 1.29.2 hides multiboards (and Team Resources) under ShowInterface(false) while keeping timer dialogs and
     * leaderboards visible (#2771); returning false also lets UI_MultiboardBottom return 0 so timer dialogs stay on
     * WC3_LAYER_TIMERDIALOG and leaderboards re-anchor without a multiboard gap. */
    if (client->ps.client_ui_state == CLIENT_UI_CINEMATIC) return false;
    /* A map board displayed under a timer dialog is not drawn until 1.29.2 lays it out (#485); Team Resources does
     * not show in its place. */
    if (board && !(board->laid_out_clients & (1u << index))) return false;
    if (board) {
        *view = (multiboardView_t){ .cells = board->cells, .rows = board->rows, .cols = board->cols,
                                    .title = board->title, .title_color = board->title_color, .minimized = board->minimized_clients & (1u << index) };
        return true;
    }
    rows = !MultiboardBound() || G_IsMultiboardSuppressed(&client->ps) ? 0 : TeamResourcesRows(client->ps.number);
    /* TODO: GlobalStrings' TEAM_RESOURCES title is TFT-only; ROC's Team Resources board has no authored title. */
    *view = (multiboardView_t){ .cells = team_cells, .rows = rows, .cols = BZ_WC3_MB_TEAM_COLS,
                                .title = "Team Resources",
                                .minimized = level.team_resources_collapsed_clients & (1u << index) };
    return rows != 0;
}

/* Where the viewer's multiboard ends below the screen's top, 0 when none shows: the leaderboard hangs below it. */
float UI_MultiboardBottom(gameClient_t *client) {
    gameClient_t *const old = ui_current_client;
    multiboardView_t view;
    float bottom;
    UI_SetCurrentClient(client);
    bottom = MultiboardViewFor(client, &view) ? MultiboardTop(client) + MultiboardHeight(&view) : 0.0f;
    UI_SetCurrentClient(old);
    return bottom;
}

void UI_WriteMultiboard(edict_t *ent) {
    gameClient_t *client;
    multiboardView_t view;
    uint32_t index, layer;
    float bottom = 0.0f;

    if (!ent || !(client = ent->client)) return;
    index = (uint32_t)(client - game.clients);
    layer = UI_TimerDialogsOnTop(ent, false) ? WC3_LAYER_TIMERDIALOG : WC3_LAYER_MULTIBOARD;
    /* Skin keys (the icons, the minimize arrows) resolve for this viewer's race. */
    UI_SetCurrentClient(client);
    if (MultiboardViewFor(client, &view)) {
        MultiboardWrite(ent, &view, layer);
        bottom = MultiboardTop(client) + MultiboardHeight(&view);
    } else {
        UI_ClearLayer(ent, layer);
    }
    /* A board that grew, shrank, moved or went re-anchors the leaderboard below it; the same height does not. */
    if (index < MAX_CLIENTS && hud.multiboard_bottom[index] != bottom) {
        hud.multiboard_bottom[index] = bottom;
        level.leaderboard_dirty_clients |= 1u << index;
    }
    UI_SetCurrentClient(NULL);
}

/* The leaderboard's backdrop style for the chat message box. */
static uiBackdrop_t MessageBackdrop(void) {
    frameDef_t const *style = hud.leaderboard.LeaderboardBackdrop;
    if (!style) return (uiBackdrop_t){ 0 };
    return MAKE(uiBackdrop_t,
        .CornerFlags = style->Backdrop.CornerFlags,
        .CornerSize = style->Backdrop.CornerSize,
        .BackgroundSize = style->Backdrop.BackgroundSize,
        .BackgroundInsets = {
            style->Backdrop.BackgroundInsets[0], style->Backdrop.BackgroundInsets[1],
            style->Backdrop.BackgroundInsets[2], style->Backdrop.BackgroundInsets[3],
        },
        .EdgeFile = UI_LiveImage(style->Backdrop.EdgeFile),
        .Background = UI_LiveImage(style->Backdrop.Background),
        .TileBackground = style->Backdrop.TileBackground,
        .Opaque = !style->Backdrop.BlendAll,
        .Mirrored = style->Backdrop.Mirrored,
    );
}

/* The client edits text locally; the game owns its position, prompts and art. Each of the client's two line editors
 * has its prompt (frame value 0 for Enter's messagemode, 1 for Shift+Enter's messagemode2), named by g_chat.c. */
void UI_WriteMessageInputLayout(edict_t *ent) {
    frameDef_t const *style = hud.leaderboard.LeaderboardBackdrop, *font = hud.leaderboard.LeaderboardTitle;
    uiFrame_t root = { .flags.type = FT_SIMPLEFRAME };
    root.flagsvalue |= UIFLAG_EXTEND_WIDESCREEN_X;
    uiFrame_t panel = { .flags.type = FT_BACKDROP }, frame = { .flags.type = FT_STRING };
    uiBackdrop_t backdrop = MessageBackdrop();
    uiLabel_t label = { .textalignx = FONT_JUSTIFYLEFT, .textaligny = FONT_JUSTIFYMIDDLE };
    char prompts[2][128];
    uint32_t number;
    if (!ent || !ent->client || !ent->client->connected) return;
    G_ChatPrompts(ent->client, prompts[0], prompts[1], sizeof(prompts[0]));
    UI_WriteStart(LAYER_CLIENT_MESSAGE);
    number = ui_next_frame_number;
    UI_SetFrameRect(&root, 0, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT);
    UI_WriteProxyFrame(&root, NULL, 0);
    panel.parent = frame.parent = number;
    panel.color = style && style->Color.a ? style->Color : COLOR32_WHITE;
    UI_SetFrameRect(&panel, 0.18f, 0.29f, 0.44f, 0.036f);
    panel.points.x[FPP_MIN].relativeTo = panel.points.y[FPP_MIN].relativeTo = UI_PARENT;
    UI_WriteProxyFrame(&panel, &backdrop, sizeof(backdrop));
    frame.stat = UI_STAT_CLIENT_MESSAGE_TEXT;
    frame.color = COLOR32_WHITE;
    label.font = font ? UI_LiveFont(font->Font.Index) : 0;
    if (!label.font) label.font = GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
    FOR_LOOP(editor, 2) {
        uiFrame_t prompt = frame;
        prompt.text = prompts[editor], prompt.value = (float)editor;
        UI_SetFrameRect(&prompt, 0.19f, 0.294f, 0.42f, 0.028f);
        prompt.points.x[FPP_MIN].relativeTo = prompt.points.y[FPP_MIN].relativeTo = UI_PARENT;
        UI_WriteProxyFrame(&prompt, &label, sizeof(label));
    }
    UI_WriteEnd(ent);
}

void G_UpdateMultiboards(void) {
    uint32_t dirty = level.multiboard_dirty_clients;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        edict_t *ent;
        if (!(dirty & (1u << i))) continue;
        if (game.clients[i].connected) {
            ent = G_GetPlayerEntityByNumber(game.clients[i].ps.number);
            if (ent && ent->client) UI_WriteMultiboard(ent);
        }
        level.multiboard_dirty_clients &= ~(1u << i);
    }
}

/* Resource transactions may belong to a computer or departed owner, and the
 * per-frame resource compare pass reports those owners too.  Dirty only
 * connected allied viewers; the regular multiboard pass coalesces multiple
 * changes into one HUD write per viewer. */
void G_MarkMultiboardPlayerDirty(uint32_t owner) {
    if (owner >= PLAYER_NEUTRAL_AGGRESSIVE) return;
    FOR_LOOP(i, MIN((uint32_t)game.max_clients, (uint32_t)MAX_CLIENTS)) {
        gameClient_t *viewer = &game.clients[i];
        if (viewer->connected && G_CanViewTeamResources(viewer->ps.number, owner))
            level.multiboard_dirty_clients |= 1u << i;
    }
}
