/*
 * cl_setup.c - the launcher's Warcraft III install chooser, and the look both launcher pages draw with
 * (docs/first-run-setup.md).
 *
 * The chooser finds the player's Warcraft III files without a terminal: installs found in the usual places are
 * listed; a folder can also be chosen with the system's folder picker, the game's own folder browser, or dropped onto
 * the window. The launcher page (cl_launcher.c) opens it at the first start, when the remembered folder is gone, and
 * from its Change button, and takes the chosen install from CL_SetupState. Mouse, keyboard and game controller (Steam
 * Deck included) all work.
 */

#include <sys/stat.h>

#include "client.h"
#include "client/cl_launcher.h"

#ifdef _WIN32
#define COBJMACROS
#include <winsock2.h> /* winsock2.h before windows.h, as everywhere in this unity build */
#include <windows.h>
#include <shobjidl.h>
#undef DrawText /* windows.h names DrawTextA so; the renderer's re.DrawText is meant */
#endif

#define SETUP_MAX_ROWS 5
#define SETUP_TEXT_H 720u // window pixels; the reference layout's height, the least one text bakes for (CL_SetupLayout)
#define SETUP_UPDATE_H SETUP_PX(44)  // FDF units; the update strip in the chooser: the page banner's 32-pixel button
#define SETUP_UPDATE_GAP SETUP_PX(8) // FDF units; between the update strip and the list; the dialog grows by both

/* The chooser's buttons in their row, then BUTTON_UPDATE: the update banner's button above the list, outside the row
 * (focus rows + BUTTON_UPDATE), there only while the updater offers something (setup.update). */
enum { BUTTON_PLAY, BUTTON_BROWSE, BUTTON_RESCAN, BUTTON_QUIT, NUM_BUTTONS, BUTTON_UPDATE = NUM_BUTTONS };

static struct {
    wc3Data_t found[WC3DATA_MAX_FOUND];
    uint32_t count;
    lanSharePeer_t peers[SETUP_MAX_ROWS]; /* launchers sharing their files on the network: rows after the installs */
    uint32_t npeers;
    int row;              /* selected install or network row (-1: none) */
    int focus;            /* 0..rows-1: an install row, rows+n: button n */
    char notice[512];
    bool notice_error;
    bool active;          /* the chooser has the window */
    bool can_back;        /* the launcher has an install to go back to: Back instead of Quit */
    setupState_t done;    /* SETUP_CHOSEN or SETUP_QUIT once the player decided */
    wc3Data_t chosen;
    rect_t dialog, row_rects[SETUP_MAX_ROWS], button_rects[NUM_BUTTONS];
    int hover;
    bool update;          /* the update strip has a button (set when drawn): Update, Restart, Try Again, Releases */
    rect_t update_rect;
} setup;

launcherLook_t look;

/* ------------------------------------------------------------------------------------------------ look */
/* The launcher draws in the manner of a modern game launcher, after Blizzard's own (owner decision 2026-12-06): a dark
 * charcoal app with its own title bar, the game's art and logo in a full-height column on the left, Play as a large
 * blue button with its settings attached, pill buttons for the other actions and plain cards for the news. The art is
 * the edition's own main-menu scene, which an install lends (its MPQs are mounted for the launcher only, then closed
 * again), and its Friz Quadrata draws the game's name; the interface is Noto Sans. No Blizzard logo or name. Sizes are
 * FDF units (screen height 0.6); SETUP_PX gives the 720-pixel-high reference layout's pixels in them
 * (docs/first-run-setup.md, "The look"). */

/* Layout and text helpers shared with the launcher; surface and button shapes live in cl_launcher_draw.c. */

#ifndef _WIN32
static bool CL_BrowseDraw(float W);
static void CL_BrowseFor(bool dest);
#endif

/* Layout is in FDF units over the whole window (height 0.6, width look.wf). Shapes are drawn in that scene, as the
 * game's menus are, so the glue borders tile exactly as in-game. Text switches to a scene of one unit per 2000 window
 * pixels, where glyphs bake at their on-screen size and stay sharp from 720p to 4K; below 720 the scene is the
 * reference's, drawn smaller (CL_SetupLayout). */
void CL_SceneFDF(void) { re.SetUIScene(&(rect_t){ 0, 0, look.wf, 0.6f }); }
static void CL_SceneText(void) { re.SetUIScene(&(rect_t){ 0, 0, look.wf * look.k, 0.6f * look.k }); }
static float CL_FX(float fdf) { return look.ox + fdf; } /* x on the centred 0.8 x 0.6 canvas */

static font_t *CL_SetupFont(cstring_t file, float fdf_size, uint32_t window_height) {
    /* A font size is half its height in window pixels (R_LoadFont lays out 2 units per size; the glyphs themselves
     * bake at the screen's em, so this sets layout, not sharpness). */
    return re.LoadFont(file, (uint32_t)MAX(8.0f, roundf(fdf_size / 0.6f * window_height / 2.0f)));
}

/* The window's measures for this frame, and fonts made for its height; false while it has no size. Text bakes for at
 * least the 720-pixel reference height: a shorter window (down to its 800x450 minimum) draws the reference text
 * scaled down with the rest of the page. Fonts made for the window itself stopped at the renderer's least size (9,
 * R_LoadFont) and this file's 8, 1.8 times too large for their boxes at 450 pixels: the chooser's empty state ran
 * under its buttons in the AppImage catalog's 800x600 test. */
bool CL_SetupLayout(size2_t window) {
    uint32_t const h = MAX((uint32_t)window.height, SETUP_TEXT_H);
    if (window.width <= 0 || window.height <= 0) return false;
    look.px = 0.6f / window.height;          /* FDF units per window pixel, for the mouse */
    look.k = h / 2000.0f / 0.6f;             /* text scene units per FDF unit */
    look.wf = 0.6f * window.width / window.height;
    look.ox = (look.wf - 0.8f) / 2;
    if (look.font_height != h || !look.body) {
        look.font_height = h;
        cstring_t const face = CL_SkinFont(); /* the game's own (Friz Quadrata) for the display type, else Noto Sans */
        look.big = CL_SetupFont(face ? face : "fonts/NotoSans-Bold.ttf", SETUP_PX(40), h);
        look.title = CL_SetupFont(face ? face : "fonts/NotoSans-Bold.ttf", SETUP_PX(20), h);
        /* At 720 pixels all four are 16: the least size CL_SetupFont makes. They were named 15, 14, 13 and 12, so a
         * taller window's text was up to a quarter smaller for its page than the 720 one the page is laid out for. */
        look.heading = CL_SetupFont(face ? face : "fonts/NotoSans-Bold.ttf", SETUP_PX(16), h);
        look.body = CL_SetupFont("fonts/NotoSans-Regular.ttf", SETUP_PX(16), h);
        look.small = CL_SetupFont("fonts/NotoSans-Regular.ttf", SETUP_PX(15), h);
        look.label = CL_SetupFont(face ? face : "fonts/NotoSans-Bold.ttf", SETUP_PX(14), h);
    }
    CL_SceneFDF();
    return true;
}

