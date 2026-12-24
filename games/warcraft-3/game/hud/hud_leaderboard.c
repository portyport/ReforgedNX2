#include "hud_local.h"
#include "script_console.h"

/* 1.29.2 keeps LeaderBoard.fdf's width (0.17) whatever its text and cuts what does not fit (#496); measured on probe
 * maps at 960 px per UI unit. The title and gap values are the FDF's own anchors. */
#define LEADERBOARD_TITLE_X        0.02f  // UI units; the FDF's LeaderboardTitle TOPLEFT x, from the board's left edge
#define LEADERBOARD_TITLE_Y        0.015f // UI units; its TOPLEFT y below the board's top edge
#define LEADERBOARD_TITLE_GAP      0.002f // UI units; the FDF's LeaderboardListContainer TOPLEFT y below the title
#define LEADERBOARD_BOTTOM_PAD     0.015f // UI units; below the last row, as the title's top inset: 2- and 3-row probes
#define LEADERBOARD_TEXT_HEIGHT    0.012f // UI units; row height when the title frame has no font size
#define LEADERBOARD_LABEL_X        0.016f // UI units; 1.29.2 labels start this far in from the board's left edge
#define LEADERBOARD_VALUE_X        0.0166f // UI units; 1.29.2 values end this far in from the board's right edge
#define LEADERBOARD_VALUE_GAP      0.005f // UI units; 1.29.2 cut labels 0.004-0.009 left of their value's text
#define LEADERBOARD_LABEL_END_X    0.005f // UI units; a label with its value hidden ends this far in from the board's
                                          // right edge: the FDF's backdrop inset (Sheep Tag's cut at about 0.0057)

typedef struct {
    uint32_t parent;
    float y;
    float h;
    cstring_t text;
    color32_t color;
    uiFontJustificationH_t align;
    bool right_anchored;
    uint32_t value; /* a label's row value frame: the label ends LEADERBOARD_VALUE_GAP left of its text; 0, hidden */
    bool team; // color.r is a player colour index the viewer's palette resolves (UIFLAG_TEAM_COLOR)
} leaderboardTextParams_t;

typedef struct {
    uint32_t rows;
    uint32_t visible_rows;
    bool has_title;
    float row_height;
    float title_height;
    float list_top;
    float total_height;
} leaderboardLayout_t;

/* Pure geometry of one board.  The shared frameDef only ever holds the last
 * authored board, so stacked panels derive each viewer's offset from here.
 * The stock list container reserves substantially more vertical space than
 * a campaign counter needs; size the visible board to its actual rows so a
 * one-line objective is only one text row tall instead of several blanks.
 * The title is one line of its font size, as the FDF's TEXT frame with no height. */
static leaderboardLayout_t LeaderboardLayout(leaderboard_t const *board) {
    frameDef_t const *title = hud.leaderboard.LeaderboardTitle;
    leaderboardLayout_t layout = { 0 };
    /* The BJ LeaderboardResize helper subtracts one from the requested size
     * when the title is blank. That size is not a cap on authored rows: maps
     * can use trailing rows as separators and headings (e.g. "High Scores"). */
    layout.rows = MAX(board->item_count,
                      board->size_by_item_count >= 0 ? (uint32_t)board->size_by_item_count : 0u);
    layout.rows = MAX(1u, MIN(layout.rows, (uint32_t)MAX_LEADERBOARD_ITEMS));
    layout.visible_rows = board->item_count ? MAX(1u, MIN(board->item_count, layout.rows)) : 0;
    layout.has_title = board->show_label && board->label[0];
    layout.row_height = title && title->Font.Size > 0.0f
        ? MAX(LEADERBOARD_TEXT_HEIGHT, title->Font.Size * 1.25f)
        : LEADERBOARD_TEXT_HEIGHT;
    layout.title_height = !layout.has_title ? 0.0f
        : title && title->Font.Size > 0.0f ? title->Font.Size : LEADERBOARD_TEXT_HEIGHT;
    layout.list_top = LEADERBOARD_TITLE_Y + layout.title_height
        + (layout.title_height > 0.0f ? LEADERBOARD_TITLE_GAP : 0.0f);
    layout.total_height = layout.list_top + layout.visible_rows * layout.row_height + LEADERBOARD_BOTTOM_PAD;
    return layout;
}

static void LeaderboardItemText(leaderboard_t const *board, struct gleaderboarditem_s const *item,
                                string_t out, size_t out_size) {
    player_t *player = item->player >= 0 ? G_GetPlayerByNumber((uint32_t)item->player) : NULL;
    cstring_t name = board->show_names && player && player->name ? player->name : "";
    cstring_t label = item->show_label ? item->label : "";
    /* Stock leaderboards use an item's authored label as its row caption.
     * The associated player supplies color/identity; prefixing its name here
     * turns campaign captions into "Player - Portal Life %". */
    strlcpy(out, *label ? label : name, out_size);
}

