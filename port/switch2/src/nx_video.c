/* The window of SDL's interface: one picture that fills the screen. The game may draw it at another size (vid_mode); the
 * renderer's last copy scales it to the screen's (renderer/vk/vk_device.c). */
#include "nx.h"
#define VK_USE_PLATFORM_VI_NN
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_vi.h>

struct SDL_Window { int w, h; Uint32 flags; };
struct SDL_Cursor { int unused; };

static SDL_Window window = { NX_SCREEN_W, NX_SCREEN_H, 0 };
static bool window_made, cursor_shown = true, text_active, text_asked;
static SDL_Cursor cursor_default, *cursor = &cursor_default;
static int screen_w = NX_SCREEN_W, screen_h = NX_SCREEN_H; /* of the picture the system shows now */
static int const modes[][2] = { { 1920, 1080 }, { 1600, 900 }, { 1366, 768 }, { 1280, 720 }, { 1024, 768 }, { 800, 600 }, { 640, 480 } };
#define NUM_MODES ((int)SDL_arraysize(modes))

void NX_WindowSize(int *w, int *h) { *w = window.w, *h = window.h; }

SDL_Window *SDL_CreateWindow(char const *title, int x, int y, int w, int h, Uint32 flags) {
    (void)title, (void)x, (void)y;
    if (window_made) { SDL_SetError("there is one window"); return NULL; }
    window = (SDL_Window){ w, h, (flags & ~SDL_WINDOW_HIDDEN) | SDL_WINDOW_SHOWN | SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_MOUSE_FOCUS };
    window_made = true;
    return &window;
}
void SDL_DestroyWindow(SDL_Window *win) { (void)win; window_made = false; }
void SDL_ShowWindow(SDL_Window *win) { (void)win; }
void SDL_RestoreWindow(SDL_Window *win) { (void)win; }
void SDL_MaximizeWindow(SDL_Window *win) { (void)win; }
void SDL_MinimizeWindow(SDL_Window *win) { (void)win; }
void SDL_SetWindowBordered(SDL_Window *win, SDL_bool on) { (void)win, (void)on; }
void SDL_SetWindowGrab(SDL_Window *win, SDL_bool on) { (void)win, (void)on; }
void SDL_SetWindowIcon(SDL_Window *win, SDL_Surface *icon) { (void)win, (void)icon; }
void SDL_SetWindowMinimumSize(SDL_Window *win, int w, int h) { (void)win, (void)w, (void)h; }
void SDL_SetWindowPosition(SDL_Window *win, int x, int y) { (void)win, (void)x, (void)y; }
int SDL_SetWindowHitTest(SDL_Window *win, SDL_HitTest test, void *data) { (void)win, (void)test, (void)data; return 0; }
void SDL_GetWindowSize(SDL_Window *win, int *w, int *h) { if (w) *w = win->w; if (h) *h = win->h; }
Uint32 SDL_GetWindowFlags(SDL_Window *win) { return win->flags; }
int SDL_GetWindowDisplayIndex(SDL_Window *win) { (void)win; return 0; }
SDL_Window *SDL_GetKeyboardFocus(void) { return window_made && atomic_load(&nx_focus) ? &window : NULL; }
SDL_Window *SDL_GL_GetCurrentWindow(void) { return NULL; }
int SDL_GL_GetSwapInterval(void) { return 0; }

void SDL_SetWindowSize(SDL_Window *win, int w, int h) {
    if (w <= 0 || h <= 0 || (win->w == w && win->h == h)) return;
    win->w = w, win->h = h;
    SDL_PushEvent(&(SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_SIZE_CHANGED, .data1 = w, .data2 = h } });
}
int SDL_SetWindowFullscreen(SDL_Window *win, Uint32 flags) {
    win->flags = (win->flags & ~SDL_WINDOW_FULLSCREEN_DESKTOP) | flags;
    if (flags == SDL_WINDOW_FULLSCREEN_DESKTOP) SDL_SetWindowSize(win, screen_w, screen_h);
    return 0;
}
int SDL_SetWindowDisplayMode(SDL_Window *win, SDL_DisplayMode const *mode) { (void)win, (void)mode; return 0; }

