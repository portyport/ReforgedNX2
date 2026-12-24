/* Stick and touchpad share the window-pixel pointer with the mouse, including Steam Input mouse motion. */
#include "cl_input_local.h"

/* Preserve subpixel travel between frames. Only whole pixel changes need another UI hit test. */
static bool CL_PadCursorMove(padCursor_t *cursor, vec2_t delta) {
    size2_t const win = re.GetWindowSize();
    vec2_t const from = mouse.origin;
    if (win.width <= 0 || win.height <= 0 || !isfinite(delta.x) || !isfinite(delta.y)) return false;
    if (!delta.x && !delta.y) return false;
    mouse.origin.x = MAX(0.0f, MIN(win.width - 1.0f, from.x + delta.x));
    mouse.origin.y = MAX(0.0f, MIN(win.height - 1.0f, from.y + delta.y));
    cursor->active = true;
    return (int)from.x != (int)mouse.origin.x || (int)from.y != (int)mouse.origin.y;
}

/* The dead zone has already removed drift. The speed grows with the square of the tilt from cl_gamepad_cursor_min, so a
 * small tilt aims finely and still moves at once. A diagonal is no faster. */
bool CL_PadCursorStick(padCursor_t *cursor, vec2_t stick, float dt) {
    float const length = hypotf(stick.x, stick.y);
    if (!length || dt <= 0) return false;
    float const tilt = MIN(length, 1.0f);
    float const speed = MAX(0.0f, Cvar_Value("cl_gamepad_cursor_speed", 900)) * tilt * tilt + MAX(0.0f, Cvar_Value("cl_gamepad_cursor_min", 0));
    size2_t const win = re.GetWindowSize(); /* the speed is for a window 1280 wide: the same way across any screen */
    float const step = speed * MAX(1.0f, win.width / 1280.0f) * dt / length;
    return CL_PadCursorMove(cursor, (vec2_t){ stick.x * step, stick.y * step });
}

#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
/* Lifting and replanting a finger never warps the pointer. Ignore other fingers and pads until this one lifts. */
bool CL_PadCursorTouch(padCursor_t *cursor, SDL_ControllerTouchpadEvent const *event) {
    vec2_t const pos = { event->x, event->y };
    if (cursor->touching && (cursor->pad != event->touchpad || cursor->finger != event->finger)) return false;
    if (event->type == SDL_CONTROLLERTOUCHPADUP) {
        cursor->touching = false;
        return false;
    }
    if (!isfinite(pos.x) || !isfinite(pos.y)) return false;
    if (event->type == SDL_CONTROLLERTOUCHPADDOWN) {
        cursor->touching = true;
        cursor->pad = event->touchpad;
        cursor->finger = event->finger;
        cursor->last = pos;
        return false;
    }
    if (!cursor->touching) return false;
    size2_t const win = re.GetWindowSize();
    float const gain = Cvar_Value("cl_gamepad_touchpad", 1);
    vec2_t delta = { (pos.x - cursor->last.x) * win.width * gain, (pos.y - cursor->last.y) * win.height * gain };
    cursor->last = pos;
    return gain > 0 && CL_PadCursorMove(cursor, delta);
}
#endif
