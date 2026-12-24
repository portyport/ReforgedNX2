/* What the player does to a script's sliders, boxes to type in and long texts (cl_frames.c finds the frame).
 *
 * The game hears of it as `frame_value`, `frame_text`, `frame_enter` and `frame_focus` and sends back what became of
 * it, up to a tenth of a second and the way there and back later. Until then the frame shows what the player did. */
#include <SDL2/SDL.h>
#include "client.h"
#include "ui_layout.h"
#include "menu_text_input.h"
#include "cl_clock.h"

#define SLIDE_TELL_MS 50u     // between two values told while the slider is dragged
#define SLIDE_SETTLE_MS 500u  // after the last one the game's own value counts again
#define EDIT_TEXT 256         // bytes with the final zero
#define EDIT_TOLD 32          // texts remembered, some seconds of fast typing
#define SCROLL_LINES 3.0f     // a tick of the wheel

static struct {
    uint32_t id;       /* 0: none was moved lately */
    float fraction, told;
    uint32_t told_ms;
    bool held;
} slide;

static struct {
    uint32_t id;       /* 0: nothing has the keys */
    char text[EDIT_TEXT];
    uint32_t cursor, anchor;
    uint32_t told[EDIT_TOLD], num_told; /* hashes; the game echoes them, late */
} edit;

static struct { uint32_t id; float y; } drag; /* a long text pulled up or down */

static bool CL_FrameIsSlider(uiFrame_t const *f) {
    return (f->flags.type == FT_SLIDER || f->flags.type == FT_SCROLLBAR) && SCR_LayoutFrameHasClickCommand(f);
}

static bool CL_FrameIsEdit(uiFrame_t const *f) {
    return (f->flags.type == FT_EDITBOX || f->flags.type == FT_GLUEEDITBOX || f->flags.type == FT_SLASHCHATBOX) &&
           f->buffer.size >= sizeof(uiEditBox_t);
}

bool CL_FrameTakesInput(uiFrame_t const *f) {
    return CL_FrameIsSlider(f) || CL_FrameIsEdit(f) || f->flags.type == FT_TEXTAREA;
}

static unsigned CL_FrameKey(uiFrame_t const *f) { /* the game's number for it, behind its command's name */
    cstring_t const number = f->onclick ? strchr(f->onclick, ' ') : NULL;
    return number ? (unsigned)strtoul(number, NULL, 10) : 0;
}

/* Sliders. */

static void CL_TellSlide(uiFrame_t const *f, bool now) {
    if (slide.fraction == slide.told || (!now && CL_AgeAt(SDL_GetTicks(), slide.told_ms) < SLIDE_TELL_MS)) return;
    slide.told = slide.fraction, slide.told_ms = SDL_GetTicks();
    CL_FrameCommand("frame_value %u %.5f", CL_FrameKey(f), slide.fraction);
}

static float CL_SlideFraction(uiFrame_t const *f, rect_t const *at, vec2_t const *point) {
    float const upright = f->flags.type == FT_SCROLLBAR;
    float const button = upright ? MIN(at->w * UI_PIXEL_ASPECT, at->h * 0.5f) : 0.0f; /* as SCR_LayoutDrawScrollBar */
    float const thumb = upright ? MIN(button, 0.010f) : MIN(at->w, MAX(at->h * UI_PIXEL_ASPECT, 0.010f));
    float const track = (upright ? at->h - button * 2.0f : at->w) - thumb;
    float const place = (upright ? point->y - at->y - button : point->x - at->x) - thumb * 0.5f;
    return track > 0.0f ? MAX(0.0f, MIN(place / track, 1.0f)) : 0.0f;
}

float CL_FrameValueShown(uint32_t id, uiFrame_t const *f) {
    bool const fresh = slide.id == id && (slide.held || CL_AgeAt(SDL_GetTicks(), slide.told_ms) < SLIDE_SETTLE_MS);
    return fresh && CL_FrameIsSlider(f) ? slide.fraction : f->value;
}

/* Boxes to type in. */

static uint32_t CL_TextHash(cstring_t text) {
    uint32_t hash = 2166136261u; /* FNV-1a */
    for (; *text; text++) hash = (hash ^ (uint8_t)*text) * 16777619u;
    return hash;
}

bool CL_FrameEditActive(void) { return edit.id != 0; }

