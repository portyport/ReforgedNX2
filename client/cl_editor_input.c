/*
 * cl_editor_input.c - scripted input for the editor (docs/editor/scripted-control.md): console commands that queue
 * window events, which the editor receives after the frame's commands ran and before it draws, in order, exactly as
 * SDL_PollEvent hands it a user's pointer and keys. A script that com_cmdfile runs drives the real GUI this way, also
 * with a hidden window (+vid_hidden 1). Each command logs one line, takes its events in one frame and lets the script
 * go on once that frame is drawn (it inserts a wait). Window pixels and key names only: the editor module adds the
 * commands that know its map (ed_camera, ed_point, ed_stroke, ed_state). Engine code: it names no game rule.
 */
#include <limits.h>

#include "client.h"
#include "client/cl_editor.h"

#define CL_EDIN_QUEUE 256 // events one frame takes from scripts; ed_type's longest line (MAX_CMD_LINE) is 37 text
                          // events, a key combination 4: more in one frame is refused, logged
#define CL_EDIN_TEXT 31   // bytes of typed text one event carries: SDL_TextInputEvent's 32 less the NUL

/* A mouse button by the name the commands take. */
typedef struct {
    cstring_t name;
    uint8_t button; /* SDL_BUTTON_* */
} clEdButton_t;

/* A modifier by the name key combinations take (ctrl+shift+z): the left key, as a hand presses it. */
typedef struct {
    cstring_t name;
    SDL_Keycode sym;
    SDL_Scancode scan;
    uint16_t mod; /* KMOD_* */
} clEdMod_t;

typedef struct {
    cstring_t name;
    xcommand_t func;
} clEdCommand_t;

/* The scripted pointer and keyboard, and the events queued for the next frame. */
static struct {
    SDL_Event queue[CL_EDIN_QUEUE];
    uint32_t count;
    uint32_t next;    /* the next event the game's poll hands out (CL_ScriptedInputPoll) */
    int x, y;        /* the pointer in window pixels, where the last ed_move put it */
    uint32_t buttons; /* SDL_BUTTON(b) of the buttons held */
    uint16_t mods;    /* KMOD_* of the modifiers held */
    bool handing;     /* CL_EditorInputFrame hands the editor a queued event now (editorImport_t.EventScripted) */
} cl_edin;

static clEdButton_t const cl_edin_buttons[] = {
    { "left", SDL_BUTTON_LEFT },
    { "middle", SDL_BUTTON_MIDDLE },
    { "right", SDL_BUTTON_RIGHT },
};

static clEdMod_t const cl_edin_mods[] = {
    { "ctrl", SDLK_LCTRL, SDL_SCANCODE_LCTRL, KMOD_LCTRL },
    { "shift", SDLK_LSHIFT, SDL_SCANCODE_LSHIFT, KMOD_LSHIFT },
    { "alt", SDLK_LALT, SDL_SCANCODE_LALT, KMOD_LALT },
};

static void CL_EdInMove_f(void);
static void CL_EdInPress_f(void);
static void CL_EdInRelease_f(void);
static void CL_EdInClick_f(void);
static void CL_EdInDoubleClick_f(void);
static void CL_EdInWheel_f(void);
static void CL_EdInKeyDown_f(void);
static void CL_EdInKeyUp_f(void);
static void CL_EdInKey_f(void);
static void CL_EdInType_f(void);
static void CL_EdInPaste_f(void);

static clEdCommand_t const cl_edin_commands[] = {
    { "ed_move", CL_EdInMove_f },
    { "ed_press", CL_EdInPress_f },
    { "ed_release", CL_EdInRelease_f },
    { "ed_click", CL_EdInClick_f },
    { "ed_dblclick", CL_EdInDoubleClick_f },
    { "ed_wheel", CL_EdInWheel_f },
    { "ed_keydown", CL_EdInKeyDown_f },
    { "ed_keyup", CL_EdInKeyUp_f },
    { "ed_key", CL_EdInKey_f },
    { "ed_type", CL_EdInType_f },
    { "ed_paste", CL_EdInPaste_f },
};

