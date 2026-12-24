/* Events of SDL's interface from what the console has: one controller, the touch screen, a Joy-Con 2 that slides on a
 * table, and a USB mouse and keyboard. All sampling happens in SDL_PumpEvents, on the game's thread. */
#include "nx.h"
#include <ctype.h>

#define NX_EVENTS 1024     // events that may wait; a frame makes a few dozen at most
#define NX_POLL_US 2000    // the shortest time between two samples of the devices
#define NX_JOYCON_HOLD 500 // ms a Joy-Con stays a mouse after it was last seen sliding
#define NX_TOUCHES 5

static Mutex queue_lock;
static SDL_Event queue[NX_EVENTS];
static unsigned queue_head, queue_tail;

static PadState pad;
static PadPointer joycon;
atomic_int nx_joycon_speed = 100; /* percent; 0: a Joy-Con is no mouse (client/cl_gamepad_layers.inc sets it) */
static bool ready, joycon_ready, had_focus = true, quit_told;
static u64 last_poll;
static u32 pad_buttons, joycon_until, mouse_down;
static bool keyboard_seen;
static s16 pad_axes[SDL_CONTROLLER_AXIS_MAX];
static struct { float x, y, fraction_x, fraction_y; } pointer; /* the game's window pixels */
static struct { bool down; u32 id; float x, y; } touches[NX_TOUCHES];
static u64 keys_down[4], mouse_sample;
static SDL_Keymod key_mods;

static bool controller_quiet; /* SDL_GameControllerEventState off */

/* ---- the queue ---- */

int SDL_PushEvent(SDL_Event *event) {
    bool full;
    if (event->type == SDL_MOUSEMOTION) pointer.x = event->motion.x, pointer.y = event->motion.y; /* the game's stick cursor */
    if (!event->common.timestamp) event->common.timestamp = SDL_GetTicks();
    mutexLock(&queue_lock);
    if (!(full = queue_head - queue_tail >= NX_EVENTS)) queue[queue_head++ % NX_EVENTS] = *event;
    mutexUnlock(&queue_lock);
    return full ? SDL_SetError("too many events wait") : 1;
}

static bool TakeEvent(SDL_Event *event) {
    bool found;
    mutexLock(&queue_lock);
    if ((found = queue_head != queue_tail)) {
        if (event) *event = queue[queue_tail % NX_EVENTS], queue_tail++;
    }
    mutexUnlock(&queue_lock);
    return found;
}

int SDL_PollEvent(SDL_Event *event) {
    if (TakeEvent(event)) return 1;
    SDL_PumpEvents();
    return TakeEvent(event);
}

Uint8 SDL_EventState(Uint32 type, int state) { (void)type; (void)state; return SDL_ENABLE; }
int SDL_JoystickEventState(int state) { return state == SDL_QUERY ? SDL_ENABLE : state; }
int SDL_GameControllerEventState(int state) {
    if (state != SDL_QUERY) controller_quiet = !state;
    return !controller_quiet;
}

/* ---- the controller ---- */

/* By the letters on the buttons, as SDL does for Nintendo controllers: A confirms. */
static struct { u64 nx; Uint8 sdl; } const buttons[] = {
    { HidNpadButton_A, SDL_CONTROLLER_BUTTON_A }, { HidNpadButton_B, SDL_CONTROLLER_BUTTON_B },
    { HidNpadButton_X, SDL_CONTROLLER_BUTTON_X }, { HidNpadButton_Y, SDL_CONTROLLER_BUTTON_Y },
    { HidNpadButton_Minus, SDL_CONTROLLER_BUTTON_BACK }, { HidNpadButton_Plus, SDL_CONTROLLER_BUTTON_START },
    { HidNpadButton_StickL, SDL_CONTROLLER_BUTTON_LEFTSTICK }, { HidNpadButton_StickR, SDL_CONTROLLER_BUTTON_RIGHTSTICK },
    { HidNpadButton_L, SDL_CONTROLLER_BUTTON_LEFTSHOULDER }, { HidNpadButton_R, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER },
    { HidNpadButton_Up, SDL_CONTROLLER_BUTTON_DPAD_UP }, { HidNpadButton_Down, SDL_CONTROLLER_BUTTON_DPAD_DOWN },
    { HidNpadButton_Left, SDL_CONTROLLER_BUTTON_DPAD_LEFT }, { HidNpadButton_Right, SDL_CONTROLLER_BUTTON_DPAD_RIGHT },
};

