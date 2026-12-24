/*
 * cl_launcher.h - the launcher every start shows (docs/first-run-setup.md), in two halves: the page with Play, the
 * edition, updates, news and settings (cl_launcher.c), and the Warcraft III install chooser together with the look
 * both draw with (cl_setup.c). Engine code: it names no game rule.
 */
#ifndef cl_launcher_h
#define cl_launcher_h

#include <SDL2/SDL.h>

#include "client/client.h"
#include "client/cl_process.h"
#include "client/cl_update.h"
#include "common/lan_share.h"
#include "common/wc3data.h"

/* The window's measures and fonts, set from the window each frame by CL_SetupLayout. Sizes are FDF units (screen
 * height 0.6), as in the game's own menus. big is the game's name (Friz Quadrata when an install lends it), title a
 * headline and Play's label, heading a bold line, body and small the text, label the 12-pixel capital labels. */
typedef struct {
    font_t *big, *title, *heading, *body, *small, *label;
    uint32_t font_height; /* window height the fonts were made for */
    float px;             /* FDF units per window pixel */
    float k;              /* text-scene units per FDF unit */
    float wf, ox;         /* window width in FDF units; left edge of the centred 0.8-wide canvas */
    bool have_controller; /* a controller is connected or was used: the footer names its buttons */
} launcherLook_t;

/* The FDF units of n pixels of the launcher's reference layout, 720 pixels high: the page is laid out on its grid
 * (32-pixel margins) and scales with the window. */
#define SETUP_PX(n) ((n) * (0.6f / 720.0f)) // FDF units; the reference layout's pixel at a 720-pixel-high window

/* The surfaces CL_SetupPanel draws: a dialog, a well inside one (lists), a glass card on the page (the news). */
enum { PANEL_DIALOG, PANEL_BOX, PANEL_CARD };
/* CL_SetupButton's tier and state: SB_ON enabled, SB_FOCUS keyboard/controller focus, SB_HOVER mouse-over, SB_DOWN
 * chosen (an edition); SB_BIG the primary button (Play; SB_DARK: the attached settings half), SB_GHOST a text-only
 * button, SB_SEGMENT a row of a one-of choice (the edition), SB_ACCENT a secondary pill highlighted with the accent
 * (urgent update actions, modal confirm); none of the four: a raised glass pill. */
enum { SB_ON = 1 << 0, SB_FOCUS = 1 << 1, SB_HOVER = 1 << 2, SB_DOWN = 1 << 3, SB_BIG = 1 << 4, SB_GHOST = 1 << 5,
       SB_SEGMENT = 1 << 6, SB_DARK = 1 << 7, SB_ACCENT = 1 << 8, SB_JOIN_R = 1 << 9, SB_JOIN_L = 1 << 10 };

/* Crisp geometric icons drawn by CL_SetupIcon in cl_launcher_draw.c. */
typedef enum {
    LUI_ICON_PLAY,
    LUI_ICON_SLIDERS,
    LUI_ICON_EDITOR,
    LUI_ICON_FOLDER,
    LUI_ICON_LINK,
    LUI_ICON_PIP,
    LUI_ICON_AUDIO_ON,
    LUI_ICON_AUDIO_OFF,
} launcherIcon_t;

/* What the install chooser has to say to the launcher (CL_SetupState). */
typedef enum {
    SETUP_CLOSED, /* the launcher page has the window */
    SETUP_OPEN,   /* the chooser (or its folder browser) has it */
    SETUP_CHOSEN, /* the player chose an install; reported once, and the chooser is closed */
    SETUP_QUIT,   /* Quit with no install to go back to */
} setupState_t;

/* The update row of the launcher page for one updater state (CL_LauncherUpdateView). */
typedef enum { LU_NONE, LU_CHECK, LU_INSTALL, LU_RESTART, LU_RELEASES } launcherUpdateAction_t;
typedef struct {
    char text[288];
    cstring_t button;
    launcherUpdateAction_t action; /* LU_NONE: the button is off */
    float progress;                /* 0..1 while downloading, else below 0 */
    bool banner;                   /* actionable state: shown as a full-width stage banner above What's New */
} launcherUpdateView_t;