/* Every launcher text, measured or drawn, steps with its font's own spacing. This is an app's interface in Noto Sans,
 * not a game text: the renderer's default, 1.29.2's ink-box steps, drops the side bearings, so "ll", "il" and "ni" ran
 * together and "f a" stood apart (#2958). */
static drawText_t CL_SetupDrawText(setupText_t const *t) {
    float const k = look.k, so = t->shadow ? 1.5f * look.px * k : 0;
    return (drawText_t){ .font = t->font, .text = t->text, .rect = { t->x * k, t->y * k, t->w * k, 1.0f },
                         .color = t->color, .textWidth = t->w * k, .halign = t->align, .valign = FONT_JUSTIFYTOP,
                         .flags = DRAW_OWN_SPACING | (t->wrap ? DRAW_WORD_WRAP : 0), .shadowOffset = { 0, so },
                         .shadowColor = t->shadow ? (color32_t){ 0, 0, 0, 175 } : (color32_t){ 0 } };
}

/* Text; returns its height. Flat, as the cards it sits on: the wash behind keeps the scene from showing through. */
float CL_SetupText(setupText_t const *t) {
    drawText_t draw = CL_SetupDrawText(t);
    vec2_t size;
    if (!t->font || !t->text) return 0;
    CL_SceneText();
    size = re.GetTextSize(&draw);
    draw.rect.h = size.y;
    re.DrawText(&draw);
    CL_SceneFDF();
    return size.y / look.k;
}

/* The height a wrapped paragraph would take, without drawing it: the news list stops before the panel's end. */
float CL_SetupMeasure(font_t const *font, cstring_t text, float w) {
    drawText_t const draw = CL_SetupDrawText(&(setupText_t){ font, text, 0, 0, w, SETUP_WHITE, FONT_JUSTIFYLEFT, true });
    float height;
    if (!font || !text) return 0;
    CL_SceneText();
    height = re.GetTextSize(&draw).y / look.k;
    CL_SceneFDF();
    return height;
}

/* The width of one line of text, without drawing it: the pills fit their labels. Measured in the scene it draws in,
 * as a paragraph's height is: in the shapes' scene a text has another size on the screen, so each frame baked its
 * glyph pages twice, once to measure and once to draw. */
float CL_SetupWidth(font_t const *font, cstring_t text) {
    drawText_t const draw = CL_SetupDrawText(&(setupText_t){ .font = font, .text = text });
    float width;
    if (!font || !text) return 0;
    CL_SceneText();
    width = re.GetTextSize(&draw).x / look.k;
    CL_SceneFDF();
    return width;
}

/* Vertical offset from a line's top y to its visual glyph midline, matching baked ascent across window scales. */
float CL_SetupLineMid(font_t const *font) {
    return font ? CL_SetupMeasure(font, "A", 1.0f) * 0.525f : 0;
}

/* Shorten a path from the middle ("/home/me/.../Warcraft III") until it fits `w`; the ends say the most. */
cstring_t CL_SetupFit(font_t const *font, cstring_t text, float w, string_t out, size_t out_size) {
    size_t length = strlen(text), cut = 0;
    if (!font || length >= out_size) return text;
    for (;;) {
        size_t const keep = length - cut, head = keep / 2, tail = keep - head;
        if (cut) snprintf(out, out_size, "%.*s...%s", (int)head, text, text + length - tail);
        else snprintf(out, out_size, "%s", text);
        if (CL_SetupWidth(font, out) <= w || keep < 8) return out;
        cut += 2;
    }
}

