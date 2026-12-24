/*
 * cl_replay_bar.c — the replay viewer's controls (docs/architecture/replays.md).
 *
 * A bar below the HUD's top bar: pause, jump back and ahead CL_REPLAY_BACK_MSEC, speed 0.5x to 8x, the time, a seek
 * bar, the player watched and their fog or full vision. Keys do the same. Watching is read-only: every other input is
 * taken here, so no click or key reaches the HUD, the world or the camera; the console still opens.
 */
#include <SDL2/SDL.h>

#include "client.h"
#include "cl_replay.h"

#define CL_REPLAY_BAR_ROWS 400   // window pixels per scale step of the bar's 8-pixel system font
#define CL_REPLAY_BAR_TOP 0.05f // fraction of the window height; below the HUD's top bar, above no HUD frame

/* What a part of the bar does when clicked. */
typedef enum {
    BAR_PAUSE,
    BAR_BACK,
    BAR_AHEAD,
    BAR_SLOWER,
    BAR_SPEED,
    BAR_FASTER,
    BAR_TIME,
    BAR_SEEK,
    BAR_PLAYER,
    BAR_VISION,
    BAR_NUM_ITEMS
} barItem_t;

/* The bar laid out for the window, in window pixels; built for each draw and click. */
typedef struct {
    rect_t rect, item[BAR_NUM_ITEMS];
    UINAME label[BAR_NUM_ITEMS];  /* the player's name is the longest */
    float scale, glyph;
} barLayout_t;

static struct {
    bool dragging;  /* the seek bar is held: the time under the mouse is shown, the seek happens on release */
    float drag_x;
} bar;

static void CL_ReplayFormatTime(string_t out, uint32_t size, uint32_t msec) {
    snprintf(out, size, "%u:%02u", msec / 60000, msec / 1000 % 60);
}

/* Lay the bar out left to right: buttons sized to their labels, the seek bar taking what the others leave. */
static void CL_ReplayBarLayout(barLayout_t *lay) {
    size2_t const win = re.GetWindowSize();
    replayHeader_t const *hdr = &cl_replay.rp.header;
    uint32_t const speed = cl_replay_speeds[cl_replay.speed];
    char now[16], end[16];
    float x, right;
    lay->scale = MAX(1.0f, floorf(win.height / (float)CL_REPLAY_BAR_ROWS));
    lay->glyph = 8.0f * lay->scale;
    lay->rect = (rect_t){ 0, floorf(win.height * CL_REPLAY_BAR_TOP), win.width, 2.5f * lay->glyph };
    CL_ReplayFormatTime(now, sizeof(now), cl_replay.time - hdr->start);
    CL_ReplayFormatTime(end, sizeof(end), hdr->duration);
    snprintf(lay->label[BAR_PAUSE], sizeof(*lay->label), "%s", cl_replay.paused ? "Play" : "Pause");
    snprintf(lay->label[BAR_BACK], sizeof(*lay->label), "<<");
    snprintf(lay->label[BAR_AHEAD], sizeof(*lay->label), ">>");
    snprintf(lay->label[BAR_SLOWER], sizeof(*lay->label), "-");
    snprintf(lay->label[BAR_SPEED], sizeof(*lay->label), speed % 2 ? "%u.5x" : "%ux", speed / 2);
    snprintf(lay->label[BAR_FASTER], sizeof(*lay->label), "+");
    snprintf(lay->label[BAR_TIME], sizeof(*lay->label), "%s / %s", now, end);
    lay->label[BAR_SEEK][0] = '\0';
    if (*hdr->perspectives[cl_replay.perspective].name)
        snprintf(lay->label[BAR_PLAYER], sizeof(*lay->label), "%s", hdr->perspectives[cl_replay.perspective].name);
    else
        snprintf(lay->label[BAR_PLAYER], sizeof(*lay->label), "Player %u", hdr->perspectives[cl_replay.perspective].player + 1);
    snprintf(lay->label[BAR_VISION], sizeof(*lay->label), "%s", cl_replay.view == REPLAY_VIEW_FULL ? "Full vision" : "Their fog");
    x = lay->glyph, right = win.width - lay->glyph;
    FOR_LOOP(i, BAR_NUM_ITEMS) {
        float const w = (strlen(lay->label[i]) + 2) * lay->glyph;
        if (i >= BAR_PLAYER) continue;
        lay->item[i] = (rect_t){ x, lay->rect.y + lay->glyph * 0.25f, w, lay->glyph * 2.0f };
        x += w + lay->glyph * 0.5f;
    }
    for (int i = BAR_NUM_ITEMS - 1; i >= BAR_PLAYER; i--) {
        float const w = (strlen(lay->label[i]) + 2) * lay->glyph;
        right -= w;
        lay->item[i] = (rect_t){ right, lay->rect.y + lay->glyph * 0.25f, w, lay->glyph * 2.0f };
        right -= lay->glyph * 0.5f;
    }
    lay->item[BAR_SEEK].w = MAX(lay->glyph, right - lay->item[BAR_SEEK].x);
}