/* One line or paragraph of text in FDF units (CL_SetupText): w is the width it fits or wraps in. */
typedef struct {
    font_t const *font;
    cstring_t text;
    float x, y, w;
    color32_t color;
    uiFontJustificationH_t align;
    bool wrap;
    bool shadow; /* subtle 1px drop shadow for headlines, primary buttons and text over art */
} setupText_t;

/* Title-bar parameters for CL_SetupTitleBar (cl_launcher_draw.c). */
typedef struct {
    float w, bar_h, art_w, wc_w;
    texture_t const *emblem;
    float const *wanim;
    int whover;
    rect_t *wrects;
} launcherTitleBar_t;

/* Settings dialog parameters for CL_SetupSettingsModal (cl_launcher_draw.c). */
typedef struct {
    float w;
    int num_rows;
    cstring_t const *names;
    cstring_t const *values;
    bool const *on;
    float const *anim;
    int focus, hover;
    cstring_t done_label;
    cstring_t hint;
    rect_t *dialog;
    rect_t *rects;
} launcherSettingsDraw_t;

/* Edition tile parameters for CL_SetupEditionTile (cl_launcher_draw.c). */
typedef struct {
    rect_t const *rect;
    cstring_t label;
    texture_t const *icon;
    uint32_t state;
    float hover, press;
} launcherEditionTile_t;

/* 1-click top-bar audio mute/unmute icon pill parameters for CL_SetupMuteButton (cl_launcher_draw.c). */
typedef struct {
    float x, y;
    uint32_t state;
    bool unmuted;
    float hover, press;
    rect_t *out_rect;
} launcherMuteButton_t;

/* The start's command line as the launcher reads it (CL_LauncherArgs, cl_launcher_size.c). */
typedef struct {
    bool launcher; /* -launcher: show it and start nothing, even with "Start the game directly" on */
    bool setup;    /* -setup: show it with the install chooser open */
    bool edition;  /* -tft or -roc */
    bool data;     /* -data <folder> */
    bool editor;   /* -editor: the editor, when its module is here */
    bool direct;   /* an argument that starts the game directly (CL_LauncherDirectArg) */
} launcherArgs_t;

/* The words the launcher starts this program with again (CL_StartSelf), for Play, the editor and the direct start. */
typedef struct {
    cstring_t args[CL_MAX_ARGS];
    uint32_t count;
} launcherCommand_t;

/* What a launcher that started the game by itself and was never opened does once the game ended (CL_LauncherAfterGame,
 * cl_launcher_minimized.c). */
typedef enum {
    LA_WAIT,  /* a look for a release is under way: its answer decides */
    LA_OPEN,  /* the window comes up: a release, a download or a failure to show */
    LA_CLOSE, /* nothing to say: the launcher ends with the game */
} launcherAfterGame_t;

/* Glass action pill parameters for CL_SetupPillIcon (cl_launcher_draw.c). */
typedef struct {
    cstring_t label;
    float x, y;
    uint32_t state;
    bool has_icon, icon_right;
    launcherIcon_t icon;
    float hover, press;
    rect_t *out_rect;
} launcherPill_t;

/* Contextual right-stage update banner parameters for CL_SetupUpdateBanner (cl_launcher_draw.c). */
typedef struct {
    rect_t const *rect;
    updateState_t state;
    cstring_t text;
    float progress;
    uint32_t time_ms;
    bool has_button;
    rect_t *button_rect;
    cstring_t button_label;
    uint32_t button_state;
    float button_hover, button_press;
} launcherUpdateBanner_t;

/* Quiet left-rail footer parameters for CL_SetupFooter (cl_launcher_draw.c). */
typedef struct {
    float x, y, w;
    cstring_t text;
    color32_t text_color, pip_color;
    bool busy, show_pip;
    uint32_t time_ms;
    bool has_button, button_hover_tip;
    rect_t *button_rect;
    cstring_t button_label;
    uint32_t button_state;
    float button_hover, button_press;
} launcherFooter_t;