bool CL_SetupInside(rect_t const *r, float x, float y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* The installs, then the launchers on the network, as many as the list shows. */
static int CL_SetupRows(void) {
    return (int)MIN(setup.count + setup.npeers, SETUP_MAX_ROWS);
}

/* The network launcher of row `row`, or NULL for an install's row. */
static lanSharePeer_t const *CL_SetupPeer(int row) {
    return row >= (int)setup.count && row < CL_SetupRows() ? &setup.peers[row - setup.count] : NULL;
}

static bool CL_SetupCanPlay(void) {
    return (setup.row >= 0 && setup.row < (int)setup.count && setup.found[setup.row].roc) || CL_SetupPeer(setup.row);
}

/* The launchers sharing on the network, searched while the chooser is open. One that comes or goes moves the buttons'
 * focus with them, so the button in focus stays the same. With no install to play, the first one is the row chosen: the
 * first button offers the copy instead of a grey Select, and the focus stays where the player has it. */
static void CL_SetupPeers(void) {
    int const before = CL_SetupRows();
    setup.npeers = CL_ShareSearch(setup.peers, SETUP_MAX_ROWS);
    int const after = CL_SetupRows();
    if (after == before) return;
    setup.hover = -1;
    if (setup.focus >= before) setup.focus += after - before;
    else if (setup.focus >= after) setup.focus = after ? after - 1 : after + BUTTON_BROWSE;
    if (setup.row >= after) setup.row = -1;
    if (setup.row < 0 && after > (int)setup.count) setup.row = (int)setup.count;
}

/* The dialog shared by the install list, the folder browser and the copy view; returns the frame. */
rect_t CL_SetupDialog(setupDialog_t const *d, float *y) {
    rect_t const dialog = { CL_FX(0.07f), 0.03f, 0.66f, 0.515f + d->extra };
    CL_SetupPanel(&dialog, PANEL_DIALOG);
    *y = dialog.y + 0.042f;
    *y += CL_SetupText(&(setupText_t){ look.title, d->title, dialog.x, *y, dialog.w, SETUP_WHITE, FONT_JUSTIFYCENTER,
                                       false, true });
    *y += 0.008f;
    *y += CL_SetupText(&(setupText_t){ look.small, d->subtitle, dialog.x + 0.04f, *y, dialog.w - 0.08f,
                                       d->subtitle_color, FONT_JUSTIFYCENTER });
    *y += 0.012f;
    return dialog;
}

/* The found installs, one row each: what it is, where, and whether it plays. */
static void CL_SetupDrawRows(rect_t const *box) {
    float const row_h = 0.05f;
    char line[256];
    for (int i = 0; i < CL_SetupRows(); i++) {
        lanSharePeer_t const *peer = CL_SetupPeer(i);
        rect_t const rect = { box->x + 0.008f, box->y + 0.01f + i * row_h, box->w - 0.016f, row_h - 0.004f };
        setup.row_rects[i] = rect;
        if (setup.row == i) {
            color32_t const acc = CL_SkinLiveAccent();
            CL_SetupRoundFill(&rect, SETUP_PX(5), (color32_t){ acc.r, acc.g, acc.b, 32 });
            CL_SetupFill(rect.x, rect.y + SETUP_PX(4), SETUP_PX(3), rect.h - SETUP_PX(8), acc);
        }
        if (setup.hover == i) CL_SetupHighlight(&rect, false);
        if (setup.focus == i) CL_SetupHighlight(&rect, true);
        if (peer) { /* another computer's launcher: whose, what it has, and where it is */
            snprintf(line, sizeof(line), "Copy from %s", peer->name);
            CL_SetupText(&(setupText_t){ look.body, line, rect.x + 0.016f, rect.y + 0.007f, rect.w - 0.15f,
                                         setup.row == i ? SETUP_YELLOW : SETUP_WHITE, FONT_JUSTIFYLEFT });
            snprintf(line, sizeof(line), "%s, %.2f GB", peer->desc, peer->size / 1e9);
            CL_SetupText(&(setupText_t){ look.small, line, rect.x + 0.016f, rect.y + 0.027f, rect.w - 0.028f,
                                         SETUP_GREY, FONT_JUSTIFYLEFT });
            CL_SetupText(&(setupText_t){ look.small, "On your network", rect.x, rect.y + 0.008f, rect.w - 0.012f,
                                         CL_SkinLiveAccent(), FONT_JUSTIFYRIGHT });
            continue;
        }
        wc3Data_t const *data = &setup.found[i];
        bool const bad = !data->roc, warn = data->roc && data->problem[0];
        WC3Data_Describe(data, line, sizeof(line));
        CL_SetupText(&(setupText_t){ look.body, line, rect.x + 0.016f, rect.y + 0.007f, rect.w - 0.15f,
                                     bad ? SETUP_OFF : setup.row == i ? SETUP_YELLOW : SETUP_WHITE, FONT_JUSTIFYLEFT });
        CL_SetupText(&(setupText_t){ look.small, CL_SetupFit(look.small, data->path, rect.w - 0.028f, line,
                                                              sizeof(line)),
                                     rect.x + 0.016f, rect.y + 0.027f, rect.w - 0.028f, SETUP_GREY, FONT_JUSTIFYLEFT });
        /* Where it was found; yellow "check": it plays, but something is missing; red: it cannot play. */
        CL_SetupText(&(setupText_t){ look.small, bad ? "cannot play" : warn ? "check" : data->where, rect.x,
                                     rect.y + 0.008f, rect.w - 0.012f, bad ? SETUP_RED : warn ? SETUP_YELLOW : SETUP_GREY,
                                     FONT_JUSTIFYRIGHT });
    }
    if (setup.count + setup.npeers > SETUP_MAX_ROWS) {
        snprintf(line, sizeof(line), "and %u more", (unsigned)(setup.count + setup.npeers - SETUP_MAX_ROWS));
        CL_SetupText(&(setupText_t){ look.small, line, box->x, box->y + box->h - 0.022f, box->w - 0.012f, SETUP_GREY,
                                     FONT_JUSTIFYRIGHT });
    }
}

/* Nothing found: which folder is needed and where Battle.net, other-computer and Steam Deck players find it. The
 * discs' own versions are older than 1.29 and refused (issue #460), so the CD row of before no longer applies. The
 * network row is where a player learns that a launcher at home can share its files (docs/launcher-lan-share.md). */
static void CL_SetupDrawEmpty(rect_t const *box) {
    static cstring_t const steps[][2] = {
        { "Battle.net", "Install Warcraft III and choose the classic version (1.29.2). Its folder is usually "
                        "\"Warcraft III (Legacy)\"." },
        { "Network", "Set up on another computer at home? Switch on sharing in its launcher's Settings and it shows "
                     "here." },
        { "Copy", "Copy an installed 1.29.2 folder to this computer. Older patches and the original discs do not "
                  "play." },
        { "Steam Deck", "Put that folder on the SD card or in Games in your home folder, then choose Search Again." },
    };
    float ty = box->y + 0.016f, tx = box->x + 0.016f, tw = box->w - 0.032f, label_w = 0.1f;
    ty += CL_SetupText(&(setupText_t){ look.body, "This game needs the folder that contains War3.mpq. War3x.mpq in it "
                                       "adds The Frozen Throne.", tx, ty, tw, SETUP_WHITE, FONT_JUSTIFYLEFT, true });
    ty += 0.014f;
    for (size_t i = 0; i < sizeof(steps) / sizeof(*steps); i++) {
        CL_SetupText(&(setupText_t){ look.heading, steps[i][0], tx, ty, label_w, SETUP_WHITE, FONT_JUSTIFYLEFT });
        ty += CL_SetupText(&(setupText_t){ look.body, steps[i][1], tx + label_w, ty, tw - label_w, SETUP_WHITE,
                                           FONT_JUSTIFYLEFT, true });
        ty += 0.01f;
    }
}

/* Where down goes from the update's button, and where the focus falls when that button goes (a download has none):
 * the list's first row, or Choose Folder when nothing was found. */
static int CL_SetupBelowUpdate(void) { return CL_SetupRows() ? 0 : BUTTON_BROWSE; }

/* The updater's banner as the page shows it above What's New (CL_SetupUpdateBanner), between the chooser's subtitle
 * and its list. The chooser covers the page, and without an install it cannot be left: the page's banner lay dimmed
 * under it, out of reach, though an update may be the one that fixes a folder's import. Its button is the launcher's
 * own (CL_LauncherUpdateAction). */
static void CL_SetupDrawUpdate(rect_t const *strip, updateStatus_t const *status, launcherUpdateView_t const *update) {
    int const target = CL_SetupRows() + BUTTON_UPDATE;
    bool const accent = update->action == LU_INSTALL || update->action == LU_RESTART;
    CL_SetupUpdateBanner(&(launcherUpdateBanner_t){
        .rect = strip, .state = status->state, .text = update->text, .progress = update->progress,
        .time_ms = SDL_GetTicks(), .has_button = setup.update, .button_rect = &setup.update_rect,
        .button_label = update->button, .button_hover = setup.hover == target ? 1.0f : 0.0f,
        .button_state = SB_ON | (accent ? SB_ACCENT : 0) | (setup.focus == target ? SB_FOCUS : 0) |
                        (setup.hover == target ? SB_HOVER : 0),
    });
}

/* The chooser on top of the launcher page, or its folder browser; false when it is closed. update is the page's
 * update row: an update to offer shows in the chooser too. */
bool CL_SetupDrawPage(float W, updateStatus_t const *status, launcherUpdateView_t const *update) {
    static cstring_t const labels[NUM_BUTTONS] = { "Select", "Choose Folder...", "Search Again", "Quit" };
    float const pad = 0.035f, bh = 0.031f, gap = 0.008f;
    float const strip = update->banner ? SETUP_UPDATE_H + SETUP_UPDATE_GAP : 0;
    float y, by, bw;
    rect_t dialog, box;

    if (!setup.active) return false;
    CL_SetupPeers();
    setup.update = update->banner && update->action != LU_NONE;
    if (!setup.update) setup.update_rect = (rect_t){ 0 };
    if (!setup.update && setup.focus == CL_SetupRows() + BUTTON_UPDATE) setup.focus = CL_SetupBelowUpdate();
#ifndef _WIN32
    if (CL_BrowseDraw(W)) return true;
#endif
    if (CL_ShareCopyDraw(W)) return true;
    /* Nothing found is the first start's normal state, not an error: the title says what to do, as the list's does. */
    dialog = setup.dialog = CL_SetupDialog(&(setupDialog_t){ CL_SetupRows() ? "Select Warcraft III" : "Find Warcraft III",
                                           "Open Work Work plays your own copy of Warcraft III.", SETUP_GREY, strip },
                                           &y);
    if (update->banner) {
        CL_SetupDrawUpdate(&(rect_t){ dialog.x + pad, y, dialog.w - 2 * pad, SETUP_UPDATE_H }, status, update);
        y += strip;
    }
    by = dialog.y + dialog.h - pad - bh;
    box = (rect_t){ dialog.x + pad, y, dialog.w - 2 * pad, by - 0.05f - y };
    CL_SetupPanel(&box, PANEL_BOX);
    if (CL_SetupRows()) CL_SetupDrawRows(&box);
    else CL_SetupDrawEmpty(&box);

    /* Under the list: a message, or what is wrong with the focused install. */
    {
        cstring_t text = setup.notice[0] ? setup.notice : NULL;
        color32_t color = setup.notice_error ? SETUP_RED : SETUP_WHITE;
        if (!text && setup.focus >= 0 && setup.focus < (int)MIN(setup.count, SETUP_MAX_ROWS)) {
            wc3Data_t const *data = &setup.found[setup.focus];
            text = data->problem[0] ? data->problem
                 : data->reforged   ? "This is Warcraft III: Reforged, but its data is missing or from another "
                                      "version than 3.0.1. In Battle.net, choose Scan and Repair."
                                    : NULL;
            color = data->roc ? SETUP_YELLOW : SETUP_RED;
        }
        if (text)
            CL_SetupText(&(setupText_t){ look.small, text, box.x, box.y + box.h + 0.008f, box.w, color,
                                         FONT_JUSTIFYLEFT, true });
    }
    bw = (box.w - gap * (NUM_BUTTONS - 1)) / NUM_BUTTONS;
    for (int b = 0; b < NUM_BUTTONS; b++) {
        rect_t const rect = { box.x + b * (bw + gap), by, bw, bh };
        setup.button_rects[b] = rect;
        CL_SetupButton(&rect, b == BUTTON_QUIT && setup.can_back ? "Back" : b == BUTTON_PLAY && CL_SetupPeer(setup.row) ?
                                                                            "Copy..." : labels[b],
                       (b != BUTTON_PLAY || CL_SetupCanPlay() ? SB_ON : 0) | (b == BUTTON_PLAY ? SB_ACCENT : 0) |
                       (setup.focus == CL_SetupRows() + b ? SB_FOCUS : 0) |
                       (setup.hover == CL_SetupRows() + b ? SB_HOVER : 0));
    }
    return true;
}

/* ------------------------------------------------------------------------------------------------ actions */

static void CL_SetupNotice(bool error, cstring_t format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(setup.notice, sizeof(setup.notice), format, args);
    va_end(args);
    setup.notice_error = error;
}

static void CL_SetupScan(void) {
    setup.count = WC3Data_Find(setup.found, WC3DATA_MAX_FOUND);
    setup.row = setup.count && setup.found[0].roc ? 0 : -1;
    setup.focus = setup.row >= 0 ? 0 : CL_SetupRows() + BUTTON_BROWSE;
    CL_SkinLoad(setup.row >= 0 ? &setup.found[0] : NULL); /* the best install lends its art */
}

/* Open the chooser: a fresh search, and problem (the remembered folder moved) under the list. */
void CL_SetupOpen(cstring_t problem, bool can_back) {
    memset(&setup, 0, sizeof(setup));
    setup.active = true, setup.can_back = can_back, setup.hover = -1;
    CL_SetupScan();
    if (problem && *problem) CL_SetupNotice(true, "%s", problem);
    fprintf(stderr, "CL_SetupOpen: %u Warcraft III folder(s) found\n", (unsigned)setup.count);
}

/* The launcher closing over an open chooser (the window closed): it is not left open for a later launcher. */
void CL_SetupClose(void) { setup.active = false, setup.done = SETUP_CLOSED; }

/* The chooser's decision, once: SETUP_CHOSEN fills chosen and closes it. */
setupState_t CL_SetupState(wc3Data_t *chosen) {
    setupState_t const done = setup.done;
    if (done == SETUP_CHOSEN) *chosen = setup.chosen;
    if (done != SETUP_CLOSED) setup.active = false, setup.done = SETUP_CLOSED;
    return done != SETUP_CLOSED ? done : setup.active ? SETUP_OPEN : SETUP_CLOSED;
}

/* What a folder the player chose (picker, browser, drop) holds: its install, or false with what is wrong with it. */
bool CL_SetupProbeFolder(cstring_t path, wc3Data_t *out, string_t notice, size_t size) {
    PATHSTR dir;
    struct stat st;

    snprintf(dir, sizeof(dir), "%s", path);
    /* A dropped War3.mpq (or any file in the folder) stands for its folder. A folder stands only for itself: before,
     * any path fell back to its parent, so Maps dropped from inside an install was taken as the install. */
    if (!WC3Data_Probe(dir, out) && !out->reforged && !stat(dir, &st) && !S_ISDIR(st.st_mode)) {
        string_t slash = strrchr(dir, '/');
#ifdef _WIN32
        string_t back = strrchr(dir, '\\');
        if (!slash || (back && back > slash)) slash = back;
#endif
        if (slash) {
            *slash = '\0';
            WC3Data_Probe(dir, out);
        }
    }
    if (out->roc) return true;
    if (out->reforged)
        snprintf(notice, size, "That is Warcraft III: Reforged, but its data is missing or from another version than "
                               "3.0.1. In Battle.net, choose Scan and Repair, then choose the folder again.");
    else if (out->problem[0]) /* too old or damaged: say that, not that War3.mpq is missing */
        snprintf(notice, size, "%s", out->problem);
    else
        snprintf(notice, size, "There is no War3.mpq in %s. Choose the folder that contains War3.mpq, usually "
                               "\"Warcraft III\" or \"Warcraft III (Legacy)\".", path);
    return false;
}

/* A folder chosen in the chooser: take it, or explain exactly what is wrong with it. */
void CL_SetupUseFolder(cstring_t path) {
    wc3Data_t data;
    if (CL_SetupProbeFolder(path, &data, setup.notice, sizeof(setup.notice))) {
        setup.chosen = data;
        setup.done = SETUP_CHOSEN;
        return;
    }
    setup.notice_error = true;
}

/* B, Escape and the last button: back to the launcher page, or Quit when there is no install to go back to. */
static void CL_SetupBack(void) {
    if (setup.can_back) setup.active = false;
    else setup.done = SETUP_QUIT;
}

#ifdef _WIN32
/* The system's picker for a Warcraft III folder (the launcher) or a map file (the editor's Open map file). */
bool CL_PickPath(clPick_t pick, string_t out, size_t out_size) {
    static wchar_t const *const titles[PICK_COUNT] = {
        [PICK_FOLDER] = L"Choose your Warcraft III folder (the one with War3.mpq)",
        [PICK_MAP] = L"Choose a map file (.w3m or .w3x)",
        [PICK_DEST] = L"Choose where to copy Warcraft III",
    };
    /* A named array: a compound literal's comma split the SetFileTypes macro's arguments in MinGW's shobjidl.h. */
    static COMDLG_FILTERSPEC const map_types[] = { { L"Maps", L"*.w3m;*.w3x" } };
    IFileOpenDialog *dialog = NULL;
    IShellItem *item = NULL;
    PWSTR wide = NULL;
    DWORD options = 0;
    bool ok = false;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)&dialog))) {
        IFileOpenDialog_GetOptions(dialog, &options);
        IFileOpenDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | (pick != PICK_MAP ? FOS_PICKFOLDERS : 0));
        if (pick == PICK_MAP) IFileOpenDialog_SetFileTypes(dialog, 1, map_types);
        IFileOpenDialog_SetTitle(dialog, titles[pick]);
        if (SUCCEEDED(IFileOpenDialog_Show(dialog, NULL)) && SUCCEEDED(IFileOpenDialog_GetResult(dialog, &item)) &&
            SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &wide))) {
            ok = WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)out_size, NULL, NULL) > 0;
            CoTaskMemFree(wide);
        }
        if (item) IShellItem_Release(item);
        IFileOpenDialog_Release(dialog);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return ok;
}