static void SetAxis(int axis, int value) {
    value = SDL_max(-32767, SDL_min(32767, value));
    if (pad_axes[axis] == value) return;
    pad_axes[axis] = (s16)value;
    SDL_PushEvent(&(SDL_Event){ .caxis = { .type = SDL_CONTROLLERAXISMOTION, .axis = (Uint8)axis, .value = (Sint16)value } });
}

static void SendPad(u64 held, HidAnalogStickState left, HidAnalogStickState right) {
    for (size_t i = 0; i < SDL_arraysize(buttons); i++) {
        u32 const bit = 1u << i;
        bool const down = held & buttons[i].nx;
        if (down == !!(pad_buttons & bit)) continue;
        pad_buttons ^= bit;
        SDL_PushEvent(&(SDL_Event){ .cbutton = { .type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP,
                                                 .button = buttons[i].sdl, .state = down ? SDL_PRESSED : SDL_RELEASED } });
    }
    SetAxis(SDL_CONTROLLER_AXIS_LEFTX, left.x), SetAxis(SDL_CONTROLLER_AXIS_LEFTY, -left.y);
    SetAxis(SDL_CONTROLLER_AXIS_RIGHTX, right.x), SetAxis(SDL_CONTROLLER_AXIS_RIGHTY, -right.y);
    SetAxis(SDL_CONTROLLER_AXIS_TRIGGERLEFT, held & HidNpadButton_ZL ? 32767 : 0);
    SetAxis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, held & HidNpadButton_ZR ? 32767 : 0);
}

/* ---- mice ---- */

/* The game moves its pointer with the stick; what slides next goes on from there. */
void SDL_WarpMouseInWindow(SDL_Window *window, int x, int y) { (void)window; pointer.x = (float)x, pointer.y = (float)y; }

static void MovePointer(float dx, float dy) {
    int w, h;
    NX_WindowSize(&w, &h);
    pointer.fraction_x += dx, pointer.fraction_y += dy; /* a slow hand moves less than a pixel in one sample */
    int const step_x = (int)pointer.fraction_x, step_y = (int)pointer.fraction_y;
    pointer.fraction_x -= step_x, pointer.fraction_y -= step_y;
    if (!step_x && !step_y) return;
    int const x = SDL_clamp((int)pointer.x + step_x, 0, w - 1), y = SDL_clamp((int)pointer.y + step_y, 0, h - 1);
    SDL_PushEvent(&(SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .state = mouse_down, .x = x, .y = y, .xrel = step_x, .yrel = step_y } });
}

static void SetMouseButtons(u32 want) { /* HidMouseButton bits */
    static Uint8 const names[] = { SDL_BUTTON_LEFT, SDL_BUTTON_RIGHT, SDL_BUTTON_MIDDLE, SDL_BUTTON_X2, SDL_BUTTON_X1 };
    static u32 held;
    for (int i = 0; i < 5; i++) {
        if (!((held ^ want) >> i & 1)) continue;
        bool const down = want >> i & 1;
        if (down) mouse_down |= SDL_BUTTON(names[i]); else mouse_down &= ~SDL_BUTTON(names[i]);
        SDL_PushEvent(&(SDL_Event){ .button = { .type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP, .button = names[i],
            .state = down ? SDL_PRESSED : SDL_RELEASED, .clicks = 1, .x = (int)pointer.x, .y = (int)pointer.y } });
    }
    held = want;
}

static void TurnWheel(int steps) {
    if (steps) SDL_PushEvent(&(SDL_Event){ .wheel = { .type = SDL_MOUSEWHEEL, .y = steps, .preciseY = (float)steps,
        .direction = SDL_MOUSEWHEEL_NORMAL, .mouseX = (int)pointer.x, .mouseY = (int)pointer.y } });
}

