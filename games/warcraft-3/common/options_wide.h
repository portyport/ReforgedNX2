#ifndef OPTIONS_WIDE_H
#define OPTIONS_WIDE_H

/* The wide Options screen, which common/options_pages.h includes: two columns of settings under a row of tabs, with a line
 * at the bottom that says what the setting under the pointer does. Every checkbox, slider and pop-up of a column starts
 * at one place, so that the eye and the D-pad go straight down. The frames are copies of the screen's own (optionsArt_t);
 * the places are ours, since retail has no such page (docs/design/patterns/options-pages.md). */

#include "common/options_pages.h"
#include "common/options_help.h"

#define OPTIONS_COLUMNS 2
#define OPTIONS_HEADING_ROOM 0.007f // FDF units: what a heading keeps from the group above it, beside its own row

/* A place on a frame's upper edge: x to the right of its `at` corner or middle. */
typedef struct {
    frameDef_t const *on;
    UIFRAMEPOINT at;
    float x;
} optionsEdge_t;

typedef struct optionsWide_s {
    optionsEdge_t labels[OPTIONS_COLUMNS], controls[OPTIONS_COLUMNS]; /* left edges */
    float top;              /* FDF units: from the upper edge down to the first row */
    float label, control;   /* widths: where a label wraps, and a slider's or pop-up's */
    float step[OPTS_COUNT]; /* the height of a row of each shape */
} optionsWide_t;

static inline void OptionsWide_Point(frameDef_t *frame, optionsEdge_t const *edge, float y) {
    frame->AnyPointsSet = false;
    UI_SetPoint(frame, FRAMEPOINT_LEFT, edge->on, edge->at, edge->x, -y);
}

/* A label and its control on the next row of a column, whose lower end `y` moves down. A screen's own retail rows are
 * placed by it too. NULL for a heading or a note, which take the whole width, and for no label. */
static inline void OptionsWide_Row(optionsWide_t const *wide, uint32_t column, float *y, optionsShape_t shape,
                                   frameDef_t *label, frameDef_t *control) {
    float const middle = *y + wide->step[shape] * 0.5f;
    *y += wide->step[shape];
    if (label) {
        OptionsWide_Point(label, &wide->labels[column], middle);
        UI_SetSize(label, control ? wide->label : wide->label + wide->control, 0);
        label->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
        label->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
    }
    if (!control) return;
    OptionsWide_Point(control, &wide->controls[column], middle);
    if (shape == OPTS_ROW) UI_SetSize(control, wide->control, control->Height);
}

/* Line `i` of the page: made on the first pass, found again when the screen's width has changed. */
static inline bool OptionsWide_Line(frameDef_t *panel, optionsPage_t const *page, uint32_t i, optionsArt_t const *art,
                                    bool make, frameDef_t *out[2]) {
    optionsLine_t const *line = &page->lines[i];
    optionsControl_t const *control = line->control;
    char name[sizeof(UINAME)], part[16] = "Label";
    snprintf(name, sizeof(name), "%.60s", control ? control->cvar : page->name);
    if (!control) snprintf(part, sizeof(part), "Line%u", (unsigned)i);
    out[1] = NULL;
    if (!make) {
        out[0] = OptionsPage_Find(panel, name, part);
        if (control) out[1] = OptionsPage_Control(panel, control);
        return out[0] && (!control || out[1]);
    }
    if (!(out[0] = OptionsPage_Copy(panel, line->kind == OPTL_HEADING ? art->heading : art->note, name, part))) return false;
    UI_SetText(out[0], "%s", control ? control->label : line->text);
    if (!control) return true;
    out[1] = control->kind <= OPT_UNCHECK ? OptionsPage_Copy(panel, art->check, control->cvar, "CheckBox")
           : control->kind == OPT_CHOICE ? OptionsPage_PopUp(panel, art->popup, control->cvar)
                                         : OptionsPage_Copy(panel, art->slider, control->cvar, "Slider");
    if (out[1]) out[0]->Tip = out[1]->Tip = Options_Help(control->cvar);
    return out[1] != NULL;
}

/* Makes a page's lines under its panel (`make`), or places them anew. `reach` gets how far down each column reaches, where a
 * screen's own rows follow. False when a frame could not be made or found, which was reported. */