bool CL_SetupGameMode(void) { return false; }
#else
/* Desktop Linux and macOS: whichever picker the desktop ships (portal-backed zenity/kdialog on most), for a Warcraft
 * III folder (the launcher) or a map file (the editor's Open map file); each list ends in NULL. */
bool CL_PickPath(clPick_t pick, string_t out, size_t out_size) {
    static cstring_t const pickers[PICK_COUNT][4] = {
        [PICK_FOLDER] = {
#ifdef __APPLE__
            "osascript -e 'POSIX path of (choose folder with prompt \"Choose your Warcraft III folder (the one with War3.mpq)\")' 2>/dev/null",
#endif
            "kdialog --title 'Choose your Warcraft III folder (the one with War3.mpq)' --getexistingdirectory \"$HOME\" 2>/dev/null",
            "zenity --file-selection --directory --title='Choose your Warcraft III folder (the one with War3.mpq)' 2>/dev/null",
        },
        [PICK_MAP] = {
#ifdef __APPLE__
            "osascript -e 'POSIX path of (choose file with prompt \"Choose a map file (.w3m or .w3x)\" of type {\"w3m\", \"w3x\"})' 2>/dev/null",
#endif
            "kdialog --title 'Choose a map file (.w3m or .w3x)' --getopenfilename \"$HOME\" '*.w3m *.w3x *.W3M *.W3X|Maps' 2>/dev/null",
            "zenity --file-selection --title='Choose a map file (.w3m or .w3x)' --file-filter='Maps | *.w3m *.w3x *.W3M *.W3X' 2>/dev/null",
        },
        [PICK_DEST] = {
#ifdef __APPLE__
            "osascript -e 'POSIX path of (choose folder with prompt \"Choose where to copy Warcraft III\")' 2>/dev/null",
#endif
            "kdialog --title 'Choose where to copy Warcraft III' --getexistingdirectory \"$HOME\" 2>/dev/null",
            "zenity --file-selection --directory --title='Choose where to copy Warcraft III' 2>/dev/null",
        },
    };
    for (cstring_t const *picker = pickers[pick]; *picker; picker++) {
        char probe[64];
        FILE *pipe;
        size_t length;
        snprintf(probe, sizeof(probe), "command -v %.*s >/dev/null 2>&1", (int)strcspn(*picker, " "), *picker);
        if (system(probe) != 0) continue;
        if (!(pipe = popen(*picker, "r"))) continue;
        out[0] = '\0';
        if (!fgets(out, (int)out_size, pipe)) out[0] = '\0';
        pclose(pipe);
        length = strcspn(out, "\r\n");
        out[length] = '\0';
        while (length > 1 && out[length - 1] == '/') out[--length] = '\0';
        return out[0] != '\0';
    }
    /* No system picker installed: the game's own browser does a folder's job; the editor says so for a map's */
    if (pick != PICK_MAP) CL_BrowseFor(pick == PICK_DEST);
    else fprintf(stderr, "editor: no file picker (kdialog or zenity) is installed; drop the map onto the window\n");
    return false;
}