static void CL_FocusEdit(uint32_t id, uiFrame_t const *f) {
    memset(&edit, 0, sizeof(edit));
    edit.id = id;
    strlcpy(edit.text, f->text ? f->text : "", sizeof(edit.text));
    edit.cursor = edit.anchor = (uint32_t)strlen(edit.text);
    CL_SetTransientTextInput(true);
}

/* `tell`: the player left it, not the game. */
void CL_BlurFrameEdit(bool tell) {
    uint32_t const id = edit.id;
    uiFrame_t const *const f = id ? CL_KeptFrame(id, NULL) : NULL;
    edit.id = 0;
    if (!id) return;
    if (tell && f) CL_FrameCommand("frame_focus %u 0", CL_FrameKey(f));
    CL_SetTransientTextInput(CL_WindowTextInputActive());
}

/* The text goes in hexadecimal, 30 bytes a word: a command's words are short and cannot hold every character. */
static void CL_TellText(uiFrame_t const *f) {
    char words[EDIT_TEXT * 2 + EDIT_TEXT / 30 + 2];
    uint32_t n = 0;
    for (uint32_t i = 0; edit.text[i]; i++) {
        if (i && i % 30 == 0) words[n++] = ' ';
        n += (uint32_t)snprintf(words + n, sizeof(words) - n, "%02x", (uint8_t)edit.text[i]);
    }
    words[n] = '\0';
    edit.told[edit.num_told++ % EDIT_TOLD] = CL_TextHash(edit.text);
    CL_FrameCommand("frame_text %u %s", CL_FrameKey(f), words);
}

/* The game sent the frame anew: its focus is an order when it changed, and its text when it is none of those told. */
void CL_FrameEditSent(uint32_t id, uiFrame_t const *f, bool had_focus) {
    if (!CL_FrameIsEdit(f)) {
        if (edit.id == id) CL_BlurFrameEdit(false);
        return;
    }
    bool const enabled = !(f->flagsvalue & UIFRAME_DISABLED);
    if (f->stat && !had_focus && edit.id != id && enabled) CL_FocusEdit(id, f);
    if (edit.id != id) return;
    if (!enabled || (!f->stat && had_focus)) {
        CL_BlurFrameEdit(false);
        return;
    }
    cstring_t const text = f->text ? f->text : "";
    uint32_t const hash = CL_TextHash(text);
    FOR_LOOP(i, MIN(edit.num_told, EDIT_TOLD)) if (edit.told[i] == hash) return;
    strlcpy(edit.text, text, sizeof(edit.text));
    edit.cursor = edit.anchor = MIN(edit.cursor, (uint32_t)strlen(edit.text));
}

static menuTextInput_t CL_EditInput(uiFrame_t const *f) {
    uiEditBox_t const *const box = f->buffer.data;
    return MAKE(menuTextInput_t, .text = edit.text, .size = sizeof(edit.text), .max_chars = box->maxChars,
                .cursor = edit.cursor, .anchor = edit.anchor);
}

static uiFrame_t const *CL_EditedFrame(void) {
    uiFrame_t const *const f = edit.id ? CL_KeptFrame(edit.id, NULL) : NULL;
    if (f && CL_FrameIsEdit(f)) return f;
    if (edit.id) CL_BlurFrameEdit(false);
    return NULL;
}

bool CL_FrameTextInput(cstring_t text) {
    char typed[EDIT_TEXT];
    uiFrame_t const *const f = CL_EditedFrame();
    if (!f) return false;
    if (!M_TextInput_Filter(text, typed, sizeof(typed))) return true;
    menuTextInput_t ti = CL_EditInput(f);
    M_TextInput_Insert(&ti, typed);
    edit.cursor = ti.cursor, edit.anchor = ti.anchor;
    CL_TellText(f);
    return true;
}

/* True when the key was the box's: letters come as text and must not play the game too. */
bool CL_FrameEditKey(int key, uint32_t mods) {
    uiFrame_t const *const f = CL_EditedFrame();
    if (!f) return false;
    menuTextInput_t ti = CL_EditInput(f);
    uint32_t const before = CL_TextHash(edit.text);
    switch (M_TextInput_KeyModified(&ti, key, mods & KEY_MOD_SHIFT, mods & KEY_MOD_CTRL)) {
        case MENU_TEXTINPUT_ENTER: CL_FrameCommand("frame_enter %u", CL_FrameKey(f)); return true;
        case MENU_TEXTINPUT_ESCAPE:
        case MENU_TEXTINPUT_TAB: CL_BlurFrameEdit(true); return true;
        default: break;
    }
    edit.cursor = ti.cursor, edit.anchor = ti.anchor;
    if (CL_TextHash(edit.text) != before) CL_TellText(f);
    return key < K_F1 || key > K_F12; /* the function keys stay the game's */
}

