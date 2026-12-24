/*
 * cl_launcher.c - the launcher every start shows (docs/first-run-setup.md): the Warcraft III install in use with
 * Change, the edition, Play, the game's own updates, the newest release's news and the start's settings, with a small
 * Editor button beside Settings when a libeditor module is present.
 *
 * It runs from common/main.c before any game data is mounted, in the window and renderer the game then keeps (CL_Init
 * skips its own re.Init), and draws with the install's own menu art through cl_setup.c's look. Mouse, keyboard and
 * game controller (Steam Deck Game Mode) all work. It names no game rule: updates and news come from the updater
 * (cl_update.c), the Editor button from the module's presence. -play, a +map, +menu_*, +load, -connect or -data
 * start go past it. With the "Start the game directly" setting it starts the game and stays minimized beside it
 * (cl_launcher_minimized.c).
 */

#include "client.h"
#include "client/cl_editor.h"
#include "client/cl_launcher.h"
#include "client/cl_launcher_start.h"
#include "client/cl_process.h"
#include "client/cl_statistics.h"

/* The launcher page's controls, in Tab order. */
typedef enum {
    LN_ROC, LN_TFT, LN_PLAY, LN_SETTINGS, LN_UPDATE, LN_EDITOR, LN_CHANGE, LN_MUTE, LN_NEWS, NUM_LN
} launcherItem_t;
/* The settings dialog's rows. */
typedef enum { LS_DIRECT, LS_MUSIC, LS_UPDATES, LS_STATS, LS_SHARE, LS_DONE, NUM_LS } launcherSetting_t;

/* Where the D-pad and arrow keys go from each control: up, down, left, right, as the page places them: the art
 * column's foot top to bottom (the editions, Play with its settings beside it, the updater's button), the pills and
 * the news's button on the right. A move onto a control that is not there (Editor without its module, the updater's
 * button while it has nothing to do) goes on one more step the same way, or stays put (CL_LauncherMove). */
static launcherItem_t const launcher_moves[NUM_LN][4] = {
    [LN_ROC] = { LN_ROC, LN_TFT, LN_ROC, LN_EDITOR },
    [LN_TFT] = { LN_ROC, LN_PLAY, LN_TFT, LN_NEWS },
    [LN_PLAY] = { LN_TFT, LN_UPDATE, LN_PLAY, LN_SETTINGS },
    [LN_SETTINGS] = { LN_TFT, LN_UPDATE, LN_PLAY, LN_NEWS },
    [LN_UPDATE] = { LN_PLAY, LN_UPDATE, LN_UPDATE, LN_NEWS },
    [LN_EDITOR] = { LN_EDITOR, LN_NEWS, LN_ROC, LN_CHANGE },
    [LN_CHANGE] = { LN_CHANGE, LN_NEWS, LN_EDITOR, LN_MUTE },
    [LN_MUTE] = { LN_MUTE, LN_NEWS, LN_CHANGE, LN_MUTE },
    [LN_NEWS] = { LN_CHANGE, LN_NEWS, LN_PLAY, LN_NEWS },
};

static launcherItem_t const launcher_banner_moves[NUM_LN][4] = {
    [LN_ROC] = { LN_ROC, LN_TFT, LN_ROC, LN_EDITOR },
    [LN_TFT] = { LN_ROC, LN_PLAY, LN_TFT, LN_UPDATE },
    [LN_PLAY] = { LN_TFT, LN_PLAY, LN_PLAY, LN_SETTINGS },
    [LN_SETTINGS] = { LN_TFT, LN_SETTINGS, LN_PLAY, LN_NEWS },
    [LN_UPDATE] = { LN_CHANGE, LN_NEWS, LN_TFT, LN_UPDATE },
    [LN_EDITOR] = { LN_EDITOR, LN_UPDATE, LN_ROC, LN_CHANGE },
    [LN_CHANGE] = { LN_CHANGE, LN_UPDATE, LN_EDITOR, LN_MUTE },
    [LN_MUTE] = { LN_MUTE, LN_UPDATE, LN_CHANGE, LN_MUTE },
    [LN_NEWS] = { LN_UPDATE, LN_NEWS, LN_PLAY, LN_NEWS },
};

/* The window's own controls in the title bar, right to left: close, maximise (restore while maximised), minimise. */
typedef enum { WC_CLOSE, WC_MAXIMIZE, WC_MINIMIZE, NUM_WC } windowControl_t;

static cstring_t const launcher_setting_names[NUM_LS] = {
    "Start the game directly",
    "Music",
    "Check for updates",
    "Usage statistics",
    "Share files on my network",
    "Done",
};

static struct {
    wc3Data_t install;      /* the install in use; install.roc is false while there is none */
    bool tft;               /* the edition: The Frozen Throne */
    bool editor;            /* a libeditor module is here (docs/editor.md) */
    bool update;            /* the updater's button is up: it has something to do (footer or stage banner) */
    bool banner;            /* the updater's actionable banner is shown above What's New */
    bool done;
    bool page;              /* the page has the input: no chooser or settings dialog on top */
    bool chooser;           /* the install chooser (cl_setup.c) is open */
    bool settings;          /* the settings dialog is open */
    int focus, hover;       /* page controls (launcherItem_t); hover -1: none */
    int sfocus, shover;     /* settings rows (launcherSetting_t) */
    char notice[320];
    bool dirty;             /* a choice config.cfg keeps */
    rect_t rects[NUM_LN], srects[NUM_LS], wrects[NUM_WC], sdialog;
    int whover;             /* the window control under the mouse (windowControl_t); -1: none */
    launcherStart_t start;  /* most recent Play or Editor launch */
    bool keys;              /* the keyboard moved the focus: its ring shows (a controller shows it always) */
    bool idle, hidden;      /* the window lost the focus, or is minimised: frames slow down, or stop drawing */
    bool unopened;          /* this start ran the game by itself and the player has not opened the launcher since */
    SDL_Cursor *hand;       /* the pointer over a control when no hardware skin cursor is active */
    SDL_Cursor *cursor;     /* most recently applied SDL cursor to avoid redundant SDL_SetCursor calls */
    float mx, my;           /* the pointer in FDF units, for the fallback software cursor (CL_SkinCursor) */
    bool inside;            /* the pointer is over the window */
    uint32_t cursor_h;      /* reference window height for hardware cursor sizing (cached at window creation) */
    clLauncherPace_t pace;  /* active-frame display-refresh pacer (cl_launcher_pad.c) */
    launcherPostInit_t post_init; /* staggered post-init stage after frame 1 presents */
    float anim[NUM_LN];     /* smooth hover blend (0..1) per page control */
    float press[NUM_LN];    /* brief tactile press pulse (1..0) per page control */
    float wanim[NUM_WC];    /* smooth hover blend (0..1) per title-bar window control */
    float sanim[NUM_LS];    /* smooth hover blend (0..1) per settings row */
    float modal_a;          /* modal scrim fade-in (0..1) while a dialog is open */
    uint32_t anim_ms;       /* SDL_GetTicks of the previous frame for smooth animation dt */
    texture_t *app_icon;    /* shipped Open Work Work icon for the title bar before any install is mounted */
    clLauncherStick_t stick; /* left analog stick directional repeat (cl_launcher_pad.c) */
} ln;

static bool launcher_active;   /* the launcher loop runs: its commands answer */

#define LN_IDLE_MS 100     // milliseconds; a frame while another window (the game it started) has the focus
#define LN_BG_MS 250       // milliseconds; poll interval while paused behind a running child in Steam Deck Game Mode
#define LN_HOVER_IN 9.5f   // per second; hover ramp-up speed (~105 ms to full glow)
#define LN_HOVER_OUT 6.5f  // per second; hover fade-out speed (~150 ms to rest)
#define LN_PRESS_DECAY 7.5f // per second; click recoil decay speed (~130 ms)
#define LN_MODAL_SPEED 8.0f // per second; modal backdrop fade speed (~125 ms)
#define LN_DT_CAP 0.05f    // seconds; clamp animation delta so idle or hitch frames never overshoot