int SDL_GetNumDisplayModes(int display) { (void)display; return NUM_MODES; }
int SDL_GetDisplayMode(int display, int index, SDL_DisplayMode *mode) {
    (void)display;
    if (index < 0 || index >= NUM_MODES) return SDL_SetError("no mode %d", index);
    *mode = (SDL_DisplayMode){ .format = SDL_PIXELFORMAT_RGB888, .w = modes[index][0], .h = modes[index][1], .refresh_rate = 60 };
    return 0;
}
int SDL_GetDesktopDisplayMode(int display, SDL_DisplayMode *mode) { return SDL_GetDisplayMode(display, 0, mode); }
int SDL_GetCurrentDisplayMode(int display, SDL_DisplayMode *mode) { return SDL_GetDisplayMode(display, 0, mode); }
SDL_DisplayMode *SDL_GetClosestDisplayMode(int display, SDL_DisplayMode const *want, SDL_DisplayMode *closest) {
    for (int i = NUM_MODES; i--;)
        if (modes[i][0] >= want->w && modes[i][1] >= want->h) return SDL_GetDisplayMode(display, i, closest) ? NULL : closest;
    return NULL;
}
int SDL_GetDisplayBounds(int display, SDL_Rect *area) { (void)display; *area = (SDL_Rect){ 0, 0, screen_w, screen_h }; return 0; }
int SDL_GetDisplayUsableBounds(int display, SDL_Rect *area) { return SDL_GetDisplayBounds(display, area); }
char const *SDL_GetCurrentVideoDriver(void) { return "switch2"; }

/* A docked console's picture has `lines` lines, but no more than its television; its own screen has 1080. The window
 * follows when the console is docked or undocked, and the swapchain with it: the system calls the old one unfit. */
void NX_ScreenLines(int lines) {
    static int asked = NX_SCREEN_H;
    NWindow *const native = nwindowGetDefault();
    s32 tv_w = 0, tv_h = 0;
    u32 w = 0, h = 0;
    if (!native || !nwindowIsValid(native)) return;
    if (lines != 1440 && lines != 2160) lines = NX_SCREEN_H;
    if (lines > NX_SCREEN_H && appletGetOperationMode() == AppletOperationMode_Console &&
        R_SUCCEEDED(appletGetDefaultDisplayResolution(&tv_w, &tv_h)) && tv_h > 0 && lines > tv_h) lines = SDL_max(tv_h, NX_SCREEN_H);
    if (lines != asked) {
        Result const result = nwindowSetModeDimensions(native, NX_SCREEN_W, NX_SCREEN_H, (u32)lines * 16 / 9, (u32)lines);
        fprintf(stderr, "[nx] a picture of %d lines asked for when docked, the television has %dx%d: %#x\n", lines, tv_w, tv_h, result);
        asked = lines;
    }
    if (R_FAILED(nwindowGetDimensions(native, &w, &h)) || !w || !h || ((int)w == screen_w && (int)h == screen_h)) return;
    fprintf(stderr, "[nx] the picture is %ux%u now\n", w, h);
    screen_w = (int)w, screen_h = (int)h;
    if (window.flags & SDL_WINDOW_FULLSCREEN_DESKTOP) SDL_SetWindowSize(&window, screen_w, screen_h);
}

/* Asks for a screen of 120 pictures a second, or 60, and answers how many it shows now (0: not known). The system
 * decides: the console's own screen can, most televisions cannot. Above 60 a picture is shown when it is done where the
 * screen can wait for it. */
int NX_ScreenRate(int want) {
    static int asked = 60, known = -1;
    static bool known_vrr;
    NWindow *const native = nwindowGetDefault();
    Vi2Display *display;
    u32 hz = 0;
    bool vrr = false;
    if (!native || !nwindowIsValid(native)) return 0;
    if (want != asked) {
        Result const result = want > 60 ? nwindowSetFrameRates(native, 0, 0, true) : nwindowSetSwapInterval(native, 1);
        fprintf(stderr, "[nx] a screen of %d Hz asked for: %#x\n", want, result);
        asked = want;
    }
    if (R_FAILED(nwindowGetVi2Display(native, &display)) || R_FAILED(vi2QueryDisplayRefreshRate(display, &hz, &vrr))) hz = 0;
    if ((int)hz != known || vrr != known_vrr) fprintf(stderr, "[nx] the screen shows %u Hz%s\n", hz, vrr ? ", or as many as are drawn" : "");
    known = (int)hz, known_vrr = vrr;
    return known;
}