/* Room for n more events this frame; false (logged) when a script queues more than a frame takes. */
static bool CL_EdInRoom(cstring_t cmd, uint32_t n) {
    if (cl_edin.count + n <= CL_EDIN_QUEUE) return true;
    fprintf(stderr, "editor: error: %s: %u events; this frame takes %u more\n", cmd, n, CL_EDIN_QUEUE - cl_edin.count);
    return false;
}

static void CL_EdInPush(SDL_Event e) { e.common.timestamp = SDL_GetTicks(), cl_edin.queue[cl_edin.count++] = e; }

/* A whole decimal number. */
static bool CL_EdInInt(cstring_t s, int *out) {
    char *end;
    long const v = strtol(s, &end, 10);
    return *s && !*end && v >= INT_MIN && v <= INT_MAX ? *out = (int)v, true : false;
}

/* x y from argument first on, inside the window; false (logged) otherwise. */
static bool CL_EdInPoint(cstring_t cmd, int first, int *x, int *y) {
    size2_t const win = re.GetWindowSize();
    if (!CL_EdInInt(Cmd_Argv(first), x) || !CL_EdInInt(Cmd_Argv(first + 1), y)) {
        fprintf(stderr, "editor: error: %s: %s %s is no pixel\n", cmd, Cmd_Argv(first), Cmd_Argv(first + 1));
        return false;
    }
    if (*x >= 0 && *y >= 0 && (uint32_t)*x < win.width && (uint32_t)*y < win.height) return true;
    fprintf(stderr, "editor: error: %s: pixel %d %d is off the window, %ux%u\n", cmd, *x, *y, win.width, win.height);
    return false;
}

static void CL_EdInMotion(int x, int y) {
    SDL_Event const e = { .motion = { .type = SDL_MOUSEMOTION, .state = cl_edin.buttons, .x = x, .y = y,
                                      .xrel = x - cl_edin.x, .yrel = y - cl_edin.y } };
    CL_EdInPush(e), cl_edin.x = x, cl_edin.y = y;
}

/* [button] [clicks] from argument first on: left (when absent), middle or right; 1 (when absent) or more clicks, the
 * count SDL gives a double click's second press and release. False (logged) for anything else. */
static bool CL_EdInButton(cstring_t cmd, int first, clEdButton_t const **button, int *clicks) {
    int const argc = Cmd_Argc();
    *button = &cl_edin_buttons[0], *clicks = 1;
    if (first < argc) {
        *button = NULL;
        FOR_LOOP(i, sizeof(cl_edin_buttons) / sizeof(*cl_edin_buttons))
            if (!strcmp(Cmd_Argv(first), cl_edin_buttons[i].name)) *button = &cl_edin_buttons[i];
    }
    bool const counted = first + 1 >= argc || (CL_EdInInt(Cmd_Argv(first + 1), clicks) && *clicks >= 1);
    if (*button && counted && first + 2 >= argc) return true;
    fprintf(stderr, "editor: error: usage: %s [left|middle|right] [clicks]\n", cmd);
    return false;
}

static void CL_EdInMouseButton(clEdButton_t const *b, int clicks, bool down) {
    uint32_t const mask = SDL_BUTTON(b->button);
    uint8_t const count = (uint8_t)MIN(clicks, 255);
    cl_edin.buttons = down ? cl_edin.buttons | mask : cl_edin.buttons & ~mask;
    SDL_Event const e = { .button = { .type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, .button = b->button,
                                      .state = down ? SDL_PRESSED : SDL_RELEASED, .clicks = count,
                                      .x = cl_edin.x, .y = cl_edin.y } };
    CL_EdInPush(e);
}

/* ed_move x y: the pointer to a window pixel, the buttons held as they are (a drag while one is). */
static void CL_EdInMove_f(void) {
    int x, y;
    if (Cmd_Argc() != 3) {
        fprintf(stderr, "editor: error: usage: ed_move x y (window pixels)\n");
        return;
    }
    if (!CL_EdInPoint("ed_move", 1, &x, &y) || !CL_EdInRoom("ed_move", 1)) return;
    CL_EdInMotion(x, y);
    fprintf(stderr, "editor: ed_move %d %d%s\n", x, y, cl_edin.buttons ? " (dragging)" : "");
    Cbuf_InsertText("wait");
}