/* ------------------------------------------------------------------------------------------------ choices */

/* The Editor button needs libeditor's entry point (docs/editor.md, cl_editor.c). Steam Deck Game Mode never shows it:
 * the editor wants the mouse and keyboard of Desktop Mode. */
static bool CL_LauncherFindEditor(void) { return !CL_SetupGameMode() && CL_EditorPresent(); }

static void CL_LauncherFinish(void) {
    ln.done = true;
}

static bool CL_LauncherShown(int item) { return (item != LN_EDITOR || ln.editor) && (item != LN_UPDATE || ln.update); }

static bool CL_LauncherEnabled(int item) {
    switch (item) {
    case LN_ROC: case LN_PLAY: return ln.install.roc;
    case LN_TFT: return ln.install.roc && ln.install.tft;
    case LN_EDITOR: return ln.editor && ln.install.roc;
    case LN_UPDATE: return ln.update;
    default: return item >= 0 && item < NUM_LN;
    }
}

/* The install in use: its art, and the edition chosen here (remembered or overridden by -roc/-tft). */
static void CL_LauncherApplyInstall(wc3Data_t const *data, bool tft) {
    ln.install = *data;
    ln.tft = data->tft && tft;
    ln.notice[0] = '\0';
    ln.focus = LN_PLAY;
    CL_SkinLoadEdition(data, ln.tft);
}

static void CL_LauncherSetInstall(wc3Data_t const *data) {
    CL_LauncherApplyInstall(data, Cvar_Integer("cl_launcher_expansion", 1) != 0);
}

static void CL_LauncherEdition(bool tft) {
    if (!ln.install.roc || (tft && !ln.install.tft) || ln.tft == tft) return;
    ln.tft = tft;
    ln.dirty = true;
    ln.notice[0] = '\0';
    Cvar_Set("cl_launcher_expansion", tft ? "1" : "0");
    CL_SkinEdition(tft);
}

/* A folder dropped onto the window or picked by a script: the chooser takes it when open, else the page does. */
static void CL_LauncherUseFolder(cstring_t path) {
    wc3Data_t data;
    if (ln.chooser) CL_SetupUseFolder(path);
    else if (CL_SetupProbeFolder(path, &data, ln.notice, sizeof(ln.notice))) CL_LauncherSetInstall(&data);
}

/* The update's button does what the updater's state offers. The chooser (cl_setup.c) shows the same button: without a
 * Warcraft III folder it cannot be left, and an update may be the one that fixes the folder's import. */
void CL_LauncherUpdateAction(void) {
    updateStatus_t status;
    launcherUpdateView_t view;
    CL_UpdateStatus(&status);
    CL_LauncherUpdateView(&status, &view);
    switch (view.action) {
    case LU_CHECK: Cmd_ExecuteString("update_check"); break;
    case LU_INSTALL: Cmd_ExecuteString("update_install"); break;
    case LU_RESTART: CL_UpdateRestart(!Cvar_Integer("cl_launcher", 1)); CL_LauncherFinish(); break;
    case LU_RELEASES: Sys_OpenURL(UPD_RELEASES); break;
    case LU_NONE: break;
    }
}

void CL_LauncherCheckNow(void) {
    updateStatus_t st;
    CL_UpdateStatus(&st);
    if (st.can_look && !st.looking) Cmd_ExecuteString("update_check");
}

/* Toggle launcher audio (cl_launcher_music): stays silent when muting, plays a subtle confirmation click when unmuting. */
static void CL_LauncherToggleAudio(void) {
    bool const next = !Cvar_Integer("cl_launcher_music", 1);
    Cvar_Set("cl_launcher_music", next ? "1" : "0");
    ln.dirty = true;
    if (next) CL_SkinClick();
}

/* One step of a settings row (dir -1 or 1); Done closes the dialog. The display (window, borderless, its size) is
 * the game's, in its own Options (Video, Display): the launcher has its own window and the editor its own. */
static void CL_LauncherChangeSetting(int row, int dir) {
    static cstring_t const vars[LS_DONE] = {
        [LS_DIRECT] = "cl_launcher", [LS_MUSIC] = "cl_launcher_music", [LS_UPDATES] = "cl_update_check",
        [LS_SHARE] = "cl_share",
    };
    (void)dir; /* on/off rows: either way flips them */
    if (row == LS_MUSIC) {
        CL_LauncherToggleAudio();
        return;
    }
    CL_SkinClick();
    if (row == LS_STATS) {
        CL_StatsOpen(false);
        return;
    }
    if (row == LS_DONE) {
        ln.settings = false;
        return;
    }
    bool const next = !Cvar_Integer(vars[row], row != LS_SHARE); /* sharing is the one off by default */
    Cvar_Set(vars[row], next ? "1" : "0");
    ln.dirty = true;
    if (row == LS_UPDATES && next) {
        updateStatus_t st;
        CL_UpdateStatus(&st);
        if (st.can_look && !st.looking && !st.answered) Cmd_ExecuteString("update_check");
    }
}

static bool CL_LauncherSettingOn(int row) {
    if (row == LS_STATS) return CL_StatsEnabled();
    if (row == LS_DIRECT) return !Cvar_Integer("cl_launcher", 1);
    if (row == LS_MUSIC) return Cvar_Integer("cl_launcher_music", 1) != 0;
    if (row == LS_SHARE) return Cvar_Integer("cl_share", 0) != 0;
    return Cvar_Integer("cl_update_check", 1) != 0;
}

/* A row's value: Start the game directly is on when the launcher is off (cl_launcher 0). */
static void CL_LauncherSettingValue(int row, string_t out, size_t size) {
    snprintf(out, size, "%s", row == LS_DONE ? "" : CL_LauncherSettingOn(row) ? "On" : "Off");
}

/* Play and Editor: this program again as a process of its own, past the launcher (-play, -editor), with the install
 * and the edition chosen here, in a window of its own; the launcher stays open, as a game launcher does. The choices
 * are written first, so the started program reads them from config.cfg. argc and argv are words of this start the
 * program gets as well. */
static bool CL_LauncherStartWith(bool editor, int argc, cstring_t *argv) {
    launcherCommand_t cmd = { { editor ? "-editor" : "-play", "-data", ln.install.path, ln.tft ? "-tft" : "-roc" }, 4 };
    if (!CL_LauncherGameArgs(&cmd, argc, argv)) return false;
    Cvar_Set("data", ln.install.path);
    Cmd_ExecuteString("writeconfig"), ln.dirty = false;
    if (!CL_StartSelf(cmd.args, cmd.count)) return false;
    ln.start = (launcherStart_t){ .tick = SDL_GetTicks(), .valid = true, .editor = editor };
    CL_StatisticsEvent(editor ? STATS_EDITOR : STATS_PLAY);
    return true;
}

static void CL_LauncherStart(bool editor) {
    if (CL_StartRecent(ln.start, SDL_GetTicks(), LN_START_HOLD)) return; /* a double click starts one */
    ln.notice[0] = '\0';
    if (!CL_LauncherStartWith(editor, 0, NULL))
        snprintf(ln.notice, sizeof(ln.notice), "%s did not start. The log says why.", editor ? "The editor" : "The game");
}

/* "Start the game directly": once the game this start ran has ended, a launcher nobody opened closes, or comes up when
 * it has something to say (CL_LauncherAfterGame), for each release once. */