/* Game Mode (gamescope) gets the game's own browser: a system dialog there is unusable without a keyboard. It also
 * keeps the launcher's Editor button hidden: the editor wants the mouse and keyboard of Desktop Mode. */
bool CL_SetupGameMode(void) {
    cstring_t desktop = getenv("XDG_CURRENT_DESKTOP");
    return (desktop && strstr(desktop, "gamescope")) || getenv("SteamGamepadUI") || getenv("GAMESCOPE_WAYLAND_DISPLAY");
}
#endif


/* ------------------------------------------------------------------------------------------------ folder browser */
/* A folder browser drawn by the game itself: Steam Deck Game Mode has no usable system picker, and some desktops
 * have none. Controller first, no typing: A opens a folder, B goes up, Y uses the folder shown, X closes. */

#ifndef _WIN32
#include <dirent.h>

#define BROWSE_MAX 256
#define BROWSE_ROWS 16 /* most rows ever shown; the list fits what the window leaves */
enum { BROWSE_USE, BROWSE_HOME, BROWSE_MEDIA, BROWSE_CLOSE, NUM_BROWSE_BUTTONS };
static cstring_t const browse_labels[NUM_BROWSE_BUTTONS] = { "Use This Folder", "Home", "SD Card / USB", "Back" };

static struct {
    bool active;
    PATHSTR dir;
    char names[BROWSE_MAX][96];
    bool war3[BROWSE_MAX];
    cstring_t bad[BROWSE_MAX]; /* the red tag of a folder that holds Warcraft III but cannot play, or NULL */
    uint32_t count;
    int focus;   /* 0: "up one folder", 1..count: folders, count+1+n: button n */
    int scroll;
    bool here_ok;
    bool dest;   /* choosing where a copy goes (the copy view's Change Folder): any folder will do */
    int visible; /* rows that fit, set when drawn */
    int hover;   /* hovered row (0..visible-1) or button (visible+b); -1: none */
    rect_t dialog, rows[BROWSE_ROWS], buttons[NUM_BROWSE_BUTTONS];
} browse;

