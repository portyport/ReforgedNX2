#ifndef OPTIONS_BUILD_H
#define OPTIONS_BUILD_H

#include "common/options_pages.h"

/* Makes the frames of a sheet of common/options_pages.h, which includes this: each screen says which of its retail
 * frames to copy and what distances to keep (optionsArt_t). */

/* ---- The art a screen builds its pages from ---- */

/* What a line needs room for, which sets the gap to the next one. */
typedef enum {
    OPTS_WORDS, /* a heading or a note */
    OPTS_CHECK, /* a checkbox with its words */
    OPTS_ROW,   /* a label with a slider or pop-up beside it */
    OPTS_COUNT
} optionsShape_t;

/* Where a row's control sits: `point` of it on the label's left edge, moved by x and y (FDF units), so that no control
 * starts where its label happens to end. */
typedef struct {
    UIFRAMEPOINT point;
    frameDef_t const *on; /* the frame x counts from instead; NULL: the label */
    float x, y, width;    /* width 0: the copied frame's own */
} optionsPlace_t;

/* The place `slot` has in the FDF, with its anchors on `on` moved to `to` (UI_TakePlace). */
typedef struct { frameDef_t const *slot, *on, *to; } optionsSlot_t;

/* One screen's retail frames to copy, and its distances, all read from its FDF. */
typedef struct {
    frameDef_t const *title, *heading, *note; /* a row's label is a heading's art */
    frameDef_t const *check, *words;          /* a checkbox, and the words that hang from it */
    frameDef_t const *popup, *slider;
    frameDef_t const *first;                  /* its place is a page's first line's; hangs from `title` or the screen */
    optionsPlace_t popup_at, slider_at;
    float line, label;                        /* FDF units: where words wrap on a whole line and beside a control; 0: never */
    float gap[OPTS_COUNT][OPTS_COUNT];        /* FDF units: [the line above][this line], negative downwards */
    frameDef_t const *next;                   /* the button that shows the next sheet, `next_size` large */
    float next_size[2];
    uint32_t skip;                            /* OPTF_* of the lines this screen leaves out */
} optionsArt_t;

/* One sheet of a page to make. */
typedef struct {
    frameDef_t *panel;
    optionsPage_t const *page;
    frameDef_t *title;   /* the panel's own; NULL: a copy of the art's */
    optionsSlot_t first; /* where the lines start on a sheet that has retail rows above them; no slot: at the top */
    frameDef_t const *below; /* or: the lines hang `below_y` under this retail frame's lower edge */
    float below_y;
    uint32_t sheet;          /* from 0 */
} optionsBuild_t;

static inline optionsShape_t OptionsPage_Shape(optionsLine_t const *line) {
    if (line->kind != OPTL_CONTROL) return OPTS_WORDS;
    return line->control->kind <= OPT_UNCHECK ? OPTS_CHECK : OPTS_ROW;
}

/* ---- Finding what was built ---- */

/* The frame <name><part> under `root`; NULL when there is none. */
static inline frameDef_t *OptionsPage_Find(frameDef_t *root, cstring_t name, cstring_t part) {
    char full[sizeof(UINAME)];
    snprintf(full, sizeof(full), "%.60s%.19s", name, part);
    return root ? UI_FindChildFrame(root, full) : NULL;
}

/* A setting's frame: its checkbox, slider or POPUPMENU, each named after its cvar. */
static inline frameDef_t *OptionsPage_Control(frameDef_t *panel, optionsControl_t const *control) {
    cstring_t const part = control->kind <= OPT_UNCHECK ? "CheckBox" : control->kind == OPT_CHOICE ? "Menu" : "Slider";
    return OptionsPage_Find(panel, control->cvar, part);
}

/* Where a gamma slider's "1.0" notch sits, as a share of its travel: both Options FDFs hang the notch (GammaNotch, its
 * neighbour) that far along the slider (GammaSlider). Half way when the frames say nothing usable. */