static void CL_LauncherUnopened(void) {
    updateStatus_t status;
    if (!ln.unopened || ((CL_ProcessRunning(false) || CL_ProcessRunning(true)) && !ln.notice[0])) return;
    CL_UpdateStatus(&status);
    switch (ln.notice[0] ? LA_OPEN : CL_LauncherAfterGame(&status, Cvar_String("cl_launcher_told", ""))) {
    case LA_WAIT: return;
    case LA_CLOSE: CL_LauncherFinish(); return;
    case LA_OPEN: break;
    }
    if (status.version[0]) Cvar_Set("cl_launcher_told", status.version), ln.dirty = true;
    ln.unopened = false;
    re.SetWindowState(WINDOW_NORMAL);
}

/* A start a moment ago, of the editor or of the game: Play and the status line say so for LN_START_SHOW. */
static bool CL_LauncherStarting(bool editor) {
    return ln.start.editor == editor && CL_StartRecent(ln.start, SDL_GetTicks(), LN_START_SHOW);
}

static void CL_LauncherActivate(int item) {
    if (!CL_LauncherEnabled(item)) return;
    if ((item == LN_ROC && !ln.tft) || (item == LN_TFT && ln.tft)) return;
    ln.press[item] = 1.0f;
    if (item == LN_MUTE) {
        CL_LauncherToggleAudio();
        return;
    }
    CL_SkinClick();
    switch (item) {
    case LN_ROC: case LN_TFT: CL_LauncherEdition(item == LN_TFT); break;
    case LN_PLAY: CL_LauncherStart(false); break;
    case LN_EDITOR: CL_LauncherStart(true); break;
    case LN_CHANGE: ln.notice[0] = '\0', ln.hover = -1, CL_SetupOpen(NULL, ln.install.roc), ln.chooser = true; break;
    case LN_UPDATE: CL_LauncherUpdateAction(); break;
    case LN_NEWS: CL_NewsActivate(); break;
    case LN_SETTINGS: ln.notice[0] = '\0', ln.hover = -1, ln.settings = true, ln.sfocus = LS_DIRECT, ln.shover = -1; break;
    }
}

/* ------------------------------------------------------------------------------------------------ page */
/* Laid out after a modern game launcher on the 720-pixel reference grid (SETUP_PX): a 40-pixel title bar with the
 * window's own controls; the game's art column on the left (x 0 to 320) with the game's name at its head and, at its
 * foot on solid dark, the edition, Play with its settings and the updater; the page beside it with the pills (Editor,
 * Change Folder) and the install they act on, and the news card under them, as tall as its content. */

#define LN_BAR_H SETUP_PX(40)  // FDF units; the title bar's height: the window controls are 46 by 40
#define LN_ART_W SETUP_PX(320) // FDF units; the art column's width: Play, its settings and 32-pixel margins
#define LN_M SETUP_PX(32)      // FDF units; the margin inside the column and around the page
#define LN_WC_W SETUP_PX(46)   // FDF units; a window control's width, as the system's own
#define LN_LOGO_Y 96           // reference pixels; the logo model's origin under the title bar: its art hangs above it
#define LN_HEADER_H SETUP_PX(68) // FDF units; the translucent action and install header bar on the right stage
#define LN_OK_DOT ((color32_t){ 62, 214, 152, 255 })     // healthy install / up-to-date emerald status indicator

/* Advance smooth hover, click-recoil and modal fade animations from SDL_GetTicks(). */
static float CL_LauncherStep(float cur, float target, float speed, float dt) {
    return cur < target ? MIN(target, cur + speed * dt) : MAX(target, cur - speed * dt);
}

static void CL_LauncherTickAnim(void) {
    uint32_t const now = SDL_GetTicks();
    float const dt = ln.anim_ms ? MIN(LN_DT_CAP, (float)(now - ln.anim_ms) / 1000.0f) : 0.016f;
    ln.anim_ms = now;
    for (int i = 0; i < NUM_LN; i++) {
        bool const hov = ln.page && ln.hover == i && CL_LauncherEnabled(i);
        ln.anim[i] = CL_LauncherStep(ln.anim[i], hov ? 1.0f : 0.0f, hov ? LN_HOVER_IN : LN_HOVER_OUT, dt);
        ln.press[i] = CL_LauncherStep(ln.press[i], 0.0f, LN_PRESS_DECAY, dt);
    }
    for (int i = 0; i < NUM_WC; i++) {
        bool const hov = ln.whover == i;
        ln.wanim[i] = CL_LauncherStep(ln.wanim[i], hov ? 1.0f : 0.0f, hov ? LN_HOVER_IN : LN_HOVER_OUT, dt);
    }
    for (int i = 0; i < NUM_LS; i++) {
        bool const hov = ln.settings && ln.shover == i;
        ln.sanim[i] = CL_LauncherStep(ln.sanim[i], hov ? 1.0f : 0.0f, hov ? LN_HOVER_IN : LN_HOVER_OUT, dt);
    }
    ln.modal_a = CL_LauncherStep(ln.modal_a, ln.page ? 0.0f : 1.0f, LN_MODAL_SPEED, dt);
}

/* A control of the page in its rect (ln.rects[item], set by the caller), with animated hover and click recoil. */
static void CL_LauncherButton(int item, cstring_t label, uint32_t state) {
    if (ln.page && ln.focus == item && (ln.keys || look.have_controller)) state |= SB_FOCUS; /* none for the mouse */
    if (ln.page && ln.hover == item) state |= SB_HOVER;
    CL_SetupButtonEx(&ln.rects[item], label, state, ln.anim[item], ln.press[item]);
}

/* A 12-pixel uppercase section label; returns the y under it. */
static float CL_LauncherLabel(cstring_t text, float x, float y, float w) {
    return y + CL_SetupText(&(setupText_t){ look.label, text, x, y, w, SETUP_GREY, FONT_JUSTIFYLEFT }) + SETUP_PX(8);
}

/* The title bar: delegated to cl_launcher_draw.c with the shipped/skin app emblem and animated window controls. */
static void CL_LauncherDrawBar(float W) {
    CL_SetupTitleBar(&(launcherTitleBar_t){
        .w = W, .bar_h = LN_BAR_H, .art_w = LN_ART_W, .wc_w = LN_WC_W,
        .emblem = CL_SkinAppIcon() ? CL_SkinAppIcon() : ln.app_icon,
        .wanim = ln.wanim, .whover = ln.whover, .wrects = ln.wrects,
    });
}

/* Quiet single-line build/status footer at the left rail's foot; delegates drawing to CL_SetupFooter. */
static void CL_LauncherDrawFooter(float x, float y, float w, updateStatus_t const *status, launcherUpdateView_t const *view) {
    bool const starting = CL_LauncherStarting(false) || CL_LauncherStarting(true);
    bool const run_game = CL_ProcessRunning(false) > 0, run_ed = CL_ProcessRunning(true) > 0;
    bool const running = !starting && (run_game || run_ed);
    bool const footer_btn = !view->banner && !starting && view->action != LU_NONE;
    char label[sizeof(view->text)];
    updVersion_t ver;
    bool const is_rel = UPD_ParseVersion(status->current, &ver);

    bool sending = false; /* another computer copies the files: the line says how much */
    if (starting) strlcpy(label, ln.start.editor ? "Starting the editor..." : "Starting Warcraft III...", sizeof(label));
    else if (CL_ShareHostLine(label, sizeof(label))) sending = true;
    else if (running && !view->banner)
        strlcpy(label, run_game && run_ed ? "Game and editor running"
                     : run_ed ? "The editor is running" : "Warcraft III is running", sizeof(label));
    else if (view->banner) snprintf(label, sizeof(label), is_rel ? "v%s" : "Dev build", status->current);
    else strlcpy(label, view->text, sizeof(label));

    bool const busy = starting || sending || (!view->banner && status->looking);
    bool const show_pip = !busy && (running || (!view->banner && strcmp(label, "Development build")));
    color32_t const pcol = starting || sending ? CL_SkinLiveAccent()
                         : running || (!view->banner && status->answered && !status->skipped[0] && is_rel)
                             ? LN_OK_DOT : SETUP_GREY;
    uint32_t bst = SB_ON | SB_GHOST;
    if (ln.page && ln.focus == LN_UPDATE && (ln.keys || look.have_controller)) bst |= SB_FOCUS;
    if (ln.page && ln.hover == LN_UPDATE) bst |= SB_HOVER;
    CL_SetupFooter(&(launcherFooter_t){
        .x = x, .y = y, .w = w, .text = label,
        .text_color = starting || sending || (running && !view->banner) ? SETUP_WHITE : SETUP_GREY,
        .pip_color = pcol, .busy = busy, .show_pip = show_pip, .time_ms = SDL_GetTicks(),
        .has_button = footer_btn, .button_hover_tip = footer_btn && ln.page && ln.hover == LN_UPDATE,
        .button_rect = view->banner ? NULL : &ln.rects[LN_UPDATE], .button_label = view->button, .button_state = bst,
        .button_hover = ln.anim[LN_UPDATE], .button_press = ln.press[LN_UPDATE],
    });
}

