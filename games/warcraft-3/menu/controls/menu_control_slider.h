#ifndef UI_CONTROL_SLIDER_H
#define UI_CONTROL_SLIDER_H

static float UI_SliderFraction(frameDef_t const *frame) {
    float min_value = frame->Slider.MinValue;
    float max_value = frame->Slider.MaxValue;
    float value = frame->Slider.InitialValue;

    if (max_value <= min_value) {
        return 0.0f;
    }
    value = MAX(min_value, MIN(max_value, value));
    return (value - min_value) / (max_value - min_value);
}

/* The rectangles of a slider: the track its thumb travels and, on a SCROLLBAR, the two step buttons at its ends.
 * Inc sits at the top, where a vertical slider has its maximum, and Dec at the bottom (StandardScrollBarTemplate
 * gives Inc the up arrow); a SLIDER's track is its whole frame. Used by the draw and by the mouse (menu_render.c). */
typedef struct {
    rect_t track, inc, dec;
} sliderParts_t;

static rect_t UI_SliderButtonRect(frameDef_t const *button, rect_t const *rect, bool bottom) {
    float const w = button ? button->Width : 0.0f, h = button ? button->Height : 0.0f;
    return (rect_t){ rect->x + (rect->w - w) * 0.5f, bottom ? rect->y + rect->h - h : rect->y, w, h };
}

static sliderParts_t UI_SliderParts(frameDef_t const *frame, rect_t const *rect) {
    sliderParts_t parts = { .track = *rect };

    if (frame->Type != FT_SCROLLBAR)
        return parts;
    parts.inc = UI_SliderButtonRect(UI_FindFrameNear(frame, frame->Slider.IncButtonFrame), rect, false);
    parts.dec = UI_SliderButtonRect(UI_FindFrameNear(frame, frame->Slider.DecButtonFrame), rect, true);
    parts.track.y += parts.inc.h;
    parts.track.h = MAX(0.0f, rect->h - parts.inc.h - parts.dec.h);
    return parts;
}

static rect_t UI_SliderThumbRect(frameDef_t const *slider, rect_t const *slider_rect, frameDef_t const *thumb) {
    float const fraction = UI_SliderFraction(slider);
    float const thumb_w = thumb && thumb->Width > 0 ? thumb->Width : slider_rect->h;
    float const thumb_h = thumb && thumb->Height > 0 ? thumb->Height : slider_rect->h;
    float const travel_w = MAX(0.0f, slider_rect->w - thumb_w);
    float const travel_h = MAX(0.0f, slider_rect->h - thumb_h);
    rect_t rect = {
        .x = slider_rect->x + (slider_rect->w - thumb_w) * 0.5f,
        .y = slider_rect->y + (slider_rect->h - thumb_h) * 0.5f,
        .w = thumb_w,
        .h = thumb_h,
    };

    if (slider->Slider.Layout == LAYOUT_VERTICAL) {
        rect.y = slider_rect->y + travel_h * (1.0f - fraction);
    } else {
        rect.x = slider_rect->x + travel_w * fraction;
    }
    return rect;
}

static float UI_SliderValueFromMousePos(frameDef_t const *slider, rect_t const *slider_rect, frameDef_t const *thumb, vec2_t mouse) {
    float const min_value = slider->Slider.MinValue;
    float const max_value = slider->Slider.MaxValue;
    float value_range = max_value - min_value;
    float fraction;
    float value;

    if (value_range <= 0.0f) {
        return min_value;
    }

    if (slider->Slider.Layout == LAYOUT_VERTICAL) {
        float const thumb_h = thumb && thumb->Height > 0 ? thumb->Height : slider_rect->h;
        float const travel_h = MAX(0.0f, slider_rect->h - thumb_h);
        float const local = mouse.y - slider_rect->y - thumb_h * 0.5f;
        fraction = travel_h > 0.0f ? 1.0f - (local / travel_h) : 0.0f;
    } else {
        float const thumb_w = thumb && thumb->Width > 0 ? thumb->Width : slider_rect->h;
        float const travel_w = MAX(0.0f, slider_rect->w - thumb_w);
        float const local = mouse.x - slider_rect->x - thumb_w * 0.5f;
        fraction = travel_w > 0.0f ? local / travel_w : 0.0f;
    }

    fraction = MAX(0.0f, MIN(1.0f, fraction));
    value = min_value + fraction * value_range;
    if (slider->Slider.StepSize > 0.0f) {
        value = min_value + roundf((value - min_value) / slider->Slider.StepSize) * slider->Slider.StepSize;
    }
    return MAX(min_value, MIN(max_value, value));
}

static void UI_DrawSliderButton(frameDef_t const *button, rect_t const *rect) {
    frameDef_t const *backdrop = UI_FindFrameNear(button, button->Control.Backdrop.Normal);

    UI_DrawBackdropWithColor(backdrop ? backdrop : UI_ButtonBackdrop(button, rect), rect, button->Color);
    UI_DrawTexture(button, rect);
}

static void UI_DrawSlider(frameDef_t const *frame, rect_t const *rect) {
    sliderParts_t const parts = UI_SliderParts(frame, rect);
    frameDef_t const *backdrop;
    frameDef_t const *thumb;

    /* A scrollbar exists only while its content overflows, as the map list's does and as in the original client. */
    if (frame->Type == FT_SCROLLBAR && frame->Slider.MaxValue <= frame->Slider.MinValue)
        return;
    if (frame->Control.Backdrop.Normal[0]) {
        backdrop = UI_FindFrameNear(frame, frame->Control.Backdrop.Normal);
        UI_DrawBackdropWithColor(backdrop, rect, frame->Color);
    }
    if (parts.inc.h > 0.0f)
        UI_DrawSliderButton(UI_FindFrameNear(frame, frame->Slider.IncButtonFrame), &parts.inc);
    if (parts.dec.h > 0.0f)
        UI_DrawSliderButton(UI_FindFrameNear(frame, frame->Slider.DecButtonFrame), &parts.dec);

    thumb = UI_FindFrameNear(frame, frame->Slider.ThumbButtonFrame);
    if (thumb) {
        rect_t thumb_rect = UI_SliderThumbRect(frame, &parts.track, thumb);
        UI_DrawSliderButton(thumb, &thumb_rect);
    }
}

#endif