static void CL_EdInPressOrRelease(cstring_t cmd, bool down) {
    clEdButton_t const *b;
    int clicks;
    if (!CL_EdInButton(cmd, 1, &b, &clicks) || !CL_EdInRoom(cmd, 1)) return;
    CL_EdInMouseButton(b, clicks, down);
    fprintf(stderr, "editor: %s %s %d at %d %d\n", cmd, b->name, clicks, cl_edin.x, cl_edin.y);
    Cbuf_InsertText("wait");
}

/* ed_press [button] [clicks], ed_release [button] [clicks]: a button down or up where the pointer is. */
static void CL_EdInPress_f(void) { CL_EdInPressOrRelease("ed_press", true); }
static void CL_EdInRelease_f(void) { CL_EdInPressOrRelease("ed_release", false); }

/* ed_click [x y] [button] [clicks]: the pointer there (where it is without x y) and the button down in one frame, up
 * in the next, as Nuklear needs a press and its release in frames of their own. */
static void CL_EdInClick_f(void) {
    clEdButton_t const *b;
    int x = cl_edin.x, y = cl_edin.y, clicks;
    char next[64];
    bool const at = Cmd_Argc() >= 3 && CL_EdInInt(Cmd_Argv(1), &x);
    if ((at && !CL_EdInPoint("ed_click", 1, &x, &y)) || !CL_EdInButton("ed_click", at ? 3 : 1, &b, &clicks) ||
        !CL_EdInRoom("ed_click", 2))
        return;
    if (at) CL_EdInMotion(x, y);
    CL_EdInMouseButton(b, clicks, true);
    fprintf(stderr, "editor: ed_click %s %d at %d %d\n", b->name, clicks, x, y);
    snprintf(next, sizeof(next), "wait\ned_release %s %d", b->name, clicks);
    Cbuf_InsertText(next);
}

/* ed_dblclick [x y] [button]: two clicks, the second's press and release with SDL's count of 2. */
static void CL_EdInDoubleClick_f(void) {
    int x = cl_edin.x, y = cl_edin.y;
    bool const at = Cmd_Argc() >= 3 && CL_EdInInt(Cmd_Argv(1), &x);
    clEdButton_t const *b;
    int clicks;
    char next[96];
    if ((at && !CL_EdInPoint("ed_dblclick", 1, &x, &y)) || !CL_EdInButton("ed_dblclick", at ? 3 : 1, &b, &clicks))
        return;
    fprintf(stderr, "editor: ed_dblclick %s at %d %d\n", b->name, x, y);
    snprintf(next, sizeof(next), "ed_click %d %d %s 1\ned_click %s 2", x, y, b->name, b->name);
    Cbuf_InsertText(next);
}

/* ed_wheel n: n notches of the vertical wheel, positive away from the user. */
static void CL_EdInWheel_f(void) {
    int n;
    if (Cmd_Argc() != 2 || !CL_EdInInt(Cmd_Argv(1), &n) || !n) {
        fprintf(stderr, "editor: error: usage: ed_wheel notches (not 0; positive away from the user)\n");
        return;
    }
    if (!CL_EdInRoom("ed_wheel", 1)) return;
    CL_EdInPush((SDL_Event){ .wheel = { .type = SDL_MOUSEWHEEL, .y = n, .direction = SDL_MOUSEWHEEL_NORMAL } });
    fprintf(stderr, "editor: ed_wheel %d at %d %d\n", n, cl_edin.x, cl_edin.y);
    Cbuf_InsertText("wait");
}

static clEdMod_t const *CL_EdInMod(cstring_t name, size_t len) {
    FOR_LOOP(i, sizeof(cl_edin_mods) / sizeof(*cl_edin_mods))
        if (len == strlen(cl_edin_mods[i].name) && !SDL_strncasecmp(name, cl_edin_mods[i].name, len))
            return &cl_edin_mods[i];
    return NULL;
}

/* A key combination, modifiers first: ctrl+shift+z, Return, F5, Page Up, or shift alone (key->sym 0); the key by
 * SDL's name for it (SDL_GetKeyName), read without the video subsystem. False (logged) for a name SDL does not know. */