/* One edition tile in the left column, delegated to CL_SetupEditionTile. */
static void CL_LauncherDrawEdition(int item, bool tft, cstring_t label, bool enabled, bool chosen) {
    uint32_t st = SB_SEGMENT | (enabled ? SB_ON : 0) | (chosen ? SB_DOWN : 0);
    if (ln.page && ln.focus == item && (ln.keys || look.have_controller)) st |= SB_FOCUS;
    if (ln.page && ln.hover == item) st |= SB_HOVER;
    CL_SetupEditionTile(&(launcherEditionTile_t){
        .rect = &ln.rects[item], .label = label, .icon = CL_SkinEditionIcon(tft), .state = st,
        .hover = ln.anim[item], .press = ln.press[item],
    });
}

/* The left rail: clear around the animated Warcraft III logo at its head, shaded smoothly into deep obsidian at its
 * foot for the edition tiles, sculpted Play/Settings split button and quiet version footer, edged with an accent line. */
static void CL_LauncherDrawGame(updateStatus_t const *status, launcherUpdateView_t const *view) {
    float const x = LN_M, w = LN_ART_W - 2 * LN_M, rh = SETUP_PX(44), ph = SETUP_PX(56), H = 0.6f;
    bool const have = ln.install.roc, starting = CL_LauncherStarting(false);
    float const foot = H - SETUP_PX(18) - SETUP_PX(24), play = foot - SETUP_PX(28) - ph;
    float const edit = play - SETUP_PX(22) - 2 * rh - SETUP_PX(6), label = edit - SETUP_PX(22);
    color32_t const accent = CL_SkinLiveAccent();
    float y;

    CL_SetupShade(&(rect_t){ 0, LN_BAR_H, LN_ART_W, SETUP_PX(120) }, SETUP_BAR, 0.58f, 0.0f);
    CL_SetupShade(&(rect_t){ 0, SETUP_PX(230), LN_ART_W, SETUP_PX(165) }, SETUP_BAR, 0.0f, 0.76f);
    CL_SetupShade(&(rect_t){ 0, SETUP_PX(395), LN_ART_W, SETUP_PX(65) }, SETUP_BAR, 0.76f, 0.94f);
    CL_SetupFill(0, SETUP_PX(460), LN_ART_W, H - SETUP_PX(460), (color32_t){ 11, 13, 17, 238 });
    /* Luminous sidebar edge: subtle base hairline with an accent glow centred on Play. */
    CL_SetupFill(LN_ART_W - look.px, LN_BAR_H, look.px, H - LN_BAR_H, (color32_t){ 255, 255, 255, 22 });
    CL_SetupShade(&(rect_t){ LN_ART_W - look.px, LN_BAR_H, look.px, play - LN_BAR_H }, accent, 0.14f, 0.65f);
    CL_SetupShade(&(rect_t){ LN_ART_W - look.px, play, look.px, H - play }, accent, 0.65f, 0.16f);

    y = LN_BAR_H + SETUP_PX(36);
    if (!CL_SkinLogo(LN_ART_W / 2, LN_BAR_H + SETUP_PX(LN_LOGO_Y))) { /* the game's own logo, else its name written */
        y += CL_SetupText(&(setupText_t){ look.big, "WARCRAFT III", x, y, w, SETUP_WHITE, FONT_JUSTIFYLEFT, false, true });
        CL_SetupText(&(setupText_t){ look.label, ln.tft ? "THE FROZEN THRONE" : "REIGN OF CHAOS", x + SETUP_PX(2), y,
                                     w, CL_SetupMix(accent, SETUP_WHITE, 0.45f), FONT_JUSTIFYLEFT, false, true });
    }

    if (ln.notice[0])
        CL_SetupText(&(setupText_t){ look.small, ln.notice, x, label - SETUP_PX(12) - CL_SetupMeasure(look.small,
                                     ln.notice, w), w, SETUP_RED, FONT_JUSTIFYLEFT, true });
    CL_LauncherLabel("EDITION", x, label, w);
    ln.rects[LN_ROC] = (rect_t){ x, edit, w, rh };
    ln.rects[LN_TFT] = (rect_t){ x, edit + rh + SETUP_PX(6), w, rh };
    CL_LauncherDrawEdition(LN_ROC, false, "Reign of Chaos", have, have && !ln.tft);
    CL_LauncherDrawEdition(LN_TFT, true, "The Frozen Throne", ln.install.tft, ln.tft);

    ln.rects[LN_PLAY] = (rect_t){ x, play, w - ph, ph };
    ln.rects[LN_SETTINGS] = (rect_t){ x + w - ph, play, ph, ph };
    cstring_t const play_label = starting ? "Starting..." : "Play";
    CL_LauncherButton(LN_PLAY, play_label, (have ? SB_ON : 0) | SB_BIG | SB_JOIN_R);
    float const pw = CL_SetupWidth(look.title, play_label);
    float const icx = ln.rects[LN_PLAY].x + (ln.rects[LN_PLAY].w - pw) * 0.5f - SETUP_PX(12);
    float const icy = play + ph * 0.5f + ln.press[LN_PLAY] * SETUP_PX(1);
    if (starting)
        re.DrawLoadingIndicator(&(rect_t){ icx - SETUP_PX(10), icy - SETUP_PX(10), SETUP_PX(20), SETUP_PX(20) },
                                SDL_GetTicks(), SETUP_WHITE);
    else if (have) CL_SetupIcon(LUI_ICON_PLAY, icx, icy, SETUP_PX(11.5f), SETUP_WHITE);

    CL_LauncherButton(LN_SETTINGS, "", SB_ON | SB_BIG | SB_DARK | SB_JOIN_L);
    CL_SetupIcon(LUI_ICON_SLIDERS, ln.rects[LN_SETTINGS].x + ph * 0.5f,
                 play + ph * 0.5f + ln.press[LN_SETTINGS] * SETUP_PX(1), SETUP_PX(18), SETUP_WHITE);
    if (ln.page && ln.hover == LN_SETTINGS) CL_SetupTip(&ln.rects[LN_SETTINGS], "Settings", true);
    CL_LauncherDrawFooter(x, foot, w, status, view);
}

