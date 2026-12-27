/* The D-pad in the menu, included by menu_render.c: the pointer goes from control to control, so A presses what it stands
 * on. An open list goes through its choices and a slider takes left and right, as in a game's windows
 * (client/cl_window_pad.inc). */
#define PAD_SLIDER_STEPS 20.0f // presses from one end of a slider to the other
#define PAD_STILL 0.003f       // FDF units: the pointer is still where it was put, but for whole pixels

static struct { frameDef_t const *popup; vec2_t at; } menu_pad; /* the list the D-pad is in, and where it left the pointer */

/* The open list's rows that show, the first one's area in `row`; 0 with no list open. */
static uint32_t UI_PopupRows(rect_t *row) {
    frameDef_t *menu = active_popup ? UI_PopupMenuFrame(active_popup) : NULL;
    rect_t const *rect = menu && !menu->hidden ? UI_LayoutRect(menu) : NULL;
    if (!rect || !menu->Menu.ItemCount) return 0;
    float const border = menu->Menu.Border > 0.0f ? menu->Menu.Border : 0.006f;
    float const height = menu->Menu.Item.Height > 0.0f ? menu->Menu.Item.Height : 0.014f;
    *row = (rect_t){ rect->x + border, rect->y + border, MAX(0.0f, rect->w - border * 2.0f), height };
    return UI_PopupVisibleRows(menu, MAX(0.0f, rect->h - border * 2.0f), height);
}

/* From the choice under the pointer to the next one, which scrolls into view; from anywhere else to the one that is set. */
static bool UI_PadPopup(int direction, vec2_t from, vec2_t *to) {
    rect_t row;
    int const shown = (int)UI_PopupRows(&row);
    if (!shown) return false;
    frameDef_t *menu = UI_PopupMenuFrame(active_popup), *title = UI_PopupTitleTextFrame((frameDef_t *)active_popup);
    int const under = (int)floorf((from.y - row.y) / row.h), count = (int)menu->Menu.ItemCount;
    int item = 0;
    if (from.x >= row.x && from.x <= row.x + row.w && under >= 0 && under < shown) {
        item = (int)active_popup_scroll + under + (direction == 2) - (direction == 0);
    } else if (title && title->Text) {
        FOR_LOOP(i, count) if (!strcmp(title->Text, menu->Menu.Items[i].text)) { item = (int)i; break; }
    }
    item = MIN(MAX(item, 0), count - 1);
    active_popup_scroll_menu = menu;
    if (item < (int)active_popup_scroll) active_popup_scroll = (uint32_t)item;
    if (item >= (int)active_popup_scroll + shown) active_popup_scroll = (uint32_t)(item - shown + 1);
    *to = (vec2_t){ row.x + row.w * 0.5f, row.y + ((float)(item - (int)active_popup_scroll) + 0.5f) * row.h };
    menu_pad.popup = active_popup, menu_pad.at = *to;
    return true;
}

/* Once a list the D-pad was in has closed: the pointer goes back to its control, off whatever lies under the choices. */
bool UI_GamepadPopupClosed(vec2_t from, vec2_t *to) {
    frameDef_t const *popup = menu_pad.popup;
    rect_t rect;
    if (!popup || active_popup == popup) return false;
    menu_pad.popup = NULL;
    if (active_popup || !popup->inuse || !UI_FrameLaidOutRect(popup, &rect) ||
        fabsf(from.x - menu_pad.at.x) > PAD_STILL || fabsf(from.y - menu_pad.at.y) > PAD_STILL) return false;
    *to = (vec2_t){ rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f };
    return true;
}

int UI_PopupHovered(void) { return active_popup_hover_item; }

/* Left and right move the slider under the pointer a twentieth of its way; its value is what the screens read. */
static bool UI_PadSlider(int direction, vec2_t from, vec2_t *to) {
    frameDef_t *slider = (frameDef_t *)UI_HitTest(from.x, from.y);
    if (!(direction & 1) || !slider || slider->Type != FT_SLIDER || slider->Slider.MaxValue <= slider->Slider.MinValue) return false;
    float const lo = slider->Slider.MinValue, step = (slider->Slider.MaxValue - lo) / PAD_SLIDER_STEPS;
    float const at = roundf((slider->Slider.InitialValue - lo) / step) + (direction == 1 ? 1.0f : -1.0f);
    slider->Slider.InitialValue = lo + MIN(MAX(at, 0.0f), PAD_SLIDER_STEPS) * step;
    *to = from;
    return true;
}

/* One press of the D-pad: 0 up, 1 right, 2 down, 3 left. */
bool UI_GamepadNavigate(int direction, vec2_t from, vec2_t *to) {
    bool found = false;
    float best = 1e30f, wrap_best = 1e30f;
    vec2_t wrap = { 0 };
    if (!to || direction < 0 || direction > 3) return false;
    if (UI_PadPopup(direction, from, to) || UI_PadSlider(direction, from, to)) return true;
    for (uint32_t i = 0; i < MAX_UI_CLASSES; i++) {
        frameDef_t const *frame = &frames[i];
        rect_t const *rect = &runtimes[i].rect;
        if (!runtimes[i].calculated || !frame->inuse || !UI_FrameIsInteractive(frame)) continue;
        float const x = rect->x + rect->w * 0.5f;
        float const y = rect->y + rect->h * 0.5f;
        /* Honor stacking, active modal dialogs, and open popups exactly like
         * pointer hit testing so hidden controls never receive focus. */
        if (UI_HitTest(x, y) != frame) continue;
        float const dx = x - from.x, dy = y - from.y;
        float const parallel = direction == 0 ? -dy : direction == 1 ? dx :
                               direction == 2 ? dy : -dx;
        float const orthogonal = (direction & 1) ? dy : dx;
        if (parallel < -0.002f) {
            float const score = -parallel + 2.5f * fabsf(orthogonal);
            if (score < wrap_best) { wrap_best = score; wrap = (vec2_t){ x, y }; }
            continue;
        }
        if (parallel <= 0.002f) continue;
        float const score = parallel + 2.5f * fabsf(orthogonal);
        if (score < best) { best = score; *to = (vec2_t){ x, y }; found = true; }
    }
    if (!found && wrap_best < 1e30f) { *to = wrap; found = true; }
    return found;
}