static bool LeaderboardItemValueVisible(leaderboard_t const *board,
                                        struct gleaderboarditem_s const *item) {
    if (!item->show_value || !board->show_values) return false;
    return !item->value_color_set || item->value_color.a != 0;
}

/* A row's colour when the script sets none: its player's colour, as 1.29.2 draws LeaderboardAddItemBJ rows (Player 1
 * at (255,3,3), Player 5 at (255,252,0) on a probe map); the four neutral players' rows draw black. Rows of no player
 * keep the FDF's item colour. We drew every row in that colour before. A player's colour goes out as its index, *team
 * set, so each viewer's r_player_colors picks Classic or Reforged RGB (docs/games/warcraft-3/team-colors.md). */
static color32_t LeaderboardItemColor(struct gleaderboarditem_s const *item, bool *team) {
    player_t *player = item->player >= 0 ? G_GetPlayerByNumber((uint32_t)item->player) : NULL;
    *team = false;
    if (item->player >= PLAYER_NEUTRAL_AGGRESSIVE) return MAKE(color32_t, 0, 0, 0, 255);
    if (!player) return hud.leaderboard_default_item_color;
    *team = true;
    return MAKE(color32_t, (uint8_t)player->color, 0, 0, 255);
}

/* One row's value (right_anchored, as wide as its text, which the client measures) or label. A label runs from the
 * row's left inset to just before its value and shows only the first line it would wrap to there, so a long label
 * neither widens the board nor spills into the next row, as in 1.29.2. Returns the written frame's number. */
static uint32_t WriteLeaderboardText(leaderboardTextParams_t const *params) {
    uiFrame_t frame;
    uiLabel_t label;
    memset(&frame, 0, sizeof(frame));
    memset(&label, 0, sizeof(label));
    frame.flags.type = FT_STRING;
    frame.parent = params->parent;
    frame.text = params->text;
    frame.color = params->color.a ? params->color : COLOR32_WHITE;
    if (params->team) frame.flagsvalue |= UIFLAG_TEAM_COLOR;
    label.font = hud.leaderboard.LeaderboardTitle
        ? UI_LiveFont(hud.leaderboard.LeaderboardTitle->Font.Index)
        : GI_FontIndex(&gi, "Fonts\\FRIZQT__.TTF", HUD_FONT_SIZE);
    label.textalignx = params->align;
    label.textaligny = FONT_JUSTIFYMIDDLE;
    frame.size.height = params->h;
    if (params->right_anchored) {
        UI_SetFramePoint(&frame.points.x[FPP_MAX], FPP_MAX, UI_PARENT, -LEADERBOARD_VALUE_X, false);
    } else {
        UI_SetFramePoint(&frame.points.x[FPP_MIN], FPP_MIN, UI_PARENT, LEADERBOARD_LABEL_X, false);
        /* With its value styled hidden the label runs to the backdrop's inset, as 1.29.2 cuts Sheep Tag's rows on a
         * board 0.0365 wide. It ended where a blank value began, 0.0216 in, which left such a board's labels no width. */
        if (params->value)
            UI_SetFramePoint(&frame.points.x[FPP_MAX], FPP_MIN, params->value, -LEADERBOARD_VALUE_GAP, false);
        else
            UI_SetFramePoint(&frame.points.x[FPP_MAX], FPP_MAX, UI_PARENT, -LEADERBOARD_LABEL_END_X, false);
        label.flags = UILABEL_CUT_AT_WRAP;
    }
    UI_SetFramePoint(&frame.points.y[FPP_MIN], FPP_MIN, UI_PARENT, params->y, true);
    UI_WriteProxyFrame(&frame, &label, sizeof(label));
    return frame.number;
}

static void ResetFramePoints(frameDef_t *frame) {
    if (!frame) return;
    memset(&frame->Points, 0, sizeof(frame->Points));
    frame->AnyPointsSet = false;
}