/* While a Joy-Con slides, its buttons and stick belong to the mouse and not to the controller. */
static u32 ReadJoyCon(u32 now, u64 *held, HidAnalogStickState *left, HidAnalogStickState *right) {
    static u32 down, wheel_at;
    int w, h;
    if (!joycon_ready) return 0;
    padPointerUpdate(&joycon, &pad);
    float const speed = (float)atomic_load(&nx_joycon_speed) / 100.0f;
    if (!joycon.active || !speed) return down = 0;
    if (joycon.engaged) joycon_until = now + NX_JOYCON_HOLD;
    bool const mousing = joycon.engaged || (Sint32)(joycon_until - now) > 0;
    down = mousing ? joycon.buttons_cur & 3 : down & joycon.buttons_cur;
    if (!mousing && !down) return 0;
    NX_WindowSize(&w, &h);
    MovePointer(speed * (float)joycon.delta_x * w / NX_SCREEN_W, speed * (float)joycon.delta_y * h / NX_SCREEN_H);
    if (joycon.wheel_delta_y && now - wheel_at > 80) wheel_at = now, TurnWheel(joycon.wheel_delta_y > 0 ? 1 : -1);
    if (joycon.side == PadPointerSide_Right)
        *held &= ~(u64)(HidNpadButton_R | HidNpadButton_ZR), *right = (HidAnalogStickState){ 0 };
    if (joycon.side == PadPointerSide_Left)
        *held &= ~(u64)(HidNpadButton_L | HidNpadButton_ZL), *left = (HidAnalogStickState){ 0 };
    return down;
}

static u32 ReadMouse(void) {
    HidMouseState states[16];
    size_t const count = hidGetMouseStates(states, SDL_arraysize(states));
    if (!count) return 0;
    for (size_t i = count; i--;) { /* the newest comes first */
        if (states[i].sampling_number <= mouse_sample) continue;
        MovePointer((float)states[i].delta_x, (float)states[i].delta_y);
        TurnWheel(states[i].wheel_delta_y > 0 ? 1 : states[i].wheel_delta_y < 0 ? -1 : 0);
        mouse_sample = states[i].sampling_number;
    }
    return states[0].buttons & 31;
}

/* ---- the touch screen ---- */

static void SendTouch(Uint32 type, u32 id, float x, float y, float dx, float dy) {
    SDL_PushEvent(&(SDL_Event){ .tfinger = { .type = type, .touchId = 1, .fingerId = id, .x = x, .y = y, .dx = dx, .dy = dy, .pressure = 1 } });
}

static void ReadTouch(void) {
    HidTouchScreenState state = { 0 };
    if (!hidGetTouchScreenStates(&state, 1)) return;
    for (int i = 0; i < NX_TOUCHES; i++) {
        bool still = false;
        for (int t = 0; t < state.count; t++) still |= touches[i].down && state.touches[t].finger_id == touches[i].id;
        if (touches[i].down && !still) touches[i].down = false, SendTouch(SDL_FINGERUP, touches[i].id, touches[i].x, touches[i].y, 0, 0);
    }
    for (int t = 0; t < state.count; t++) {
        float const x = state.touches[t].x / 1280.0f, y = state.touches[t].y / 720.0f;
        int slot = -1;
        for (int i = 0; i < NX_TOUCHES; i++) if (touches[i].down && touches[i].id == state.touches[t].finger_id) slot = i;
        if (slot >= 0) {
            if (touches[slot].x == x && touches[slot].y == y) continue;
            SendTouch(SDL_FINGERMOTION, touches[slot].id, x, y, x - touches[slot].x, y - touches[slot].y);
        } else {
            for (int i = 0; i < NX_TOUCHES && slot < 0; i++) if (!touches[i].down) slot = i;
            if (slot < 0) continue;
            touches[slot].down = true, touches[slot].id = state.touches[t].finger_id;
            SendTouch(SDL_FINGERDOWN, touches[slot].id, x, y, 0, 0);
        }
        touches[slot].x = x, touches[slot].y = y;
    }
}

/* ---- the keyboard: HID usages are SDL's scancodes ---- */