static bool CL_EdInCombo(cstring_t cmd, cstring_t combo, SDL_Keysym *key, uint16_t *mods) {
    clEdMod_t const *m;
    cstring_t p = combo;
    *mods = 0, *key = (SDL_Keysym){ 0 };
    for (cstring_t plus; (plus = strchr(p, '+')) && plus > p && (m = CL_EdInMod(p, plus - p)); p = plus + 1)
        *mods |= m->mod;
    if ((m = CL_EdInMod(p, strlen(p)))) *mods |= m->mod;
    else key->sym = SDL_GetKeyFromName(p), key->scancode = SDL_GetScancodeFromName(p);
    if (m || key->sym != SDLK_UNKNOWN) return true;
    fprintf(stderr, "editor: error: %s: %s is no key (ctrl, shift, alt, then a key as SDL names it)\n", cmd, combo);
    return false;
}

static void CL_EdInKey(SDL_Keysym k, bool down) {
    if (down && k.sym == SDLK_NUMLOCKCLEAR) cl_edin.mods ^= KMOD_NUM; /* off at the start, as on a fresh X server */
    k.mod = cl_edin.mods;
    SDL_Event const e = { .key = { .type = down ? SDL_KEYDOWN : SDL_KEYUP, .state = down ? SDL_PRESSED : SDL_RELEASED,
                                   .keysym = k } };
    CL_EdInPush(e);
}

/* The combination's keys down, modifiers first, or up, modifiers last; each event carries the modifiers held then,
 * as SDL sends them, and the editor's frame sees SDL_GetModState as they left it (CL_EditorInputFrame). A modifier
 * already down gets no second event. */
static bool CL_EdInKeys(cstring_t cmd, cstring_t combo, bool down) {
    SDL_Keysym key;
    uint16_t mods;
    uint32_t const count = sizeof(cl_edin_mods) / sizeof(*cl_edin_mods);
    if (!CL_EdInCombo(cmd, combo, &key, &mods) || !CL_EdInRoom(cmd, count + 1)) return false;
    if (!down && key.sym) CL_EdInKey(key, false);
    FOR_LOOP(i, count) {
        clEdMod_t const *m = &cl_edin_mods[down ? i : count - 1 - i];
        if (!(mods & m->mod) || !(cl_edin.mods & m->mod) != down) continue; /* not in it, or already as asked */
        cl_edin.mods ^= m->mod;
        CL_EdInKey((SDL_Keysym){ .scancode = m->scan, .sym = m->sym }, down);
    }
    if (down && key.sym) CL_EdInKey(key, true);
    fprintf(stderr, "editor: %s %s\n", cmd, combo);
    return true;
}

/* ed_keydown combo, ed_keyup combo: keys held down, or let go, across later commands (shift held through a stroke). */
static void CL_EdInKeyDown_f(void) {
    if (CL_EdInKeys("ed_keydown", Cmd_ArgsFrom(1), true)) Cbuf_InsertText("wait");
}

static void CL_EdInKeyUp_f(void) {
    if (CL_EdInKeys("ed_keyup", Cmd_ArgsFrom(1), false)) Cbuf_InsertText("wait");
}

/* ed_key combo: down in one frame, up in the next (ctrl+z, Return, Escape). */
static void CL_EdInKey_f(void) {
    char next[96]; /* a combination SDL knew: three modifiers and a key name SDL_GetKeyName gives, under 64 bytes */
    cstring_t const combo = Cmd_ArgsFrom(1);
    if (!CL_EdInKeys("ed_key", combo, true)) return;
    snprintf(next, sizeof(next), "wait\ned_keyup %s", combo);
    Cbuf_InsertText(next);
}

/* ed_type text: the text typed into the focused field, as SDL_TEXTINPUT events cut at a character's start. Handed to
 * the editor directly, never through SDL_PushEvent: sdl2-compat (MSYS2's SDL2) crashed on a queued SDL_TEXTINPUT. No
 * key events come with it: ed_key presses keys. */
