#ifndef UI_CONTROL_MAP_LIST_H
#define UI_CONTROL_MAP_LIST_H

#define MAP_LIST_SCROLLBAR_WIDTH 0.0125f

typedef struct {
    rect_t up, down, track, thumb;
} mapListScrollbar_t;

/* The header row above a list with column titles takes one row's height; the entries and the scrollbar start
 * below it. */
static float UI_MapListHeaderHeight(uiMapListControl_t const *control) {
    return control->Header[0] ? (control->RowHeight > 0 ? control->RowHeight : 0.019f) : 0.0f;
}

/* The column a point at x falls in, for a header click. */
static uint32_t UI_MapListColumnAt(uiMapListControl_t const *control, float x, float row_x, float row_w) {
    uint32_t column = 0;
    for (uint32_t i = 1; i < UI_MAP_LIST_COLUMNS && control->Columns[i] > 0.0f; i++)
        if (x >= row_x + control->Columns[i] * row_w) column = i;
    return column;
}

/* The text a row draws: its name with the bytes a search matched (item->marks) in the list's gold, or in white on the
 * selected row, whose text is gold. The name's own colour goes on after a mark; a tab starts a cell without one. */
static void UI_MapListRowText(uiMapListItem_t const *item, bool selected, string_t out, size_t size) {
    cstring_t const name = item->name[0] ? item->name : item->path;
    char colour[11] = "|r"; /* the code in force around the marks */
    size_t n = (size_t)snprintf(out, size, "%s", name);
    bool in = false;
    if (!item->name[0] || !(item->marks[0] | item->marks[1])) return;
    n = 0;
    for (size_t i = 0; name[i] && n + sizeof(colour) + 1 < size; i++) {
        bool const mark = item->marks[i / 64] >> i % 64 & 1;
        if (mark != in) n += (size_t)snprintf(out + n, size - n, "%s", mark ? (selected ? "|cffffffff" : "|cfffcd211") : colour);
        in = mark;
        if (name[i] == '\t') snprintf(colour, sizeof(colour), "|r");
        else if (name[i] == '|' && name[i + 1]) snprintf(colour, sizeof(colour), "%.*s", tolower((unsigned char)name[i + 1]) == 'c' ? 10 : 2, name + i);
        out[n++] = name[i];
    }
    out[n] = '\0';
}

/* Draw a row's tab-separated cells at the control's column edges, each clipped to its own column so a long game
 * name cannot run under the next cell. */
static void UI_DrawMapListCells(refExport_t *renderer, uiMapListControl_t const *control, font_t const *font,
                                cstring_t text, rect_t const *row, rect_t const *clip, color32_t color) {
    char cell[256];
    for (uint32_t i = 0; i < UI_MAP_LIST_COLUMNS && text; i++) {
        cstring_t const tab = strchr(text, '\t');
        float const left = row->x + control->Columns[i] * row->w;
        float const right = i + 1 < UI_MAP_LIST_COLUMNS && control->Columns[i + 1] > 0.0f ? row->x + control->Columns[i + 1] * row->w : row->x + row->w;
        rect_t const cell_rect = MAKE(rect_t, left + 0.004f, row->y, right - left - 0.008f, row->h);
        rect_t cell_clip = cell_rect;
        snprintf(cell, sizeof(cell), "%.*s", tab ? (int)(tab - text) : (int)strlen(text), text);
        cell_clip.y = MAX(cell_rect.y, clip->y);
        cell_clip.h = MIN(cell_rect.y + cell_rect.h, clip->y + clip->h) - cell_clip.y;
        renderer->DrawText(&MAKE(drawText_t, .font = font, .text = cell, .rect = cell_rect, .color = color, .textWidth = cell_rect.w,
                                 .lineHeight = 1.0f, .flags = DRAW_CLIP, .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYMIDDLE, .clip = cell_clip));
        text = tab ? tab + 1 : NULL;
    }
}

static uint32_t UI_MapListVisibleRows(uiMapListControl_t const *control, rect_t const *rect) {
    float const row_height = control->RowHeight > 0 ? control->RowHeight : 0.019f;

    return control->VisibleRows ? control->VisibleRows
                                : (uint32_t)((rect->h - control->InsetY * 2.0f) / row_height);
}