/* The launcher page and the release reader share the same directional input. */
enum { MOVE_UP, MOVE_DOWN, MOVE_LEFT, MOVE_RIGHT };

extern launcherLook_t look;
extern color32_t const SETUP_YELLOW, SETUP_WHITE, SETUP_GREY, SETUP_OFF, SETUP_RED, SETUP_BAR, SETUP_PAGE;

/* cl_setup.c: the look */
bool CL_SetupLayout(size2_t window);
void CL_SceneFDF(void);
void CL_SetupBackground(float W, float H);
/* cl_launcher_skin.c: the look and sound an install lends */
void CL_SkinLoad(wc3Data_t const *source);
void CL_SkinLoadEdition(wc3Data_t const *source, bool tft);
void CL_SkinInitAudio(void);
void CL_SkinEdition(bool tft);
void CL_SkinUnload(void);
void CL_SkinFrame(bool focused);
void CL_SkinClick(void);
cstring_t CL_SkinFont(void);
color32_t CL_SkinAccent(void);
color32_t CL_SkinLiveAccent(void);
float CL_SkinTransition(void);
bool CL_SkinHasScene(void);
texture_t const *CL_SkinEditionIcon(bool tft);
texture_t const *CL_SkinAppIcon(void);
bool CL_SkinLogo(float x, float y);
bool CL_SkinHasArt(void);
bool CL_SkinArt(rect_t const *r);
SDL_Cursor *CL_SkinHardwareCursor(uint32_t ref_height);
void CL_SkinCursor(float x, float y, bool inside, bool idle);
float CL_SetupText(setupText_t const *text);
float CL_SetupMeasure(font_t const *font, cstring_t text, float w);
float CL_SetupWidth(font_t const *font, cstring_t text);
float CL_SetupLineMid(font_t const *font);
cstring_t CL_SetupFit(font_t const *font, cstring_t text, float w, string_t out, size_t out_size);
color32_t CL_SetupMix(color32_t a, color32_t b, float t);
color32_t CL_SetupScale(color32_t c, float factor, uint8_t alpha);
void CL_SetupFill(float x, float y, float w, float h, color32_t color);
void CL_SetupRoundFill(rect_t const *r, float radius, color32_t color);
void CL_SetupRoundFrame(rect_t const *r, float radius, float t, color32_t color);
void CL_SetupGradFill(rect_t const *r, float radius, color32_t top, color32_t bot);
void CL_SetupShadow(rect_t const *r, float radius, float spread, uint8_t alpha);
void CL_SetupToggle(float x, float y, bool on, color32_t accent);
void CL_SetupProgressBar(rect_t const *r, float progress, color32_t accent, uint32_t time_ms);
void CL_SetupIcon(launcherIcon_t icon, float cx, float cy, float size, color32_t color);
void CL_SetupTip(rect_t const *r, cstring_t text, bool above);
float CL_SetupBadge(cstring_t text, float x, float y);
void CL_SetupWindowMark(int wc, rect_t const *r, color32_t color);
void CL_SetupTitleBar(launcherTitleBar_t const *tb);
void CL_SetupSettingsModal(launcherSettingsDraw_t const *sd);
void CL_SetupEditionTile(launcherEditionTile_t const *tile);
float CL_SetupPillIcon(launcherPill_t const *pill);
float CL_SetupMuteButton(launcherMuteButton_t const *mb);
void CL_SetupStageScrim(float art_w, float bar_h, float header_h, float W);
void CL_SetupCardArt(rect_t const *card, float art_h);
/* cl_launcher_news.c: the right stage, including its local navigation and screenshot viewer. */
void CL_NewsReset(void);
void CL_NewsDraw(rect_t const *card, updateStatus_t const *status, bool focus);
bool CL_NewsMove(int dir);
bool CL_NewsTab(int dir, bool entering);
void CL_NewsActivate(void);
void CL_NewsHover(float x, float y);
bool CL_NewsPoint(void);
bool CL_NewsHovering(void);
bool CL_NewsBack(void);
bool CL_NewsZoomed(void);
void CL_NewsStep(int dir);
void CL_SetupUpdateBanner(launcherUpdateBanner_t const *ub);
void CL_SetupFooter(launcherFooter_t const *ft);
void CL_SetupPanel(rect_t const *r, int panel);
void CL_SetupHighlight(rect_t const *r, bool focus);
void CL_SetupButton(rect_t const *r, cstring_t label, uint32_t state);
void CL_SetupButtonEx(rect_t const *r, cstring_t label, uint32_t state, float hover, float press);
bool CL_SetupInside(rect_t const *r, float x, float y);
void CL_SetupShade(rect_t const *r, color32_t color, float a0, float a1);
void CL_SetupShadeH(rect_t const *r, color32_t color, float a0, float a1);
void CL_SetupFrame(rect_t const *r, float t, color32_t color);
bool CL_SetupGameMode(void);