void UI_LoadHudLeaderboards(void) {
    if (!LeaderBoard_Load(&hud.leaderboard)) {
        fprintf(stderr, "WC3 HUD: missing LeaderBoard.fdf\n");
        return;
    }
#ifdef WC3_DEBUG_HUMAN06
    if (WC3_HUMAN06_DEBUG_ENABLED())
        fprintf(stderr, "Human06Diag leaderboard hud_load root=%p backdrop=%p title=%p container=%p\n",
                (void *)hud.leaderboard.Leaderboard, (void *)hud.leaderboard.LeaderboardBackdrop,
                (void *)hud.leaderboard.LeaderboardTitle, (void *)hud.leaderboard.LeaderboardListContainer);
#endif

    /* The board column, at the TimerDialog's top and edge inset; UI_WriteLeaderboard moves it below a multiboard. */
    if (hud.leaderboard.Leaderboard) {
        hud.leaderboard_width = hud.leaderboard.Leaderboard->Width;
        ResetFramePoints(hud.leaderboard.Leaderboard);
        UI_SetPoint(hud.leaderboard.Leaderboard,
                    FRAMEPOINT_TOPRIGHT, &hud.boards, FRAMEPOINT_TOPRIGHT,
                    -HUD_HERO_SHORTCUT_EDGE_X, -HUD_HERO_SHORTCUT_TOP_Y);
    }

    /* The FDF title is JUSTIFYCENTER in a TEXT frame as wide as its text, so a title that fits starts at its 0.02
     * inset. Here it spans to the board's right edge to have a width to cut at, so it is left-justified.
     * TODO: 1.29.2 centres an over-long title's first line in that span (a probe's "This is a very long"); we
     * left-justify it, as the client has no text frame that is as wide as its text up to a limit. */
    if (hud.leaderboard.LeaderboardTitle) {
        hud.leaderboard_default_title_color = hud.leaderboard.LeaderboardTitle->Font.Color;
        hud.leaderboard_default_item_color = hud.leaderboard.LeaderboardTitle->Font.Color;
        hud.leaderboard.LeaderboardTitle->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
        hud.leaderboard.LeaderboardTitle->Font.LabelFlags |= UILABEL_CUT_AT_WRAP;
    }
}