/* A glass action pill with an optional leading or trailing geometric icon; returns its right edge. */
static float CL_LauncherPillIcon(int item, cstring_t label, float x, float y, uint32_t state, bool has_icon,
                                 launcherIcon_t icon, bool icon_right) {
    if (ln.page && ln.focus == item && (ln.keys || look.have_controller)) state |= SB_FOCUS;
    if (ln.page && ln.hover == item) state |= SB_HOVER;
    return CL_SetupPillIcon(&(launcherPill_t){
        .label = label, .x = x, .y = y, .state = state, .has_icon = has_icon, .icon_right = icon_right,
        .icon = icon, .hover = ln.anim[item], .press = ln.press[item], .out_rect = &ln.rects[item],
    });
}

/* 1-click mute/unmute icon pill beside Change Folder, delegated to CL_SetupMuteButton. */
static float CL_LauncherDrawMute(float x, float y) {
    uint32_t state = SB_ON;
    if (ln.page && ln.focus == LN_MUTE && (ln.keys || look.have_controller)) state |= SB_FOCUS;
    if (ln.page && ln.hover == LN_MUTE) state |= SB_HOVER;
    return CL_SetupMuteButton(&(launcherMuteButton_t){
        .x = x, .y = y, .state = state, .unmuted = Cvar_Integer("cl_launcher_music", 1) != 0,
        .hover = ln.anim[LN_MUTE], .press = ln.press[LN_MUTE], .out_rect = &ln.rects[LN_MUTE],
    });
}

/* The right stage over the live 3D scene: atmospheric vignette scrims, a sleek translucent top bar with Editor,
 * Change Folder and Audio Mute pills, and the install status readout on the right. */
static void CL_LauncherDrawPage(float W) {
    float const x = LN_ART_W + LN_M, y = LN_BAR_H + SETUP_PX(16), right = W - LN_M;
    bool const have = ln.install.roc;
    char line[256], path[MAX_PATHLEN];
    float end = x;

    CL_SetupStageScrim(LN_ART_W, LN_BAR_H, LN_HEADER_H, W);
    if (ln.editor)
        end = CL_LauncherPillIcon(LN_EDITOR, "Editor", x, y, ln.install.roc ? SB_ON : 0, true, LUI_ICON_EDITOR, false) +
              SETUP_PX(10);
    else ln.rects[LN_EDITOR] = (rect_t){ 0 };
    end = CL_LauncherPillIcon(LN_CHANGE, "Change Folder", end, y, SB_ON, true, LUI_ICON_FOLDER, false) + SETUP_PX(10);
    end = CL_LauncherDrawMute(end, y) + SETUP_PX(24);

    if (have) WC3Data_Describe(&ln.install, line, sizeof(line));
    cstring_t const desc = have ? line : "No Warcraft III folder chosen";
    float const desc_w = CL_SetupWidth(look.body, desc);
    color32_t const pip = !have ? SETUP_RED : ln.install.problem[0] ? SETUP_YELLOW : LN_OK_DOT;
    if (right - desc_w - SETUP_PX(14) > end)
        CL_SetupIcon(LUI_ICON_PIP, right - desc_w - SETUP_PX(12), y + SETUP_PX(1) + CL_SetupLineMid(look.body),
                     SETUP_PX(5), pip);
    CL_SetupText(&(setupText_t){ look.body, desc, end, y + SETUP_PX(1), right - end, have ? SETUP_WHITE : SETUP_RED,
                                 FONT_JUSTIFYRIGHT, false, true });
    if (have)
        CL_SetupText(&(setupText_t){ look.small, CL_SetupFit(look.small, ln.install.path, right - end, path, sizeof(path)),
                                     end, y + SETUP_PX(20), right - end, SETUP_GREY, FONT_JUSTIFYRIGHT });
}

/* Actionable update banner above What's New; returns the y where What's New starts. */
static float CL_LauncherDrawUpdateBanner(float W, updateStatus_t const *status, launcherUpdateView_t const *view) {
    float const x = LN_ART_W + LN_M, cw = W - LN_ART_W - 2 * LN_M;
    float const base_y = LN_BAR_H + LN_HEADER_H + SETUP_PX(24);
    if (!view->banner) return base_y;
    float const by = LN_BAR_H + LN_HEADER_H + SETUP_PX(18), bh = SETUP_PX(52);
    uint32_t bst = SB_ON | (view->action == LU_INSTALL || view->action == LU_RESTART ? SB_ACCENT : 0);
    if (ln.page && ln.focus == LN_UPDATE && (ln.keys || look.have_controller)) bst |= SB_FOCUS;
    if (ln.page && ln.hover == LN_UPDATE) bst |= SB_HOVER;
    CL_SetupUpdateBanner(&(launcherUpdateBanner_t){
        .rect = &(rect_t){ x, by, cw, bh }, .state = status->state, .text = view->text, .progress = view->progress,
        .time_ms = SDL_GetTicks(), .has_button = view->action != LU_NONE, .button_rect = &ln.rects[LN_UPDATE],
        .button_label = view->button, .button_state = bst,
        .button_hover = ln.anim[LN_UPDATE], .button_press = ln.press[LN_UPDATE],
    });
    return by + bh + SETUP_PX(14);
}

/* Keep the reader below the update banner, including when a check finishes mid-session. */
static void CL_LauncherDrawNews(float W, float y, updateStatus_t const *status) {
    ln.rects[LN_NEWS] = (rect_t){ LN_ART_W + LN_M, y, W - LN_ART_W - 2 * LN_M, 0.6f - LN_M - y };
    bool const focus = ln.page && ln.focus == LN_NEWS && (ln.keys || look.have_controller);
    CL_NewsHover(ln.page && ln.inside ? ln.mx : -1, ln.my);
    CL_NewsDraw(&ln.rects[LN_NEWS], status, focus);
}

static void CL_LauncherDrawSettings(float W) {
    char vbuf[LS_DONE][64];
    cstring_t values[LS_DONE];
    bool on[LS_DONE];
    for (int r = 0; r < LS_DONE; r++) {
        CL_LauncherSettingValue(r, vbuf[r], sizeof(vbuf[r]));
        values[r] = vbuf[r];
        on[r] = CL_LauncherSettingOn(r);
    }
    CL_SetupSettingsModal(&(launcherSettingsDraw_t){
        .w = W, .num_rows = LS_DONE, .names = launcher_setting_names, .values = values, .on = on,
        .anim = ln.sanim, .focus = ln.sfocus, .hover = ln.shover, .done_label = launcher_setting_names[LS_DONE],
        .hint = ln.sfocus == LS_SHARE ? CL_ShareSettingHint()
                                      : "With Start the game directly on, the next start opens the main menu at once "
                                        "and keeps this launcher minimized beside it. The game's display (window or "
                                        "borderless) is in its Options, Video.",
        .dialog = &ln.sdialog, .rects = ln.srects,
    });
}