static struct { char const *name; SDL_Scancode scancode; SDL_Keycode key; } const key_names[] = {
    { "Return", SDL_SCANCODE_RETURN, SDLK_RETURN }, { "Escape", SDL_SCANCODE_ESCAPE, SDLK_ESCAPE },
    { "Backspace", SDL_SCANCODE_BACKSPACE, SDLK_BACKSPACE }, { "Tab", SDL_SCANCODE_TAB, SDLK_TAB },
    { "Space", SDL_SCANCODE_SPACE, SDLK_SPACE }, { "-", SDL_SCANCODE_MINUS, SDLK_MINUS }, { "=", SDL_SCANCODE_EQUALS, SDLK_EQUALS },
    { "[", SDL_SCANCODE_LEFTBRACKET, SDLK_LEFTBRACKET }, { "]", SDL_SCANCODE_RIGHTBRACKET, SDLK_RIGHTBRACKET },
    { "\\", SDL_SCANCODE_BACKSLASH, SDLK_BACKSLASH }, { ";", SDL_SCANCODE_SEMICOLON, SDLK_SEMICOLON },
    { "'", SDL_SCANCODE_APOSTROPHE, SDLK_QUOTE }, { "`", SDL_SCANCODE_GRAVE, SDLK_BACKQUOTE }, { ",", SDL_SCANCODE_COMMA, SDLK_COMMA },
    { ".", SDL_SCANCODE_PERIOD, SDLK_PERIOD }, { "/", SDL_SCANCODE_SLASH, SDLK_SLASH }, { "CapsLock", SDL_SCANCODE_CAPSLOCK, SDLK_CAPSLOCK },
    { "Insert", SDL_SCANCODE_INSERT, SDLK_INSERT }, { "Home", SDL_SCANCODE_HOME, SDLK_HOME }, { "PageUp", SDL_SCANCODE_PAGEUP, SDLK_PAGEUP },
    { "Delete", SDL_SCANCODE_DELETE, SDLK_DELETE }, { "End", SDL_SCANCODE_END, SDLK_END }, { "PageDown", SDL_SCANCODE_PAGEDOWN, SDLK_PAGEDOWN },
    { "Right", SDL_SCANCODE_RIGHT, SDLK_RIGHT }, { "Left", SDL_SCANCODE_LEFT, SDLK_LEFT }, { "Down", SDL_SCANCODE_DOWN, SDLK_DOWN },
    { "Up", SDL_SCANCODE_UP, SDLK_UP }, { "Left Ctrl", SDL_SCANCODE_LCTRL, SDLK_LCTRL }, { "Left Shift", SDL_SCANCODE_LSHIFT, SDLK_LSHIFT },
    { "Left Alt", SDL_SCANCODE_LALT, SDLK_LALT }, { "Left GUI", SDL_SCANCODE_LGUI, SDLK_LGUI }, { "Right Ctrl", SDL_SCANCODE_RCTRL, SDLK_RCTRL },
    { "Right Shift", SDL_SCANCODE_RSHIFT, SDLK_RSHIFT }, { "Right Alt", SDL_SCANCODE_RALT, SDLK_RALT }, { "Right GUI", SDL_SCANCODE_RGUI, SDLK_RGUI },
};

static SDL_Keycode KeyOf(SDL_Scancode code) {
    if (code >= SDL_SCANCODE_A && code <= SDL_SCANCODE_Z) return 'a' + (code - SDL_SCANCODE_A);
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_9) return '1' + (code - SDL_SCANCODE_1);
    if (code == SDL_SCANCODE_0) return '0';
    for (size_t i = 0; i < SDL_arraysize(key_names); i++) if (key_names[i].scancode == code) return key_names[i].key;
    return SDL_SCANCODE_TO_KEYCODE(code); /* function keys and the keypad */
}

SDL_Scancode SDL_GetScancodeFromName(char const *name) {
    int number;
    if (!name || !*name) return SDL_SCANCODE_UNKNOWN;
    if (!name[1] && isalpha((unsigned char)*name)) return SDL_SCANCODE_A + (tolower((unsigned char)*name) - 'a');
    if (!name[1] && *name >= '1' && *name <= '9') return SDL_SCANCODE_1 + (*name - '1');
    if (!strcmp(name, "0")) return SDL_SCANCODE_0;
    if (toupper((unsigned char)*name) == 'F' && sscanf(name + 1, "%d", &number) == 1 && number >= 1 && number <= 12)
        return SDL_SCANCODE_F1 + number - 1;
    for (size_t i = 0; i < SDL_arraysize(key_names); i++) if (!strcasecmp(name, key_names[i].name)) return key_names[i].scancode;
    return SDL_SCANCODE_UNKNOWN;
}
SDL_Keycode SDL_GetKeyFromName(char const *name) {
    SDL_Scancode const code = SDL_GetScancodeFromName(name);
    return code == SDL_SCANCODE_UNKNOWN ? SDLK_UNKNOWN : KeyOf(code);
}