static void CL_EdInType_f(void) {
    cstring_t const text = Cmd_ArgsFrom(1);
    size_t const len = strlen(text);
    if (!len) {
        fprintf(stderr, "editor: error: usage: ed_type text (quoted for spaces at the ends or a ;)\n");
        return;
    }
    uint32_t n = 0;
    if (!CL_EdInRoom("ed_type", (uint32_t)(len / (CL_EDIN_TEXT - 3) + 1))) return; /* a cut drops 3 bytes at most */
    for (size_t at = 0, part; at < len; at += part, n++) {
        size_t cut = part = MIN(len - at, CL_EDIN_TEXT);
        while (cut && cut < len - at && (text[at + cut] & 0xC0) == 0x80) cut--; /* the next part starts a character */
        part = cut ? cut : part;
        SDL_Event e = { .text = { .type = SDL_TEXTINPUT } };
        memcpy(e.text.text, text + at, part);
        CL_EdInPush(e);
    }
    fprintf(stderr, "editor: ed_type %u bytes in %u events: %.40s\n", (unsigned)len, n, text);
    Cbuf_InsertText("wait");
}

/* ed_paste file: a disk file's text on the system clipboard, then Ctrl+V into the focused field: a whole war3map.j
 * into the script window in one step. On Windows SDL's clipboard turns each line feed into CR LF. */
static void CL_EdInPaste_f(void) {
    cstring_t const path = Cmd_Argv(1);
    if (Cmd_Argc() != 2) {
        fprintf(stderr, "editor: error: usage: ed_paste file (a disk path)\n");
        return;
    }
    FILE *f = fopen(path, "rb");
    long const size = f && !fseek(f, 0, SEEK_END) ? ftell(f) : -1;
    char *text = size >= 0 ? malloc((size_t)size + 1) : NULL;
    bool const read = text && !fseek(f, 0, SEEK_SET) && fread(text, 1, (size_t)size, f) == (size_t)size;
    if (f) fclose(f);
    if (read) text[size] = '\0';
    if (!read || strlen(text) != (size_t)size) {
        fprintf(stderr, "editor: error: ed_paste: %s %s\n", path, read ? "holds a NUL byte: no text" : "does not read");
    } else if (SDL_SetClipboardText(text)) {
        fprintf(stderr, "editor: error: ed_paste: the clipboard took nothing: %s\n", SDL_GetError());
    } else if (CL_EdInKeys("ed_paste", "ctrl+v", true)) {
        fprintf(stderr, "editor: ed_paste %ld bytes from %s\n", size, path);
        Cbuf_InsertText("wait\ned_keyup ctrl+v");
    }
    free(text);
}

void CL_EditorInputInit(void) {
    memset(&cl_edin, 0, sizeof(cl_edin));
    FOR_LOOP(i, sizeof(cl_edin_commands) / sizeof(*cl_edin_commands))
        if (!Cmd_Exists(cl_edin_commands[i].name)) Cmd_AddCommand(cl_edin_commands[i].name, cl_edin_commands[i].func);
}

/* The events scripts queued, to the editor in order; a key event's modifiers become SDL's, which the editor reads
 * (Shift reverses a brush) and which a hidden window's keyboard never sets. While it hands one, EventScripted says so:
 * the event is the same SDL_Event a hand makes, and the editor tells an AI request's input from the user's by it. */
void CL_EditorInputFrame(void (*event)(SDL_Event const *e)) {
    cl_edin.handing = true;
    FOR_LOOP(i, cl_edin.count) {
        SDL_Event const *e = &cl_edin.queue[i];
        if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) SDL_SetModState((SDL_Keymod)e->key.keysym.mod);
        event(e);
    }
    cl_edin.count = 0, cl_edin.handing = false;
}

bool CL_EditorEventScripted(void) { return cl_edin.handing; }

bool CL_EditorInputIdle(void) { return cl_edin.count == 0; }

/* The game's poll (cl_input.c): what scripts queued, in order, then SDL's own events. The game registers the same
 * commands under OWW_UI_TEST=1, so one input script (tools/oww_input.py) drives the game as it drives the editor.
 * Handed out directly, never through SDL_PushEvent, for ed_type's SDL_TEXTINPUT (see CL_EdInType_f). */
int CL_ScriptedInputPoll(SDL_Event *e) {
    if (cl_edin.next < cl_edin.count) {
        *e = cl_edin.queue[cl_edin.next++];
        if (e->type == SDL_KEYDOWN || e->type == SDL_KEYUP) SDL_SetModState((SDL_Keymod)e->key.keysym.mod);
        return 1;
    }
    cl_edin.next = cl_edin.count = 0;
    return SDL_PollEvent(e);
}