static inline float OptionsGammaNotch(frameDef_t const *slider) {
    frameDef_t const *notch = slider ? OptionsPage_Find((frameDef_t *)slider->Parent, "GammaNotch", "") : NULL;
    framePoint_t const *at = notch ? &notch->Points.x[FPP_MIN] : NULL;
    float const share = at && at->used && slider->Width > 0 ? at->offset / slider->Width : 0;
    return share > 0 && share < 1 ? share : 0.5f;
}

/* ---- Building a page ---- */

static inline void OptionsPage_Name(frameDef_t *frame, cstring_t name, cstring_t part) {
    snprintf(frame->Name, sizeof(frame->Name), "%.60s%.19s", name, part);
}

/* A shown copy of one of the art's frames under the panel, by a name of its own: a search answers with the first frame
 * of a name. Its action is the page's to set. */
static inline frameDef_t *OptionsPage_Copy(frameDef_t *panel, frameDef_t const *source, cstring_t name, cstring_t part) {
    frameDef_t *copy = source ? UI_CloneFrameTree(source, panel) : NULL;
    if (!copy) {
        fprintf(stderr, "Options: could not copy %s as %s%s\n", source ? source->Name : "a missing frame", name, part);
        return NULL;
    }
    OptionsPage_Name(copy, name, part);
    copy->OnClick[0] = '\0';
    UI_SetHidden(copy, false);
    return copy;
}

/* A copy of a pop-up with its list, named after the setting (a pop-up finds its list by name). Where the screen's
 * pop-ups stand on a backdrop, that is what is copied and returned. */
static inline frameDef_t *OptionsPage_PopUp(frameDef_t *panel, frameDef_t const *source, cstring_t name) {
    frameDef_t *copy = OptionsPage_Copy(panel, source, name, "Backdrop");
    frameDef_t *popup = UI_FindChildFrameType(copy, FT_POPUPMENU), *menu = UI_FindChildFrameType(popup, FT_MENU);
    if (!menu) {
        fprintf(stderr, "Options: %s has no list for %s\n", source ? source->Name : "a missing pop-up", name);
        return NULL;
    }
    OptionsPage_Name(popup, name, "Menu");
    OptionsPage_Name(menu, name, "PopupMenuMenu");
    snprintf(popup->Popup.MenuFrame, sizeof(popup->Popup.MenuFrame), "%s", menu->Name);
    return copy;
}

/* The words, wrapped at `width` unless that is 0. Retail centres most of its texts, which shows once one has a width. */
static inline void OptionsPage_Say(frameDef_t *words, cstring_t text, float width) {
    UI_SetText(words, "%s", text);
    if (width <= 0) return;
    UI_SetSize(words, width, 0);
    words->Font.Justification.Horizontal = FONT_JUSTIFYLEFT;
}

/* A row's control on the screen's one column. A pop-up used to start where its label ended, so a long label pushed it
 * over the dialog's frame and no two pages had the same column. */
static inline void OptionsPage_Place(frameDef_t *control, optionsPlace_t const *at, frameDef_t const *label) {
    control->AnyPointsSet = false; /* the art's own place, on its own label */
    UI_SetPoint(control, at->point, label, FRAMEPOINT_LEFT, at->x, at->y);
    if (at->on) control->Points.x[at->point & 3].relativeTo = at->on;
    if (at->width > 0) UI_SetSize(control, at->width, control->Height);
}

/* Line `i` of the page, unplaced: a heading or note is <page>Line<i>, a setting's words <cvar>Label. Returns what the
 * next line hangs from: the words, or a checkbox. Each frame is made after the one it hangs from, since an in-game
 * window resolves an anchor only to a frame it wrote before. */