static void TypeText(SDL_Scancode code) {
    static char const plain[] = "1234567890\0\0\0\0 -=[]\\\0;'`,./", shifted[] = "!@#$%^&*()\0\0\0\0 _+{}|\0:\"~<>?";
    bool const shift = key_mods & KMOD_SHIFT;
    SDL_Event event = { .text = { .type = SDL_TEXTINPUT } };
    if (!SDL_IsTextInputActive() || key_mods & (KMOD_CTRL | KMOD_ALT)) return;
    if (code >= SDL_SCANCODE_A && code <= SDL_SCANCODE_Z)
        event.text.text[0] = (char)((shift != !!(key_mods & KMOD_CAPS) ? 'A' : 'a') + (code - SDL_SCANCODE_A));
    else if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_SLASH)
        event.text.text[0] = (shift ? shifted : plain)[code - SDL_SCANCODE_1];
    if (event.text.text[0]) SDL_PushEvent(&event);
}

static void ReadKeyboard(void) {
    HidKeyboardState state;
    static struct { u32 hid; SDL_Keymod sdl; } const mods[] = { { HidKeyboardModifier_Control, KMOD_LCTRL }, { HidKeyboardModifier_Shift, KMOD_LSHIFT },
        { HidKeyboardModifier_LeftAlt, KMOD_LALT }, { HidKeyboardModifier_RightAlt, KMOD_RALT }, { HidKeyboardModifier_CapsLock, KMOD_CAPS } };
    if (!hidGetKeyboardStates(&state, 1)) return;
    key_mods = KMOD_NONE;
    for (size_t i = 0; i < SDL_arraysize(mods); i++) if (state.modifiers & mods[i].hid) key_mods |= mods[i].sdl;
    for (int word = 0; word < 4; word++) {
        u64 changed = state.keys[word] ^ keys_down[word];
        keys_down[word] = state.keys[word];
        for (; changed; changed &= changed - 1) {
            int const bit = __builtin_ctzll(changed);
            SDL_Scancode const code = word * 64 + bit;
            bool const down = state.keys[word] >> bit & 1;
            keyboard_seen = true;
            SDL_PushEvent(&(SDL_Event){ .key = { .type = down ? SDL_KEYDOWN : SDL_KEYUP, .state = down ? SDL_PRESSED : SDL_RELEASED,
                                                 .keysym = { .scancode = code, .sym = KeyOf(code), .mod = key_mods } } });
            if (down) TypeText(code);
        }
    }
}

bool NX_HasKeyboard(void) { return keyboard_seen; }
SDL_Keymod SDL_GetModState(void) { return key_mods; }
void SDL_SetModState(SDL_Keymod mods) { key_mods = mods; }

/* ---- */

void NX_InitInput(void) {
    if (ready) return;
    ready = true;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();
    hidInitializeMouse();
    hidInitializeKeyboard();
    Result const pointed = padPointerInitialize(&joycon, NX_SCREEN_W, NX_SCREEN_H);
    joycon_ready = R_SUCCEEDED(pointed);
    if (joycon_ready) { /* R or L is the left mouse button, ZR or ZL the right one */
        hidSetNmouseButtonConfigJoyRightJcms(&(HidNmouseButtonConfigJoyRightJcms){ { 1, 2 } });
        hidSetNmouseButtonConfigJoyLeftJcms(&(HidNmouseButtonConfigJoyLeftJcms){ { 1, 2 } });
    }
    fprintf(stderr, "[nx] Joy-Con mouse: %s (%#x)\n", joycon_ready ? "ready" : "unavailable", pointed);
    pointer.x = NX_SCREEN_W / 2, pointer.y = NX_SCREEN_H / 2;
    SDL_PushEvent(&(SDL_Event){ .cdevice = { .type = SDL_CONTROLLERDEVICEADDED, .which = 0 } });
}

