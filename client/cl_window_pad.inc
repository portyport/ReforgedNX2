/* The D-pad in a window: up and down go from row to row, left and right along a row, and a control with something inside
 * takes the press itself: a slider moves, a list goes through its rows, an open popup through its choices and a text
 * scrolls (docs/games/warcraft-3/gamepad-controls.md#menu-shortcuts-and-modal-navigation). The pointer goes along, so A presses what it stands on. */
#define PAD_TARGETS_MAX 256
#define PAD_ROW_MIN 0.005f     // canvas units: centres closer than this are one row
#define PAD_STILL 0.003f       // canvas units: the pointer is still where it was put, but for whole pixels
#define PAD_TIE 0.002f         // canvas units: as near as that, the control further left wins
#define PAD_COLUMN 0.12f       // canvas units: a control at most this far beside another one is in its column
#define PAD_SLIDER_STEPS 20.0f // presses from one end of a slider to the other

typedef struct { rect_t rect; uint32_t frame; bool scrollbar; } padTarget_t;
typedef struct { rect_t area; float step; int count, shown, first; } padRows_t;

/* Where the D-pad or a click last was: a page sent again keeps the place, a new one starts at its first control. */
static struct { rect_t rect; vec2_t at; bool opened, popup; } cl_window_pad;

static vec2_t PadCenter(rect_t const *rect) { return (vec2_t){ rect->x + rect->w * 0.5f, rect->y + rect->h * 0.5f }; }
static bool PadStill(vec2_t point) {
    return fabsf(point.x - cl_window_pad.at.x) < PAD_STILL && fabsf(point.y - cl_window_pad.at.y) < PAD_STILL;
}
static bool PadSameRect(rect_t const *a, rect_t const *b) {
    return fabsf(a->x - b->x) < PAD_TIE && fabsf(a->y - b->y) < PAD_TIE && fabsf(a->w - b->w) < PAD_TIE &&
           fabsf(a->h - b->h) < PAD_TIE;
}
static bool PadSameRow(rect_t const *a, rect_t const *b) {
    return fabsf(PadCenter(a).y - PadCenter(b).y) < MAX(MIN(a->h, b->h) * 0.5f, PAD_ROW_MIN);
}

/* In the row of `row`: the target nearest `x`, the one further left of two as near. */
static int PadNearestInRow(padTarget_t const *targets, uint32_t count, uint32_t row, float x) {
    int best = (int)row;
    float best_gap = 1e30f, best_x = 0;
    FOR_LOOP(i, count) {
        rect_t const *r = &targets[i].rect;
        float const gap = MAX(MAX(r->x - x, x - r->x - r->w), 0.0f);
        if (targets[i].scrollbar || !PadSameRow(r, &targets[row].rect)) continue;
        if (gap > best_gap + PAD_TIE || (gap > best_gap - PAD_TIE && r->x >= best_x)) continue;
        best = (int)i, best_gap = gap, best_x = r->x;
    }
    return best;
}

/* The first row (direction down) or the last (up); -1 with nothing to go to. */
static int PadEdgeRow(padTarget_t const *targets, uint32_t count, bool last) {
    int best = -1;
    FOR_LOOP(i, count) {
        float const y = PadCenter(&targets[i].rect).y;
        if (targets[i].scrollbar) continue;
        if (best < 0 || (last ? y > PadCenter(&targets[best].rect).y : y < PadCenter(&targets[best].rect).y)) best = (int)i;
    }
    return best;
}

/* The nearest target in a direction from `from`, up and down at most `reach` beside it; -1 with none. */
static int PadPickWithin(padTarget_t const *targets, uint32_t count, rect_t const *from, int direction, float reach) {
    vec2_t const at = PadCenter(from);
    int best = -1;
    float best_score = 1e30f;
    FOR_LOOP(i, count) {
        rect_t const *r = &targets[i].rect;
        vec2_t const c = PadCenter(r);
        float score;
        if (direction & 1) {
            float const along = direction == 1 ? c.x - at.x : at.x - c.x;
            if (along <= PAD_ROW_MIN || r->y >= from->y + from->h || from->y >= r->y + r->h) continue;
            score = along + 2.5f * fabsf(c.y - at.y);
        } else {
            score = direction == 2 ? c.y - at.y : at.y - c.y;
            if (score <= PAD_ROW_MIN || targets[i].scrollbar || PadSameRow(r, from)) continue;
            if (MAX(r->x - from->x - from->w, from->x - r->x - r->w) > reach) continue;
        }
        if (score < best_score) best = (int)i, best_score = score;
    }
    return best;
}

/* The target a press leads to from `from`, a control's area or the pointer's place; -1 to stay. Past the last row it
 * starts over, but not while the D-pad is held. Up and down stay in the column while it goes on, so a page of two is gone through one after the other. */