static void CL_LauncherDraw(void) {
    updateStatus_t status;
    launcherUpdateView_t view;
    float W;
    if (!CL_SetupLayout(re.GetWindowSize())) return;
    W = look.wf;
    ln.page = !ln.chooser && !ln.settings && !CL_StatsVisible() && !CL_ShareAsking();
    CL_UpdateStatus(&status);
    CL_LauncherUpdateView(&status, &view);
    ln.banner = view.banner;
    ln.update = view.action != LU_NONE && (view.banner || (!CL_LauncherStarting(false) && !CL_LauncherStarting(true)));
    CL_LauncherTickAnim();
    CL_SetupBackground(W, 0.6f);
    float const trans = CL_SkinTransition();
    if (trans > 0.01f) CL_SetupFill(0, 0, W, 0.6f, (color32_t){ 11, 13, 17, (uint8_t)(145 * trans) });
    CL_LauncherDrawGame(&status, &view);
    CL_LauncherDrawPage(W);
    CL_LauncherDrawNews(W, CL_LauncherDrawUpdateBanner(W, &status, &view), &status);
    /* Draw the top-bar mute tooltip after the update banner and news card so it always stays on top of them. */
    if (ln.page && (ln.hover == LN_MUTE || (ln.focus == LN_MUTE && (ln.keys || look.have_controller))))
        CL_SetupTip(&ln.rects[LN_MUTE],
                    Cvar_Integer("cl_launcher_music", 1) ? "Mute launcher audio (M)" : "Unmute launcher audio (M)",
                    false);
    if (ln.modal_a > 0.01f) CL_SetupFill(0, 0, W, 0.6f, (color32_t){ 5, 7, 11, (uint8_t)(175 * ln.modal_a) });
    if (CL_StatsVisible()) CL_StatsDraw(W);
    else if (!CL_SetupDrawPage(W, &status, &view) && ln.settings) CL_LauncherDrawSettings(W);
    if (CL_ShareAsking()) CL_SetupFill(0, 0, W, 0.6f, (color32_t){ 5, 7, 11, 120 }), CL_ShareAskDraw(W); /* over all */
    CL_LauncherDrawBar(W); /* last: the title bar stays lit over a dialog's dimming */
    CL_SkinCursor(ln.mx, ln.my, ln.inside, ln.idle); /* fallback when hardware OS cursor is unavailable */
}

/* ------------------------------------------------------------------------------------------------ input */

static int CL_LauncherHit(rect_t const *rects, int count, float x, float y) {
    for (int i = 0; i < count; i++)
        if (CL_SetupInside(&rects[i], x, y)) return i;
    return -1;
}

static void CL_LauncherMove(int dir) {
    if (ln.focus == LN_NEWS && CL_NewsMove(dir)) return;
    launcherItem_t const (*moves)[4] = ln.banner ? launcher_banner_moves : launcher_moves;
    int const item = moves[ln.focus][dir], next = moves[item][dir];
    ln.focus = CL_LauncherShown(item) ? item : CL_LauncherShown(next) ? next : ln.focus;
}

static void CL_LauncherTab(int dir) {
    if (ln.focus == LN_NEWS && CL_NewsTab(dir, false)) return;
    do ln.focus = (ln.focus + dir + NUM_LN) % NUM_LN;
    while (!CL_LauncherShown(ln.focus));
    if (ln.focus == LN_NEWS) CL_NewsTab(dir, true);
}

static void CL_LauncherRefreshHover(void) {
    ln.hover = ln.inside && ln.page ? CL_LauncherHit(ln.rects, NUM_LN, ln.mx, ln.my) : -1;
}

static void CL_LauncherPageEvent(SDL_Event const *event) {
    int hit;
    if (CL_NewsZoomed()) {
        if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_KEYDOWN || event->type == SDL_CONTROLLERBUTTONDOWN)
            CL_NewsBack();
        return;
    }
    switch (event->type) {
    case SDL_MOUSEMOTION:
        ln.hover = CL_LauncherHit(ln.rects, NUM_LN, event->motion.x * look.px, event->motion.y * look.px);
        break;
    case SDL_MOUSEBUTTONDOWN:
        hit = CL_LauncherHit(ln.rects, NUM_LN, event->button.x * look.px, event->button.y * look.px);
        if (event->button.button != SDL_BUTTON_LEFT) break;
        if (hit == LN_NEWS) {
            CL_NewsHover(event->button.x * look.px, event->button.y * look.px);
            if (!CL_NewsPoint()) break;
        }
        if (hit >= 0 && CL_LauncherEnabled(hit))
            ln.focus = hit, CL_LauncherActivate(hit);
        break;
    case SDL_MOUSEWHEEL:
        if (ln.hover == LN_NEWS && event->wheel.y) CL_NewsStep(event->wheel.y < 0 ? 1 : -1);
        break;
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_UP: CL_LauncherMove(MOVE_UP); break;
        case SDLK_DOWN: CL_LauncherMove(MOVE_DOWN); break;
        case SDLK_LEFT: CL_LauncherMove(MOVE_LEFT); break;
        case SDLK_RIGHT: CL_LauncherMove(MOVE_RIGHT); break;
        case SDLK_TAB: CL_LauncherTab(event->key.keysym.mod & KMOD_SHIFT ? -1 : 1); break;
        case SDLK_F5: if (!event->key.repeat) CL_LauncherCheckNow(); break;
        case SDLK_m:
            if (!event->key.repeat && !(event->key.keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)))
                ln.press[LN_MUTE] = 1.0f, CL_LauncherToggleAudio();
            break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: CL_LauncherActivate(ln.focus); break;
        case SDLK_PAGEUP: CL_NewsStep(-1); break;
        case SDLK_PAGEDOWN: CL_NewsStep(1); break;
        case SDLK_ESCAPE: CL_NewsBack(); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: CL_LauncherMove(MOVE_UP); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: CL_LauncherMove(MOVE_DOWN); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: CL_LauncherMove(MOVE_LEFT); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: CL_LauncherMove(MOVE_RIGHT); break;
        case SDL_CONTROLLER_BUTTON_A: CL_LauncherActivate(ln.focus); break;
        case SDL_CONTROLLER_BUTTON_START: CL_LauncherActivate(LN_PLAY); break;
        case SDL_CONTROLLER_BUTTON_X: CL_LauncherActivate(LN_CHANGE); break;
        case SDL_CONTROLLER_BUTTON_Y: CL_LauncherActivate(LN_SETTINGS); break;
        case SDL_CONTROLLER_BUTTON_B: if (!CL_NewsBack()) CL_LauncherFinish(); break;
        default: break;
        }
        break;
    default:
        break;
    }
}

/* The settings dialog: up and down pick a row, left and right (or A, Enter, a click) change it; clicking outside
 * the dialog card dismisses it cleanly. */
static void CL_LauncherSettingsEvent(SDL_Event const *event) {
    int hit, move = 0, change = 0;
    bool wrap = false;
    switch (event->type) {
    case SDL_MOUSEMOTION:
        ln.shover = CL_LauncherHit(ln.srects, NUM_LS, event->motion.x * look.px, event->motion.y * look.px);
        return;
    case SDL_MOUSEBUTTONDOWN:
        if (event->button.button != SDL_BUTTON_LEFT) return;
        hit = CL_LauncherHit(ln.srects, NUM_LS, event->button.x * look.px, event->button.y * look.px);
        if (hit >= 0) ln.sfocus = hit, change = 1;
        else if (event->button.y * look.px >= LN_BAR_H &&
                 !CL_SetupInside(&ln.sdialog, event->button.x * look.px, event->button.y * look.px)) {
            CL_SkinClick(), ln.settings = false, ln.shover = -1, ln.page = true, CL_LauncherRefreshHover();
            return;
        }
        break;
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_UP: move = -1; break;
        case SDLK_DOWN: move = 1; break;
        case SDLK_TAB: move = event->key.keysym.mod & KMOD_SHIFT ? -1 : 1, wrap = true; break;
        case SDLK_LEFT: change = ln.sfocus != LS_DONE ? -1 : 0; break;
        case SDLK_RIGHT: change = ln.sfocus != LS_DONE ? 1 : 0; break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: change = 1; break;
        case SDLK_ESCAPE: ln.settings = false, ln.shover = -1, ln.page = true, CL_LauncherRefreshHover(); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: move = -1; break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move = 1; break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: change = ln.sfocus != LS_DONE ? -1 : 0; break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: change = ln.sfocus != LS_DONE ? 1 : 0; break;
        case SDL_CONTROLLER_BUTTON_A: change = 1; break;
        case SDL_CONTROLLER_BUTTON_B: case SDL_CONTROLLER_BUTTON_Y:
            ln.settings = false, ln.shover = -1, ln.page = true, CL_LauncherRefreshHover();
            break;
        default: break;
        }
        break;
    default:
        return;
    }
    ln.sfocus = wrap ? (ln.sfocus + move + NUM_LS) % NUM_LS : MAX(0, MIN(NUM_LS - 1, ln.sfocus + move));
    if (change) CL_LauncherChangeSetting(ln.sfocus, change);
}