void SDL_PumpEvents(void) {
    u64 const at = armTicksToNs(armGetSystemTick()) / 1000;
    u32 const now = SDL_GetTicks();
    if (!ready || at - last_poll < NX_POLL_US) return;
    last_poll = at;
    if (atomic_load(&nx_quit) && !quit_told) quit_told = true, SDL_PushEvent(&(SDL_Event){ .type = SDL_QUIT });
    bool const focus = atomic_load(&nx_focus);
    if (focus != had_focus)
        SDL_PushEvent(&(SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = focus ? SDL_WINDOWEVENT_FOCUS_GAINED : SDL_WINDOWEVENT_FOCUS_LOST } });
    had_focus = focus;
    NX_RunKeyboard();
    padUpdate(&pad);
    u64 held = focus ? padGetButtons(&pad) : 0;
    HidAnalogStickState left = focus ? padGetStickPos(&pad, 0) : (HidAnalogStickState){ 0 };
    HidAnalogStickState right = focus ? padGetStickPos(&pad, 1) : (HidAnalogStickState){ 0 };
    u32 const sliding = ReadJoyCon(now, &held, &left, &right);
    SetMouseButtons(sliding | ReadMouse());
    SendPad(held, left, right);
    ReadTouch();
    ReadKeyboard();
}

Uint32 SDL_GetMouseState(int *x, int *y) {
    if (x) *x = (int)pointer.x;
    if (y) *y = (int)pointer.y;
    return mouse_down;
}
static SDL_bool relative;
SDL_bool SDL_GetRelativeMouseMode(void) { return relative; }
int SDL_SetRelativeMouseMode(SDL_bool on) { relative = on; return 0; }
SDL_TouchDeviceType SDL_GetTouchDeviceType(SDL_TouchID id) { (void)id; return SDL_TOUCH_DEVICE_DIRECT; }

/* One controller, always there: the console merges the player's Joy-Cons, the handheld ones and a Pro Controller. */
struct _SDL_GameController { int unused; };
struct _SDL_Joystick { int unused; };
static SDL_GameController controller;
static SDL_Joystick joystick;
int SDL_NumJoysticks(void) { return 1; }
SDL_bool SDL_IsGameController(int index) { return index == 0 ? SDL_TRUE : SDL_FALSE; }
SDL_GameController *SDL_GameControllerOpen(int index) { return index == 0 ? &controller : NULL; }
void SDL_GameControllerClose(SDL_GameController *old) {
    (void)old;
    pad_buttons = 0, memset(pad_axes, 0, sizeof(pad_axes)); /* held buttons are told again to whoever opens it next */
}
SDL_GameController *SDL_GameControllerFromInstanceID(SDL_JoystickID id) { return id == 0 ? &controller : NULL; }
SDL_Joystick *SDL_GameControllerGetJoystick(SDL_GameController *from) { (void)from; return &joystick; }
SDL_GameControllerType SDL_GameControllerGetType(SDL_GameController *from) { (void)from; return SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO; }
SDL_Joystick *SDL_JoystickOpen(int index) { return index == 0 ? &joystick : NULL; }
void SDL_JoystickClose(SDL_Joystick *old) { (void)old; }
SDL_JoystickID SDL_JoystickInstanceID(SDL_Joystick *from) { (void)from; return 0; }
SDL_JoystickID SDL_JoystickGetDeviceInstanceID(int index) { return index == 0 ? 0 : -1; }
char const *SDL_JoystickName(SDL_Joystick *from) { (void)from; return "Nintendo Switch 2 controller"; }
int SDL_JoystickNumAxes(SDL_Joystick *from) { (void)from; return 6; }
int SDL_JoystickNumButtons(SDL_Joystick *from) { (void)from; return (int)SDL_arraysize(buttons); }
int SDL_JoystickNumHats(SDL_Joystick *from) { (void)from; return 0; }
Uint16 SDL_JoystickGetVendor(SDL_Joystick *from) { (void)from; return 0x057e; }
Uint16 SDL_JoystickGetProduct(SDL_Joystick *from) { (void)from; return 0x2009; }