static int PadPick(padTarget_t const *targets, uint32_t count, rect_t const *from, int direction, bool held) {
    int best = PadPickWithin(targets, count, from, direction, PAD_COLUMN);
    if (direction & 1) return best;
    if (best < 0) best = PadPickWithin(targets, count, from, direction, 1e6f);
    if (best < 0 && !held) best = PadEdgeRow(targets, count, direction == 0);
    return best < 0 ? best : PadNearestInRow(targets, count, (uint32_t)best, PadCenter(from).x);
}

static bool PadListRows(uiFrame_t const *frame, padRows_t *out) {
    uiListBox_t const *list = frame->buffer.data;
    if (!list || frame->buffer.size < sizeof(*list) || !frame->text || !*frame->text) return false;
    if (!strcmp(list->fetchCommand, "FRAME_ROWS")) return false; /* its rows are controls of their own */
    int const scroll = CL_WindowListMaxScroll(frame);
    *out = (padRows_t){ .area = Rect_inset(SCR_LayoutRect(frame), list->border), .count = (int)CL_WindowMenuRows(frame),
                        .step = list->itemHeight > 0.0f ? list->itemHeight : 0.018f };
    out->shown = frame->flags.type == FT_MENU ? out->count : MIN(out->count, MAX((int)floorf(out->area.h / out->step), 1));
    out->first = (int)lroundf(MIN(MAX(frame->value, 0.0f), 1.0f) * (float)scroll);
    return true;
}
static vec2_t PadRowPoint(padRows_t const *rows, int row) {
    return (vec2_t){ rows->area.x + rows->area.w * 0.5f, rows->area.y + ((float)(row - rows->first) + 0.5f) * rows->step };
}
/* The row at a point, -1 with none there. */
static int PadRowAt(padRows_t const *rows, vec2_t point) {
    int const row = Rect_contains(&rows->area, &point) ? rows->first + (int)floorf((point.y - rows->area.y) / rows->step) : -1;
    return row < rows->count ? row : -1;
}

static bool PadIsTarget(uiFrame_t const *frame) {
    padRows_t rows;
    rect_t const *rect = frame ? SCR_LayoutRect(frame) : NULL;
    if (!rect || rect->w <= 0.001f || rect->h <= 0.001f) return false;
    if (frame->flags.type == FT_MENU) return false;
    if (frame->flags.type == FT_LISTBOX) return PadListRows(frame, &rows);
    if (frame->flags.type == FT_TEXTAREA) return SCR_LayoutTextAreaMaxScroll(frame) > 0.0f;
    if (frame->flags.type == FT_SCROLLBAR && CL_WindowScrollOwner((uiFrame_t *)frame) != frame) return false;
    return CL_WindowIsEditBox(frame) || SCR_LayoutFrameHasClickCommand(frame);
}

static vec2_t PadSliderKnob(uiFrame_t const *slider) {
    rect_t const *rect = SCR_LayoutRect(slider);
    return (vec2_t){ rect->x + rect->w * MIN(MAX(slider->value, 0.0f), 1.0f), rect->y + rect->h * 0.5f };
}

/* A command slider goes to the next stop, any other a twentieth of its way. */
static void PadSlide(clientWindow_t *window, uiFrame_t *slider, bool up) {
    windowCvar_t binding;
    if (!CL_WindowCvarBinding(slider, &binding)) return;
    if (binding.kind != WINDOW_COMMAND_SLIDER) {
        slider->value = MIN(MAX(roundf(slider->value * PAD_SLIDER_STEPS) + (up ? 1.0f : -1.0f), 0.0f), PAD_SLIDER_STEPS) / PAD_SLIDER_STEPS;
        CL_WindowSetCvar(&binding, slider->value);
        return;
    }
    float const now = CL_WindowNearestStop(&binding, slider->value)->x;
    vec2_t const *next = NULL;
    FOR_LOOP(i, binding.count) {
        vec2_t const *stop = &binding.stops[i];
        if ((up ? stop->x > now : stop->x < now) && (!next || fabsf(stop->x - now) < fabsf(next->x - now))) next = stop;
    }
    if (!next) return;
    char text[CMDARG_LEN * 2];
    slider->value = next->x;
    CL_WindowRememberScroll(window, slider->number, slider->value); /* as a drag's end does */
    snprintf(text, sizeof(text), "%s %g", binding.name, (double)next->y);
    Cmd_ForwardToServer(text);
}