SDL_bool SDL_Vulkan_GetInstanceExtensions(SDL_Window *win, unsigned *count, char const **names) {
    static char const *const wanted[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_NN_VI_SURFACE_EXTENSION_NAME };
    (void)win;
    if (names) for (unsigned i = 0; i < 2 && i < *count; i++) names[i] = wanted[i];
    *count = 2;
    return SDL_TRUE;
}
SDL_bool SDL_Vulkan_CreateSurface(SDL_Window *win, VkInstance instance, VkSurfaceKHR *surface) {
    PFN_vkCreateViSurfaceNN const create = (PFN_vkCreateViSurfaceNN)vkGetInstanceProcAddr(instance, "vkCreateViSurfaceNN");
    NWindow *const native = nwindowGetDefault();
    (void)win;
    if (!create || !native || !nwindowIsValid(native)) return SDL_SetError("the system has no window for Vulkan"), SDL_FALSE;
    Result const sized = nwindowSetDimensions(native, NX_SCREEN_W, NX_SCREEN_H);
    if (R_FAILED(sized)) fprintf(stderr, "[nx] nwindowSetDimensions: %#x\n", sized);
    VkResult const result = create(instance, &(VkViSurfaceCreateInfoNN){ .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = native },
                                   NULL, surface);
    if (result != VK_SUCCESS) return SDL_SetError("vkCreateViSurfaceNN failed (%d)", result), SDL_FALSE;
    return SDL_TRUE;
}
void SDL_Vulkan_GetDrawableSize(SDL_Window *win, int *w, int *h) { SDL_GetWindowSize(win, w, h); }

/* The game draws its own cursor; the system has none. */
SDL_Cursor *SDL_CreateSystemCursor(SDL_SystemCursor id) { (void)id; return calloc(1, sizeof(SDL_Cursor)); }
SDL_Cursor *SDL_CreateColorCursor(SDL_Surface *picture, int x, int y) { (void)picture, (void)x, (void)y; return calloc(1, sizeof(SDL_Cursor)); }
void SDL_FreeCursor(SDL_Cursor *old) {
    if (cursor == old) cursor = &cursor_default;
    if (old != &cursor_default) free(old);
}
void SDL_SetCursor(SDL_Cursor *next) { if (next) cursor = next; }
SDL_Cursor *SDL_GetCursor(void) { return cursor; }
SDL_Cursor *SDL_GetDefaultCursor(void) { return &cursor_default; }
int SDL_ShowCursor(int toggle) {
    int const was = cursor_shown;
    if (toggle >= 0) cursor_shown = toggle != 0;
    return was;
}
SDL_Surface *SDL_CreateRGBSurfaceWithFormatFrom(void *pixels, int w, int h, int depth, int pitch, Uint32 format) {
    SDL_Surface *surface = calloc(1, sizeof(*surface));
    (void)depth, (void)format;
    if (surface) surface->pixels = pixels, surface->w = w, surface->h = h, surface->pitch = pitch, surface->refcount = 1;
    return surface;
}
void SDL_FreeSurface(SDL_Surface *surface) { free(surface); }

/* A field that takes text opens the system's keyboard once, unless a real one is there. Put away without a word, or not
 * there at all, it sends Cancel: the chat closes then. */
void SDL_StartTextInput(void) { if (!text_active) text_active = text_asked = true; }
void SDL_StopTextInput(void) { text_active = text_asked = false; }
SDL_bool SDL_IsTextInputActive(void) { return text_active ? SDL_TRUE : SDL_FALSE; }
void SDL_SetTextInputRect(SDL_Rect const *rect) { (void)rect; }

static void PushKey(SDL_Scancode scancode, SDL_Keycode key) {
    for (int down = 1; down >= 0; down--)
        SDL_PushEvent(&(SDL_Event){ .key = { .type = down ? SDL_KEYDOWN : SDL_KEYUP, .timestamp = SDL_GetTicks(),
            .state = down ? SDL_PRESSED : SDL_RELEASED, .keysym = { .scancode = scancode, .sym = key } } });
}

void NX_RunKeyboard(void) {
    SwkbdConfig config;
    char text[256] = "";
    if (!text_asked) return;
    text_asked = false;
    if (NX_HasKeyboard()) return;
    if (R_FAILED(swkbdCreate(&config, 0))) {
        PushKey(SDL_SCANCODE_CANCEL, SDLK_CANCEL);
        return;
    }
    swkbdConfigMakePresetDefault(&config);
    swkbdConfigSetStringLenMax(&config, 120);
    Result const shown = swkbdShow(&config, text, sizeof(text));
    swkbdClose(&config);
    if (R_FAILED(shown) || !text[0]) {
        PushKey(SDL_SCANCODE_CANCEL, SDLK_CANCEL);
        return;
    }
    for (char const *at = text; *at;) {
        SDL_Event event = { .text = { .type = SDL_TEXTINPUT, .timestamp = SDL_GetTicks() } };
        size_t length = strnlen(at, SDL_TEXTINPUTEVENT_TEXT_SIZE - 1);
        while (length && ((unsigned char)at[length] & 0xC0) == 0x80) length--; /* whole characters */
        if (!length) break;
        memcpy(event.text.text, at, length);
        SDL_PushEvent(&event);
        at += length;
    }
    PushKey(SDL_SCANCODE_RETURN, SDLK_RETURN);
}