static inline frameDef_t *OptionsPage_Line(optionsBuild_t const *build, optionsArt_t const *art, uint32_t i) {
    optionsLine_t const *line = &build->page->lines[i];
    optionsControl_t const *control = line->control;
    frameDef_t *panel = build->panel, *words, *frame;
    char name[sizeof(UINAME)];
    switch (OptionsPage_Shape(line)) {
        case OPTS_CHECK:
            if (!(frame = OptionsPage_Copy(panel, art->check, control->cvar, "CheckBox")) ||
                !(words = OptionsPage_Copy(panel, art->words, control->cvar, "Label"))) return NULL;
            UI_TakePlace(words, art->words, art->check, frame);
            OptionsPage_Say(words, control->label, art->line > 0 ? art->line - frame->Width - art->words->SetPoint.x : 0);
            return frame;
        case OPTS_ROW:
            if (!(words = OptionsPage_Copy(panel, art->heading, control->cvar, "Label"))) return NULL;
            frame = control->kind == OPT_CHOICE ? OptionsPage_PopUp(panel, art->popup, control->cvar)
                                                : OptionsPage_Copy(panel, art->slider, control->cvar, "Slider");
            if (!frame) return NULL;
            OptionsPage_Place(frame, control->kind == OPT_CHOICE ? &art->popup_at : &art->slider_at, words);
            OptionsPage_Say(words, control->label, art->label);
            return words;
        default:
            snprintf(name, sizeof(name), "%sLine%u", build->page->name, (unsigned)i);
            words = OptionsPage_Copy(panel, line->kind == OPTL_NOTE ? art->note : art->heading, name, "");
            if (words) OptionsPage_Say(words, line->text, art->line);
            return words;
    }
}

/* Hangs a line below the last one. Retail's gap runs from edge to edge of labels one font size tall; a row is measured
 * from its middle, where its control stands, so a label of two lines (German Unit Shadows) leaves the rows in step. */
static inline void OptionsPage_Hang(frameDef_t *line, frameDef_t const *above, optionsShape_t const shape[2], optionsArt_t const *art) {
    float const half = art->heading->Font.Size * 0.5f;
    bool const from = shape[0] == OPTS_ROW, to = shape[1] == OPTS_ROW;
    line->AnyPointsSet = false;
    UI_SetPoint(line, to ? FRAMEPOINT_LEFT : FRAMEPOINT_TOPLEFT, above, from ? FRAMEPOINT_LEFT : FRAMEPOINT_BOTTOMLEFT, 0,
                art->gap[shape[0]][shape[1]] - half * (float)(from + to));
}

/* ---- A page's button ---- */

/* True when no other button under `list` answers to the letter. */
static inline bool OptionsPage_KeyFree(frameDef_t const *list, frameDef_t const *button, char letter) {
    FOR_LOOP(i, MAX_UI_CLASSES) {
        frameDef_t const *up = frames[i].Parent;
        cstring_t const key = frames[i].Control.ShortcutKey;
        if (!frames[i].inuse || &frames[i] == button || !key[0] || key[1] || (key[0] | 32) != (letter | 32)) continue;
        while (up && up != list) up = up->Parent;
        if (up) return false;
    }
    return true;
}

/* A button's words with its hotkey in white, as retail writes one ("|CffffffffV|Rideo"). It keeps the letter the words
 * mark unless another button under `list` has it (English Previous Menu has Multiplayer's M), and takes the first free
 * letter of its words then; none free, or none on a keyboard, and it has no hotkey and no white letter. */
static inline void OptionsPage_Hotkey(frameDef_t *button, frameDef_t const *list, cstring_t words) {
    frameDef_t *text = button->TextStorage[0] ? UI_FindChildFrame(button, button->TextStorage) : NULL;
    char plain[sizeof(UINAME)] = { 0 };
    uint32_t len = 0, at = 0;
    bool marked = false;
    button->Control.ShortcutKey[0] = '\0';
    for (cstring_t c = UI_GetString(words); *c && len + 1 < sizeof(plain);) {
        if (c[0] == '|' && (c[1] | 32) == 'c' && strlen(c) > 10) {
            if (!marked) at = len;
            marked = true, c += 10; /* |Caarrggbb */
        } else if (c[0] == '|' && (c[1] | 32) == 'r') {
            c += 2;
        } else {
            plain[len++] = *c++;
        }
    }
    for (uint32_t i = 0; i <= len; i++) { /* the marked letter, then each letter from the first */
        uint32_t const n = i ? i - 1 : at;
        char const letter = plain[n];
        if ((letter | 32) < 'a' || (letter | 32) > 'z' || !OptionsPage_KeyFree(list, button, letter)) continue;
        if (text) UI_SetText(text, "%.*s|Cffffffff%c|R%s", (int)n, plain, letter, plain + n + 1);
        snprintf(button->Control.ShortcutKey, sizeof(button->Control.ShortcutKey), "%c", letter & ~32);
        return;
    }
    if (text) UI_SetText(text, "%s", plain);
}