void CL_DrawFrameEdit(uint32_t id, uiFrame_t const *f, rect_t const *at) {
    if (!CL_FrameIsEdit(f)) return;
    uiEditBox_t const *const box = f->buffer.data;
    bool const typing = edit.id == id;
    cstring_t const text = typing ? edit.text : f->text ? f->text : "";
    rect_t const inner = Rect_inset(at, MAX(box->borderSize, 0.0f));
    drawText_t dt = SCR_GetDrawText(f, inner.w, text, &MAKE(uiLabel_t, .font = box->font, .textalignx = FONT_JUSTIFYLEFT,
                                                            .textaligny = FONT_JUSTIFYMIDDLE));
    dt.rect = dt.clip = inner;
    dt.flags |= DRAW_CLIP;
    dt.color = box->textColor.a ? box->textColor : COLOR32_WHITE;
    if (typing && edit.anchor != edit.cursor) dt.color = COLOR32_WHITE; /* all of it marked, with Ctrl and A */
    re.DrawText(&dt);
    if (typing) M_DrawTextInputCursor(&re, &dt, text, edit.cursor, box->cursorColor);
}

/* Long texts. */

static bool CL_ScrollLongText(uiFrame_t *f, rect_t const *at, float distance) {
    uiTextArea_t const *const area = f->buffer.data;
    if (f->flags.type != FT_TEXTAREA || f->buffer.size < sizeof(*area) || !re.GetTextSize) return false;
    drawText_t dt = SCR_GetDrawText(f, at->w - area->inset * 2.0f, f->text ? f->text : "",
                                    &MAKE(uiLabel_t, .font = area->font, .lineheight = area->lineheight));
    dt.flags |= DRAW_WORD_WRAP;
    float const more = re.GetTextSize(&dt).y - (at->h - area->inset * 2.0f);
    if (more <= 0.0f) return false;
    f->value = MAX(0.0f, MIN(f->value + distance / more, 1.0f));
    return true;
}

bool CL_FrameWheel(uint32_t id, int ticks) {
    rect_t at;
    uiFrame_t *const f = CL_KeptFrame(id, &at);
    if (!f || f->flags.type != FT_TEXTAREA || f->buffer.size < sizeof(uiTextArea_t)) return false;
    float const line = ((uiTextArea_t const *)f->buffer.data)->lineheight / UI_FRAMEPOINT_SCALE;
    return CL_ScrollLongText(f, &at, -(float)ticks * SCROLL_LINES * (line > 0.0f ? line : 0.013f));
}

/* The pointer. */

void CL_FramePress(uint32_t id, vec2_t const *point) {
    rect_t at;
    uiFrame_t *const f = CL_KeptFrame(id, &at);
    if (edit.id != id) CL_BlurFrameEdit(true);
    if (!f || (f->flagsvalue & UIFRAME_DISABLED)) return;
    if (f->flags.type == FT_TEXTAREA) drag.id = id, drag.y = point->y;
    if (CL_FrameIsEdit(f) && edit.id != id) {
        CL_FocusEdit(id, f);
        CL_FrameCommand("frame_focus %u 1", CL_FrameKey(f));
    }
    if (!CL_FrameIsSlider(f)) return;
    slide.id = id, slide.held = true, slide.told = f->value;
    slide.fraction = CL_SlideFraction(f, &at, point);
    CL_TellSlide(f, true);
}

/* The pointer moved with the button down, or let it go. True while one of these frames has it. */
bool CL_FrameDrag(vec2_t const *point, bool up) {
    rect_t at;
    uint32_t const id = slide.held ? slide.id : drag.id;
    uiFrame_t *const f = id ? CL_KeptFrame(id, &at) : NULL;
    bool const slides = slide.held;
    if (up) slide.held = false, drag.id = 0;
    if (!f) return false;
    if (slides && CL_FrameIsSlider(f)) {
        slide.fraction = CL_SlideFraction(f, &at, point);
        CL_TellSlide(f, up);
        if (up) slide.told_ms = SDL_GetTicks();
    } else {
        CL_ScrollLongText(f, &at, drag.y - point->y);
        drag.y = point->y;
    }
    return true;
}

void CL_ClearFrameInput(void) {
    memset(&slide, 0, sizeof(slide)), memset(&drag, 0, sizeof(drag));
    CL_BlurFrameEdit(false);
}