/* Every event of the launcher's window: quitting, drops and controllers for all of it, the rest to whatever is on
 * top (the chooser, the settings dialog or the page). */
void CL_LauncherEvent(SDL_Event const *event) {
    switch (event->type) {
    case SDL_QUIT:
        CL_LauncherFinish();
        return;
    case SDL_DROPFILE:
        CL_LauncherUseFolder(event->drop.file);
        SDL_free(event->drop.file);
        return;
    case SDL_WINDOWEVENT:
        re.WindowChanged(); /* a resized window: the renderer reads its new drawable at the next frame */
        ln.pace.refresh_hz = 0; /* re-query monitor refresh rate after moves, display changes, or focus transitions */
        switch (event->window.event) {
        case SDL_WINDOWEVENT_FOCUS_LOST:
            ln.idle = true, ln.hover = ln.shover = ln.whover = -1, CL_SetupClearHover();
            CL_LauncherStickReset(&ln.stick);
            break;
        case SDL_WINDOWEVENT_LEAVE:
            ln.inside = false, ln.hover = ln.shover = ln.whover = -1, CL_SetupClearHover();
            break;
        case SDL_WINDOWEVENT_FOCUS_GAINED: ln.idle = false; break;
        case SDL_WINDOWEVENT_MINIMIZED: ln.hidden = true; break;
        case SDL_WINDOWEVENT_RESTORED: ln.hidden = ln.unopened = false; break;
        case SDL_WINDOWEVENT_SHOWN:
        case SDL_WINDOWEVENT_EXPOSED: ln.hidden = re.GetWindowState() == WINDOW_MINIMIZED; break; /* X11 may send it late */
        default: break;
        }
        return;
    case SDL_KEYDOWN:
        if (event->key.keysym.sym == SDLK_q && (event->key.keysym.mod & (KMOD_CTRL | KMOD_GUI))) {
            CL_LauncherFinish();
            return;
        }
        ln.keys = true, ln.unopened = false;
        break;
    case SDL_CONTROLLERDEVICEADDED:
        CL_LauncherOpenController(event->cdevice.which);
        return;
    case SDL_CONTROLLERAXISMOTION:
        CL_LauncherStickAxis(&ln.stick, &event->caxis);
        return;
    case SDL_CONTROLLERBUTTONDOWN:
        look.have_controller = true;
        break;
    case SDL_MOUSEMOTION:
        ln.whover = CL_LauncherHit(ln.wrects, NUM_WC, event->motion.x * look.px, event->motion.y * look.px);
        ln.mx = event->motion.x * look.px, ln.my = event->motion.y * look.px, ln.inside = true;
        break;
    case SDL_MOUSEBUTTONDOWN: /* the window's own controls and title-bar double-click answer over any dialog */
        ln.keys = ln.unopened = false; /* Wayland reports no restored window, so its first click says it was opened */
        if (event->button.button == SDL_BUTTON_LEFT) {
            float const bx = event->button.x * look.px, by = event->button.y * look.px;
            switch (CL_LauncherHit(ln.wrects, NUM_WC, bx, by)) {
            case WC_CLOSE: CL_LauncherFinish(); return;
            case WC_MAXIMIZE:
                re.SetWindowState(re.GetWindowState() == WINDOW_MAXIMIZED ? WINDOW_NORMAL : WINDOW_MAXIMIZED);
                return;
            case WC_MINIMIZE: re.SetWindowState(WINDOW_MINIMIZED); return;
            default:
                if (by < LN_BAR_H && event->button.clicks == 2) {
                    re.SetWindowState(re.GetWindowState() == WINDOW_MAXIMIZED ? WINDOW_NORMAL : WINDOW_MAXIMIZED);
                    return;
                }
                break;
            }
        }
        break;
    default:
        break;
    }
    if (CL_ShareAskEvent(event)) return; /* another computer's request answers first, over any dialog */
    if (CL_StatsVisible()) {
        CL_StatsInput(event);
        return;
    }
    if (CL_SetupEvent(event)) return;
    if (ln.settings) CL_LauncherSettingsEvent(event);
    else CL_LauncherPageEvent(event);
}

/* ------------------------------------------------------------------------------------------------ entry */

/* Scripted control through com_cmdfile, for tests and agents (docs/first-run-setup.md): launcher_pick <folder>,
 * launcher_rescan, launcher_quit, and launcher_button <a|b|x|y|start|up|down|left|right>, which presses a controller
 * button through SDL's own event queue. */
static void CL_LauncherPick_f(void) { if (launcher_active) CL_LauncherUseFolder(Cmd_ArgsFrom(1)); }
static void CL_LauncherRescan_f(void) { if (launcher_active) CL_SetupRescan(); }
static void CL_LauncherQuit_f(void) { if (launcher_active) CL_LauncherFinish(); }
static void CL_LauncherButton_f(void) { if (launcher_active) CL_LauncherPressButton(Cmd_Argv(1)); }

/* The edition of this start: its own -tft or -roc, else the one the launcher remembers. */
static bool CL_LauncherWantsTFT(launcherArgs_t const *args) {
    return Cvar_Integer(args->edition ? "fs_expansion" : "cl_launcher_expansion", args->edition ? 0 : 1) != 0;
}

/* The window, the renderer, the controllers and the updater's look come up; then the install in use, or the chooser
 * when there is none (or on -setup). */
static void CL_LauncherBegin(wc3Data_t const *install, cstring_t problem, launcherArgs_t const *args) {
    static struct { cstring_t name; xcommand_t func; } const commands[] = {
        { "launcher_pick", CL_LauncherPick_f },
        { "launcher_rescan", CL_LauncherRescan_f },
        { "launcher_quit", CL_LauncherQuit_f },
        { "launcher_button", CL_LauncherButton_f },
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(*commands); i++)
        if (!Cmd_Exists(commands[i].name)) Cmd_AddCommand(commands[i].name, commands[i].func);
    if (!Cmd_Exists("screenshot")) Cmd_AddCommand("screenshot", CL_Screenshot_f);
    launcher_active = true;
    CL_NewsReset();
    CL_StatsOpen(true);
    ln.focus = LN_PLAY, ln.hover = ln.shover = ln.whover = -1;
    CL_LauncherStickReset(&ln.stick);
    ln.cursor_h = CL_LauncherWindow(ln.unopened);
    ln.app_icon = re.LoadTexture("open-work-work-icon.png");
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    CL_UpdateInitDeferred(); /* register cvars/notes now; start the network thread after frame 1 and post-init */
    if (install)
        CL_LauncherApplyInstall(install, CL_LauncherWantsTFT(args));
    if (!install || args->setup) CL_SetupOpen(problem, install != NULL), ln.chooser = true;
    if (args->editor && !ln.editor)
        snprintf(ln.notice, sizeof(ln.notice), "This copy has no editor: its module (libeditor) is not beside the "
                                               "program.");
    fprintf(stderr, "CL_Launcher: %s\n", install ? install->path : "no Warcraft III folder yet");
}

/* Hardware OS cursor from the game skin when available (zero latency at full monitor Hz), else system hand over
 * enabled controls and default arrow elsewhere. */
