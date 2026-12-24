/* The launcher window's opening size for a screen's free area (docs/first-run-setup.md): the 720-pixel reference
 * layout scaled by the desktop's UI scale, capped at nine tenths of the screen, never below the frameless window's
 * minimum. */
#include <math.h>

#include "client/cl_launcher.h"

#define LN_WINDOW_H 720 // screen points; the window's least height: the page's own 720-pixel grid (SETUP_PX)

size2_t CL_LauncherWindowSizeScaled(size2_t area, float scale, bool fill) {
    float const s = MAX(1.0f, MIN(4.0f, scale));
    uint32_t const base_h = (uint32_t)roundf(LN_WINDOW_H * s);
    uint32_t h = MAX(base_h, area.height / 2), w = h * 16 / 9;
    if (fill) return area;
    if (w * 10 > area.width * 9) w = area.width * 9 / 10, h = w * 9 / 16;
    if (h * 10 > area.height * 9) h = area.height * 9 / 10, w = h * 16 / 9;
    /* Never below the frameless window's minimum (R_SetWindowChrome), which grows the window from its top-left corner:
     * on an 800x600 screen the 90% cap opened it at 720x405, centred, and the minimum then pushed it 40 pixels off the
     * right edge (#1350). A window this function sizes always has chrome scale 1 below 720 pixels high. */
    w = MAX(w, MIN((uint32_t)WINDOW_CHROME_MIN_W, area.width));
    h = MAX(h, MIN((uint32_t)WINDOW_CHROME_MIN_H, area.height));
    return (size2_t){ w, h };
}

size2_t CL_LauncherWindowSize(size2_t area, bool fill) { return CL_LauncherWindowSizeScaled(area, 1.0f, fill); }

static float CL_LauncherScale(void) {
    float const set = (float)atof(Cvar_String("cl_launcher_scale", "0"));
    float const raw = set > 0 ? set : CL_DisplayScale();
    return MAX(1.0f, MIN(4.0f, raw));
}

/* The launcher's own window: a plain one (VID_WINDOWED), whatever the game's display is (borderless at the desktop's
 * size by default), sized for the screen's free area and desktop UI scale before creation so SDL opens directly at the
 * final readable size with no initial 640x480 resize flash. One that starts minimised is not shown before it is, except
 * in Steam Deck Game Mode, which shows the newest window and has nothing to minimise to. Returns the height the mouse
 * cursor is sized for. */
uint32_t CL_LauncherWindow(bool minimised) {
    uint32_t const flags = minimised && !CL_SetupGameMode() ? VID_HIDDEN : VID_WINDOWED;
    size2_t area;
    float const scale = CL_LauncherScale();
    uint32_t const cursor_h = (uint32_t)roundf(LN_WINDOW_H * scale);
    if (!CL_QueryDisplayBounds(&area)) {
        fprintf(stderr, "CL_Launcher: the screen's size is unknown (%s): the window keeps vid_mode's\n", SDL_GetError());
        CL_InitRenderer(flags);
        return cursor_h;
    }
    size2_t const size = CL_LauncherWindowSizeScaled(area, scale, CL_SetupGameMode());
    if (scale > 1.01f) fprintf(stderr, "CL_Launcher: UI scale %.2g (%ux%u)\n", scale, size.width, size.height);
    CL_InitRendererSized(size.width, size.height, flags);
    return MAX(cursor_h, size.height);
}

/* Start arguments that go straight into the game, past the launcher; a trailing '*' takes any argument it begins. */
static cstring_t const launcher_direct[] = {
    "-play",
    "-data",
    "-data=*",
    "+map",
    "+menu_*",
    "+load",
    "-connect",
    "+connect",
    "+test",
};

bool CL_LauncherDirectArg(cstring_t arg) {
    for (size_t i = 0; i < sizeof(launcher_direct) / sizeof(*launcher_direct); i++) {
        cstring_t const d = launcher_direct[i];
        size_t const n = strlen(d);
        if (d[n - 1] == '*' ? !strncmp(arg, d, n - 1) : !strcmp(arg, d)) return true;
    }
    return false;
}

void CL_LauncherArgs(int argc, cstring_t *argv, launcherArgs_t *out) {
    *out = (launcherArgs_t){ 0 };
    for (int i = 1; i < argc; i++) {
        out->launcher |= !strcmp(argv[i], "-launcher");
        out->setup |= !strcmp(argv[i], "-setup");
        out->edition |= !strcmp(argv[i], "-tft") || !strcmp(argv[i], "-roc");
        out->data |= !strcmp(argv[i], "-data") || !strncmp(argv[i], "-data=", 6);
        out->editor |= !strcmp(argv[i], "-editor");
        out->direct |= CL_LauncherDirectArg(argv[i]);
    }
}