/* The scrollbar exists only when the list overflows, as in the original client. */
static bool UI_MapListScrollbar(uiMapListControl_t const *control, rect_t const *rect, mapListScrollbar_t *bar) {
    uiMapListState_t const *state = control->State;
    float const row_height = control->RowHeight > 0 ? control->RowHeight : 0.019f;
    uint32_t const visible_rows = UI_MapListVisibleRows(control, rect);
    float const width = MAP_LIST_SCROLLBAR_WIDTH;
    float const height = row_height * (float)visible_rows;
    float x, y, travel, fraction;

    if (!state || visible_rows == 0 || state->count <= visible_rows) {
        return false;
    }
    x = rect->x + rect->w - control->InsetX - width;
    y = rect->y + control->InsetY + UI_MapListHeaderHeight(control);
    bar->track = MAKE(rect_t, x, y, width, height);
    bar->up = MAKE(rect_t, x, y, width, width);
    bar->down = MAKE(rect_t, x, y + height - width, width, width);
    travel = height - width * 3.0f;
    fraction = (float)MIN(state->scroll, state->count - visible_rows) / (float)(state->count - visible_rows);
    bar->thumb = MAKE(rect_t, x, y + width + travel * fraction, width, width);
    return true;
}

static void UI_DrawMapListControl(frameDef_t const *frame, rect_t const *rect) {
    refExport_t *renderer = mi.GetRenderer();
    uiMapListControl_t const *control;
    uiMapListState_t *state;
    font_t const *font;
    uint32_t visible_rows;
    float row_height;
    uint32_t first_row;
    float visual_scroll;
    float row_offset;
    rect_t content;
    rect_t clip;
    mapListScrollbar_t bar;
    bool has_bar;

    if (!frame || !rect) {
        return;
    }

    control = &frame->MapListControl;
    state = control->State;
    if (!state || !renderer || !renderer->LoadFont || !renderer->DrawText) {
        return;
    }

    row_height = control->RowHeight > 0 ? control->RowHeight : 0.019f;
    visible_rows = control->VisibleRows ? control->VisibleRows : (uint32_t)((rect->h - control->InsetY * 2.0f) / row_height);
    content = MAKE(rect_t,
                   rect->x + control->InsetX,
                   rect->y + control->InsetY + UI_MapListHeaderHeight(control),
                   rect->w - control->InsetX * 2.0f,
                   row_height);
    has_bar = UI_MapListScrollbar(control, rect, &bar);
    if (has_bar) {
        content.w -= MAP_LIST_SCROLLBAR_WIDTH + 0.002f;
    }
    clip = MAKE(rect_t,
                content.x,
                content.y,
                content.w,
                row_height * (float)visible_rows);

    font = renderer->LoadFont(UI_FontFile(control->FontName), UI_FontPixelSize(control->FontSize));
    if (!font) {
        return;
    }
    if (control->Header[0]) {
        rect_t header = content, header_clip;
        header.y -= row_height;
        header_clip = header;
        UI_DrawMapListCells(renderer, control, font, control->Header, &header, &header_clip, Theme_ListBoxIconTextColor());
    }

    visual_scroll = state->visualScroll;
    if (visual_scroll < 0.0f) {
        visual_scroll = 0.0f;
    }
    first_row = (uint32_t)floorf(visual_scroll);
    row_offset = (visual_scroll - (float)first_row) * row_height;

    for (uint32_t row = 0; row <= visible_rows; row++) {
        uint32_t const index = first_row + row;
        uiMapListItem_t const *item;
        char text[512]; /* a 127 byte name and the colour codes around its marks */
        bool selected;
        rect_t row_rect = content;
        rect_t icon_rect;
        rect_t text_rect;

        if (index >= state->count) {
            break;
        }

        item = &state->items[index];
        selected = index == state->selected;
        row_rect.y += row_height * (float)row - row_offset;
        if (row_rect.y + row_rect.h <= clip.y || row_rect.y >= clip.y + clip.h) {
            continue;
        }
        if (selected && renderer->DrawImageEx) {
            rect_t selection = row_rect;
            selection.x += 0.0025f;
            selection.y += 0.002f;
            selection.w -= 0.005f;
            selection.h -= 0.004f;
            renderer->DrawImageEx(&MAKE(drawImage_t,
                                        .texture = NULL,
                                        .shader = SHADER_UI,
                                        .alphamode = BLEND_MODE_BLEND,
                                        .screen = selection,
                                        .uv = MAKE(rect_t, 0, 0, 1, 1),
                                         .color = Theme_ListBoxSelectionColor(),
                                         .flags = DRAW_CLIP,
                                        .clip = clip));
        }
        if (item->kind == UI_MAP_ITEM_NOTE) {
            rect_t note = row_rect;
            note.x += 0.004f, note.w -= 0.008f;
            renderer->DrawText(&MAKE(drawText_t, .font = font, .text = item->name, .rect = note, .color = Theme_HintTextColor(), .textWidth = note.w, .lineHeight = 1.0f, .flags = DRAW_CLIP, .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYMIDDLE, .clip = clip));
            continue;
        }
        UI_MapListRowText(item, selected, text, sizeof(text));
        icon_rect = row_rect;
        icon_rect.x += 0.004f;
        icon_rect.y += 0.001f;
        icon_rect.w = row_height - 0.002f;
        icon_rect.h = row_height - 0.002f;
        if (renderer->DrawImageEx && item->kind != UI_MAP_ITEM_TEXT) {
            cstring_t const icon_path = item->kind == UI_MAP_ITEM_FOLDER ? "ui\\widgets\\glues\\icon-folder.blp"
                                      : item->kind == UI_MAP_ITEM_PARENT ? "ui\\widgets\\glues\\icon-folder-up.blp"
                                      : item->kind == UI_MAP_ITEM_FILE ? "ui\\widgets\\glues\\icon-file.blp"
                                                                         : "ui\\widgets\\glues\\icon-file-melee.blp";
            uint32_t const icon = UI_LoadTexture(icon_path, false);
            texture_t const *icon_texture = UI_GetTexture(icon);

            if (icon_texture) {
                renderer->DrawImageEx(&MAKE(drawImage_t,
                                            .texture = icon_texture,
                                            .shader = SHADER_UI,
                                            .alphamode = BLEND_MODE_BLEND,
                                            .screen = icon_rect,
                                            .uv = MAKE(rect_t, 0, 0, 1, 1),
                                             .color = COLOR32_WHITE,
                                             .flags = DRAW_CLIP,
                                            .clip = clip));
            }
        }
        if (item->kind == UI_MAP_ITEM_MAP && item->players > 0) {
            char players[8];
            font_t const *small_font = renderer->LoadFont(UI_FontFile(control->FontName), 9);

            snprintf(players, sizeof(players), "%u", (unsigned)item->players);
            if (small_font) {
                renderer->DrawText(&MAKE(drawText_t,
                                         .font = small_font,
                                         .text = players,
                                         .rect = icon_rect,
                                         .color = Theme_ListBoxIconTextColor(),
                                         .textWidth = icon_rect.w,
                                          .lineHeight = 1.0f,
                                          .flags = DRAW_CLIP,
                                          .halign = FONT_JUSTIFYCENTER,
                                          .valign = FONT_JUSTIFYMIDDLE,
                                          .clip = clip));
            }
        }
        if (control->Columns[1] > 0.0f) {
            UI_DrawMapListCells(renderer, control, font, text, &row_rect, &clip, selected ? control->SelectedTextColor : control->TextColor);
            continue;
        }
        text_rect = row_rect;
        /* A bare name starts where a file row's icon does; retail's profile rows carry no icon. */
        text_rect.x += item->kind == UI_MAP_ITEM_TEXT ? icon_rect.x - row_rect.x : 0.026f;
        text_rect.w -= 0.028f;
        if (item->folder[0]) {
            /* a search result's folder, right of the name in the space the name leaves */
            font_t const *small_font = renderer->LoadFont(UI_FontFile(control->FontName), 9);
            rect_t where = text_rect;
            where.w -= 0.004f;
            renderer->DrawText(&MAKE(drawText_t, .font = small_font ? small_font : font, .text = item->folder, .rect = where, .color = Theme_HintTextColor(), .textWidth = where.w, .lineHeight = 1.0f, .flags = DRAW_CLIP, .halign = FONT_JUSTIFYRIGHT, .valign = FONT_JUSTIFYMIDDLE, .clip = clip));
        }
        renderer->DrawText(&MAKE(drawText_t,
                                 .font = font,
                                 .text = text,
                                 .rect = text_rect,
                                 .color = selected ? control->SelectedTextColor : control->TextColor,
                                 .textWidth = text_rect.w,
                                  .lineHeight = 1.0f,
                                  .flags = DRAW_CLIP,
                                  .halign = FONT_JUSTIFYLEFT,
                                  .valign = FONT_JUSTIFYMIDDLE,
                                  .clip = clip));
    }

    if (has_bar && renderer->DrawImageEx) {
        struct { rect_t const *rect; cstring_t path; } const parts[] = {
            { &bar.up, "UI\\Widgets\\Glues\\GlueScreen-Scrollbar-UpArrow.blp" },
            { &bar.down, "UI\\Widgets\\Glues\\GlueScreen-Scrollbar-DownArrow.blp" },
            { &bar.thumb, "UI\\Widgets\\Glues\\SinglePlayerSkirmish-ScrollBarKnob.blp" },
        };

        for (uint32_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
            texture_t const *texture = UI_GetTexture(UI_LoadTexture(parts[i].path, false));

            if (!texture) {
                continue;
            }
            renderer->DrawImageEx(&MAKE(drawImage_t,
                                        .texture = texture,
                                        .shader = SHADER_UI,
                                        .alphamode = BLEND_MODE_BLEND,
                                        .screen = *parts[i].rect,
                                        .uv = MAKE(rect_t, 0, 0, 1, 1),
                                        .color = COLOR32_WHITE));
        }
    }
}

#endif