static void CL_LauncherCursor(void) {
    SDL_Cursor *want = CL_SkinHardwareCursor(ln.cursor_h);
    if (!want) {
        bool const over = ln.whover >= 0 || (CL_StatsVisible() ? CL_StatsHover() :
            (ln.page && (ln.hover == LN_NEWS ? CL_NewsHovering() : ln.hover >= 0 && CL_LauncherEnabled(ln.hover))) ||
            (ln.settings && ln.shover >= 0) || CL_SetupHovering() || CL_ShareHovering());
        if (over && !ln.hand) ln.hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
        want = over && ln.hand ? ln.hand : SDL_GetDefaultCursor();
    }
    if (want == ln.cursor && SDL_GetCursor() == want) return;
    ln.cursor = want;
    SDL_SetCursor(want);
}

static void CL_LauncherFrame(void) {
    SDL_Event event;
    wc3Data_t chosen;
    setupState_t state;
    bool was_chooser = ln.chooser, fail_ed = false;
    int fail_code = 0;
    CL_LauncherPaceBegin(&ln.pace);
    while (SDL_PollEvent(&event)) CL_LauncherEvent(&event);
    if (!ln.idle && !ln.hidden) CL_LauncherStickStep(&ln.stick, SDL_GetTicks());
    CL_ReapProcesses(); /* a game or an editor it started that ended */
    if (CL_ProcessTakeFailure(&fail_ed, &fail_code)) {
        if (ln.start.editor == fail_ed) ln.start.valid = false;
        snprintf(ln.notice, sizeof(ln.notice), "%s exited with an error (code %d). Check the log.",
                 fail_ed ? "The editor" : "Warcraft III", fail_code);
    }
    CL_LauncherUnopened();
    Com_RunCommandFile();
    state = CL_SetupState(&chosen);
    ln.chooser = state == SETUP_OPEN;
    if (state == SETUP_CHOSEN) CL_LauncherSetInstall(&chosen);
    if (state == SETUP_QUIT) CL_LauncherFinish();
    if (was_chooser && !ln.chooser) ln.page = !ln.settings, CL_LauncherRefreshHover();
    CL_ShareFrame(&ln.install, ln.chooser); /* drawn or not: a request or a search answer never waits on the window */
    if (Com_ParentGone(SDL_GetTicks())) CL_LauncherFinish(); /* a hidden run that stopped here (sys_parent.c) */
    CL_LauncherCursor();
    /* Pause launcher music immediately after clicking Play so it never overlaps the starting game's audio. */
    CL_SkinFrame(!ln.idle && !ln.hidden && !CL_LauncherStarting(false));
    bool const child_running = CL_ProcessRunning(false) || CL_ProcessRunning(true);
    bool const skip_draw = CL_LauncherShouldSkipDraw(ln.hidden, ln.idle, CL_SetupGameMode(), child_running);
    if (!skip_draw) {
        re.BeginFrame();
        CL_LauncherDraw();
        if (CL_ScreenshotReady()) re.Screenshot();
        re.EndFrame();
    }
    if (!ln.done) CL_LauncherPostInitStep(&ln.post_init);
    CL_LauncherPaceEnd(&ln.pace, skip_draw && !ln.hidden ? LN_BG_MS : (ln.idle || ln.hidden ? LN_IDLE_MS : 0));
}

/* The launcher's window closes: the install and the edition it shows are kept for the next start, written at once
 * when they changed. The game and the editor it started go on in their own processes. */
static launchResult_t CL_LauncherEnd(void) {
    bool const moved = ln.install.roc && strcmp(Cvar_String("data", ""), ln.install.path);
    launcher_active = false;
    CL_UpdateCancel(); /* start cancelling any in-flight update check in parallel with statistics and audio teardown */
    CL_StatisticsShutdown();
    ln.cursor = NULL;
    if (ln.hand) SDL_SetCursor(SDL_GetDefaultCursor()), SDL_FreeCursor(ln.hand), ln.hand = NULL;
    CL_SetupClose();
    CL_ShareShutdown();
    CL_SkinUnload();
    if (ln.install.roc) Cvar_Set("data", ln.install.path);
    CL_UpdateShutdown();
    if (moved || ln.dirty) Cmd_ExecuteString("writeconfig");
    fprintf(stderr, "CL_Launcher: closed %s\n", ln.install.path);
    return LAUNCH_QUIT;
}

launchResult_t CL_Launcher(int argc, cstring_t *argv) {
    launcherArgs_t args;
    wc3Data_t probe = { 0 };
    char problem[MAX_PATHLEN + 96] = "";
    cstring_t const dir = Cvar_String("data", "");
    bool usable;

    Cvar_GetD("cl_launcher", "1", CVAR_ARCHIVE, "the launcher at the start (docs/first-run-setup.md): 1=show, "
                                                "0=start the game directly, the launcher minimized beside it");
    Cvar_GetD("cl_launcher_told", "", CVAR_ARCHIVE, "the newest release a minimized launcher came up for after a game");
    Cvar_GetD("cl_launcher_expansion", "1", CVAR_ARCHIVE, "the launcher's edition: 1=The Frozen Throne when the "
                                                          "install has it, 0=Reign of Chaos");
    Cvar_GetD("cl_launcher_music", "1", CVAR_ARCHIVE, "the launcher's audio (music, startup greeting and clicks): "
                                                      "1=on, 0=muted");
    Cvar_GetD("cl_launcher_scale", "0", CVAR_ARCHIVE, "the launcher's UI scale (0=desktop scale, 1..4=override)");
    if (Cvar_Integer("dedicated", 0)) return LAUNCH_PLAY; /* a dedicated server never shows UI */
    CL_LauncherArgs(argc, argv, &args);
    usable = dir && *dir && WC3Data_Probe(dir, &probe);
    /* A folder that is there but cannot play (too old, damaged) says why; before, it read as "no longer in". */
    if (dir && *dir && !usable && !probe.reforged && probe.problem[0])
        snprintf(problem, sizeof(problem), "%s", probe.problem);
    else if (dir && *dir && !usable)
        snprintf(problem, sizeof(problem), probe.reforged ? "The Warcraft III: Reforged data in %s is missing or not "
                                                            "3.0.1. In Battle.net, choose Scan and Repair."
                                                          : "Your Warcraft III files are no longer in %s. Choose the "
                                                            "folder again.", dir);
    memset(&ln, 0, sizeof(ln));
    ln.dirty = CL_ShareInit(); /* a new sharing id is written with the other choices */
    ln.editor = CL_LauncherFindEditor();
    bool const editor = args.editor && ln.editor; /* -editor goes past it like -play, to the editor */
    bool const past = usable && !args.launcher && !args.setup && !args.editor;
    if (past && !args.direct && !Cvar_Integer("cl_launcher", 1)) {
        /* Start the game directly: the game runs at once and this launcher waits minimized beside it. It used to go
         * past the launcher, and nobody who did was ever told of a release (#2893). The game starts first, so the
         * window costs it no time. Where it cannot (no second process), this process becomes the game, as below. */
        ln.install = probe;
        ln.tft = probe.tft && CL_LauncherWantsTFT(&args);
        ln.unopened = ln.idle = CL_LauncherStartWith(false, argc, argv);
    }
    if (editor ? usable : past && !ln.unopened && (args.direct || !Cvar_Integer("cl_launcher", 1))) {
        /* Past the launcher without -tft/-roc or -data: the edition it remembers. -data starts keep Reign of Chaos. */
        if (!args.edition && !args.data)
            Cvar_Set("fs_expansion", probe.tft && Cvar_Integer("cl_launcher_expansion", 1) ? "1" : "0");
        return editor ? LAUNCH_EDITOR : LAUNCH_PLAY;
    }
    CL_LauncherBegin(usable ? &probe : NULL, problem, &args);
    if (ln.unopened) { /* one frame gives the window its own title bar before it can be opened */
        CL_LauncherFrame();
        if (ln.unopened && !CL_SetupGameMode()) re.SetWindowState(WINDOW_MINIMIZED);
    }
    while (!ln.done) CL_LauncherFrame();
    return CL_LauncherEnd();
}