/* The control's own part of a press; false when the press leaves it. */
static bool PadInside(clientWindow_t *window, uiFrame_t *frame, int direction, vec2_t from, vec2_t *to) {
    padRows_t rows;
    bool const vertical = !(direction & 1);
    if (!vertical && CL_WindowCvarIsSlider(frame)) {
        PadSlide(window, frame, direction == 1);
        *to = PadSliderKnob(frame);
        return true;
    }
    if (vertical && frame->flags.type == FT_LISTBOX && PadListRows(frame, &rows)) {
        int const row = PadRowAt(&rows, from) + (direction == 2 ? 1 : -1);
        if (row < 0 || row >= rows.count) return false;
        if (row < rows.first || row >= rows.first + rows.shown) {
            rows.first = row < rows.first ? row : row - rows.shown + 1;
            CL_WindowSetScroll(window, frame, (float)rows.first / (float)MAX(CL_WindowListMaxScroll(frame), 1));
        }
        *to = PadRowPoint(&rows, row);
        return true;
    }
    if (vertical && (frame->flags.type == FT_TEXTAREA || frame->flags.type == FT_SCROLLBAR)) {
        float const old = frame->value;
        CL_WindowSetScroll(window, frame, old + (direction == 2 ? 1.0f : -1.0f) * CL_WindowScrollStep(frame));
        *to = from;
        return fabsf(frame->value - old) > 0.0001f;
    }
    return false;
}

/* Where on a control the pointer comes to stand: a slider's knob, a list's picked row or the first one met. */
static vec2_t PadLanding(uiFrame_t const *frame, int direction) {
    padRows_t rows;
    if (CL_WindowCvarIsSlider(frame)) return PadSliderKnob(frame);
    if (frame->flags.type == FT_LISTBOX && PadListRows(frame, &rows)) {
        int const picked = ((uiListBox_t const *)frame->buffer.data)->selectedIndex;
        bool const shown = picked >= rows.first && picked < rows.first + rows.shown;
        return PadRowPoint(&rows, shown ? picked : direction == 0 ? rows.first + rows.shown - 1 : rows.first);
    }
    return PadCenter(SCR_LayoutRect(frame));
}

static bool PadPopup(uiFrame_t const *popup, uiFrame_t const *menu, int direction, vec2_t from, vec2_t *to) {
    padRows_t rows;
    if (!PadListRows(menu, &rows)) return false;
    int row = PadRowAt(&rows, from);
    if (row < 0) row = MAX(((uiListBox_t const *)menu->buffer.data)->selectedIndex, 0);
    else if (!(direction & 1)) row += direction == 2 ? 1 : -1;
    *to = PadRowPoint(&rows, MIN(MAX(row, 0), rows.count - 1));
    cl_window_pad.rect = *SCR_LayoutRect(popup);
    cl_window_pad.at = *to;
    cl_window_pad.popup = true;
    return true;
}

/* One press of the D-pad in the modal window. The pages are prepared here: input comes before the frame's drawing. */
bool CL_WindowGamepadNavigate(int direction, vec2_t from, vec2_t *to, bool held) {
    static padTarget_t targets[PAD_TARGETS_MAX];
    clientWindow_t *window = CL_WindowModal();
    uint32_t count = 0;
    int on = -1, next;
    if (!window || !to || window->blackout) return false;
    rect_t const root = CL_WindowRoot(window);
    CL_WindowPrepareState(window, &root);
    uiFrame_t *popup = window->open_popup ? SCR_Frame(window->open_popup) : NULL;
    uiFrame_t *menu = popup ? CL_WindowPopupMenu(popup) : NULL;
    if (menu) return PadPopup(popup, menu, direction, from, to);
    bool const still = PadStill(from);
    bool kept = false;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *frame = SCR_Frame(i);
        if (count >= PAD_TARGETS_MAX || !PadIsTarget(frame)) continue;
        padTarget_t const target = { *SCR_LayoutRect(frame), i, frame->flags.type == FT_SCROLLBAR };
        if (still && PadSameRect(&target.rect, &cl_window_pad.rect)) on = (int)count, kept = true;
        else if (!kept && Rect_contains(&target.rect, &from)) on = (int)count;
        targets[count++] = target;
    }
    *to = from;
    if (cl_window_pad.opened && !kept) {
        next = PadEdgeRow(targets, count, direction == 0);
        if (next >= 0) next = PadNearestInRow(targets, count, (uint32_t)next, -1e6f);
    } else if (on >= 0 && PadInside(window, SCR_Frame(targets[on].frame), direction, from, to)) next = on;
    else {
        next = PadPick(targets, count, on >= 0 ? &targets[on].rect : &(rect_t){ from.x, from.y, 0, 0 }, direction, held);
        if (next < 0 && on < 0) next = PadPick(targets, count, &(rect_t){ from.x, -1.0f, 0, 3.0f }, direction, held);
        if (next >= 0) *to = PadLanding(SCR_Frame(targets[next].frame), direction);
        else next = on;
    }
    if (next >= 0) {
        if (cl_window_pad.opened && !kept) *to = PadLanding(SCR_Frame(targets[next].frame), direction);
        cl_window_pad.rect = targets[next].rect;
    }
    cl_window_pad.at = *to;
    cl_window_pad.opened = false;
    return true;
}