static inline bool OptionsPage_BuildWide(frameDef_t *panel, optionsPage_t const *page, optionsArt_t const *art,
                                         optionsWide_t const *wide, bool make, float reach[OPTIONS_COLUMNS]) {
    uint32_t column = 0;
    bool first = true;
    FOR_LOOP(i, OPTIONS_COLUMNS) reach[i] = wide->top;
    FOR_LOOP(i, page->count) {
        optionsLine_t const *line = &page->lines[i];
        frameDef_t *made[2];
        if (line->kind == OPTL_COLUMN) {
            column++, first = true;
            continue;
        }
        if (line->flags & art->skip) continue;
        if (!OptionsWide_Line(panel, page, i, art, make, made)) return false;
        if (line->kind == OPTL_HEADING && !first) reach[column] += OPTIONS_HEADING_ROOM;
        OptionsWide_Row(wide, column, &reach[column], OptionsPage_Shape(line), made[0], made[1]);
        first = false;
    }
    return true;
}

/* ---- The tabs ---- */

#define OPTIONS_TAB_ROOM 5 // letters; what a tab is wider than its words

/* A page's tab, a copy of the art's button. Its words have no hotkey: eight buttons would take the letters of OK and
 * Cancel. */
static inline frameDef_t *OptionsPage_Tab(frameDef_t *parent, optionsPage_t const *page, optionsArt_t const *art) {
    frameDef_t *tab = OptionsPage_Copy(parent, art->next, page->name, "Tab"), *text, *mark;
    if (!tab) return NULL;
    tab->Control.TabFocusNext[0] = tab->Control.ShortcutKey[0] = '\0';
    if ((text = UI_FindChildFrame(tab, tab->TextStorage))) {
        text->Font = art->heading->Font;
        text->Font.Justification.Horizontal = FONT_JUSTIFYCENTER;
        text->Font.Justification.Vertical = FONT_JUSTIFYMIDDLE;
        text->Font.Justification.Offset = MAKE(vec2_t, 0, 0);
        UI_SetText(text, "%s", page->tab);
    }
    if ((mark = UI_Spawn(FT_TEXTURE, parent))) { /* the bar under the tab that is up */
        OptionsPage_Name(mark, page->name, "TabMark");
        mark->Texture.Image = UI_LoadTexture("Textures\\white.blp", false);
        mark->Texture.TexCoord = MAKE(box2_t, { 0, 0 }, { 1, 1 });
        mark->Color = art->heading->Font.Color;
        mark->ui_flags |= UIFLAG_PASSTHROUGH;
    }
    return tab;
}
/* All the tabs in a row as wide as `size[0]`, each as wide as its words need. */
static inline void OptionsPage_PlaceTabs(frameDef_t *parent, optionsPage_t const *const *pages, uint32_t count,
                                         optionsEdge_t const *middle, float const size[2], float y) {
    float letters = 0, x = middle->x - size[0] * 0.5f;
    FOR_LOOP(i, count) letters += (float)(strlen(pages[i]->tab) + OPTIONS_TAB_ROOM);
    FOR_LOOP(i, count) {
        frameDef_t *tab = OptionsPage_Find(parent, pages[i]->name, "Tab"), *mark = OptionsPage_Find(parent, pages[i]->name, "TabMark");
        float const width = size[0] * (float)(strlen(pages[i]->tab) + OPTIONS_TAB_ROOM) / letters;
        x += width;
        if (!tab) continue;
        tab->AnyPointsSet = false;
        UI_SetSize(tab, width - 0.003f, size[1]);
        UI_SetPoint(tab, FRAMEPOINT_CENTER, middle->on, middle->at, x - width * 0.5f, -y);
        if (!mark) continue;
        mark->AnyPointsSet = false;
        UI_SetSize(mark, width - 0.016f, 0.0018f);
        UI_SetPoint(mark, FRAMEPOINT_TOP, tab, FRAMEPOINT_BOTTOM, 0, -0.0005f);
    }
}
/* The tab that is up has white words and the bar. */
static inline void OptionsPage_ShowTab(frameDef_t *parent, optionsPage_t const *page, optionsArt_t const *art, bool up) {
    frameDef_t *tab = OptionsPage_Find(parent, page->name, "Tab"), *text = tab ? UI_FindChildFrame(tab, tab->TextStorage) : NULL;
    frameDef_t *mark = OptionsPage_Find(parent, page->name, "TabMark");
    if (text) text->Font.Color = up ? art->note->Font.Color : art->heading->Font.Color;
    if (mark) UI_SetHidden(mark, !up);
}

#endif