static int CL_BrowseCompare(void const *a, void const *b) {
    return strcasecmp((char const *)a, (char const *)b);
}

static void CL_BrowseOpen(cstring_t dir) {
    DIR *d = opendir(dir && *dir ? dir : "/");
    struct dirent *entry;
    wc3Data_t probe;

    snprintf(browse.dir, sizeof(browse.dir), "%s", dir && *dir ? dir : "/");
    browse.count = 0;
    while (d && (entry = readdir(d)) && browse.count < BROWSE_MAX) {
        char full[MAX_PATHLEN + 128];
        size_t const length = strlen(entry->d_name);
        struct stat st;
        if (entry->d_name[0] == '.' || length >= sizeof(browse.names[0])) continue;
        if (snprintf(full, sizeof(full), "%s/%s", strcmp(browse.dir, "/") ? browse.dir : "", entry->d_name) >=
            (int)sizeof(full))
            continue;
        if (stat(full, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        memcpy(browse.names[browse.count++], entry->d_name, length + 1);
    }
    if (d) closedir(d);
    qsort(browse.names, browse.count, sizeof(browse.names[0]), CL_BrowseCompare);
    for (uint32_t i = 0; i < browse.count; i++) {
        char full[MAX_PATHLEN + 128];
        if (snprintf(full, sizeof(full), "%s/%s", strcmp(browse.dir, "/") ? browse.dir : "", browse.names[i]) >=
            (int)sizeof(full))
            full[0] = '\0';
        browse.war3[i] = full[0] && WC3Data_Probe(full, &probe);
        browse.bad[i] = !full[0] || browse.war3[i] ? NULL : probe.reforged ? "Reforged: not 3.0.1"
                      : probe.too_old ? "Too old: cannot play" : NULL;
    }
    browse.here_ok = WC3Data_Probe(browse.dir, &probe) || browse.dest;
    browse.focus = browse.here_ok && !browse.dest ? (int)browse.count + 1 + BROWSE_USE : (browse.count ? 1 : 0);
    browse.scroll = 0;
    browse.hover = -1;
    browse.active = true;
}

/* The browser from the home folder, for an install to play or for where a copy goes. */
static void CL_BrowseFor(bool dest) {
    browse.dest = dest;
    CL_BrowseOpen(getenv("HOME"));
}

static void CL_BrowseUp(void) {
    PATHSTR parent;
    string_t slash;
    snprintf(parent, sizeof(parent), "%s", browse.dir);
    slash = strrchr(parent, '/');
    if (!slash || slash == parent) snprintf(parent, sizeof(parent), "/");
    else *slash = '\0';
    CL_BrowseOpen(parent);
}

static void CL_BrowseActivate(int target) {
    int const buttons = (int)browse.count + 1;
    if (target == 0) {
        CL_BrowseUp();
    } else if (target <= (int)browse.count) {
        char next[MAX_PATHLEN + 128];
        if (snprintf(next, sizeof(next), "%s/%s", strcmp(browse.dir, "/") ? browse.dir : "",
                     browse.names[target - 1]) < MAX_PATHLEN)
            CL_BrowseOpen(next);
    } else switch (target - buttons) {
    case BROWSE_USE:
        if (browse.here_ok) {
            browse.active = false;
            if (browse.dest) CL_ShareSetDest(browse.dir);
            else CL_SetupUseFolder(browse.dir);
        }
        break;
    case BROWSE_HOME:
        CL_BrowseOpen(getenv("HOME"));
        break;
    case BROWSE_MEDIA: {
        /* /run/media/<user> holds the SD card and USB drives on SteamOS and most desktops. */
        char media[MAX_PATHLEN];
        cstring_t user = getenv("USER");
        snprintf(media, sizeof(media), "/run/media/%s", user ? user : "");
        CL_BrowseOpen(user && *user ? media : "/run/media");
        break;
    }
    case BROWSE_CLOSE:
        browse.active = false;
        break;
    }
}

static void CL_BrowseMove(int dx, int dy) {
    int const buttons = (int)browse.count + 1, total = buttons + NUM_BROWSE_BUTTONS;
    if (dy) {
        if (browse.focus >= buttons) {
            if (dy < 0) browse.focus = buttons - 1;
        } else if (dy > 0 && browse.focus == buttons - 1) {
            browse.focus = buttons + BROWSE_USE;
        } else {
            browse.focus = MAX(0, MIN(buttons - 1, browse.focus + dy));
        }
    }
    if (dx) {
        if (browse.focus < buttons) browse.focus = buttons + (dx > 0 ? BROWSE_HOME : BROWSE_USE);
        else browse.focus = buttons + (browse.focus - buttons + dx + NUM_BROWSE_BUTTONS) % NUM_BROWSE_BUTTONS;
    }
    browse.focus = MAX(0, MIN(total - 1, browse.focus));
}

static bool CL_BrowseDraw(float W) {
    int const buttons = (int)browse.count + 1;
    float const pad = 0.035f, row_h = 0.029f, bh = 0.031f;
    rect_t dialog, box;
    float y, by;
    char shown[MAX_PATHLEN];

    if (!browse.active) return false;
    dialog = browse.dialog = CL_SetupDialog(&(setupDialog_t){
                                            browse.dest ? "Copy Warcraft III To" : "Choose Warcraft III Folder",
                                            CL_SetupFit(look.small, browse.dir, 0.58f, shown, sizeof(shown)),
                                            browse.here_ok && !browse.dest ? SETUP_YELLOW : SETUP_GREY }, &y);
    by = dialog.y + dialog.h - pad - bh;
    box = (rect_t){ dialog.x + pad, y, dialog.w - 2 * pad, by - 0.04f - y };
    CL_SetupPanel(&box, PANEL_BOX);
    browse.visible = MAX(1, MIN(BROWSE_ROWS, (int)((box.h - 0.02f) / row_h)));
    if (browse.focus < buttons) { /* keep the focused folder in view */
        if (browse.focus < browse.scroll) browse.scroll = browse.focus;
        if (browse.focus >= browse.scroll + browse.visible) browse.scroll = browse.focus - browse.visible + 1;
    }
    for (int i = 0; i < BROWSE_ROWS; i++) {
        int const item = browse.scroll + i;
        rect_t const rect = { box.x + 0.008f, box.y + 0.01f + i * row_h, box.w - 0.016f, row_h - 0.002f };
        bool const war3 = item > 0 && browse.war3[item - 1];
        cstring_t const bad = item > 0 ? browse.bad[item - 1] : NULL;
        if (i >= browse.visible || item > (int)browse.count) {
            browse.rows[i] = (rect_t){ 0 };
            continue;
        }
        browse.rows[i] = rect;
        if (browse.hover == i) CL_SetupHighlight(&rect, false);
        if (browse.focus == item) CL_SetupHighlight(&rect, true);
        CL_SetupText(&(setupText_t){ look.body, item == 0 ? "..  (up one folder)" : browse.names[item - 1],
                                     rect.x + 0.012f, rect.y + 0.006f, rect.w - 0.16f,
                                     war3 ? SETUP_YELLOW : SETUP_WHITE, FONT_JUSTIFYLEFT });
        if (war3 || bad)
            CL_SetupText(&(setupText_t){ look.small, war3 ? "Warcraft III" : bad, rect.x,
                                         rect.y + 0.007f, rect.w - 0.012f, war3 ? SETUP_YELLOW : SETUP_RED,
                                         FONT_JUSTIFYRIGHT });
    }
    CL_SetupText(&(setupText_t){ look.small, browse.dest     ? "Open the folder to copy into, then choose Copy Here: the "
                                                               "files go into a Warcraft III folder in it."
                                             : browse.here_ok ? "Warcraft III is in this folder: choose Use This Folder "
                                                               "to play it."
                                                             : "Open the folder that contains War3.mpq. Folders that "
                                                               "have it are marked Warcraft III.",
                                 box.x, box.y + box.h + 0.009f, box.w,
                                 browse.here_ok && !browse.dest ? SETUP_YELLOW : SETUP_GREY, FONT_JUSTIFYLEFT });
    {
        float const gap = 0.008f, bw = (box.w - gap * (NUM_BROWSE_BUTTONS - 1)) / NUM_BROWSE_BUTTONS;
        for (int b = 0; b < NUM_BROWSE_BUTTONS; b++) {
            rect_t const rect = { box.x + b * (bw + gap), by, bw, bh };
            browse.buttons[b] = rect;
            CL_SetupButton(&rect, b == BROWSE_USE && browse.dest ? "Copy Here" : browse_labels[b],
                           (b != BROWSE_USE || browse.here_ok ? SB_ON : 0) |
                                                    (b == BROWSE_USE ? SB_ACCENT : 0) |
                                                    (browse.focus == buttons + b ? SB_FOCUS : 0) |
                                                    (browse.hover == browse.visible + b ? SB_HOVER : 0));
        }
    }
    return true;
}

static int CL_BrowseHit(float x, float y) {
    for (int i = 0; i < browse.visible; i++)
        if (browse.rows[i].w > 0 && CL_SetupInside(&browse.rows[i], x, y)) return i;
    for (int b = 0; b < NUM_BROWSE_BUTTONS; b++)
        if (CL_SetupInside(&browse.buttons[b], x, y)) return browse.visible + b;
    return -1;
}

static bool CL_BrowseEvent(SDL_Event const *event) {
    int const buttons = (int)browse.count + 1;
    if (!browse.active) return false;
    switch (event->type) {
    case SDL_MOUSEMOTION:
        browse.hover = CL_BrowseHit(event->motion.x * look.px, event->motion.y * look.px);
        return true;
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_UP: CL_BrowseMove(0, -1); break;
        case SDLK_DOWN: CL_BrowseMove(0, 1); break;
        case SDLK_LEFT: CL_BrowseMove(-1, 0); break;
        case SDLK_RIGHT: CL_BrowseMove(1, 0); break;
        case SDLK_TAB: CL_BrowseMove(event->key.keysym.mod & KMOD_SHIFT ? -1 : 1, 0); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: CL_BrowseActivate(browse.focus); break;
        case SDLK_BACKSPACE: CL_BrowseUp(); break;
        case SDLK_ESCAPE: browse.active = false; break;
        default: break;
        }
        return true;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: CL_BrowseMove(0, -1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: CL_BrowseMove(0, 1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: CL_BrowseMove(-1, 0); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: CL_BrowseMove(1, 0); break;
        case SDL_CONTROLLER_BUTTON_A: CL_BrowseActivate(browse.focus); break;
        case SDL_CONTROLLER_BUTTON_B: CL_BrowseUp(); break;
        case SDL_CONTROLLER_BUTTON_Y: CL_BrowseActivate(buttons + BROWSE_USE); break;
        case SDL_CONTROLLER_BUTTON_X: browse.active = false; break;
        default: break;
        }
        return true;
    case SDL_MOUSEWHEEL:
        /* The wheel moves the selection; the list follows it. */
        browse.focus = MAX(0, MIN(buttons - 1, MIN(browse.focus, buttons - 1) - event->wheel.y));
        return true;
    case SDL_MOUSEBUTTONDOWN: {
        if (event->button.button != SDL_BUTTON_LEFT) return true;
        float const x = event->button.x * look.px, y = event->button.y * look.px;
        if (y >= SETUP_PX(40) && !CL_SetupInside(&browse.dialog, x, y)) { browse.active = false; return true; }
        int const hit = CL_BrowseHit(x, y);
        if (hit >= 0 && hit < browse.visible) CL_BrowseActivate(browse.scroll + hit);
        else if (hit >= browse.visible) CL_BrowseActivate(buttons + (hit - browse.visible));
        return true;
    }
    default:
        return false;
    }
}
#endif

static void CL_SetupActivate(int target) {
    int const rows = CL_SetupRows();
    PATHSTR picked;

    if (target >= 0 && target < rows) {
        setup.row = target;
        if (CL_SetupPeer(target)) CL_ShareCopyOpen(CL_SetupPeer(target));
        else CL_SetupUseFolder(setup.found[target].path); /* explains a Reforged folder */
        return;
    }
    switch (target - rows) {
    case BUTTON_PLAY:
        if (CL_SetupPeer(setup.row)) CL_ShareCopyOpen(CL_SetupPeer(setup.row));
        else if (CL_SetupCanPlay()) CL_SetupUseFolder(setup.found[setup.row].path);
        break;
    case BUTTON_BROWSE:
#ifndef _WIN32
        if (CL_SetupGameMode()) {
            CL_BrowseFor(false);
            break;
        }
#endif
        if (CL_PickPath(PICK_FOLDER, picked, sizeof(picked))) CL_SetupUseFolder(picked);
        break;
    case BUTTON_RESCAN:
        CL_SetupScan();
        CL_SetupNotice(false, setup.count ? "Search finished." : "Still nothing found. Choose the folder yourself, "
                                                                  "or drop it onto this window.");
        break;
    case BUTTON_QUIT:
        CL_SetupBack();
        break;
    case BUTTON_UPDATE:
        if (setup.update) CL_LauncherUpdateAction();
        break;
    }
}

/* The copy view's Change Folder: Game Mode gets the game's browser, as Choose Folder does. */
void CL_SetupPickDest(void) {
    PATHSTR picked;
#ifndef _WIN32
    if (CL_SetupGameMode()) {
        CL_BrowseFor(true);
        return;
    }
#endif
    if (CL_PickPath(PICK_DEST, picked, sizeof(picked))) CL_ShareSetDest(picked);
}

/* launcher_rescan: Search Again, as if pressed. */
void CL_SetupRescan(void) {
    if (setup.active) CL_SetupActivate(CL_SetupRows() + BUTTON_RESCAN);
}

/* Rows top to bottom, then the buttons' row; the update's button, while there, sits above them all: up from the first
 * row (from the buttons when nothing was found) reaches it, down leaves it, sideways stays on it. */
static void CL_SetupMove(int dx, int dy) {
    int const rows = CL_SetupRows(), total = rows + NUM_BUTTONS, update = rows + BUTTON_UPDATE;
    bool const top = rows ? setup.focus == 0 : setup.focus >= rows;
    if (setup.focus == update) setup.focus = dy > 0 ? CL_SetupBelowUpdate() : update;
    else if (dy < 0 && setup.update && top) setup.focus = update;
    else {
        if (dy) {
            if (setup.focus < rows) setup.focus = setup.focus + dy < 0 ? 0 : setup.focus + dy;
            else if (dy < 0 && rows) setup.focus = rows - 1;
            if (setup.focus >= rows && dy > 0) setup.focus = rows + BUTTON_PLAY;
        }
        if (dx) {
            if (setup.focus < rows) setup.focus = rows + (dx > 0 ? BUTTON_BROWSE : BUTTON_PLAY);
            else setup.focus = rows + (setup.focus - rows + dx + NUM_BUTTONS) % NUM_BUTTONS;
        }
        setup.focus = MAX(0, MIN(total - 1, setup.focus));
    }
    if (setup.focus < rows) setup.row = setup.focus;
}

static int CL_SetupHit(float x, float y) {
    if (setup.update && CL_SetupInside(&setup.update_rect, x, y)) return CL_SetupRows() + BUTTON_UPDATE;
    for (int i = 0; i < CL_SetupRows(); i++)
        if (CL_SetupInside(&setup.row_rects[i], x, y)) return i;
    for (int b = 0; b < NUM_BUTTONS; b++)
        if (CL_SetupInside(&setup.button_rects[b], x, y)) return CL_SetupRows() + b;
    return -1;
}

/* True when the pointer is over an enabled row or button in the open chooser or folder browser. */
bool CL_SetupHovering(void) {
    if (!setup.active) return false;
#ifndef _WIN32
    if (browse.active)
        return browse.hover >= 0 && (browse.hover != browse.visible + BROWSE_USE || browse.here_ok);
#endif
    if (CL_ShareHovering()) return true;
    return setup.hover >= 0 && (setup.hover != CL_SetupRows() + BUTTON_PLAY || CL_SetupCanPlay());
}

void CL_SetupClearHover(void) {
    setup.hover = -1;
    CL_ShareClearHover();
#ifndef _WIN32
    browse.hover = -1;
#endif
}

/* The chooser's share of the window's events while it is open; false when it is closed. The launcher handles
 * quitting, drops and new controllers for both pages. */
bool CL_SetupEvent(SDL_Event const *event) {
    if (!setup.active) return false;
#ifndef _WIN32
    if (CL_BrowseEvent(event)) return true;
#endif
    if (CL_ShareCopyEvent(event)) return true;
    switch (event->type) {
    case SDL_MOUSEMOTION:
        setup.hover = CL_SetupHit(event->motion.x * look.px, event->motion.y * look.px);
        break;
    case SDL_MOUSEWHEEL: /* along the list; the update's button above it is for the pointer, keys and the D-pad */
        if (CL_SetupRows() > 0 && (event->wheel.y <= 0 || setup.focus > 0)) CL_SetupMove(0, -event->wheel.y);
        break;
    case SDL_MOUSEBUTTONDOWN:
        if (event->button.button == SDL_BUTTON_LEFT) {
            float const x = event->button.x * look.px, y = event->button.y * look.px;
            int const hit = CL_SetupHit(x, y);
            if (hit >= 0) setup.focus = hit, CL_SetupActivate(hit);
            else if (setup.can_back && y >= SETUP_PX(40) && !CL_SetupInside(&setup.dialog, x, y)) CL_SetupBack();
        }
        break;
    case SDL_KEYDOWN:
        switch (event->key.keysym.sym) {
        case SDLK_UP: CL_SetupMove(0, -1); break;
        case SDLK_DOWN: CL_SetupMove(0, 1); break;
        case SDLK_LEFT: CL_SetupMove(-1, 0); break;
        case SDLK_RIGHT: CL_SetupMove(1, 0); break;
        case SDLK_TAB: CL_SetupMove(event->key.keysym.mod & KMOD_SHIFT ? -1 : 1, 0); break;
        case SDLK_F5: /* refresh what the chooser shows: the installs, and the update as the page's F5 does */
            CL_SetupRescan();
            if (!event->key.repeat) CL_LauncherCheckNow();
            break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: CL_SetupActivate(setup.focus); break;
        case SDLK_ESCAPE: CL_SetupBack(); break;
        default: break;
        }
        break;
    case SDL_CONTROLLERBUTTONDOWN:
        switch (event->cbutton.button) {
        case SDL_CONTROLLER_BUTTON_DPAD_UP: CL_SetupMove(0, -1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: CL_SetupMove(0, 1); break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT: CL_SetupMove(-1, 0); break;
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: CL_SetupMove(1, 0); break;
        case SDL_CONTROLLER_BUTTON_A: CL_SetupActivate(setup.focus); break;
        case SDL_CONTROLLER_BUTTON_X: CL_SetupActivate(CL_SetupRows() + BUTTON_BROWSE); break;
        case SDL_CONTROLLER_BUTTON_Y: CL_SetupActivate(CL_SetupRows() + BUTTON_RESCAN); break;
        case SDL_CONTROLLER_BUTTON_B: CL_SetupBack(); break;
        default: break;
        }
        break;
    default:
        break;
    }
    return true;
}