/* Once a popup the D-pad was in has closed: the pointer goes back to it, off whatever lies under its choices. */
bool CL_WindowPadPopupClosed(vec2_t from, vec2_t *to) {
    clientWindow_t const *window = CL_WindowModal();
    if (!cl_window_pad.popup || (window && window->open_popup)) return false;
    cl_window_pad.popup = false;
    if (!window || !PadStill(from)) return false;
    *to = cl_window_pad.at = PadCenter(&cl_window_pad.rect);
    return true;
}

/* A window opened or sent again; the pointer moved by hand ends the wait for its first control. */
static void CL_WindowPadOpened(uiWindowDef_t const *def) {
    if (!(def->flags & UI_WINDOW_REFRESH)) cl_window_pad.opened = true;
}
static void CL_WindowPadPointer(menuMouseEvent_t event, vec2_t point, uiFrame_t const *clicked) {
    if (event == MENU_MOUSE_MOVE && !PadStill(point)) cl_window_pad.opened = false;
    if (!clicked) return;
    cl_window_pad.rect = *SCR_LayoutRect(clicked);
    cl_window_pad.at = point;
}

#ifdef BZ_TESTS
#include "shared/test.h"

/* A page of options: a tick, a slider set in from the left, a tick with a button beside it, and OK with Cancel under. */
static padTarget_t const pad_test_page[] = {
    { { 0.30f, 0.10f, 0.02f, 0.02f }, 0 }, { { 0.40f, 0.14f, 0.15f, 0.01f }, 1 }, { { 0.30f, 0.17f, 0.02f, 0.02f }, 2 },
    { { 0.45f, 0.17f, 0.08f, 0.02f }, 3 }, { { 0.28f, 0.40f, 0.10f, 0.03f }, 4 }, { { 0.42f, 0.40f, 0.10f, 0.03f }, 5 },
    { { 0.60f, 0.10f, 0.01f, 0.33f }, 6, true },
};
#define PAD_TEST(from, direction, held) \
    PadPick(pad_test_page, sizeof(pad_test_page) / sizeof(*pad_test_page), &pad_test_page[from].rect, direction, held)

TEST(client_windows, the_d_pad_takes_every_row_in_turn) {
    T_EQ(PAD_TEST(0, 2, false), 1);
    T_EQ(PAD_TEST(1, 2, false), 3); /* the slider's middle is over the button */
    T_EQ(PAD_TEST(2, 2, false), 4);
    T_EQ(PAD_TEST(3, 0, false), 1);
    T_EQ(PAD_TEST(5, 0, false), 3);
    T_EQ(PAD_TEST(2, 0, false), 1);
}
TEST(client_windows, the_d_pad_stays_in_its_column) {
    static padTarget_t const page[] = { /* two columns that are not in step, and OK under the right one */
        { { 0.23f, 0.10f, 0.02f, 0.02f }, 0 }, { { 0.23f, 0.15f, 0.15f, 0.02f }, 1 },
        { { 0.60f, 0.125f, 0.02f, 0.02f }, 2 }, { { 0.60f, 0.175f, 0.15f, 0.02f }, 3 }, { { 0.52f, 0.50f, 0.11f, 0.03f }, 4 },
    };
    T_EQ(PadPick(page, 5, &page[0].rect, 2, false), 1);
    T_EQ(PadPick(page, 5, &page[2].rect, 2, false), 3);
    T_EQ(PadPick(page, 5, &page[3].rect, 2, false), 4);
    T_EQ(PadPick(page, 5, &page[1].rect, 2, false), 3); /* the column ends: whatever is further down */
    T_EQ(PadPick(page, 5, &page[4].rect, 0, false), 3);
}
TEST(client_windows, the_d_pad_starts_over_past_the_end_unless_held) {
    T_EQ(PAD_TEST(4, 2, false), 0);
    T_EQ(PAD_TEST(0, 0, false), 4);
    T_EQ(PAD_TEST(4, 2, true), -1);
    T_EQ(PAD_TEST(0, 0, true), -1);
}
TEST(client_windows, the_d_pad_goes_along_a_row_and_stays_at_its_end) {
    T_EQ(PAD_TEST(2, 1, false), 3);
    T_EQ(PAD_TEST(3, 3, false), 2);
    T_EQ(PAD_TEST(4, 1, false), 5);
    T_EQ(PAD_TEST(4, 3, false), -1);
    T_EQ(PAD_TEST(5, 1, false), 6); /* a scroll bar is only met sideways */
}
#endif