static bool CL_ReplayInside(rect_t const *r, float x, float y) {
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* Game time under a window x on the seek bar. */
static uint32_t CL_ReplayTimeAt(barLayout_t const *lay, float x) {
    rect_t const *r = &lay->item[BAR_SEEK];
    float const t = MAX(0.0f, MIN(1.0f, (x - r->x) / r->w));
    return cl_replay.rp.header.start + (uint32_t)(t * cl_replay.rp.header.duration);
}

/* Watch the next player who has joined by now, after the last one the first again. */
static void CL_ReplayNextPlayer(void) {
    uint32_t const count = cl_replay.rp.header.num_perspectives;
    for (uint32_t i = 1; i < count; i++)
        if (CL_ReplaySetView((cl_replay.perspective + i) % count, cl_replay.view)) return;
}

static void CL_ReplayAction(barItem_t item) {
    switch (item) {
    case BAR_PAUSE: Cmd_ExecuteString("replay_pause"); break;
    case BAR_BACK: CL_ReplaySeek(cl_replay.time - MIN(cl_replay.time, CL_REPLAY_BACK_MSEC)); break;
    case BAR_AHEAD: CL_ReplaySeek(cl_replay.time + CL_REPLAY_BACK_MSEC); break;
    case BAR_SLOWER: Cmd_ExecuteString("replay_speed -1"); break;
    case BAR_FASTER: Cmd_ExecuteString("replay_speed 1"); break;
    case BAR_PLAYER: CL_ReplayNextPlayer(); break;
    case BAR_VISION:
        CL_ReplaySetView(cl_replay.perspective, cl_replay.view == REPLAY_VIEW_FULL ? REPLAY_VIEW_FOG : REPLAY_VIEW_FULL);
        break;
    default: break;
    }
}

/* The viewer's keys: Space pauses, Left and Right jump, - and + change speed, Home restarts, Tab and 1..9 pick a
 * player, V switches fog and full vision, Escape leaves. */
static void CL_ReplayKey(SDL_Keycode sym) {
    switch (sym) {
    case SDLK_SPACE: CL_ReplayAction(BAR_PAUSE); break;
    case SDLK_LEFT: CL_ReplayAction(BAR_BACK); break;
    case SDLK_RIGHT: CL_ReplayAction(BAR_AHEAD); break;
    case SDLK_MINUS: case SDLK_KP_MINUS: CL_ReplayAction(BAR_SLOWER); break;
    case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS: CL_ReplayAction(BAR_FASTER); break;
    case SDLK_HOME: CL_ReplaySeek(0); break;
    case SDLK_TAB: CL_ReplayAction(BAR_PLAYER); break;
    case SDLK_v: CL_ReplayAction(BAR_VISION); break;
    case SDLK_ESCAPE: CL_Disconnect("Replay closed.", false); break;
    default:
        if (sym >= SDLK_1 && sym <= SDLK_9) CL_ReplaySetView((uint32_t)(sym - SDLK_1), cl_replay.view);
        break;
    }
}

/* A presentation the replay recorded, the score screen at its end, takes the mouse as in the game (#845): its OK
 * leaves the replay (cl_window.c). The HUD and the world under it still never see a click. */
static bool CL_ReplayWindowMouse(menuMouseEvent_t type, int x, int y, int32_t button) {
    if (!CL_WindowPresentationActive()) return false;
    CL_WindowMouseEvent(type, x, y, button);
    return true;
}

/* Take every input while a replay plays, except what opens and feeds the console and what the window needs. */
bool CL_ReplayInputEvent(union SDL_Event const *event) {
    barLayout_t lay;
    if (!cl_replay.active) return false;
    switch (event->type) {
    case SDL_KEYDOWN:
        if (cls.key_dest == key_console || event->key.keysym.sym == SDLK_BACKQUOTE) return false;
        if (cls.state == ca_active) CL_ReplayKey(event->key.keysym.sym);
        return true;
    case SDL_KEYUP: return cls.key_dest != key_console && event->key.keysym.sym != SDLK_BACKQUOTE;
    case SDL_TEXTINPUT: return cls.key_dest != key_console;
    case SDL_MOUSEMOTION:
        mouse.origin = (vec2_t){ event->motion.x, event->motion.y };
        bar.drag_x = event->motion.x;
        CL_ReplayWindowMouse(MENU_MOUSE_MOVE, event->motion.x, event->motion.y, 0);
        return true;
    case SDL_MOUSEBUTTONDOWN:
        mouse.origin = (vec2_t){ event->button.x, event->button.y };
        if (CL_ReplayWindowMouse(MENU_MOUSE_DOWN, event->button.x, event->button.y, event->button.button)) return true;
        if (event->button.button != SDL_BUTTON_LEFT || cls.state != ca_active) return true;
        CL_ReplayBarLayout(&lay);
        FOR_LOOP(i, BAR_NUM_ITEMS) {
            if (!CL_ReplayInside(&lay.item[i], event->button.x, event->button.y)) continue;
            if (i == BAR_SEEK) bar.dragging = true, bar.drag_x = event->button.x;
            else CL_ReplayAction((barItem_t)i);
        }
        return true;
    case SDL_MOUSEBUTTONUP:
        mouse.origin = (vec2_t){ event->button.x, event->button.y };
        if (!bar.dragging && CL_ReplayWindowMouse(MENU_MOUSE_UP, event->button.x, event->button.y, event->button.button))
            return true;
        if (bar.dragging && event->button.button == SDL_BUTTON_LEFT) {
            CL_ReplayBarLayout(&lay);
            bar.dragging = false;
            CL_ReplaySeek(CL_ReplayTimeAt(&lay, event->button.x));
        }
        return true;
    case SDL_MOUSEWHEEL: return true;
    default: return false;
    }
}

/* DrawFill takes UI-scene coordinates, the bar is laid out in window pixels. */
static void CL_ReplayFill(rect_t const *r, color32_t color) {
    size2_t const win = re.GetWindowSize();
    rect_t const scene = re.GetUISceneRect();
    if (!win.width || !win.height) return;
    float const sx = scene.w / win.width, sy = scene.h / win.height;
    re.DrawFill(&(rect_t){ scene.x + r->x * sx, scene.y + r->y * sy, r->w * sx, r->h * sy }, color);
}

static void CL_ReplayText(float x, float y, cstring_t text, float scale) {
    for (; *text; text++, x += 8.0f * scale) re.DrawCharScaled(x, y, (uint8_t)*text, scale);
}

#include "cl_replay_observer.inc"

void CL_ReplayDraw(void) {
    barLayout_t lay;
    color32_t const button = { 40, 40, 48, 230 }, lit = { 90, 80, 40, 240 };
    if (!cl_replay.active || cls.state != ca_active) return;
    CL_ReplayBarLayout(&lay);
    CL_ReplayFill(&lay.rect, (color32_t){ 0, 0, 0, 170 });
    FOR_LOOP(i, BAR_NUM_ITEMS) {
        rect_t const *r = &lay.item[i];
        bool const hot = CL_ReplayInside(r, mouse.origin.x, mouse.origin.y);
        if (i == BAR_SEEK) {
            uint32_t const shown = bar.dragging ? CL_ReplayTimeAt(&lay, bar.drag_x) : cl_replay.time;
            replayHeader_t const *hdr = &cl_replay.rp.header;
            float const done = hdr->duration ? (float)(shown - hdr->start) / hdr->duration : 1.0f;
            CL_ReplayFill(&(rect_t){ r->x, r->y + r->h * 0.35f, r->w, r->h * 0.3f }, button);
            CL_ReplayFill(&(rect_t){ r->x, r->y + r->h * 0.35f, r->w * MIN(1.0f, done), r->h * 0.3f }, (color32_t){ 200, 170, 60, 240 });
            continue;
        }
        if (i != BAR_TIME && i != BAR_SPEED) CL_ReplayFill(r, hot ? lit : button);
        CL_ReplayText(r->x + lay.glyph, r->y + lay.glyph * 0.5f, lay.label[i], lay.scale);
    }
    CL_ObserverDraw(&lay);
}