/* The first line under a retail row that is not one of ours: from that frame's lower edge, a row by its middle. */
static inline void OptionsPage_HangUnder(frameDef_t *line, optionsBuild_t const *build, bool row, optionsArt_t const *art) {
    float const half = row ? art->heading->Font.Size * 0.5f : 0;
    line->AnyPointsSet = false;
    UI_SetPoint(line, row ? FRAMEPOINT_LEFT : FRAMEPOINT_TOPLEFT, build->below, FRAMEPOINT_BOTTOMLEFT, 0, build->below_y - half);
}

/* One sheet's title and lines under its panel. False when this screen's FDF lacks a frame, which was reported. */
static inline bool OptionsPage_Build(optionsBuild_t const *build, optionsArt_t const *art) {
    optionsPage_t const *page = build->page;
    char name[sizeof(UINAME)];
    frameDef_t *title = build->title && !build->sheet ? build->title
        : OptionsPage_Copy(build->panel, build->title ? build->title : art->title,
                           OptionsPage_SheetName(name, sizeof(name), page, build->sheet), "Title");
    frameDef_t *above = NULL, *line;
    optionsShape_t shape[2] = { OPTS_WORDS }; /* the line above and this one */
    uint32_t sheet = 0;
    if (!title) return false;
    if (page->title) UI_SetText(title, "%s", page->title);
    FOR_LOOP(i, page->count) {
        if (page->lines[i].kind == OPTL_SHEET) sheet++;
        if (page->lines[i].kind == OPTL_SHEET || sheet != build->sheet || (page->lines[i].flags & art->skip)) continue;
        shape[1] = OptionsPage_Shape(&page->lines[i]);
        if (!(line = OptionsPage_Line(build, art, i))) return false;
        if (above) OptionsPage_Hang(line, above, shape, art);
        else if (build->below) OptionsPage_HangUnder(line, build, shape[1] == OPTS_ROW, art);
        else if (build->first.slot) UI_TakePlace(line, build->first.slot, build->first.on, build->first.to);
        else UI_TakePlace(line, art->first, art->title, title);
        above = line, shape[0] = shape[1];
    }
    return true;
}

/* The button under a sheet that shows the next one: "Next page (1/3)". NULL on a page of one sheet, or when it could not
 * be copied, which was reported. The screen places it and gives it its action. */
static inline frameDef_t *OptionsPage_NextButton(optionsBuild_t const *build, optionsArt_t const *art, frameDef_t const *list) {
    char name[sizeof(UINAME)], words[64];
    uint32_t const sheets = OptionsPage_Sheets(build->page);
    frameDef_t *button;
    if (sheets < 2) return NULL;
    button = OptionsPage_Copy(build->panel, art->next, OptionsPage_SheetName(name, sizeof(name), build->page, build->sheet), "NextButton");
    if (!button) return NULL;
    button->Control.TabFocusNext[0] = '\0';
    button->AnyPointsSet = false;
    UI_SetSize(button, art->next_size[0], art->next_size[1]);
    snprintf(words, sizeof(words), "%s (%u/%u)", UI_GetString("Next page"), (unsigned)(build->sheet + 1), (unsigned)sheets);
    OptionsPage_Hotkey(button, list, words);
    return button;
}

/* Hide what retail's panel holds but the frames to keep: its rows set nothing the engine has. */
static inline void OptionsPage_Clear(frameDef_t const *panel, frameDef_t *const *keep, uint32_t count) {
    FOR_LOOP(i, MAX_UI_CLASSES) {
        uint32_t k = 0;
        if (!frames[i].inuse || frames[i].Parent != panel) continue;
        while (k < count && keep[k] != &frames[i]) k++;
        if (k == count) UI_SetHidden(&frames[i], true);
    }
}

#endif