void UI_WriteLeaderboard(edict_t *ent) {
    leaderboard_t *board;
    frameDef_t *root, *backdrop, *title, *container;
    leaderboardLayout_t layout;
    float top_y, mb_bottom, row;
    uint32_t player, parent;

    if (!ent || !ent->client) return;
    player = ent->client->ps.number;
    board = G_PlayerLeaderboard(player);
    root = hud.leaderboard.Leaderboard;
    backdrop = hud.leaderboard.LeaderboardBackdrop;
    title = hud.leaderboard.LeaderboardTitle;
    container = hud.leaderboard.LeaderboardListContainer;
    /* Displayed under a timer dialog, the board waits for 1.29.2 to lay it out (#485, g_board_layout.c). */
    if (!board || !G_IsLeaderboardDisplayed(board, &ent->client->ps) || !root || !container ||
        !(board->laid_out_clients & (1u << (uint32_t)(ent->client - game.clients)))) {
#ifdef WC3_DEBUG_HUMAN06
        if (WC3_HUMAN06_DEBUG_ENABLED())
            fprintf(stderr, "Human06Diag leaderboard skip client=%u board=%p displayed=%d root=%p container=%p\n",
                    player, (void *)board, board ? (int)G_IsLeaderboardDisplayed(board, &ent->client->ps) : 0,
                    (void *)root, (void *)container);
#endif
        UI_ClearLayer(ent, WC3_LAYER_LEADERBOARD);
        return;
    }

    /* 1.29.2 hangs a shown multiboard above the board, whichever was displayed first (#466): the leaderboard then
     * sits HUD_BOARD_STACK_GAP below the multiboard. Alone it hangs from the timer dialog row its viewer sees, its
     * left edge at the row's left end and its right edge on the board column's, without its own inset, so at 16:9,
     * where the row stands right of the board column, it shrinks to its title's first letters and its values (Map
     * Tong Hop's "zMidouz" under "Duel in:", #521; Burbenog TD's "Welcome" under "Voting Time": 7 px wider at 1280
     * than with the inset, which it kept here too); with no dialog it is at the stock top, LeaderBoard.fdf's width.
     * TODO: past a 1.87:1 screen the row's left end is right of the Classic HUD's board column and the span is
     * negative; retail is not measured there. */
    mb_bottom = UI_MultiboardBottom(ent->client);
    row = mb_bottom > 0.0f ? 0.0f : UI_TimerDialogRowWidth(player);
    top_y = mb_bottom > 0.0f ? mb_bottom + HUD_BOARD_STACK_GAP
                             : HUD_HERO_SHORTCUT_TOP_Y + UI_TimerDialogLeaderboardOffset(player);
    ResetFramePoints(root);
    root->Width = hud.leaderboard_width; /* both anchors below make it anchor-sized (UI_ApplyFramePoints) */
    if (row > 0.0f) UI_SetPoint(root, FRAMEPOINT_TOPLEFT, &hud.corner, FRAMEPOINT_TOPRIGHT, -row, -top_y);
    UI_SetPoint(root, FRAMEPOINT_TOPRIGHT, &hud.boards, FRAMEPOINT_TOPRIGHT, row > 0.0f ? 0.0f : -HUD_HERO_SHORTCUT_EDGE_X, -top_y);
#ifdef WC3_DEBUG_HUMAN06
    if (WC3_HUMAN06_DEBUG_ENABLED())
        fprintf(stderr, "Human06Diag leaderboard draw client=%u board=%p items=%u label=\"%s\" displayed=0x%08x\n",
                player, (void *)board, board->item_count, board->label, board->displayed_clients);
#endif

    layout = LeaderboardLayout(board);

    UI_SetHidden(root, false);
    root->Height = layout.total_height;

    if (backdrop) {
        UI_SetHidden(backdrop, !UI_ConsoleShows(ent->client, CONSOLE_PART_BOARD_BACK));
        ResetFramePoints(backdrop);
        UI_SetPoint(backdrop, FRAMEPOINT_TOPLEFT, root, FRAMEPOINT_TOPLEFT, 0.0f, 0.0f);
        UI_SetPoint(backdrop, FRAMEPOINT_BOTTOMRIGHT, root, FRAMEPOINT_BOTTOMRIGHT, 0.0f, 0.0f);
    }

    if (title) {
        UI_SetHidden(title, !layout.has_title || !UI_ConsoleShows(ent->client, CONSOLE_PART_BOARD_TITLE));
        /* The script's label as written (1.29.2 shows CreateLeaderboardBJ "HARD" so; UI_SetText looked it up and showed
         * GlobalStrings' "Hard"). The board is set again before each write, as the multiboard title is. */
        UI_SetTextPointer(title, board->label[0] ? board->label : " ");
        title->Font.Color = hud.leaderboard_default_title_color; /* LeaderboardSetLabelColor colours rows, not this */
        /* The FDF's TOPLEFT, and the board's right edge to cut an over-long title at (UI_LoadHudLeaderboards). */
        if (layout.has_title) {
            ResetFramePoints(title);
            UI_SetPoint(title, FRAMEPOINT_TOPLEFT, root, FRAMEPOINT_TOPLEFT, LEADERBOARD_TITLE_X, -LEADERBOARD_TITLE_Y);
            UI_SetPoint(title, FRAMEPOINT_TOPRIGHT, root, FRAMEPOINT_TOPRIGHT, 0.0f, -LEADERBOARD_TITLE_Y);
            title->Height = layout.title_height;
        }
    }

    /* The rows span the board; WriteLeaderboardText insets each label and value as 1.29.2 does. */
    UI_SetHidden(container, layout.visible_rows == 0);
    ResetFramePoints(container);
    UI_SetPoint(container, FRAMEPOINT_TOPLEFT, root, FRAMEPOINT_TOPLEFT, 0.0f, -layout.list_top);
    UI_SetPoint(container, FRAMEPOINT_TOPRIGHT, root, FRAMEPOINT_TOPRIGHT, 0.0f, -layout.list_top);
    container->Height = layout.visible_rows * layout.row_height;

    UI_SetCurrentClient(ent->client);
    UI_WriteStart(WC3_LAYER_LEADERBOARD);
    UI_WriteBoardColumn(ent->client);
    if (row > 0.0f) UI_WriteFrame(&hud.corner);
    /* The board keeps LeaderBoard.fdf's width; it was sized to its widest text, so long labels widened it (#496). */
    UI_WriteFrameWithChildren(root, &hud.boards);
    parent = UI_GetWrittenFrameNumber(container);
    FOR_LOOP(i, MIN(board->item_count, layout.rows)) {
        struct gleaderboarditem_s const *item = &board->items[i];
        char text[MAX_TRIGSTR_LENGTH], number[32];
        bool label_team = false, value_team = false;
        color32_t label_color = item->label_color_set ? item->label_color : LeaderboardItemColor(item, &label_team);
        color32_t value_color = item->value_color_set ? item->value_color : LeaderboardItemColor(item, &value_team);
        leaderboardTextParams_t label_params = {
            .parent = parent, .y = (float)i * layout.row_height, .h = layout.row_height,
            .text = NULL, .color = label_color,
            .align = FONT_JUSTIFYLEFT, .right_anchored = false, .team = label_team,
        };
        leaderboardTextParams_t value_params = label_params;
        value_params.team = value_team;
        LeaderboardItemText(board, item, text, sizeof(text));
        snprintf(number, sizeof(number), "%ld", (long)item->value);
        label_params.text = text[0] ? text : " ";
        value_params.text = LeaderboardItemValueVisible(board, item) ? number : " ";
        value_params.color = value_color;
        value_params.align = FONT_JUSTIFYRIGHT;
        value_params.right_anchored = true;
        /* First, as the label ends where it begins. A value its style hides is not written (a transparent one is). */
        label_params.value = item->show_value && board->show_values ? WriteLeaderboardText(&value_params) : 0;
        WriteLeaderboardText(&label_params);
    }
    UI_WriteEnd(ent);
    UI_SetCurrentClient(NULL);
}