/* A dialog of the chooser's (the install list, the folder browser, the copy view): its title, the line under it, and
 * how much taller than the list's own it is (the update strip). */
typedef struct {
    cstring_t title, subtitle;
    color32_t subtitle_color;
    float extra;
} setupDialog_t;

/* cl_setup.c: the install chooser */
void CL_SetupOpen(cstring_t problem, bool can_back);
void CL_SetupClose(void);
bool CL_SetupDrawPage(float W, updateStatus_t const *status, launcherUpdateView_t const *update);
bool CL_SetupEvent(SDL_Event const *event);
setupState_t CL_SetupState(wc3Data_t *chosen);
bool CL_SetupProbeFolder(cstring_t path, wc3Data_t *out, string_t notice, size_t size);
void CL_SetupUseFolder(cstring_t path);
void CL_SetupRescan(void);
bool CL_SetupHovering(void);
void CL_SetupClearHover(void);
rect_t CL_SetupDialog(setupDialog_t const *d, float *y);
void CL_SetupPickDest(void); /* the copy view's Change Folder: the system's picker, or the game's browser */

/* cl_launcher_share.c: copying the game files between the player's computers (docs/launcher-lan-share.md) */
bool CL_ShareInit(void);
void CL_ShareFrame(wc3Data_t const *install, bool chooser);
void CL_ShareShutdown(void);
uint32_t CL_ShareSearch(lanSharePeer_t *out, uint32_t max);
bool CL_ShareHostLine(string_t out, size_t size);
cstring_t CL_ShareSettingHint(void);
bool CL_ShareAsking(void);
bool CL_ShareAskDraw(float W);
bool CL_ShareAskEvent(SDL_Event const *event);
void CL_ShareCopyOpen(lanSharePeer_t const *peer);
bool CL_ShareCopyDraw(float W);
bool CL_ShareCopyEvent(SDL_Event const *event);
void CL_ShareSetDest(cstring_t folder);
bool CL_ShareHovering(void);
void CL_ShareClearHover(void);

/* cl_launcher_statistics.c */
bool CL_StatsVisible(void);
bool CL_StatsEnabled(void);
bool CL_StatsHover(void);
void CL_StatsOpen(bool startup);
void CL_StatsStartPending(void);
void CL_StatsDraw(float width);
void CL_StatsInput(SDL_Event const *event);

/* cl_launcher.c / cl_launcher_size.c */
void CL_LauncherUpdateView(updateStatus_t const *status, launcherUpdateView_t *out);
void CL_LauncherUpdateAction(void); /* the update's button, on the page or in the chooser: Check, Update, Restart... */
void CL_LauncherCheckNow(void);     /* F5: look for a newer release unless a look is under way */
bool CL_LauncherDirectArg(cstring_t arg);
void CL_LauncherArgs(int argc, cstring_t *argv, launcherArgs_t *out);
bool CL_LauncherGameArgs(launcherCommand_t *cmd, int argc, cstring_t *argv);
launcherAfterGame_t CL_LauncherAfterGame(updateStatus_t const *status, cstring_t told);
/* The launcher's window for the screen's free area (less the taskbar), in screen pixels: a window beside the others,
 * not the screen. 16:9 at the page's own 720-pixel grid scaled by the desktop UI scale (1..4), or half the area's
 * height on an unscaled 4K screen, clamped to nine tenths of the area each way. fill (Steam Deck Game Mode): the whole
 * area, since gamescope scales the one window it shows to the screen. */
