/*
 * menu_textarea.c - the glue TEXTAREA (GameChatroom's ChatTextArea, the LAN lobby chat).
 *
 * Its text is word-wrapped in whole lines TextAreaLineHeight + TextAreaLineGap apart, inside TextAreaInset and left
 * of its TextAreaScrollBar. The scrollbar holds the scroll: its value is the lines below the view, so its minimum (a
 * vertical slider's bottom) shows the newest. UI_TextAreaAddText sets its range; the draw only reads it. Without a
 * scrollbar the text shows from its first line. docs/architecture/ui-system.md, "Glue TEXTAREA".
 */

#include <math.h>

#include "menu_local.h"

static frameDef_t *UI_TextAreaBar(frameDef_t const *frame) {
    return frame->TextArea.ScrollBar[0] ? UI_FindFrameNear(frame, frame->TextArea.ScrollBar) : NULL;
}

/* Retail steps a TEXTAREA by its authored line height and gap; an FDF without them steps one font height. */
static float UI_TextAreaStep(frameDef_t const *frame) {
    float const step = frame->TextArea.LineHeight + frame->TextArea.LineGap;
    return step > 0.0f ? step : frame->Font.Size;
}

/* The text's box: the frame inside its inset, without the scrollbar's width on the right. */
static rect_t UI_TextAreaView(frameDef_t const *frame, rect_t const *rect) {
    frameDef_t const *bar = UI_TextAreaBar(frame);
    float const inset = frame->TextArea.Inset;
    return (rect_t){ rect->x + inset, rect->y + inset, MAX(0.0f, rect->w - inset * 2 - (bar ? bar->Width : 0.0f)),
                     MAX(0.0f, rect->h - inset * 2) };
}

static drawText_t UI_TextAreaText(frameDef_t const *frame, rect_t const *view) {
    drawText_t dt = UI_FrameText(frame, view);
    dt.rect = dt.clip = *view;
    dt.lineAdvance = UI_TextAreaStep(frame);
    dt.flags = DRAW_WORD_WRAP | DRAW_CLIP;
    dt.halign = FONT_JUSTIFYLEFT;
    dt.valign = FONT_JUSTIFYTOP;
    return dt;
}

void UI_TextAreaDraw(frameDef_t const *frame, rect_t const *rect) {
    frameDef_t const *bar = UI_TextAreaBar(frame);
    float const first = bar ? MAX(0.0f, bar->Slider.MaxValue - bar->Slider.InitialValue) : 0.0f; /* top line shown */
    rect_t const view = UI_TextAreaView(frame, rect);
    drawText_t dt;

    if (!frame->Text || !*frame->Text)
        return;
    dt = UI_TextAreaText(frame, &view);
    if (!dt.font)
        return;
    dt.rect.y -= first * dt.lineAdvance;
    dt.rect.h += first * dt.lineAdvance;
    mi.GetRenderer()->DrawText(&dt);
}

/* The wheel over the text or its scrollbar: a line per tick, up to older lines. */
void UI_TextAreaScroll(frameDef_t *bar, int ticks) {
    float const step = bar->Slider.StepSize > 0.0f ? bar->Slider.StepSize : 1.0f;
    float const value = bar->Slider.InitialValue + ticks * step;
    bar->Slider.InitialValue = MAX(bar->Slider.MinValue, MIN(bar->Slider.MaxValue, value));
}

void UI_TextAreaEventHandler(frameDef_t *frame, menuMouseEvent_t event, float fdf_x, float fdf_y, int32_t param) {
    frameDef_t *bar = UI_TextAreaBar(frame);
    (void)fdf_x; (void)fdf_y;
    if (event == MENU_MOUSE_SCROLL && bar)
        UI_TextAreaScroll(bar, MENU_MOUSE_PARAM_Y(param));
}

/* Adds a line and fits the scrollbar to the wrapped lines: at the bottom it stays there and shows the new line, as a
 * chat does; scrolled up, it keeps the lines in view. A scrollbar the FDF gives no points (ChatScrollBar) hangs down
 * the right edge inside the inset, where retail's TEXTAREA puts it. */
void UI_TextAreaAddText(frameDef_t *frame, cstring_t line) {
    frameDef_t *bar = UI_TextAreaBar(frame);
    float const inset = frame->TextArea.Inset;
    rect_t view;
    drawText_t dt;
    float lines, shown, max;

    UI_AddText(frame, line);
    if (!bar)
        return;
    if (!bar->AnyPointsSet) {
        UI_SetPoint(bar, FRAMEPOINT_TOPRIGHT, frame, FRAMEPOINT_TOPRIGHT, -inset, -inset);
        UI_SetPoint(bar, FRAMEPOINT_BOTTOMRIGHT, frame, FRAMEPOINT_BOTTOMRIGHT, -inset, inset);
    }
    view = UI_TextAreaView(frame, &MAKE(rect_t, 0.0f, 0.0f, frame->Width, frame->Height));
    dt = UI_TextAreaText(frame, &view);
    if (!dt.font)
        return;
    lines = roundf(mi.GetRenderer()->GetTextSize(&dt).y / dt.lineAdvance);
    shown = floorf(view.h / dt.lineAdvance + 0.001f);
    max = MAX(0.0f, lines - shown);
    bar->Slider.InitialValue = bar->Slider.InitialValue > bar->Slider.MinValue
        ? MIN(max, bar->Slider.InitialValue + max - bar->Slider.MaxValue) : 0.0f;
    bar->Slider.MinValue = 0.0f;
    bar->Slider.MaxValue = max;
    bar->Slider.StepSize = 1.0f;
}

/* Clears all lines from a TEXTAREA and resets its scrollbar to the empty state. */
void UI_TextAreaClear(frameDef_t *frame) {
    frameDef_t *bar;

    if (!frame) return;
    bar = UI_TextAreaBar(frame);
    UI_SetTextPointer(frame, NULL);
    if (bar) bar->Slider.MinValue = bar->Slider.MaxValue = bar->Slider.InitialValue = 0.0f;
}

/* Replaces the text and shows its first line: a description reads from its top, where a chat shows its newest line.
 * The scrollbar's value is the lines below the view, so the top is its maximum. */
void UI_TextAreaSetText(frameDef_t *frame, cstring_t text) {
    frameDef_t *bar = UI_TextAreaBar(frame);
    UI_TextAreaClear(frame);
    UI_TextAreaAddText(frame, text);
    if (bar)
        bar->Slider.InitialValue = bar->Slider.MaxValue;
}