size2_t CL_LauncherWindowSizeScaled(size2_t area, float scale, bool fill);
size2_t CL_LauncherWindowSize(size2_t area, bool fill);
uint32_t CL_LauncherWindow(bool minimised);
/* Left analog stick repeat state for launcher/settings/chooser/browser navigation (cl_launcher_pad.c). */
typedef struct {
    int16_t x, y;
    int dir;          /* active SDL_CONTROLLER_BUTTON_DPAD_* direction, or -1 */
    uint32_t next_ms; /* SDL_GetTicks timestamp for the next repeat while held */
} clLauncherStick_t;
/* High-resolution active frame pacer for the launcher (cl_launcher_pad.c): matches the display's refresh rate without
 * busy-spinning when VSync is off, and yields to SDL_GL_SwapWindow when VSync is active so high-Hz panels never drop. */
typedef struct {
    uint64_t next_tick;   /* SDL_GetPerformanceCounter target for the end of the current active frame; 0: unprimed */
    uint64_t perf_start;  /* SDL_GetPerformanceCounter at frame start (CL_LauncherPaceBegin) */
    uint32_t frame_start; /* SDL_GetTicks at frame start for idle throttling */
    int refresh_hz;       /* cached active monitor refresh rate (0 = re-query on next active frame) */
    int vsync_cvar;       /* last seen r_vsync value for cached swap-interval lookup */
    bool vsync;           /* cached SDL_GL_GetSwapInterval() != 0 */
} clLauncherPace_t;
/* One frame timing sample for CL_LauncherPaceDelayMs (pure helper, unit-tested without SDL display state). */
typedef struct {
    uint64_t frame_start, now, freq;
    int hz;
    bool vsync;
} clLauncherPaceSample_t;
/* Staggered startup steps after frame 1 presents: one step per frame so OS messages pump between stages and
 * controller/audio/WinHTTP DLL loads never pile onto one frame or contend on the Windows loader lock. */
typedef enum {
    LN_POST_YIELD,       /* frame 1 just presented: pump OS events and draw frame 2 before any subsystem init */
    LN_POST_CONTROLLERS, /* initialize SDL game-controller subsystem */
    LN_POST_AUDIO,       /* open audio device and load UI sound tables */
    LN_POST_UPDATE,      /* launch deferred update-check worker thread */
    LN_POST_STATS,       /* launch deferred usage-statistics worker separately from update check */
    LN_POST_DONE,        /* steady state: handle mid-session audio, update, or stats requests */
} launcherPostInit_t;
/* True when the launcher should skip 3D rendering: minimized, or unfocused behind a running child in Game Mode. */
bool CL_LauncherShouldSkipDraw(bool hidden, bool idle, bool game_mode, bool child_running);
int CL_LauncherClampHz(int hz);
uint32_t CL_LauncherPaceDelayMs(clLauncherPace_t *pace, clLauncherPaceSample_t const *sample);
void CL_LauncherPaceBegin(clLauncherPace_t *pace);
void CL_LauncherPaceEnd(clLauncherPace_t *pace, uint32_t idle_target_ms);
void CL_LauncherPressButton(cstring_t name);
void CL_LauncherOpenController(int index);
void CL_LauncherPostInitStep(launcherPostInit_t *stage);
void CL_LauncherStickReset(clLauncherStick_t *stick);
void CL_LauncherStickStep(clLauncherStick_t *stick, uint32_t now);
bool CL_LauncherStickAxis(clLauncherStick_t *stick, SDL_ControllerAxisEvent const *axis);
void CL_LauncherEvent(SDL_Event const *event); /* one event of its window, as CL_LauncherFrame polls them */

#endif
