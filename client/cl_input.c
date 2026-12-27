#include "cl_input_local.h"
#include "cl_hud_scale.h"
#include "cl_control_groups.h"
#include "cl_peers.h"
#include "cl_window.h"
#include "cl_replay.h"
#include "ui_layout.h"
#include "client/cl_editor.h"

#include <stdlib.h>
#include <strings.h>
#ifdef __EMSCRIPTEN__
#include "port/web/src/web_gamepad.h"
#endif

mouseEvent_t mouse;
static keyCode_t mouse_button_keys[8];
static struct {
    bool active;
    vec3_t anchor;
} camera_drag;

static bool smart_click_active;
static bool overlay_a, overlay_b;
static uint32_t overlay_all_keys;
static bool gamepad_unready_reset;
#define BZ_SELECT_DOUBLE_CLICK_MS 500 // milliseconds; shared opt-in same-entity double-click window
#define CL_GAMEPAD_RADIAL_HOLD_MS 250 // milliseconds; Y taps open, holds confirm the focused radial command
#define CL_GAMEPAD_ZOOM_UPDATE_STEPS 0.02f // smaller camera-distance updates keep right-stick zoom smooth
#define CL_PAD_CARD_DELAY_MS 350  // a D-pad held on the command card steps again after this
#define CL_PAD_CARD_REPEAT_MS 130 // and then this often
#define CL_GAMEPAD_LB_TAP_MS 250 // short LB presses toggle selected-unit status-panel navigation
static bool cam_west, cam_east, cam_north, cam_south;

static void CL_ScrollFrame(void);
static bool CL_MouseOverGameplayUIAt(int x, int y);
static void CL_UpdateHover(float x, float y);
static void CL_ZoomSteps(float steps, bool block_over_ui);
static void CL_InputKeyEvent(keyCode_t key, uint32_t mods, bool down, uint32_t time);
static void CL_ChatClose(bool send);
static void CL_GamepadDispatchPointer(uint32_t type, uint8_t button, int x, int y);
#ifndef __EMSCRIPTEN__
static SDL_JoystickID CL_GamepadInstance(void);
#endif
static void CL_GamepadMotion(void);
static bool CL_GamepadPointerReady(void);


/* `inside`: a pointer event has put mouse.origin in the window since it started or the pointer last left. Until then
 * the origin is (0,0) or stale, which is no place the player put the pointer. */
static struct {
    uint32_t buttons, sent, last_ms;
    bool select, look, focus, touch_pointer, inside;
    vec2_t down, travel;
    uint32_t last_select_entity, last_select_ms;
    SDL_Cursor *arrow, *cross, *hand;
} input = { .focus = true };

/* SDL's controller abstraction reports logical Xbox-labelled buttons even on
 * Switch-style hardware. cl_gamepad_nintendo swaps face-button *semantics*,
 * without depending on OS-specific button names or GUID databases. */
typedef struct {
    SDL_GameController *controller;
    SDL_Joystick *joystick; /* raw pad without an SDL mapping */
    uint8_t hat;
    int32_t raw_last[6];       /* relative axes: previous raw value */
    uint8_t rel_age[4];        /* logical axes holding a one-frame relative pulse */
    bool rel_live[4];
#ifdef __EMSCRIPTEN__
    bool web_connected, web_dispatch;
    uint32_t web_buttons, web_generation;
    int16_t web_axes[BZ_WEB_GAMEPAD_AXES];
#endif
    bool a, b, x, x_radial, y, y_radial_hold, y_radial_closed, y_repeat_spell,
         rt, rt_used, lt, lt_used, lb, lb_used, rb, rb_used, start, start_used, back,
         paint, paint_additive, paint_remove, status_panel_mode, build_queue_mode;
    bool left_stick_neutral_required;
    bool down_dpad[4];
    bool dpad_hero_shortcut[4];
    bool dpad_group_assigned[4];
    uint32_t dpad_pressed[4];
    uint32_t a_pressed, y_pressed, last_a_released, last_b_released, last_rb_released;
    uint32_t lb_pressed;
    uint32_t status_stick_next_ms;
    int status_stick_direction;
    float lx, ly, rx, ry, zoom_accumulator, menu_scroll_accumulator;
    vec2_t tilt;             /* the left stick before its dead zone */
    uint32_t start_tapped;   /* when + was last tapped, 0 once a second tap used it */
    padCursor_t cursor;
    bool menu_scroll_active;
    bool card_a;             /* A went down on the command card's focus */
    uint32_t layers, layer_used, layer_ms[3]; /* +padlayer: KEY_MOD bits held, those another button joined, since when */
    uint32_t mouse;          /* +padmouse: the buttons held, a bit each */
    int group;               /* +padgroup: the held group's number + 1, until it is saved */
    uint32_t group_ms;
    bool releasing;          /* the pad went away: "-" verbs only let go */
    uint32_t card_repeat_ms; /* when a held D-pad steps again */
    int menu_dpad;           /* the direction, from 1, pressed last in a window; 0 none */
    uint32_t painted[CL_SELECTION_CANDIDATE_LIMIT];
    uint32_t painted_count;
} gamepadState_t;
static gamepadState_t gamepad;
static bool gamepad_a_pointer_down, gamepad_a_release_pending, gamepad_a_cancel_release;
#define CL_GAMEPAD_MOUSE_ID UINT32_C(0xfffffffe)
static void CL_GamepadCancelARelease(void);
static void CL_GamepadHandleARelease(SDL_Event *event);

/* Browser and native controllers share one input state machine. */
static bool CL_GamepadConnected(void) {
#ifdef __EMSCRIPTEN__
    return gamepad.web_connected;
#else
    return gamepad.controller != NULL || gamepad.joystick != NULL;
#endif
}

static bool CL_GamepadModal(void) {
    return (CL_MenuActive() && cls.key_dest == key_menu) ||
           CL_WindowModalActive() || SCR_LayoutModalActive() || CL_WindowPresentationActive() ||
           (cls.key_dest == key_game && SCR_GamepadRadialActive());
}

/* Controller buttons are ordinary keys (JOYA.., AUX1..), bound in config.cfg
 * with `bind`, e.g. `bind JOYA "+select"` or `bind AUX3 "+attack"`. The controller verbs
 * commands are the pad's gameplay verbs; a "+command" gets "-command" on
 * release, and held ones are released when the pad disconnects. */
#define CL_PAD_DOUBLE_TAP_MS 400 // between two taps of +
#define CL_GAMEPAD_LT SDL_CONTROLLER_BUTTON_MAX
#define CL_GAMEPAD_RT (SDL_CONTROLLER_BUTTON_MAX + 1)
#define CL_GAMEPAD_BIND_LEN 256
static struct { cstring_t name; int button; } const gamepad_button_names[] = { /* order == K_JOY_A.. */
    {"a", SDL_CONTROLLER_BUTTON_A}, {"b", SDL_CONTROLLER_BUTTON_B},
    {"x", SDL_CONTROLLER_BUTTON_X}, {"y", SDL_CONTROLLER_BUTTON_Y},
    {"lb", SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {"rb", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
    {"start", SDL_CONTROLLER_BUTTON_START}, {"back", SDL_CONTROLLER_BUTTON_BACK},
    {"lstick", SDL_CONTROLLER_BUTTON_LEFTSTICK}, {"rstick", SDL_CONTROLLER_BUTTON_RIGHTSTICK},
    {"dpup", SDL_CONTROLLER_BUTTON_DPAD_UP}, {"dpdown", SDL_CONTROLLER_BUTTON_DPAD_DOWN},
    {"dpleft", SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {"dpright", SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
    {"lt", CL_GAMEPAD_LT}, {"rt", CL_GAMEPAD_RT},
};
#define CL_GAMEPAD_ROLE_COUNT (sizeof(gamepad_button_names) / sizeof(*gamepad_button_names))
static char gamepad_bind_held[MAX_KEYS][CL_GAMEPAD_BIND_LEN];

static int CL_GamepadKeyForButton(int button) {
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (button >= SDL_CONTROLLER_BUTTON_PADDLE1 && button <= SDL_CONTROLLER_BUTTON_PADDLE4)
        return K_JOY_PADDLE1 + button - SDL_CONTROLLER_BUTTON_PADDLE1;
#endif
    FOR_LOOP(i, CL_GAMEPAD_ROLE_COUNT)
        if (gamepad_button_names[i].button == button) return K_JOY_A + (int)i;
    return -1;
}

/* The binding column the buttons have now: the held +padlayer ones, or Ctrl for LT in cursor mode. With LT an unbound
 * combination keeps its ordinary pad verb; with a +padlayer it does nothing, but Shift, Alt and other layers go on. */
static uint32_t CL_GamepadLayer(void) {
    if (!CL_GameplayInputReady() || !CL_GamepadPointerReady()) return 0;
    if (gamepad.layers) return gamepad.layers;
    return gamepad.lt && !gamepad.start && !gamepad.rt && Cvar_Integer("cl_gamepad_cursor", 0) ? KEY_MOD_CTRL : 0;
}

/* cl_gamepad_sticks 1: the left stick is the mouse, the right one the arrow keys. */
static bool CL_GamepadLeftPoints(void) { return Cvar_Integer("cl_gamepad_sticks", 0) == 1; }

static bool CL_PadJoinsLayers(cstring_t binding) {
    static cstring_t const verbs[] = { "+padlayer", "+padshift", "+entityoverlay", "+system" };
    FOR_LOOP(i, sizeof(verbs) / sizeof(*verbs)) if (!strncmp(binding, verbs[i], strlen(verbs[i]))) return true;
    return false;
}

static cstring_t CL_GamepadBinding(keyCode_t key) {
    uint32_t const layer = CL_GamepadLayer();
    if (layer) {
        cstring_t binding = Key_GetBinding(key, layer);
        if (*binding) return binding;
        if (gamepad.layers && !CL_PadJoinsLayers(Key_GetBinding(key, 0))) return "";
    }
    return Key_GetBinding(key, 0);
}

/* Steam Input can present a virtual Xbox pad for a Sony controller. Allow an explicit label choice. */
static int CL_GamepadLabels(void) {
    int const style = Cvar_Integer("cl_gamepad_labels", 0);
    if (style) return style > 0 && style <= PAD_LABELS_COUNT ? style - 1 : PAD_LABELS_XBOX;
#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
    if (gamepad.controller) {
        SDL_GameControllerType const type = SDL_GameControllerGetType(gamepad.controller);
        if (type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS5) return PAD_LABELS_SONY;
        if (type == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO) return PAD_LABELS_NINTENDO;
    }
#endif
    return PAD_LABELS_XBOX;
}

int CL_GamepadLabelStyle(void) { return CL_GamepadLabels(); }

/* The last of the two to be pressed is the one the player reads about; a console begins with its controller. */
#ifdef __SWITCH__
static bool pad_speaks = true;
#else
static bool pad_speaks;
#endif
bool CL_PadSpeaks(void) { return pad_speaks && Cvar_Integer("cl_gamepad", 0); }

uint32_t CL_GamepadHeldLayer(void) { return gamepad.layers && !CL_GamepadModal() ? CL_GamepadLayer() : 0; }

/* Resolve live bindings so a rebinding changes both the action and its label. */
keyCode_t CL_GamepadCommandKey(cstring_t command, int *labels) {
    uint32_t const layer = CL_GamepadLayer();
    if (!layer) return 0;
    /* Prefer a face label when the grip duplicates it. A dedicated paddle shortcut gets its own prompt. */
    FOR_LOOP(i, CL_GAMEPAD_ROLE_COUNT + 4) {
        int const key = i < CL_GAMEPAD_ROLE_COUNT ? K_JOY_A + i : K_JOY_PADDLE1 + i - CL_GAMEPAD_ROLE_COUNT;
        if (strcasecmp(Key_GetBinding(key, layer), command)) continue;
        *labels = CL_GamepadLabels();
        return key;
    }
    return 0;
}

keyCode_t CL_GamepadSlotKey(int slot, int *labels) {
    char command[32];
    snprintf(command, sizeof(command), "padslot %d", slot);
    return CL_GamepadCommandKey(command, labels);
}

/* A slot is a shortcut to the current authored button. Targeting and validation still follow its click command. */
static void CL_GamepadSlot_f(void) {
    if (Cmd_Argc() == 2 && CL_GameplayInputReady() && CL_GamepadPointerReady())
        SCR_GamepadPressSlot(atoi(Cmd_Argv(1)));
}

bool CL_PadCardReady(void) {
    return Cvar_Integer("cl_gamepad", 0) && !gamepad.lt && !gamepad.rt && !gamepad.start && !gamepad.y && !gamepad.layers &&
           !gamepad.status_panel_mode && !gamepad.build_queue_mode && CL_GameplayInputReady() && !CL_GamepadModal();
}

/* The pointer on a frame of the HUD keeps A, if it moved last. */
static bool CL_PadCardTakesA(void) {
    return CL_PadCardReady() && SCR_PadCardActive() && (SCR_PadCardSteered() || !CL_MouseOverGameplayUI());
}

static void CL_PadCard_f(void) {
    if (!CL_PadCardReady()) return;
    if (!SCR_PadCardWant(false)) SCR_PadCardWant(true);
}

#include "cl_gamepad_peek.inc"

static void CL_GamepadExecuteAction(cstring_t cvar, bool append_cursor_point);

static void CL_GamepadRunBound(int key, bool down, uint32_t time) {
    char cmd[CL_GAMEPAD_BIND_LEN + 32];
    char *held = gamepad_bind_held[key];
    if (down) {
        cstring_t binding = CL_GamepadBinding((keyCode_t)key);
        gamepad.layer_used |= gamepad.layers;
        if (!*binding) return;
        strlcpy(held, binding, CL_GAMEPAD_BIND_LEN);
    }
    if (*held != '+') {
        if (down ? !CL_PadPeekBegin(key) : CL_PadPeekEnd(key)) Cmd_ExecuteString(held);
        if (!down) *held = '\0';
        return;
    }
    /* A paddle mirroring a face button can take over a hold. Only the first press and last release count. */
    for (int other = K_JOY_PADDLE1; other <= K_AUX32; other++) {
        if (key == other || (!Key_IsPaddle(key) && !Key_IsPaddle(other))) continue;
        if (strcasecmp(held, gamepad_bind_held[other])) continue;
        if (!down) *held = '\0';
        return;
    }
    snprintf(cmd, sizeof(cmd), "%c%s %i %u", down ? '+' : '-', held + 1, key, time);
    if (!down) *held = '\0';
    Cmd_ExecuteString(cmd);
}

static cstring_t CL_PadStartAction(int key) {
    return key == K_JOY_LB ? "cl_gamepad_start_left_shoulder_action" :
           key == K_JOY_RB ? "cl_gamepad_start_right_shoulder_action" :
           key == K_JOY_LT ? "cl_gamepad_start_left_trigger_action" :
           key == K_JOY_RT ? "cl_gamepad_start_right_trigger_action" : NULL;
}

/* L, ZL, ZR or R held, then +: the quest log, the allies, the message log or the menu (cl_gamepad_start_*). */
static bool CL_PadStartJoined(void) {
    static keyCode_t const keys[] = { K_JOY_LB, K_JOY_LT, K_JOY_RT, K_JOY_RB };
    bool const held[] = { gamepad.lb, gamepad.lt, gamepad.rt, gamepad.rb };
    FOR_LOOP(i, sizeof(keys) / sizeof(*keys)) {
        if (!held[i] && !gamepad_bind_held[keys[i]][0]) continue;
        CL_GamepadExecuteAction(CL_PadStartAction(keys[i]), false);
        return true;
    }
    return false;
}

/* The other way round, + first, does the same for a layer's button or Shift's, which then holds no layer. */
static bool CL_PadStartJoins(int key) {
    cstring_t const binding = Key_GetBinding((keyCode_t)key, 0), cvar = CL_PadStartAction(key);
    if (!gamepad.start || !cvar || (strncmp(binding, "+padlayer", 9) && strcmp(binding, "+padshift"))) return false;
    gamepad.start_used = true;
    CL_GamepadExecuteAction(cvar, false);
    return true;
}

/* An open chat line takes the buttons that end it: A and + send, B, X and - close. */
static bool CL_PadChatKey(int key) {
    bool const send = key == K_JOY_A || key == K_JOY_START;
    if (!CL_ChatActive() || (!send && key != K_JOY_B && key != K_JOY_X && key != K_JOY_BACK)) return false;
    CL_ChatClose(send);
    return true;
}

/* Run the bound command for a controller key, pairing each down with one up. */
static void CL_GamepadKey(int key, bool down, uint32_t ts) {
    if (key < 0 || key >= MAX_KEYS || CL_ScriptPadButton(key, down)) return;
    if (down == (gamepad_bind_held[key][0] != '\0')) return;
    /* + and - together end the program, whatever - does alone. */
    if (down && ((key == K_JOY_BACK && gamepad.start) || (key == K_JOY_START && gamepad_bind_held[K_JOY_BACK][0]))) {
        gamepad.start_used = true;
        Cmd_ExecuteString("quit");
        return;
    }
    if (down) pad_speaks = true;
    if (down && (CL_PadChatKey(key) || CL_PadStartJoins(key))) return;
    CL_GamepadRunBound(key, down, ts);
}

static void CL_GamepadPress(int button, bool down, uint32_t ts) {
    CL_GamepadKey(CL_GamepadKeyForButton(button), down, ts);
}

/* Release held +commands when the pad disappears so they cannot stay stuck. */
static void CL_GamepadReleaseBound(void) {
    gamepad.releasing = true;
    FOR_LOOP(i, MAX_KEYS)
        if (gamepad_bind_held[i][0]) CL_GamepadRunBound((int)i, false, SDL_GetTicks());
    gamepad.releasing = false;
    gamepad.layers = gamepad.layer_used = 0;
    gamepad.group = 0;
}

static void CL_GamepadReset(void) {
    gamepad.cursor = (padCursor_t){0};
    CL_GamepadReleaseBound();
    CL_GamepadCancelARelease();
    if (gamepad.x && !gamepad.x_radial)
        CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, SDL_BUTTON_RIGHT,
                                  (int)mouse.origin.x, (int)mouse.origin.y);
    gamepad.a = gamepad.b = gamepad.x = gamepad.y = gamepad.paint = false;
    gamepad.y_repeat_spell = gamepad.lb_used = false;
    gamepad.x_radial = false;
    gamepad.y_radial_hold = false;
    gamepad.y_radial_closed = false;
    gamepad.painted_count = 0;
    memset(gamepad.down_dpad, 0, sizeof(gamepad.down_dpad));
    memset(gamepad.dpad_hero_shortcut, 0, sizeof(gamepad.dpad_hero_shortcut));
    memset(gamepad.dpad_group_assigned, 0, sizeof(gamepad.dpad_group_assigned));
    gamepad.rt = gamepad.rt_used = gamepad.lt = gamepad.lt_used = gamepad.start = false;
    gamepad.start_used = false;
    gamepad.back = false;
    gamepad.rb = gamepad.rb_used = false;
    gamepad.lb = gamepad.status_panel_mode = gamepad.build_queue_mode = false;
    gamepad.status_stick_direction = -1;
    gamepad.status_stick_next_ms = 0;
    gamepad.last_rb_released = 0;
    gamepad.left_stick_neutral_required = false;
    gamepad.lx = gamepad.ly = gamepad.rx = gamepad.ry = gamepad.zoom_accumulator = gamepad.menu_scroll_accumulator = 0.0f;
    gamepad.menu_scroll_active = false;
    gamepad.card_a = false;
    SCR_PadCardHold(false);
    SCR_GamepadRadialCancel();
    SCR_GamepadSelectionCircle(mouse.origin, 0, false);
}

static void CL_GamepadResetHeld(void) {
    gamepad.cursor = (padCursor_t){0};
    CL_GamepadReleaseBound();
    CL_GamepadCancelARelease();
    if (gamepad.x && !gamepad.x_radial)
        CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, SDL_BUTTON_RIGHT,
                                  (int)mouse.origin.x, (int)mouse.origin.y);
    gamepad.a = gamepad.b = gamepad.x = gamepad.paint = false;
    gamepad.y_repeat_spell = gamepad.lb_used = false;
    gamepad.x_radial = false;
    gamepad.y_radial_hold = false;
    gamepad.y_radial_closed = false;
    gamepad.painted_count = 0;
    memset(gamepad.down_dpad, 0, sizeof(gamepad.down_dpad));
    memset(gamepad.dpad_hero_shortcut, 0, sizeof(gamepad.dpad_hero_shortcut));
    memset(gamepad.dpad_group_assigned, 0, sizeof(gamepad.dpad_group_assigned));
    gamepad.rt = gamepad.rt_used = gamepad.lt = gamepad.lt_used = gamepad.start = false;
    gamepad.start_used = false;
    gamepad.back = false;
    gamepad.rb = gamepad.rb_used = false;
    gamepad.lb = gamepad.status_panel_mode = gamepad.build_queue_mode = false;
    gamepad.status_stick_direction = -1;
    gamepad.status_stick_next_ms = 0;
    gamepad.last_rb_released = 0;
    gamepad.left_stick_neutral_required = false;
    gamepad.lx = gamepad.ly = gamepad.rx = gamepad.ry = gamepad.zoom_accumulator = gamepad.menu_scroll_accumulator = 0.0f;
    gamepad.menu_scroll_active = false;
    gamepad.card_a = false;
    SCR_PadCardHold(false);
    SCR_GamepadSelectionCircle(mouse.origin, 0, false);
    SCR_GamepadRadialCancel();
}

#ifndef __EMSCRIPTEN__
/* Quake 2 style joystick axes (joystick.txt): joy_advaxis<n> assigns a control
 * to raw axis n (0 unused, 1 forward, 2 pitch, 3 side, 4 yaw, 5 up; +16 marks a
 * relative axis such as a trackball). joy_advanced 0 uses the simple map and
 * joy_advancedupdate snapshots the cvars. Here forward/side drive the left
 * stick, yaw/pitch the right stick (camera zoom); "up" has no RTS control. */
#define JOY_MAX_AXES 6
static struct {
    int control[JOY_MAX_AXES];
    bool relative[JOY_MAX_AXES];
    float threshold[6], sensitivity[6]; /* indexed by control code 1..5 */
} joy_map;
static cstring_t const joy_control_names[6] = {"", "forward", "pitch", "side", "yaw", "up"};

static void CL_JoyAdvancedUpdate_f(void) {
    memset(&joy_map, 0, sizeof(joy_map));
    if (Cvar_Integer("joy_advanced", 0) == 0) {
        joy_map.control[0] = 3; /* X: side */
        joy_map.control[1] = 1; /* Y: forward */
    } else {
        cstring_t label = Cvar_String("joy_name", "joystick");
        if (strcmp(label, "joystick")) fprintf(stderr, "\n%s configured\n\n", label);
        FOR_LOOP(i, JOY_MAX_AXES) {
            char name[24];
            int value;
            snprintf(name, sizeof(name), "joy_advaxis%d", (int)i);
            value = Cvar_Integer(name, 0);
            joy_map.control[i] = value & 15;
            joy_map.relative[i] = (value & 16) != 0;
        }
    }
    for (int c = 1; c <= 5; c++) {
        char name[40];
        snprintf(name, sizeof(name), "joy_%sthreshold", joy_control_names[c]);
        joy_map.threshold[c] = MIN(1.0f, MAX(0.0f, Cvar_Value(name, 0.15f)));
        snprintf(name, sizeof(name), "joy_%ssensitivity", joy_control_names[c]);
        joy_map.sensitivity[c] = Cvar_Value(name, 1.0f);
    }
}

static void CL_GamepadOpen(int device_index) {
    if (gamepad.controller || gamepad.joystick || !Cvar_Integer("cl_gamepad", 0)) return;
    if (SDL_IsGameController(device_index)) {
        gamepad.controller = SDL_GameControllerOpen(device_index);
        return;
    }
    /* A pad SDL has no mapping for is used raw: buttons arrive as AUX1..AUX32
     * and the pad's own config (pad_<vendor><product>.cfg) binds them, like a
     * Quake 2 joystick config. */
    if (!Cvar_Integer("in_joystick", 1)) return;
    gamepad.joystick = SDL_JoystickOpen(device_index);
    if (gamepad.joystick) {
        char cmd[64];
        cstring_t const sdl_name = SDL_JoystickName(gamepad.joystick);
        fprintf(stderr, "joystick: %s (%d axes, %d buttons, %d hats)\n", sdl_name ? sdl_name : "unknown",
                SDL_JoystickNumAxes(gamepad.joystick), SDL_JoystickNumButtons(gamepad.joystick),
                SDL_JoystickNumHats(gamepad.joystick));
        CL_JoyAdvancedUpdate_f();
        snprintf(cmd, sizeof(cmd), "exec pad_%04x%04x.cfg\n",
                 SDL_JoystickGetVendor(gamepad.joystick), SDL_JoystickGetProduct(gamepad.joystick));
        Cbuf_AddText(cmd);
    }
}

static void CL_GamepadDetach(void) {
    SDL_GameController *controller = gamepad.controller;
    SDL_Joystick *joystick = gamepad.joystick;
    CL_GamepadReset();
    memset(&gamepad, 0, sizeof(gamepad));
    if (controller) SDL_GameControllerClose(controller);
    if (joystick) SDL_JoystickClose(joystick);
}
#endif

static bool gamepad_axis_prethresholded; /* raw pads apply joy_*threshold instead */
static float CL_GamepadAxis(int16_t raw) {
    float const value = raw < 0 ? raw / 32768.0f : raw / 32767.0f;
    float deadzone = gamepad_axis_prethresholded ? 0.0f : Cvar_Value("cl_gamepad_deadzone", 0.2f);
    deadzone = MIN(0.9f, MAX(0.0f, deadzone));
    if (fabsf(value) <= deadzone) return 0.0f;
    return copysignf((fabsf(value) - deadzone) / (1.0f - deadzone), value);
}

static void CL_GamepadCenterCursor(void) {
    if (CL_GamepadModal()) return;
    size2_t const win = re.GetWindowSize();
    if (win.width <= 0 || win.height <= 0) return;
    /* The viewport is bottom-left-origin in normalized render coordinates,
     * whereas SDL cursor positions are top-left-origin window pixels. The WC3
     * command console occupies the bottom of the window, so window centre is
     * not the centre of the playable camera image. */
    rect_t const view = cl.viewDef.viewport;
    if (view.w <= 0.0f || view.h <= 0.0f) return;
    mouse.origin = (vec2_t){
        (view.x + view.w * 0.5f) * win.width,
        (1.0f - view.y - view.h * 0.5f) * win.height,
    };
    gamepad.cursor.active = false;
    CL_GamepadMotion();
}

/* Aiming must survive the button that uses it. Previously every press discarded even a just-arrived mouse event. */
static void CL_GamepadPrepareCursor(void) {
    if (gamepad.status_panel_mode || gamepad.build_queue_mode || !CL_GameplayInputReady()) return;
    if (gamepad.cursor.active || (input.inside && Cvar_Integer("cl_gamepad_cursor", 0))) return;
    CL_GamepadCenterCursor();
}

/* One press switches between a movable cursor and the original centred cursor with right-stick zoom. */
static void CL_GamepadCursor_f(void) {
    if (!CL_GameplayInputReady() || !CL_GamepadPointerReady()) return;
    bool const enable = !Cvar_Integer("cl_gamepad_cursor", 0);
    Cvar_SetValue("cl_gamepad_cursor", enable);
    gamepad.zoom_accumulator = 0;
    if (!enable || !input.inside) CL_GamepadCenterCursor();
    static cstring_t const free_cursor[PAD_LABELS_COUNT] = { "Free cursor   Hold LT for commands",
        "Free cursor   Hold L2 for commands", "Free cursor   Hold ZL for commands" };
    bool const hold = enable && !strcasecmp(Key_GetBinding(K_JOY_LT, 0), "+selectremove");
    SCR_ShowLocalNotification(hold ? free_cursor[CL_GamepadLabels()] : enable ? "Free cursor" : "Centred cursor");
}

static void CL_GamepadExitStatusPanelMode(void) {
    gamepad.status_panel_mode = false;
    gamepad.status_stick_direction = -1;
    gamepad.status_stick_next_ms = 0;
    CL_GamepadCenterCursor();
}

static void CL_GamepadExitBuildQueueMode(void) {
    gamepad.build_queue_mode = false;
    gamepad.status_stick_direction = -1;
    gamepad.status_stick_next_ms = 0;
    CL_GamepadCenterCursor();
}

/* Use the same SDL mouse-event path as real clicks. The window manager, HUD
 * hit testing, minimap and normal world selection all retain their precedence. */
static void CL_GamepadDispatchPointer(uint32_t type, uint8_t button, int x, int y) {
    SDL_Event event = {0};
    event.type = type;
    if (type == SDL_MOUSEMOTION) {
        event.motion.which = CL_GAMEPAD_MOUSE_ID;
        event.motion.x = x;
        event.motion.y = y;
    } else {
        event.button.which = CL_GAMEPAD_MOUSE_ID;
        event.button.button = button;
        event.button.state = type == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED;
        event.button.x = x;
        event.button.y = y;
    }
    SDL_PushEvent(&event);
}

/* Dispatch a menu/modal wheel tick at the current virtual gamepad cursor without clobbering mouse.origin. */
static void CL_GamepadDispatchWheel(int dy) {
    SDL_Event event = { .wheel = { .type = SDL_MOUSEWHEEL, .which = CL_GAMEPAD_MOUSE_ID, .y = dy,
                                   .direction = SDL_MOUSEWHEEL_NORMAL } };
    SDL_PushEvent(&event);
}

/* Test hook: `click_at <x> <y> [right]` moves to window pixels and clicks a button, the left one, through the same SDL events as
 * a mouse. Server-authored windows carry frame numbers, not names, so the menu library's `click <name>` cannot
 * reach them. Registered only with OWW_UI_TEST=1, like `click` (docs/ui-authoring.md). */
static void CL_ClickAt_f(void) {
    static uint32_t const types[] = { SDL_MOUSEMOTION, SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP };
    if (Cmd_Argc() != 3 && Cmd_Argc() != 4) {
        fprintf(stderr, "usage: click_at <x> <y> [right]\n");
        return;
    }
    uint8_t const button = Cmd_Argc() == 4 ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
    FOR_LOOP(i, sizeof(types) / sizeof(*types)) {
        SDL_Event event = { .type = types[i] };
        if (types[i] == SDL_MOUSEMOTION) {
            event.motion.x = atoi(Cmd_Argv(1)); event.motion.y = atoi(Cmd_Argv(2));
        } else {
            event.button = (SDL_MouseButtonEvent){ .type = types[i], .button = button, .clicks = 1,
                .state = types[i] == SDL_MOUSEBUTTONDOWN ? SDL_PRESSED : SDL_RELEASED,
                .x = atoi(Cmd_Argv(1)), .y = atoi(Cmd_Argv(2)) };
        }
        SDL_PushEvent(&event);
    }
}

/* Moves the pointer to window pixels without a click: a scripted run aims a spell's preview with it (OWW_UI_TEST). */
static void CL_MouseAt_f(void) {
    if (Cmd_Argc() != 3) {
        fprintf(stderr, "usage: mouse_at <x> <y>\n");
        return;
    }
    SDL_PushEvent(&(SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = atoi(Cmd_Argv(1)), .y = atoi(Cmd_Argv(2)) } });
}

/* Presses (1) or lets go (0) of one letter or digit key the way a player does, so a scripted run reaches hotkeys and
 * their release (Quick Cast) through the real key path (OWW_UI_TEST). */
static void CL_KeyPress_f(void) {
    bool const down = Cmd_Argc() == 3 && atoi(Cmd_Argv(2));
    if (Cmd_Argc() != 3 || strlen(Cmd_Argv(1)) != 1 || !isalnum((unsigned char)Cmd_Argv(1)[0])) {
        fprintf(stderr, "usage: key_press <letter or digit> <1 down|0 up>\n");
        return;
    }
    SDL_PushEvent(&(SDL_Event){ .key = { .type = down ? SDL_KEYDOWN : SDL_KEYUP, .state = down ? SDL_PRESSED : SDL_RELEASED,
                                         .keysym = { .sym = tolower((unsigned char)Cmd_Argv(1)[0]) } } });
}

/* `pad <name> <value>`: a virtual controller's button (a, dpup, lb, ..: 1 down, 0 up) or axis (lx, ly, rx, ry, lt, rt:
 * -100 to 100), plugged in at the first use (OWW_UI_TEST). */
#if !defined(__EMSCRIPTEN__) && !defined(__SWITCH__) && SDL_VERSION_ATLEAST(2, 0, 14)
static void CL_Pad_f(void) {
    static cstring_t const axes[] = { "lx", "ly", "rx", "ry", "lt", "rt" };
    static int device = -1;
    if (Cmd_Argc() != 3) { fprintf(stderr, "usage: pad <button or axis> <value>\n"); return; }
    if (device < 0) {
        device = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 16, 0);
        CL_GamepadOpen(device);
    }
    SDL_Event event = { .cbutton = { .which = CL_GamepadInstance() } };
    FOR_LOOP(i, sizeof(axes) / sizeof(*axes)) if (!strcasecmp(axes[i], Cmd_Argv(1))) {
        event.type = SDL_CONTROLLERAXISMOTION, event.caxis.axis = (uint8_t)i;
        event.caxis.value = (int16_t)(atoi(Cmd_Argv(2)) * 327);
    }
    FOR_LOOP(i, CL_GAMEPAD_ROLE_COUNT) if (!event.type && !strcasecmp(gamepad_button_names[i].name, Cmd_Argv(1))) {
        event.type = atoi(Cmd_Argv(2)) ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        event.cbutton.button = (uint8_t)gamepad_button_names[i].button;
    }
    if (event.type) SDL_PushEvent(&event);
}
#endif

/* The pointer and key commands a scripted run drives the window with, only under OWW_UI_TEST=1. */
static void CL_AddUITestCommands(void) {
#if !defined(__EMSCRIPTEN__) && !defined(__SWITCH__) && SDL_VERSION_ATLEAST(2, 0, 14)
    Cmd_AddCommand("pad", CL_Pad_f);
#endif
    Cmd_AddCommand("click_at", CL_ClickAt_f);
    Cmd_AddCommand("mouse_at", CL_MouseAt_f);
    Cmd_AddCommand("key_press", CL_KeyPress_f);
    Cmd_AddCommand("peers", CL_Peers_f);
    CL_EditorInputInit(); /* ed_move, ed_click, ed_key, ed_type, ...: tools/oww_input.py's verbs (cl_editor_input.c) */
}

/* A controller's final A-up can be queued immediately before its device-removal
 * event. If removal follows before the synthetic mouse-up is consumed, move
 * that release off all controls so it clears the press without activating it. */
static void CL_GamepadCancelARelease(void) {
    if (!gamepad_a_pointer_down) return;
    gamepad_a_cancel_release = true;
    if (!gamepad_a_release_pending) {
        gamepad_a_release_pending = true;
        CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT, -1, -1);
    }
}

static void CL_GamepadHandleARelease(SDL_Event *event) {
    if (!event || event->type != SDL_MOUSEBUTTONUP || event->button.button != SDL_BUTTON_LEFT ||
        event->button.which != CL_GAMEPAD_MOUSE_ID || !gamepad_a_release_pending) return;
    if (gamepad_a_cancel_release) event->button.x = event->button.y = -1;
    gamepad_a_pointer_down = false;
    gamepad_a_release_pending = false;
    gamepad_a_cancel_release = false;
}

static void CL_GamepadClick(uint8_t button) {
    int const x = (int)mouse.origin.x, y = (int)mouse.origin.y;
    CL_GamepadDispatchPointer(SDL_MOUSEBUTTONDOWN, button, x, y);
    CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, button, x, y);
}

static void CL_GamepadFaceX(bool down) {
    if (gamepad.x == down) return;
    gamepad.x = down;
    if (down) {
        gamepad.x_radial = SCR_GamepadRadialActive();
        if (gamepad.x_radial) return;
        gamepad.x_radial = CL_PadCardReady() && SCR_PadCardSteered() && SCR_PadCardSecondary();
        if (gamepad.x_radial) return;
    } else if (gamepad.x_radial) {
        gamepad.x_radial = false;
        SCR_GamepadRadialSecondaryClick();
        return;
    }
    CL_GamepadDispatchPointer(down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP,
                             SDL_BUTTON_RIGHT, (int)mouse.origin.x, (int)mouse.origin.y);
}

static void CL_GamepadRightStick(bool down) {
    if (down) Cmd_ExecuteString("zoomdefault");
}

/* Game modules provide command bindings in their config. Keep this input path
 * independent of the command vocabulary owned by any one game. */
static void CL_GamepadExecuteAction(cstring_t cvar, bool append_cursor_point) {
    cstring_t action = Cvar_String(cvar, "");
    char command[CMDARG_LEN];
    if (!action || !*action) return;
    if (append_cursor_point) {
        vec3_t point;
        if (!re.TraceLocation(&cl.viewDef, mouse.origin.x, mouse.origin.y, &point)) return;
        snprintf(command, sizeof(command), "%s %d %d", action, (int)point.x, (int)point.y);
    } else {
        strlcpy(command, action, sizeof(command));
    }
    Cmd_ExecuteString(command);
}

static void CL_GamepadSelectFocusedSubgroup(void) {
    uint32_t entities[CL_SELECTION_CANDIDATE_LIMIT];
    uint32_t count = SCR_GamepadFocusedSubgroup(entities,
                                                sizeof(entities) / sizeof(entities[0]));
    if (count) CL_ApplySelectionCandidates(entities, count);
}

/* The client only sends candidates. The server's existing Select command
 * remains responsible for ownership, visibility and legal membership. */
static void CL_GamepadSelectChange(uint32_t const *ids, uint32_t count, int mode) {
    uint32_t result[CL_SELECTION_CANDIDATE_LIMIT];
    uint32_t n = 0;
    count = MIN(count, CL_SELECTION_CANDIDATE_LIMIT);
    if (mode != 0) FOR_LOOP(i, MIN(cl.selection.num_selected, MAX_SELECTED_ENTITIES)) {
        uint32_t id = cl.selection.entity_nums[i];
        bool remove = false;
        if (mode == -1) FOR_LOOP(j, count) if (ids[j] == id) { remove = true; break; }
        if (!remove && n < sizeof(result) / sizeof(result[0])) result[n++] = id;
    }
    if (mode >= 0) FOR_LOOP(i, count) {
        bool exists = false;
        FOR_LOOP(j, n) if (result[j] == ids[i]) { exists = true; break; }
        if (!exists && n < sizeof(result) / sizeof(result[0])) result[n++] = ids[i];
    }
    CL_ApplySelectionCandidates(result, n);
}

static bool CL_GamepadBulkSelectCandidate(entityState_t const *state, bool include_gatherers) {
    if (!state || !(state->flags & EF_UNIT) || (state->flags & EF_BUILDING)) return false;
    return include_gatherers || !(state->flags & EF_GATHERING);
}

static void CL_GamepadSelectVisible(bool include_gatherers) {
    uint32_t visible[MAX_CLIENT_ENTITIES];
    uint32_t selected[MAX_CLIENT_ENTITIES];
    size2_t const win = re.GetWindowSize();
    rect_t const view = { cl.viewDef.viewport.x * win.width,
        (1.0f - cl.viewDef.viewport.y - cl.viewDef.viewport.h) * win.height,
        cl.viewDef.viewport.w * win.width, cl.viewDef.viewport.h * win.height };
    uint32_t n = re.EntitiesInRect(&cl.viewDef, &view, sizeof(visible) / sizeof(visible[0]), visible);
    uint32_t selected_count = 0;
    FOR_LOOP(i, n) {
        uint32_t const id = visible[i];
        if (!id || id >= MAX_CLIENT_ENTITIES || selected_count >= MAX_CLIENT_ENTITIES) continue;
        entityState_t const *state = &cl.ents[id].current;
        if (!CL_GamepadBulkSelectCandidate(state, include_gatherers)) continue;
        selected[selected_count++] = id;
    }
    CL_ApplySelectionCandidates(selected, selected_count);
}

static void CL_GamepadDpadAction(int direction) {
    static cstring_t const actions[] = {
        "cl_gamepad_dpad_up_action", "cl_gamepad_dpad_right_action",
        "cl_gamepad_dpad_down_action", "cl_gamepad_dpad_left_action",
    };
    static cstring_t const cursor_point[] = {
        "cl_gamepad_dpad_up_cursor_point", "cl_gamepad_dpad_right_cursor_point",
        "cl_gamepad_dpad_down_cursor_point", "cl_gamepad_dpad_left_cursor_point",
    };
    if (direction < 0 || direction >= (int)(sizeof(actions) / sizeof(actions[0]))) return;
    CL_GamepadExecuteAction(actions[direction], Cvar_Integer(cursor_point[direction], 0) != 0);
}

static void CL_GamepadSameType(int mode) {
    uint32_t anchor;
    static uint32_t candidates[MAX_CLIENT_ENTITIES];
    uint32_t result[CL_SELECTION_CANDIDATE_LIMIT];
    uint32_t n, found = 0, target_type;
    size2_t const win = re.GetWindowSize();
    rect_t const view = { cl.viewDef.viewport.x * win.width,
        (1.0f - cl.viewDef.viewport.y - cl.viewDef.viewport.h) * win.height,
        cl.viewDef.viewport.w * win.width, cl.viewDef.viewport.h * win.height };
    if (!re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &anchor) ||
        !anchor || anchor >= MAX_CLIENT_ENTITIES) return;
    target_type = cl.ents[anchor].current.class_id;
    if (!target_type) return;
    n = MIN(re.EntitiesInRect(&cl.viewDef, &view, sizeof(candidates) / sizeof(candidates[0]), candidates),
            sizeof(candidates) / sizeof(candidates[0]));
    FOR_LOOP(i, n) {
        uint32_t id = candidates[i];
        if (id && id < MAX_CLIENT_ENTITIES && cl.ents[id].current.class_id == target_type &&
            found < sizeof(result) / sizeof(result[0]))
            result[found++] = id;
    }
    CL_GamepadSelectChange(result, found, mode);
}

static bool CL_GamepadProjectedPoint(vec3_t point, vec2_t *out) {
    float const *m = cl.viewDef.viewProjectionMatrix.v;
    size2_t const win = re.GetWindowSize();
    float cx = m[0] * point.x + m[4] * point.y + m[8] * point.z + m[12];
    float cy = m[1] * point.x + m[5] * point.y + m[9] * point.z + m[13];
    float cw = m[3] * point.x + m[7] * point.y + m[11] * point.z + m[15];
    if (cw <= 0.0001f) return false;
    out->x = (cl.viewDef.viewport.x + (cx / cw * 0.5f + 0.5f) * cl.viewDef.viewport.w) * win.width;
    out->y = (1.0f - cl.viewDef.viewport.y - (cy / cw * 0.5f + 0.5f) * cl.viewDef.viewport.h) * win.height;
    return true;
}

/* A held A paints units through a circular *screen-space* brush. Only when
 * held do we scan nearby rendered candidates; idle scanning is event-driven. */
static void CL_GamepadPaintFrame(void) {
    size2_t win;
    rect_t box;
    float radius;
    uint32_t visible[MAX_CLIENT_ENTITIES];
    uint32_t count, previous_painted_count;
    bool const was_painting = gamepad.paint;
    if (!gamepad.a || gamepad.card_a || !CL_GameplayInputReady() || SCR_GamepadRadialActive() ||
        (uint32_t)(SDL_GetTicks() - gamepad.a_pressed) <
                 (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_hold_ms", 180))) return;
    if (!was_painting) {
        if (CL_MouseOverGameplayUI()) return;
        gamepad.paint_remove = gamepad.lt;
        gamepad.paint_additive = gamepad.rt && !gamepad.paint_remove;
    }
    gamepad.paint = true;
    radius = MAX(24.0f, MIN(200.0f, Cvar_Value("cl_gamepad_paint_radius", 72)));
    SCR_GamepadSelectionCircle(mouse.origin, radius, true);
    win = re.GetWindowSize();
    if (win.width <= 0 || win.height <= 0) return;
    box = (rect_t){ mouse.origin.x - radius, mouse.origin.y - radius, radius * 2, radius * 2 };
    count = re.EntitiesInRect(&cl.viewDef, &box, sizeof(visible) / sizeof(visible[0]), visible);
    count = MIN(count, sizeof(visible) / sizeof(visible[0]));
    previous_painted_count = gamepad.painted_count;
    FOR_LOOP(i, count) {
        uint32_t id = visible[i];
        vec2_t screen;
        bool exists = false;
        if (!id || id >= MAX_CLIENT_ENTITIES || !cl.ents[id].current.model ||
            !CL_GamepadProjectedPoint(cl.ents[id].current.origin, &screen)) continue;
        float dx = screen.x - mouse.origin.x, dy = screen.y - mouse.origin.y;
        if (dx * dx + dy * dy > radius * radius) continue;
        FOR_LOOP(j, gamepad.painted_count) if (gamepad.painted[j] == id) { exists = true; break; }
        if (!exists && gamepad.painted_count < sizeof(gamepad.painted) / sizeof(gamepad.painted[0]))
            gamepad.painted[gamepad.painted_count++] = id;
    }
    /* Preserve the current selection until the brush first touches a unit.
     * LT latches remove mode, RT additive mode; otherwise the first hit replaces
     * selection and subsequent newly touched units extend that painted set. */
    if (gamepad.painted_count > 0 &&
        (!was_painting || gamepad.painted_count != previous_painted_count)) {
        if (gamepad.paint_remove)
            CL_GamepadSelectChange(gamepad.painted, gamepad.painted_count, -1);
        else if (gamepad.paint_additive)
            CL_GamepadSelectChange(gamepad.painted, gamepad.painted_count, 1);
        else
            CL_ApplySelectionCandidates(gamepad.painted, gamepad.painted_count);
    }
}

static void CL_GamepadFaceA(bool down, uint32_t time) {
    if (down) {
        if (gamepad.a) return;
        if (gamepad.rt) gamepad.rt_used = true;
        gamepad.a = true; gamepad.a_pressed = time;
        gamepad.painted_count = 0;
        gamepad.paint = gamepad.paint_additive = gamepad.paint_remove = false;
        if (gamepad.lt) gamepad.lt_used = true;
        if (SCR_GamepadRadialActive()) return;
        if (CL_PadCardTakesA()) {
            gamepad.card_a = true;
            SCR_PadCardHold(true);
            return;
        }
        if (CL_GamepadModal()) {
            gamepad_a_pointer_down = true;
            CL_GamepadDispatchPointer(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT,
                    (int)mouse.origin.x, (int)mouse.origin.y);
        }
        return;
    }
    if (!gamepad.a) return;
    gamepad.a = false;
    if (gamepad.card_a) {
        bool const press = CL_PadCardTakesA();
        gamepad.card_a = false;
        gamepad.last_a_released = 0;
        SCR_PadCardHold(false);
        if (press) SCR_PadCardPress();
        return;
    }
    if (gamepad_a_pointer_down) {
        gamepad_a_release_pending = true;
        if (CL_GamepadModal())
            CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT,
                                      (int)mouse.origin.x, (int)mouse.origin.y);
        else {
            gamepad_a_cancel_release = true;
            CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT, -1, -1);
        }
        return;
    }
    if (SCR_GamepadRadialActive()) {
        gamepad.left_stick_neutral_required = gamepad.lx != 0.0f || gamepad.ly != 0.0f;
        SCR_GamepadRadialRelease();
        gamepad.last_a_released = 0;
        return;
    }
    SCR_GamepadSelectionCircle(mouse.origin, 0, false);
    if (CL_GamepadModal()) {
        gamepad.last_a_released = 0;
        return;
    }
    if (gamepad.status_panel_mode) {
        gamepad.last_a_released = 0;
        CL_GamepadClick(SDL_BUTTON_LEFT);
        CL_GamepadExitStatusPanelMode();
        return;
    }
    if (gamepad.build_queue_mode) {
        gamepad.last_a_released = 0;
        CL_GamepadClick(SDL_BUTTON_LEFT);
        CL_GamepadExitBuildQueueMode();
        return;
    }
    if (!CL_GameplayInputReady()) { gamepad.last_a_released = 0; return; }
    if (gamepad.paint) {
        /* The paint path already replaced selection continuously while A was held. */
        gamepad.last_a_released = 0;
        return;
    }
    /* A second click on a HUD button must not select units behind the button. */
    if (CL_MouseOverGameplayUI()) {
        gamepad.last_a_released = 0;
        CL_GamepadClick(SDL_BUTTON_LEFT);
        return;
    }
    if (gamepad.last_a_released && time - gamepad.last_a_released <=
                                     (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_double_ms", 350))) {
        CL_GamepadSameType(gamepad.rt ? 1 : 0);
        gamepad.last_a_released = 0;
    } else if (gamepad.rt) {
        uint32_t ent;
        if (re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &ent))
            CL_GamepadSelectChange(&ent, 1, 1);
        gamepad.last_a_released = 0;
    } else {
        CL_GamepadClick(SDL_BUTTON_LEFT);
    }
    if (!gamepad.rt) gamepad.last_a_released = time;
}

static void CL_GamepadFaceB(bool down, uint32_t time) {
    if (down) { if (gamepad.b) return; gamepad.b = true; if (gamepad.rt) gamepad.rt_used = true; return; }
    if (!gamepad.b) return;
    gamepad.b = false;
    if (SCR_GamepadRadialActive()) {
        gamepad.left_stick_neutral_required = gamepad.lx != 0.0f || gamepad.ly != 0.0f;
        SCR_GamepadRadialCancel();
        return;
    }
    if (gamepad.status_panel_mode) {
        CL_GamepadExitStatusPanelMode();
        return;
    }
    if (gamepad.build_queue_mode) {
        CL_GamepadExitBuildQueueMode();
        return;
    }
    if (CL_PadCardReady() && !SCR_PadCardMenu() && SCR_PadCardActive() && SCR_PadCardWant(false)) return;
    if (gamepad.rt && CL_GameplayInputReady()) {
        if (gamepad.last_b_released && time - gamepad.last_b_released <=
            (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_double_ms", 350))) {
            CL_GamepadSameType(-1);
            gamepad.last_b_released = 0;
        } else {
            uint32_t ent;
            if (re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &ent))
                CL_GamepadSelectChange(&ent, 1, -1);
        }
        gamepad.last_b_released = time;
    } else {
        /* Escape goes through normal key dispatch, including modal windows. */
        CL_InputKeyEvent(K_ESCAPE, 0, true, time);
        CL_InputKeyEvent(K_ESCAPE, 0, false, time);
    }
}

static void CL_PadMenuPoint(vec2_t to) {
    uiCanvas_t const *canvas = CL_Canvas();
    mouse.origin = (vec2_t){ canvas->scene.w > 0.0f ? to.x * canvas->window.width / canvas->scene.w : 0.0f,
                             canvas->scene.h > 0.0f ? to.y * canvas->window.height / canvas->scene.h : 0.0f };
    CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0, (int)mouse.origin.x, (int)mouse.origin.y);
}

/* The pointer to the next control of the dialog over the game; false with nowhere to go. */
static bool CL_PadMenuMove(int d, bool held) {
    vec2_t const from = SCR_ScreenToUI((int)mouse.origin.x, (int)mouse.origin.y);
    vec2_t to;
    if (!(CL_WindowModalActive() ? CL_WindowGamepadNavigate(d, from, &to, held) : SCR_GamepadNavigate(d, from, &to))) return false;
    CL_PadMenuPoint(to);
    return true;
}

/* The same in the main menu, which has its own frames. */
static bool CL_PadInMenu(void) { return CL_MenuActive() && cls.key_dest == key_menu && menu.GamepadNavigate; }
static bool CL_PadNativeMenuMove(int d) {
    int x, y;
    if (!menu.GamepadNavigate(d, (int)mouse.origin.x, (int)mouse.origin.y, &x, &y)) return false;
    mouse.origin = (vec2_t){ (float)x, (float)y };
    CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0, x, y);
    return true;
}

/* L and R in a menu with tabs: the one beside it. The main menu's screens take the key and may do nothing with it. */
static bool CL_PadStepTab(int step, uint32_t time) {
    if (!CL_PadInMenu() || !menu.KeyEvent) return CL_WindowModalActive() && CL_WindowStepTab(step);
    menu.KeyEvent(step > 0 ? MENU_KEY_TAB_AFTER : MENU_KEY_TAB_BEFORE, 0, true, time);
    return true;
}

/* A held D-pad goes on by itself, in the menu, on the command card and in the window it was pressed in. */
static void CL_PadHeldDpad(void) {
    bool const card = CL_PadCardReady() && SCR_PadCardActive();
    vec2_t to;
    if (CL_WindowPadPopupClosed(SCR_ScreenToUI((int)mouse.origin.x, (int)mouse.origin.y), &to)) CL_PadMenuPoint(to);
    bool const in_menu = CL_PadInMenu();
    if (in_menu) CL_PadNativeMenuMove(MENU_PAD_POPUP_CLOSED);
    if ((!card && !in_menu && !CL_WindowModalActive()) || gamepad.y || (int32_t)(SDL_GetTicks() - gamepad.card_repeat_ms) < 0) return;
    FOR_LOOP(d, 4) if (gamepad.down_dpad[d] && (card || gamepad.menu_dpad == d + 1)) {
        if (card) SCR_PadCardMove(d);
        else if (in_menu) CL_PadNativeMenuMove(d);
        else CL_PadMenuMove(d, true);
        gamepad.card_repeat_ms = SDL_GetTicks() + CL_PAD_CARD_REPEAT_MS;
        return;
    }
}

static void CL_GamepadDpad(int d, bool down, uint32_t time) {
    /* Up=0, right=1, down=2, left=3. Groups occupy 1..4 in this order. */
    if (down) {
        if (gamepad.down_dpad[d]) return;
        gamepad.down_dpad[d] = true; gamepad.dpad_pressed[d] = time; gamepad.menu_dpad = 0;
        gamepad.dpad_group_assigned[d] = false;
        if (gamepad.rt) gamepad.rt_used = true;
        if (gamepad.start) {
            static cstring_t const actions[] = {
                "cl_gamepad_start_dpad_up_action", "cl_gamepad_start_dpad_right_action",
                "cl_gamepad_start_dpad_down_action", "cl_gamepad_start_dpad_left_action",
            };
            CL_GamepadExecuteAction(actions[d], false);
            return;
        }
        if (gamepad.status_panel_mode || gamepad.build_queue_mode) {
            vec2_t destination;
            bool const moved = gamepad.build_queue_mode
                ? SCR_GamepadBuildQueueMove(d, &destination)
                : SCR_GamepadStatusPanelMove(d, &destination);
            if (moved) {
                mouse.origin = destination;
                CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0,
                                          (int)destination.x, (int)destination.y);
            }
            return;
        }
        if (CL_GamepadModal() || SCR_GamepadRadialActive()) {
            if (gamepad.y || SCR_GamepadRadialActive()) return;
            if (CL_PadInMenu() && CL_PadNativeMenuMove(d)) {
                gamepad.menu_dpad = d + 1;
                gamepad.card_repeat_ms = time + CL_PAD_CARD_DELAY_MS;
                return;
            }
            if (CL_PadMenuMove(d, false)) {
                gamepad.menu_dpad = d + 1;
                gamepad.card_repeat_ms = time + CL_PAD_CARD_DELAY_MS;
            } else if (CL_MenuActive() && cls.key_dest == key_menu) {
                /* Native menus expose keyboard focus but not server-authored
                 * layout frames; forward their ordinary arrow navigation. */
                keyCode_t key = d == 0 ? K_UPARROW : d == 1 ? K_RIGHTARROW :
                                d == 2 ? K_DOWNARROW : K_LEFTARROW;
                CL_InputKeyEvent(key, 0, true, time);
                CL_InputKeyEvent(key, 0, false, time);
            }
            return;
        }
        if (gamepad.lt) {
            gamepad.dpad_hero_shortcut[d] = true;
            gamepad.lt_used = true;
            if (gamepad.rt) gamepad.rt_used = true;
            if (CL_GameplayInputReady()) {
                keyCode_t const key = (keyCode_t)(K_F1 + d);
                CL_InputKeyEvent(key, 0, true, time);
                CL_InputKeyEvent(key, 0, false, time);
            }
            return;
        }
        if (gamepad.rt) return; /* decide tap vs hold at release */
        if (!CL_GameplayInputReady()) return;
        if (CL_PadCardReady() && (SCR_PadCardTakePointer(mouse.origin) || SCR_PadCardActive())) {
            SCR_PadCardMove(d);
            gamepad.card_repeat_ms = time + CL_PAD_CARD_DELAY_MS;
            return;
        }
        CL_GamepadDpadAction(d);
        return;
    }
    if (!gamepad.down_dpad[d]) return;
    gamepad.down_dpad[d] = false;
    if (gamepad.dpad_group_assigned[d]) {
        gamepad.dpad_group_assigned[d] = false;
        return;
    }
    if (gamepad.dpad_hero_shortcut[d]) {
        gamepad.dpad_hero_shortcut[d] = false;
        return;
    }
    if (gamepad.start || !gamepad.rt || !CL_GameplayInputReady() || CL_GamepadModal()) return;
    char command[40];
    bool assign = time - gamepad.dpad_pressed[d] >=
        (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_group_hold_ms", 550));
    snprintf(command, sizeof(command), assign ? "group assign %d" : "group %d", d + 1);
    Cmd_ExecuteString(command);
}

static void CL_GamepadStatusPanelMove(int direction) {
    vec2_t destination;
    if (!SCR_GamepadStatusPanelMove(direction, &destination)) return;
    mouse.origin = destination;
    CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0, (int)destination.x, (int)destination.y);
}

static SDL_GameControllerButton CL_GamepadFace(SDL_GameControllerButton button) {
    if (!Cvar_Integer("cl_gamepad_nintendo", 0)) return button;
    if (button == SDL_CONTROLLER_BUTTON_A) return SDL_CONTROLLER_BUTTON_B;
    if (button == SDL_CONTROLLER_BUTTON_B) return SDL_CONTROLLER_BUTTON_A;
    if (button == SDL_CONTROLLER_BUTTON_X) return SDL_CONTROLLER_BUTTON_Y;
    if (button == SDL_CONTROLLER_BUTTON_Y) return SDL_CONTROLLER_BUTTON_X;
    return button;
}

/* Built-in controller roles. Nothing reaches them by button identity: config.cfg
 * binds each physical button to a verb with `bind`. */
/* + opens the game menu; tapped twice, the cheats (cl_gamepad_start_double_action), where a game has any. */
static void CL_PadStartTap(uint32_t ts) {
    bool const twice = gamepad.start_tapped && ts - gamepad.start_tapped < CL_PAD_DOUBLE_TAP_MS &&
                       *Cvar_String("cl_gamepad_start_double_action", "");
    gamepad.start_tapped = twice ? 0 : MAX(ts, 1);
    CL_GamepadExecuteAction(twice ? "cl_gamepad_start_double_action" : "cl_gamepad_start_tap_action", false);
}

static void CL_GamepadRole(int button, bool down, uint32_t ts) {
    /* A Start press is a tap unless another controller button joins it. This
     * keeps the Start action deferred until release, so modifier chords win. */
    if (down && gamepad.start && button != SDL_CONTROLLER_BUTTON_START)
        gamepad.start_used = true;
    if (button == CL_GAMEPAD_LT) {
                if (down && !gamepad.lt) {
                    gamepad.lt_used = gamepad.start || gamepad.rt || gamepad.y || SCR_GamepadRadialActive() ||
                                      Cvar_Integer("cl_gamepad_cursor", 0);
                    if (gamepad.start) CL_GamepadExecuteAction("cl_gamepad_start_left_trigger_action", false);
                    if (gamepad.rt) {
                        gamepad.rt_used = true;
                        if (!gamepad.start && !gamepad.y && !SCR_GamepadRadialActive() &&
                            CL_GameplayInputReady()) CL_GamepadSelectFocusedSubgroup();
                    }
                }
                if (!down && gamepad.lt) {
                    if (!gamepad.lt_used && CL_GameplayInputReady())
                        CL_GamepadExecuteAction("cl_gamepad_left_trigger_tap_action", false);
                    gamepad.lt_used = false;
                }
                gamepad.lt = down;
        return;
    }
    if (button == CL_GAMEPAD_RT) {
                if (down && !gamepad.rt) {
                    gamepad.rt_used = gamepad.start || gamepad.y || SCR_GamepadRadialActive();
                    if (gamepad.start) CL_GamepadExecuteAction("cl_gamepad_start_right_trigger_action", false);
                    else if (SCR_GamepadRadialActive()) SCR_GamepadRadialNextPage();
                    if (gamepad.lt) {
                        gamepad.lt_used = true;
                        gamepad.rt_used = true;
                        if (!gamepad.start && !gamepad.y && !SCR_GamepadRadialActive() &&
                            CL_GameplayInputReady()) CL_GamepadSelectFocusedSubgroup();
                    }
                }
                if (!down && gamepad.rt) {
                    if (!gamepad.rt_used && CL_GameplayInputReady())
                        CL_GamepadExecuteAction("cl_gamepad_right_trigger_tap_action", false);
                    gamepad.rt_used = false;
                }
                gamepad.rt = down;
        return;
    }
    if (down && gamepad.lt) gamepad.lt_used = true;
    if (down && button != SDL_CONTROLLER_BUTTON_LEFTSHOULDER) CL_GamepadPrepareCursor();
    if (button == SDL_CONTROLLER_BUTTON_DPAD_UP || button == SDL_CONTROLLER_BUTTON_DPAD_DOWN ||
        button == SDL_CONTROLLER_BUTTON_DPAD_LEFT || button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT) {
        int const dir = button == SDL_CONTROLLER_BUTTON_DPAD_UP ? 0 :
                        button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT ? 1 :
                        button == SDL_CONTROLLER_BUTTON_DPAD_DOWN ? 2 : 3;
        CL_GamepadDpad(dir, down, ts);
        return;
    }
    if (down && (button == SDL_CONTROLLER_BUTTON_LEFTSHOULDER || button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) &&
        !gamepad.start && CL_PadStepTab(button == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER ? 1 : -1, ts)) return;
    switch (button) {
        case SDL_CONTROLLER_BUTTON_BACK:
            if (gamepad.back == down) break;
            gamepad.back = down;
            if (down) {
                if (gamepad.start) {
                    Cmd_ExecuteString("quit");
                } else {
                    CL_InputKeyEvent(K_ESCAPE, 0, true, ts);
                    CL_InputKeyEvent(K_ESCAPE, 0, false, ts);
                }
            }
            break;
        case SDL_CONTROLLER_BUTTON_A: CL_GamepadFaceA(down, ts); break;
        case SDL_CONTROLLER_BUTTON_B: CL_GamepadFaceB(down, ts); break;
        case SDL_CONTROLLER_BUTTON_X: CL_GamepadFaceX(down); break;
        case SDL_CONTROLLER_BUTTON_Y:
            if (gamepad.y == down) break;
            if (down && gamepad.rt) gamepad.rt_used = true;
            gamepad.y = down;
            if (down) {
                gamepad.y_pressed = ts;
                gamepad.y_radial_hold = false;
                gamepad.y_radial_closed = SCR_GamepadRadialActive();
                if (gamepad.lb && !gamepad.start) {
                    gamepad.y_repeat_spell = true;
                    gamepad.y_radial_hold = true;
                    gamepad.lb_used = true;
                    SCR_GamepadRadialCancel();
                    CL_GamepadExecuteAction("cl_gamepad_repeat_cast_action", false);
                    break;
                }
                if (gamepad.y_radial_closed) {
                    gamepad.left_stick_neutral_required = gamepad.lx != 0.0f || gamepad.ly != 0.0f;
                    gamepad.y_radial_hold = true;
                    SCR_GamepadRadialCancel();
                }
            } else {
                if (gamepad.y_repeat_spell) {
                    gamepad.y_repeat_spell = false;
                    gamepad.y_radial_hold = false;
                    break;
                }
                if (gamepad.y_radial_closed) {
                    gamepad.y_radial_closed = false;
                    gamepad.y_radial_hold = false;
                    break;
                }
                bool const held = Cvar_Integer("cl_gamepad_radial_hold_confirm", 1) &&
                    (gamepad.y_radial_hold ||
                     ts - gamepad.y_pressed >= CL_GAMEPAD_RADIAL_HOLD_MS);
                if (held) {
                    if (!SCR_GamepadRadialActive() && CL_GameplayInputReady() && cl.selection.num_selected)
                        SCR_GamepadRadialOpen();
                    if (SCR_GamepadRadialActive()) {
                        SCR_GamepadRadialSetAxis(gamepad.lx, gamepad.ly);
                        gamepad.left_stick_neutral_required = gamepad.lx != 0.0f || gamepad.ly != 0.0f;
                        SCR_GamepadRadialRelease();
                    }
                } else if (!SCR_GamepadRadialActive() && CL_GameplayInputReady() && cl.selection.num_selected) {
                    SCR_GamepadRadialOpen();
                }
                gamepad.y_radial_hold = false;
                gamepad.y_radial_closed = false;
            }
            break;
        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
            if (gamepad.rb == down) break;
            gamepad.rb = down;
            if (down) {
                gamepad.rb_used = gamepad.start;
                if (gamepad.start) CL_GamepadExecuteAction("cl_gamepad_start_right_shoulder_action", false);
            } else {
                if (!gamepad.rb_used && !gamepad.start && CL_GameplayInputReady()) {
                    uint32_t const double_ms = (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_double_ms", 350));
                    if (gamepad.last_rb_released &&
                        ts - gamepad.last_rb_released <= double_ms) {
                        CL_GamepadSelectVisible(true);
                        gamepad.last_rb_released = 0;
                    } else {
                        CL_GamepadSelectVisible(false);
                        gamepad.last_rb_released = ts;
                    }
                }
                gamepad.rb_used = false;
            }
            break;
        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
            if (gamepad.lb == down) break;
            gamepad.lb = down;
            if (down) {
                if (gamepad.build_queue_mode) {
                    CL_GamepadExitBuildQueueMode();
                    SCR_PadCardWant(true); /* the queue, then what else can be trained */
                    gamepad.lb_used = true;
                    break;
                }
                gamepad.lb_used = false;
                gamepad.lb_pressed = ts;
                if (gamepad.start) CL_GamepadExecuteAction("cl_gamepad_start_left_shoulder_action", false);
                else if (gamepad.y) {
                    gamepad.y_repeat_spell = true;
                    gamepad.y_radial_hold = true;
                    gamepad.lb_used = true;
                    SCR_GamepadRadialCancel();
                    CL_GamepadExecuteAction("cl_gamepad_repeat_cast_action", false);
                }
            } else if (!gamepad.start &&
                       ts - gamepad.lb_pressed <= CL_GAMEPAD_LB_TAP_MS &&
                       !gamepad.lb_used && CL_GameplayInputReady()) {
                gamepad.status_panel_mode = false;
                gamepad.build_queue_mode = false;
                gamepad.status_stick_direction = -1;
                gamepad.status_stick_next_ms = 0;
                if (SCR_PadCardWant(false)) break;
                if (SCR_GamepadBuildQueueCursor(&mouse.origin)) gamepad.build_queue_mode = true;
                else if (SCR_GamepadStatusPanelCursor(&mouse.origin)) gamepad.status_panel_mode = true;
                if (gamepad.status_panel_mode || gamepad.build_queue_mode)
                    CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0,
                        (int)mouse.origin.x, (int)mouse.origin.y);
                else if (!SCR_PadCardWant(true)) CL_GamepadCenterCursor(); /* one unit: its command card */
            }
            gamepad.lb_used = false;
            break;
        case SDL_CONTROLLER_BUTTON_RIGHTSTICK:
            CL_GamepadRightStick(down);
            break;
        case SDL_CONTROLLER_BUTTON_LEFTSTICK: break;
        case SDL_CONTROLLER_BUTTON_START:
            if (gamepad.start == down) break;
            gamepad.start = down;
            if (down && gamepad.back) {
                gamepad.start_used = true;
                Cmd_ExecuteString("quit");
            }
            else if (down && CL_PadStartJoined())
                gamepad.start_used = true;
            if (down && (gamepad.down_dpad[0] || gamepad.down_dpad[1] ||
                         gamepad.down_dpad[2] || gamepad.down_dpad[3]))
                gamepad.start_used = true;
            if (!down && !gamepad.start_used) CL_PadStartTap(ts);
            if (!down) gamepad.start_used = false;
            if (down && gamepad.rt) gamepad.rt_used = true;
            if (down && gamepad.lt) gamepad.lt_used = true;
            if (down && gamepad.rb) gamepad.rb_used = true;
            if (down && gamepad.lb) gamepad.lb_used = true;
            break;
        case SDL_CONTROLLER_BUTTON_GUIDE: break;
        default: break;
    }
}

/* Controller verbs. +select and +smart are the mouse commands themselves: bound
 * to a controller key they take the pad route (virtual cursor, paint, radial). */
static struct { cstring_t name; int role; } const gamepad_commands[] = {
    {"cancel", SDL_CONTROLLER_BUTTON_B}, {"radial", SDL_CONTROLLER_BUTTON_Y},
    {"statuspanel", SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {"selectvisible", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
    {"selectremove", CL_GAMEPAD_LT}, {"selectadd", CL_GAMEPAD_RT},
    {"system", SDL_CONTROLLER_BUTTON_START}, {"escape", SDL_CONTROLLER_BUTTON_BACK},
    {"dpadup", SDL_CONTROLLER_BUTTON_DPAD_UP}, {"dpadright", SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
    {"dpaddown", SDL_CONTROLLER_BUTTON_DPAD_DOWN}, {"dpadleft", SDL_CONTROLLER_BUTTON_DPAD_LEFT},
};

static void CL_SendOrderQueueReleaseOnShiftUp(int sym, SDL_Keymod mods);
#include "cl_gamepad_layers.inc"

static uint32_t CL_GamepadCommandTime(void) {
    return Cmd_Argc() >= 3 ? (uint32_t)strtoul(Cmd_Argv(2), NULL, 10) : SDL_GetTicks();
}

static void CL_GamepadCommand_f(void) {
    cstring_t name = Cmd_Argv(0);
    FOR_LOOP(i, sizeof(gamepad_commands) / sizeof(*gamepad_commands))
        if (!strcasecmp(gamepad_commands[i].name, name + 1)) {
            CL_GamepadRole(gamepad_commands[i].role, name[0] == '+', CL_GamepadCommandTime());
            return;
        }
}

/* True when a mouse command was triggered by a controller key (JOY*, AUX*). */
static bool CL_GamepadKeyCommand(int role, bool down) {
    int const key = Cmd_Argc() >= 2 ? atoi(Cmd_Argv(1)) : 0;
    if (!Key_IsPaddle(key) && (key < K_JOY_A || key > K_AUX32)) return false;
    CL_GamepadRole(role, down, CL_GamepadCommandTime());
    return true;
}

#ifndef __EMSCRIPTEN__
static SDL_JoystickID CL_GamepadInstance(void) {
    if (gamepad.controller) return SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gamepad.controller));
    if (gamepad.joystick) return SDL_JoystickInstanceID(gamepad.joystick);
    return -1;
}
#endif

/* All sources reach these logical axes, including relative pulses from raw joystick mappings. */
static void CL_GamepadAxisEvent(SDL_ControllerAxisEvent const *event) {
    float const axis = CL_GamepadAxis(event->value);
    switch (event->axis) {
        case SDL_CONTROLLER_AXIS_LEFTX: gamepad.lx = axis; gamepad.tilt.x = event->value / 32767.0f; break;
        case SDL_CONTROLLER_AXIS_LEFTY: gamepad.ly = axis; gamepad.tilt.y = event->value / 32767.0f; break;
        case SDL_CONTROLLER_AXIS_RIGHTX: gamepad.rx = axis; break;
        case SDL_CONTROLLER_AXIS_RIGHTY: gamepad.ry = axis; break;
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: CL_GamepadPress(CL_GAMEPAD_LT, axis > 0.5f, event->timestamp); break;
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: CL_GamepadPress(CL_GAMEPAD_RT, axis > 0.5f, event->timestamp); break;
        default: return;
    }
    if (gamepad.left_stick_neutral_required && gamepad.lx == 0.0f && gamepad.ly == 0.0f)
        gamepad.left_stick_neutral_required = false;
    if (axis != 0 && !CL_GamepadModal()) {
        if (!Cvar_Integer("cl_gamepad_cursor", 0) && event->axis <= SDL_CONTROLLER_AXIS_RIGHTY)
            gamepad.cursor.active = false;
        CL_GamepadPrepareCursor();
    }
    if (SCR_GamepadRadialActive()) SCR_GamepadRadialSetAxis(gamepad.lx, gamepad.ly);
}

/* Controller events are consumed before the mouse/touch dispatch loop. */
static bool CL_GamepadEvent(SDL_Event const *event) {
    bool down;
    SDL_GameControllerButton button;
    if (event->type == SDL_CONTROLLERDEVICEADDED || event->type == SDL_JOYDEVICEADDED) {
#ifndef __EMSCRIPTEN__
        CL_GamepadOpen(event->cdevice.which);
#endif
        return true;
    }
    if (event->type == SDL_CONTROLLERDEVICEREMOVED || event->type == SDL_JOYDEVICEREMOVED) {
#ifndef __EMSCRIPTEN__
        if (CL_GamepadInstance() == event->cdevice.which) CL_GamepadDetach();
#endif
        return true;
    }
    /* Keep hotplug live in the background, but never latch a new stick position or chord after focus loss. */
    if (!input.focus) return false;
#ifndef __EMSCRIPTEN__
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (event->type == SDL_CONTROLLERTOUCHPADDOWN || event->type == SDL_CONTROLLERTOUCHPADMOTION ||
        event->type == SDL_CONTROLLERTOUCHPADUP) {
        if (!gamepad.controller || CL_GamepadInstance() != event->ctouchpad.which || !Cvar_Integer("cl_gamepad", 0))
            return true;
        if (!CL_GamepadPointerReady()) gamepad.cursor.touching = false;
        else if (CL_PadCursorTouch(&gamepad.cursor, &event->ctouchpad)) CL_GamepadMotion();
        return true;
    }
#endif
    if (event->type == SDL_JOYBUTTONDOWN || event->type == SDL_JOYBUTTONUP ||
        event->type == SDL_JOYHATMOTION || event->type == SDL_JOYAXISMOTION) {
        /* Raw pads only; mapped controllers report through SDL_CONTROLLER*. */
        if (!gamepad.joystick || !Cvar_Integer("cl_gamepad", 0) ||
            SDL_JoystickInstanceID(gamepad.joystick) != event->jbutton.which) return true;
        if (event->type == SDL_JOYBUTTONDOWN || event->type == SDL_JOYBUTTONUP) {
            if (event->jbutton.button < 32)
                CL_GamepadKey(K_AUX1 + event->jbutton.button, event->type == SDL_JOYBUTTONDOWN, event->jbutton.timestamp);
        } else if (event->type == SDL_JOYHATMOTION) {
            static uint8_t const hat_bits[4] = {SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT};
            if (event->jhat.hat != 0) return true;
            FOR_LOOP(i, 4) {
                bool const now = (event->jhat.value & hat_bits[i]) != 0;
                if (now != ((gamepad.hat & hat_bits[i]) != 0))
                    CL_GamepadKey(K_AUX1 + 28 + (int)i, now, event->jhat.timestamp); /* Q2: POV = AUX29..32 */
            }
            gamepad.hat = event->jhat.value;
        } else {
            static int const logical[5] = {-1, SDL_CONTROLLER_AXIS_LEFTY, SDL_CONTROLLER_AXIS_RIGHTY,
                                           SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_RIGHTX};
            int const raw_axis = event->jaxis.axis;
            if (raw_axis >= JOY_MAX_AXES) return true;
            int const code = joy_map.control[raw_axis];
            if (code >= 1 && code <= 4) {
                float n = event->jaxis.value < 0 ? event->jaxis.value / 32768.0f : event->jaxis.value / 32767.0f;
                if (joy_map.relative[raw_axis]) { /* trackball: speed from the change since last event */
                    float const delta = (float)(event->jaxis.value - gamepad.raw_last[raw_axis]);
                    gamepad.raw_last[raw_axis] = event->jaxis.value;
                    n = MAX(-1.0f, MIN(1.0f, delta / 1024.0f));
                }
                n = fabsf(n) < joy_map.threshold[code] ? 0.0f : n * joy_map.sensitivity[code];
                n = MAX(-1.0f, MIN(1.0f, n));
                SDL_Event axis = {0};
                axis.type = SDL_CONTROLLERAXISMOTION;
                axis.caxis.timestamp = event->jaxis.timestamp;
                axis.caxis.which = event->jaxis.which;
                axis.caxis.axis = logical[code];
                axis.caxis.value = (int16_t)(n * 32767.0f);
                gamepad_axis_prethresholded = true;
                CL_GamepadEvent(&axis);
                gamepad_axis_prethresholded = false;
                if (joy_map.relative[raw_axis]) { /* hold one frame, then release */
                    int const l = logical[code] == SDL_CONTROLLER_AXIS_LEFTX ? 0 : logical[code] == SDL_CONTROLLER_AXIS_LEFTY ? 1 :
                                  logical[code] == SDL_CONTROLLER_AXIS_RIGHTX ? 2 : 3;
                    gamepad.rel_live[l] = n != 0.0f;
                    gamepad.rel_age[l] = 0;
                }
            }
        }
        return true;
    }
#endif
    if (event->type != SDL_CONTROLLERBUTTONDOWN && event->type != SDL_CONTROLLERBUTTONUP &&
        event->type != SDL_CONTROLLERAXISMOTION) return false;
#ifdef __EMSCRIPTEN__
    /* The browser JS sampler is the sole source of WC3 controller events.
     * Ignore SDL's own browser joystick events to avoid duplicate actions. */
    if (!gamepad.web_dispatch || !gamepad.web_connected || !Cvar_Integer("cl_gamepad", 0)) return true;
#else
    if (CL_GamepadInstance() < 0 || !Cvar_Integer("cl_gamepad", 0) ||
        CL_GamepadInstance() !=
                (event->type == SDL_CONTROLLERAXISMOTION ? event->caxis.which : event->cbutton.which))
        return true;
#endif
    if (event->type == SDL_CONTROLLERAXISMOTION) {
        CL_GamepadAxisEvent(&event->caxis);
        return true;
    }
    down = event->type == SDL_CONTROLLERBUTTONDOWN;
    button = (SDL_GameControllerButton)event->cbutton.button;
    if (button != SDL_CONTROLLER_BUTTON_DPAD_UP && button != SDL_CONTROLLER_BUTTON_DPAD_DOWN &&
        button != SDL_CONTROLLER_BUTTON_DPAD_LEFT && button != SDL_CONTROLLER_BUTTON_DPAD_RIGHT)
        button = CL_GamepadFace(button);
    CL_GamepadPress(button, down, event->cbutton.timestamp);
    return true;
}

#ifdef __EMSCRIPTEN__
/* Reconstruct SDL2 controller events from the page-owned shared snapshot.
 * A latched press with an already released button becomes a down/up pair.
 * Triggers are axes in SDL2 and receive an equivalent short analogue pulse. */
static void CL_GamepadWebFrame(void) {
    webGamepadSnapshot_t state;
    SDL_Event event = {0};
    uint32_t const now = SDL_GetTicks();
    Web_GamepadRead(&state);
    if (!state.connected) {
        if (gamepad.web_connected) CL_GamepadReset();
        gamepad.web_connected = false;
        gamepad.web_buttons = 0;
        memset(gamepad.web_axes, 0, sizeof(gamepad.web_axes));
        return;
    }
    if (gamepad.web_connected && gamepad.web_generation != state.generation)
        CL_GamepadReset(); /* A replacement pad must not inherit held Y/RT/etc. */
    if (!gamepad.web_connected || gamepad.web_generation != state.generation) {
        gamepad.web_connected = true;
        gamepad.web_generation = state.generation;
        gamepad.web_buttons = 0;
        memset(gamepad.web_axes, 0, sizeof(gamepad.web_axes));
    }
    gamepad.web_dispatch = true;
    FOR_LOOP(button, SDL_CONTROLLER_BUTTON_MAX) {
        uint32_t const bit = 1u << button;
        bool const was = (gamepad.web_buttons & bit) != 0;
        bool const down = (state.buttons & bit) != 0;
        bool const pressed = (state.pressed & bit) != 0;
        event.cbutton.timestamp = now;
        event.cbutton.button = button;
        if ((!was && down) || pressed) {
            event.type = SDL_CONTROLLERBUTTONDOWN;
            CL_GamepadEvent(&event);
        }
        if ((was || pressed) && !down) {
            event.type = SDL_CONTROLLERBUTTONUP;
            CL_GamepadEvent(&event);
        }
    }
    FOR_LOOP(axis, BZ_WEB_GAMEPAD_AXES) {
        int16_t const value = (int16_t)MAX(-32768, MIN(32767, state.axes[axis]));
        uint32_t const latch = axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? BZ_WEB_GAMEPAD_TRIG_LEFT :
                               axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT ? BZ_WEB_GAMEPAD_TRIG_RIGHT : 0;
        event.type = SDL_CONTROLLERAXISMOTION;
        event.caxis.timestamp = now;
        event.caxis.axis = axis;
        if (latch && (state.pressed & latch) && value <= 16384) {
            event.caxis.value = 32767;
            CL_GamepadEvent(&event);
        }
        if (value != gamepad.web_axes[axis] || (latch && (state.pressed & latch))) {
            event.caxis.value = value;
            CL_GamepadEvent(&event);
        }
        gamepad.web_axes[axis] = value;
    }
    gamepad.web_buttons = state.buttons;
    gamepad.web_dispatch = false;
}
#endif

/* Drive smooth list/chat scrolling with the right stick in menus and modal dialogs (Steam Deck / controller). */
static void CL_GamepadModalScroll(float dt) {
    if (gamepad.y || SCR_GamepadRadialActive() || gamepad.ry == 0.0f) {
        gamepad.menu_scroll_accumulator = 0.0f;
        gamepad.menu_scroll_active = false;
        return;
    }
    if (!gamepad.menu_scroll_active) {
        gamepad.menu_scroll_active = true;
        gamepad.menu_scroll_accumulator = 0.0f;
        CL_GamepadDispatchWheel(gamepad.ry < 0.0f ? 1 : -1);
        return;
    }
    if (dt <= 0.0f) return;
    float const rate = MAX(1.0f, Cvar_Value("cl_gamepad_menu_scroll_rate", 10.0f));
    gamepad.menu_scroll_accumulator -= gamepad.ry * rate * dt;
    int const ticks = (int)gamepad.menu_scroll_accumulator;
    if (ticks) {
        gamepad.menu_scroll_accumulator -= (float)ticks;
        CL_GamepadDispatchWheel(ticks);
    }
}

/* Another profile runs its file once. The first look only learns which one the saved bindings came from. */
static void CL_GamepadProfile(void) {
    static int applied = -1;
    int const profile = MAX(0, Cvar_Integer("cl_gamepad_profile", 0));
    char name[32], command[CMDARG_LEN + 8];
    if (applied == profile) return;
    bool const first = applied < 0;
    applied = profile;
    snprintf(name, sizeof(name), "cl_gamepad_profile_%d", profile);
    cstring_t const file = Cvar_String(name, "");
    if (first || !*file) return;
    snprintf(command, sizeof(command), "exec %s", file);
    Cmd_ExecuteString(command);
}

/* With the left stick on the pointer, the right one zooms while the second layer (ZL) is held. */
static bool CL_GamepadZooms(void) { return CL_GamepadLeftPoints() && gamepad.layers == KEY_MOD_CTRL; }

static void CL_GamepadFrame(float dt) {
    CL_GamepadProfile();
    CL_PadJoyConMouse();
#ifdef __EMSCRIPTEN__
    if (!Cvar_Integer("cl_gamepad", 0)) {
        if (gamepad.web_connected) CL_GamepadReset();
        gamepad.web_connected = false;
        return;
    }
    CL_GamepadWebFrame();
#else
    if (!gamepad.controller && !gamepad.joystick && Cvar_Integer("cl_gamepad", 0) &&
        (SDL_WasInit(SDL_INIT_GAMECONTROLLER) & SDL_INIT_GAMECONTROLLER))
        FOR_LOOP(i, SDL_NumJoysticks()) CL_GamepadOpen(i);
    if (!Cvar_Integer("cl_gamepad", 0)) {
        if (gamepad.controller || gamepad.joystick) CL_GamepadDetach();
        return;
    }
#endif
    if (input.focus) CL_PadHeldDpad(); /* a press may come from the console or a rebound key, with no controller */
    if (!CL_GamepadConnected() || !input.focus) return;
#ifndef __EMSCRIPTEN__
    FOR_LOOP(l, 4) {
        static int const axes[4] = {SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY,
                                    SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY};
        if (!gamepad.rel_live[l]) continue;
        if (gamepad.rel_age[l]++ < 1) continue;
        gamepad.rel_live[l] = false;
        SDL_Event zero = {0};
        zero.type = SDL_CONTROLLERAXISMOTION;
        zero.caxis.which = CL_GamepadInstance();
        zero.caxis.axis = axes[l];
        CL_GamepadEvent(&zero);
    }
#endif
    CL_ScriptPadStick((vec2_t){ gamepad.lx, gamepad.ly });
    CL_PadLayersFrame();
    CL_PadPeekFrame(SDL_GetTicks());
    if (gamepad.rt && !gamepad.start && CL_GameplayInputReady() && !CL_GamepadModal()) {
        uint32_t const now = SDL_GetTicks();
        uint32_t const hold_ms = (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_group_hold_ms", 550));
        FOR_LOOP(d, 4) {
            if (!gamepad.down_dpad[d] || gamepad.dpad_group_assigned[d] ||
                (uint32_t)(now - gamepad.dpad_pressed[d]) < hold_ms) continue;
            char command[40];
            snprintf(command, sizeof(command), "group assign %d", d + 1);
            Cmd_ExecuteString(command);
            gamepad.dpad_group_assigned[d] = true;
        }
    }
    if (Cvar_Integer("cl_gamepad_radial_hold_confirm", 1) && gamepad.y && !gamepad.y_radial_hold &&
        SDL_GetTicks() - gamepad.y_pressed >= CL_GAMEPAD_RADIAL_HOLD_MS) {
        gamepad.y_radial_hold = true;
        if (!SCR_GamepadRadialActive() && CL_GameplayInputReady() && cl.selection.num_selected)
            SCR_GamepadRadialOpen();
    }
    if (SCR_GamepadRadialActive()) SCR_GamepadRadialSetAxis(gamepad.lx, gamepad.ly);
    if (CL_GamepadModal()) {
        float speed = Cvar_Value("cl_gamepad_menu_cursor_speed", 600);
        if (CL_GamepadLeftPoints() && !gamepad.y && !SCR_GamepadRadialActive()) { /* one pointer, in menus too */
            if (CL_PadCursorStick(&gamepad.cursor, CL_PadPointerStick(), dt)) CL_GamepadMotion();
            speed = 0;
        }
        if (speed && !gamepad.y && !SCR_GamepadRadialActive() && !gamepad.left_stick_neutral_required &&
            (gamepad.lx || gamepad.ly) && dt > 0.0f) {
            size2_t const win = re.GetWindowSize();
            mouse.origin.x = MIN(win.width - 1.0f, MAX(0.0f, mouse.origin.x + gamepad.lx * dt * speed));
            mouse.origin.y = MIN(win.height - 1.0f, MAX(0.0f, mouse.origin.y + gamepad.ly * dt * speed));
            CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0, (int)mouse.origin.x, (int)mouse.origin.y);
        }
        CL_GamepadModalScroll(dt);
        return;
    }
    if (gamepad.status_panel_mode || gamepad.build_queue_mode) {
        float const ax = fabsf(gamepad.lx), ay = fabsf(gamepad.ly);
        int direction = -1;
        uint32_t const now = SDL_GetTicks();
        if (MAX(ax, ay) >= 0.5f)
            direction = ax > ay ? (gamepad.lx > 0.0f ? 1 : 3) :
                                  (gamepad.ly > 0.0f ? 2 : 0);
        if (direction < 0) {
            gamepad.status_stick_direction = -1;
            gamepad.status_stick_next_ms = 0;
        } else if (direction != gamepad.status_stick_direction ||
                   (int32_t)(now - gamepad.status_stick_next_ms) >= 0) {
            if (gamepad.build_queue_mode) {
                vec2_t destination;
                if (SCR_GamepadBuildQueueMove(direction, &destination)) {
                    mouse.origin = destination;
                    CL_GamepadDispatchPointer(SDL_MOUSEMOTION, 0,
                        (int)destination.x, (int)destination.y);
                }
            } else CL_GamepadStatusPanelMove(direction);
            gamepad.status_stick_direction = direction;
            gamepad.status_stick_next_ms = now + 180;
        }
        return;
    }
    if (!CL_GameplayInputReady() && !SCR_GamepadRadialActive()) return;
    bool const left = CL_GamepadLeftPoints(), aim = left || Cvar_Integer("cl_gamepad_cursor", 0);
    vec2_t const stick = left ? CL_PadPointerStick() : (vec2_t){ gamepad.rx, gamepad.ry };
    if (aim && CL_GamepadPointerReady() && CL_PadCursorStick(&gamepad.cursor, stick, dt))
        CL_GamepadMotion();
    CL_GamepadPaintFrame();
    if (dt > 0 && (!aim || CL_GamepadZooms())) {
        /* Coalesce analog zoom changes; avoid sending one tiny camera packet
         * every display frame while the stick is held off centre. */
        if (!SCR_GamepadRadialActive())
            gamepad.zoom_accumulator -= gamepad.ry * Cvar_Value("cl_gamepad_zoom_rate", 3.0f) * dt;
        if (gamepad.ry) gamepad.layer_used |= gamepad.layers;
        if (fabsf(gamepad.zoom_accumulator) >= CL_GAMEPAD_ZOOM_UPDATE_STEPS) {
            CL_ZoomSteps(gamepad.zoom_accumulator, false);
            gamepad.zoom_accumulator = 0.0f;
        }
    }
}

/* A game may publish player-local camera preferences without teaching the
 * universal client its cvar names. Send them before `begin` so the game can
 * apply them to the initial server-authored camera sample. */
void CL_SendCameraPreference(void) {
    float user_default, user_maximum;
    if (!CL_GameCameraPreferences(&user_default, &user_maximum) ||
        !isfinite(user_default) || user_default < 0.0f ||
        !isfinite(user_maximum) || user_maximum < 0.0f) return;
    CL_SendInput(&(inputCmd_t){ .action = BZ_INPUT_CAMERA_PREFERENCE,
        .camera_preference = { user_default, user_maximum } });
}

/* Keep immediate orbit feedback separate from the authoritative delta-compressed player state. */
static void CL_SendView(vec3_t angles, float dist) {
    cl.camera_prediction.view = true;
    cl.camera_prediction.angles = angles;
    cl.camera_prediction.distance = dist;
    cl.camera_prediction.view_ms = cl.time;
    FOR_LOOP(i, 2) {
        cl.viewDef.camerastate[i].viewangles = angles;
        cl.viewDef.camerastate[i].distance = dist;
    }
    CL_SendInput(&(inputCmd_t){ .action = BZ_INPUT_VIEW, .view = { angles, dist } });
}

/* Relative travel distinguishes a context click from a drag even while SDL locks the pointer. */
static void CL_LookMotion(SDL_MouseMotionEvent const *motion) {
    if (!input.look || !CL_GameplayInputReady()) return;
    float speed = Cvar_Value("cl_mouse_speed", 0.18f);
    float lo = Cvar_Value("cl_camera_min_pitch", -85), hi = Cvar_Value("cl_camera_max_pitch", 85);
    vec3_t angles = cl.viewDef.camerastate[0].viewangles;
    input.travel.x += motion->xrel; input.travel.y += motion->yrel;
    angles.x = remainderf(angles.x, 360.0f);
    angles.z = remainderf(angles.z - motion->xrel * speed, 360.0f);
    angles.x = MAX(lo, MIN(hi, angles.x + motion->yrel * speed));
    CL_SendView(angles, cl.viewDef.camerastate[0].distance);
}

/* Native context cursors are an independent presentation option, unrelated to camera or selection. */
static void CL_UpdateCursor(void) {
    if (!Cvar_Integer("cl_context_cursor", 0)) return;
    if (!input.arrow) {
        input.arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
        input.cross = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_CROSSHAIR);
        input.hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
        /* An option this platform cannot show, not a broken game, so not fatal now that Com_Error ends the process:
         * it used to report a fatal error, return, set NULL cursors and try again, reporting, every frame. */
        if (!input.arrow || !input.cross || !input.hand) {
            fprintf(stderr, "Input cursor creation failed: %s; cl_context_cursor turned off\n", SDL_GetError());
            SAFE_DELETE(input.arrow, SDL_FreeCursor);
            SAFE_DELETE(input.cross, SDL_FreeCursor);
            SAFE_DELETE(input.hand, SDL_FreeCursor);
            Cvar_Set("cl_context_cursor", "0");
            return;
        }
    }
    bool hostile = false;
    FOR_LOOP(i, cl.viewDef.num_entities)
        if (cl.viewDef.entities[i].number == cl.hover_entity) hostile = cl.viewDef.entities[i].flags & RF_HOSTILE;
    SDL_SetCursor(!cl.hover_entity ? input.arrow : hostile ? input.cross : input.hand);
}

static bool CL_ClickTravel(vec2_t delta) {
    float limit = Cvar_Value("cl_click_threshold", 10);
    return delta.x * delta.x + delta.y * delta.y <= limit * limit;
}

static void IN_LookDown(void) {
    if (!CL_GameplayInputReady() || CL_MouseOverGameplayUI()) return;
    input.look = true; input.travel = (vec2_t){0};
    SDL_SetRelativeMouseMode(SDL_TRUE);
}

/* Config can attach a game command to a look-button click without coupling the camera to that game. */
static void IN_LookUp(void) {
    bool click = input.look && CL_ClickTravel(input.travel);
    input.look = false;
    SDL_SetRelativeMouseMode(SDL_FALSE);
    cstring_t cmd = Cvar_String("cl_look_command", "");
    if (!click || !*cmd || !CL_GameplayInputReady() || CL_MouseOverGameplayUI()) return;
    uint32_t entnum;
    if (!re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &entnum)) {
        if (!cl.selection.num_selected) return;
        entnum = cl.selection.entity_nums[0];
    }
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s %u", cmd, entnum);
}

/* Optional click-to-attack binding uses the same click threshold as selection and look. */
static void IN_AttackDown(void) {
    input.select = CL_GameplayInputReady() && !CL_MouseOverGameplayUI();
    input.down = mouse.origin;
}

static void IN_AttackUp(void) {
    bool held = input.select;
    input.select = false;
    if (!held || !CL_GameplayInputReady() || CL_MouseOverGameplayUI()) return;
    vec2_t delta = {mouse.origin.x - input.down.x, mouse.origin.y - input.down.y};
    uint32_t entnum;
    if (!CL_ClickTravel(delta) || !re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &entnum)) return;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "attack %u", entnum);
}

static void IN_ForwardDown(void) { input.buttons |= BZ_MOVE_FORWARD; }
static void IN_ForwardUp(void) { input.buttons &= ~BZ_MOVE_FORWARD; }
static void IN_BackDown(void) { input.buttons |= BZ_MOVE_BACK; }
static void IN_BackUp(void) { input.buttons &= ~BZ_MOVE_BACK; }
static void IN_MoveLeftDown(void) { input.buttons |= BZ_MOVE_LEFT; }
static void IN_MoveLeftUp(void) { input.buttons &= ~BZ_MOVE_LEFT; }
static void IN_MoveRightDown(void) { input.buttons |= BZ_MOVE_RIGHT; }
static void IN_MoveRightUp(void) { input.buttons &= ~BZ_MOVE_RIGHT; }

/* Cancel held controls at ownership transitions, including a stop for a previously moving actor. */
void CL_ResetInput(void) {
    if (input.sent && cls.state == ca_active)
        CL_SendInput(&(inputCmd_t){ .action = BZ_INPUT_MOVE });
    input.buttons = input.sent = 0;
    overlay_a = overlay_b = false; overlay_all_keys = 0;
    cl.camera_prediction.active = cl.camera_prediction.view = false;
    input.select = input.look = camera_drag.active = smart_click_active = false;
    input.last_select_entity = input.last_select_ms = 0;
    cam_west = cam_east = cam_north = cam_south = false;
    CL_ReleaseScriptKeys();
    CL_ReleaseScriptMouse();
    CL_GamepadResetHeld();

    cl.selection.in_progress = false;
    cl.hover_entity = 0;
    CL_EndMinimapDrag();
    if (SDL_GetRelativeMouseMode()) SDL_SetRelativeMouseMode(SDL_FALSE);
}

/* All controls run together. Bindings and individual options determine which controls are active. */
static void CL_InputFrame(void) {
    uint32_t now = SDL_GetTicks(), msec = input.last_ms ? MIN(now - input.last_ms, BZ_INPUT_MAX_MSEC) : 0;
    int const fixed = Cvar_Integer("com_fixed_msec", 0);
    if (fixed > 0) msec = (uint32_t)fixed;
    input.last_ms = now;
    if (!CL_GameplayInputReady()) {
        if (!gamepad_unready_reset) {
            float const lx = gamepad.lx, ly = gamepad.ly;
            bool const keep_cursor_axis = input.focus && CL_GamepadModal();
            CL_ResetInput();
            if (keep_cursor_axis) { gamepad.lx = lx; gamepad.ly = ly; }
            gamepad_unready_reset = true;
        }
        CL_GamepadFrame(msec / 1000.0f);
        return;
    }
    gamepad_unready_reset = false;
    uint32_t bits = input.buttons;
    if (Cvar_Integer("cl_move_mouse", 0) && input.select && input.look) bits |= BZ_MOVE_FORWARD;
    if (bits || input.sent) CL_SendInput(&(inputCmd_t){ .action = BZ_INPUT_MOVE, .move = { bits, msec } });
    input.sent = bits;
    CL_GamepadFrame(msec / 1000.0f);
    CL_ScrollFrame();
}

/* Generic local display categories; each game authors eligible entities and binds controls. */
static void IN_OverlayADown(void) { overlay_a = true; }
static void IN_OverlayAUp(void) { overlay_a = false; }
static void IN_OverlayBDown(void) { overlay_b = true; }
static void IN_OverlayBUp(void) { overlay_b = false; }
static uint32_t CL_OverlayKeyBit(void) {
    int key = atoi(Cmd_Argv(1));
    return key == K_LALT ? 1u : key == K_RALT ? 2u : 4u;
}
static void IN_OverlayAllDown(void) { overlay_all_keys |= CL_OverlayKeyBit(); }
static void IN_OverlayAllUp(void) { overlay_all_keys &= ~CL_OverlayKeyBit(); }
bool CL_EntityOverlayAllHeld(void) { return overlay_all_keys != 0; }
/* Unit Life Bars "Damaged": the standing option alone shows the bars, and a unit at full life keeps none. */
bool CL_EntityOverlayDamagedOnly(void) {
    return !overlay_all_keys && !overlay_a && !overlay_b && Cvar_Integer("cl_entity_overlay_default", 0) == 2;
}
uint32_t CL_EntityOverlayMask(void) {
    uint32_t mask = 0;
    if (overlay_all_keys) return EF_OVERLAY_A | EF_OVERLAY_B | EF_OVERLAY_C;
    if (overlay_a || Cvar_Integer("cl_entity_overlay_default", 0)) mask |= EF_OVERLAY_A;
    if (overlay_b) mask |= EF_OVERLAY_B;
    return mask;
}

/* The order words (CL_OrderModifierWords) for the modifiers held now, for orders the mouse gives in the world. */
cstring_t CL_HeldOrderWords(void) {
    SDL_Keymod const m = SDL_GetModState();
    return CL_OrderModifierWords((m & KMOD_SHIFT ? KEY_MOD_SHIFT : 0) | (m & KMOD_CTRL ? KEY_MOD_CTRL : 0) |
                                 (m & KMOD_ALT ? KEY_MOD_ALT : 0));
}

static bool CL_IsShiftKey(int sym) {
    return sym == SDLK_LSHIFT || sym == SDLK_RSHIFT;
}

static void CL_SendOrderQueueRelease(void) {
    cstring_t command = CL_GameOrderQueueReleaseCommand();
    if (cls.state != ca_active || !command) return;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", command);
}

static void CL_SendOrderQueueReleaseOnShiftUp(int sym, SDL_Keymod mods) {
    if (!CL_IsShiftKey(sym) || cls.state != ca_active) return;
    /* SDL backends differ on whether KEYUP's modifier snapshot still includes
     * the key being released. Remove that key explicitly and only notify when
     * neither Shift remains held. */
    if (sym == SDLK_LSHIFT) mods &= ~KMOD_LSHIFT;
    if (sym == SDLK_RSHIFT) mods &= ~KMOD_RSHIFT;
    if (mods & (KMOD_LSHIFT | KMOD_RSHIFT)) return;
    CL_SendOrderQueueRelease();
}

static bool CL_TracePan(float x, float y, vec3_t *point) {
    return Cvar_Integer("cl_camera_pan_plane", 0)
        ? re.TraceCameraPlane(&cl.viewDef, x, y, point) : re.TraceLocation(&cl.viewDef, x, y, point);
}


static void CL_BeginPan(float x, float y) {
    if (!CL_GameplayInputReady()) {
        camera_drag.active = false;
        return;
    }
    camera_drag.active = CL_TracePan(x, y, &camera_drag.anchor);
}

static void CL_UpdatePan(float x, float y) {
    vec3_t point;
    vec2_t position;

    if (!CL_GameplayInputReady()) {
        camera_drag.active = false;
        return;
    }
    if (!camera_drag.active) {
        CL_BeginPan(x, y);
        return;
    }
    if (!CL_TracePan(x, y, &point)) {
        return;
    }

    position.x = cl.viewDef.camerastate[0].origin.x + camera_drag.anchor.x - point.x;
    position.y = cl.viewDef.camerastate[0].origin.y + camera_drag.anchor.y - point.y;
    CL_SetCameraPosition(position);
}

static void CL_EndPan(void) {
    camera_drag.active = false;
}

/* The pan trace uses the view matrix built at the last render while
 * CL_SetCameraPosition moves the camera origin immediately, so a second pan
 * update in the same input pass would re-apply the whole offset (two fingers
 * send one motion event each per frame: the pan then overshoots, oscillates,
 * and runs off to the map edge). Motion only records the latest pan point;
 * CL_Input applies it once after draining SDL events. */
static struct {
    bool pending;
    vec2_t point;
} pan_motion;

static void CL_QueuePan(float x, float y) {
    pan_motion.pending = true;
    pan_motion.point = (vec2_t){ x, y };
}

static void CL_FlushPan(void) {
    if (!pan_motion.pending) return;
    pan_motion.pending = false;
    if (camera_drag.active) CL_UpdatePan(pan_motion.point.x, pan_motion.point.y);
}

/* SDL may deliver both fingers' motions in a single poll. Multiplying their
 * distance ratios and applying the result once avoids intermediate zoom jumps
 * when both contacts translate together (pan without a net pinch). */
static struct {
    bool pending;
    float ratio;
} pinch_motion;

static void CL_QueuePinch(float ratio) {
    if (!isfinite(ratio) || ratio <= 0.0f) return;
    if (!pinch_motion.pending) {
        pinch_motion.pending = true;
        pinch_motion.ratio = ratio;
    } else {
        pinch_motion.ratio *= ratio;
    }
}

static void CL_ZoomRatio(float ratio);
static void CL_FlushPinch(void) {
    if (!pinch_motion.pending) return;
    float ratio = pinch_motion.ratio;
    pinch_motion.pending = false;
    if (fabsf(ratio - 1.0f) > 0.0001f) CL_ZoomRatio(ratio);
}

/* Direct touch uses the normal mouse/UI pipeline, not SDL-synthesized mouse
 * events. Two contacts cancel the first left press: a stationary, short
 * two-finger tap becomes one right click; travel beyond the tap slop pans.
 * Indirect trackpads keep their ordinary mouse/wheel input. */
#define TOUCH_TWO_FINGER_TAP_MS 350u
#define TOUCH_TWO_FINGER_SLOP 0.02f /* fraction of shorter SDL window axis */
#define TOUCH_PINCH_SLOP 0.04f      /* deliberate separation change to start zoom */
#define TOUCH_PINCH_STEP 0.01f      /* separation change per subsequent zoom */
#define TOUCH_PINCH_FINGER_SLOP 0.012f /* each finger must move against the other */
#define TOUCH_PINCH_MIN_SPAN 0.04f /* ignore near-overlapping contacts */
static struct {
    SDL_TouchID device;
    SDL_FingerID id[2];
    vec2_t pos[2], start_pos[2], pinch_reference[2];
    vec2_t pan_origin, tap_midpoint;
    float pinch_start_span, pinch_last_span;
    uint32_t count, first_down_ms;
    bool gesture, panning, pinching, tap_candidate, first_moved, pointer_down, pointer_on_ui;
    uint32_t mouse_buttons;
} touch_pan;

static bool CL_TouchIsDirect(SDL_TouchID touch) {
    return SDL_GetTouchDeviceType(touch) == SDL_TOUCH_DEVICE_DIRECT;
}
static bool (*touch_is_direct)(SDL_TouchID) = CL_TouchIsDirect;

static vec2_t CL_TouchPanCenter(void) {
    return (vec2_t){ (touch_pan.pos[0].x + touch_pan.pos[1].x) * 0.5f,
                     (touch_pan.pos[0].y + touch_pan.pos[1].y) * 0.5f };
}

static float CL_TouchSpan(void) {
    return hypotf(touch_pan.pos[0].x - touch_pan.pos[1].x,
                  touch_pan.pos[0].y - touch_pan.pos[1].y);
}

/* A pan is delivered as two independent SDL motion events, sometimes in
 * different input polls. Temporary separation changes alone must not zoom.
 * Require both fingers to move in opposite directions along their original
 * separation axis. Remove shared translation from the reference positions so
 * a deliberate pinch still works after a camera pan. */
static void CL_TouchUpdatePinch(size2_t win) {
    float span = CL_TouchSpan();
    float short_axis = MIN(win.width, win.height);
    float min_span = short_axis * TOUCH_PINCH_MIN_SPAN;
    float axis_x, axis_y, move0, move1, common;
    float finger_slop = short_axis * (touch_pan.pinching ? 0.004f : TOUCH_PINCH_FINGER_SLOP);

    if (touch_pan.pinch_start_span < min_span) return;
    if (span < min_span) {
        /* Crossing fingers must not create an unbounded zoom ratio. */
        touch_pan.pinch_last_span = 0.0f;
        return;
    }
    if (touch_pan.pinch_last_span < min_span) {
        touch_pan.pinch_last_span = span;
        touch_pan.pinch_reference[0] = touch_pan.pos[0];
        touch_pan.pinch_reference[1] = touch_pan.pos[1];
        return;
    }

    axis_x = (touch_pan.start_pos[1].x - touch_pan.start_pos[0].x) / touch_pan.pinch_start_span;
    axis_y = (touch_pan.start_pos[1].y - touch_pan.start_pos[0].y) / touch_pan.pinch_start_span;
    move0 = (touch_pan.pos[0].x - touch_pan.pinch_reference[0].x) * axis_x +
            (touch_pan.pos[0].y - touch_pan.pinch_reference[0].y) * axis_y;
    move1 = (touch_pan.pos[1].x - touch_pan.pinch_reference[1].x) * axis_x +
            (touch_pan.pos[1].y - touch_pan.pinch_reference[1].y) * axis_y;

    if ((move0 > 0 && move1 > 0) || (move0 < 0 && move1 < 0)) {
        /* Both fingers travel together: rebase their shared pan without
         * treating whichever SDL event arrived first as a zoom gesture. */
        common = move0 > 0 ? MIN(move0, move1) : MAX(move0, move1);
        FOR_LOOP(i, 2) {
            touch_pan.pinch_reference[i].x += common * axis_x;
            touch_pan.pinch_reference[i].y += common * axis_y;
        }
        touch_pan.pinch_last_span = span;
        return;
    }
    if (!((move0 < -finger_slop && move1 > finger_slop) ||
          (move0 > finger_slop && move1 < -finger_slop))) return;
    if (fabsf(span - touch_pan.pinch_last_span) <= short_axis *
            (touch_pan.pinching ? TOUCH_PINCH_STEP : TOUCH_PINCH_SLOP)) return;

    touch_pan.pinching = true;
    touch_pan.tap_candidate = false;
    CL_QueuePinch(touch_pan.pinch_last_span / span);
    touch_pan.pinch_last_span = span;
    touch_pan.pinch_reference[0] = touch_pan.pos[0];
    touch_pan.pinch_reference[1] = touch_pan.pos[1];
}

static bool CL_TouchMovedBeyondSlop(vec2_t start, vec2_t end, size2_t win) {
    float slop = MIN(win.width, win.height) * TOUCH_TWO_FINGER_SLOP;
    float dx = end.x - start.x, dy = end.y - start.y;
    return dx * dx + dy * dy > slop * slop;
}

/* Produce zero, one, or two mouse events. A two-finger right-click must emit
 * both button edges into the normal input pipeline in the same SDL poll pass;
 * queuing a fake SDL mouse-up would risk dropping it on focus changes. */
static uint32_t CL_TouchFingerEvent(SDL_TouchFingerEvent const *finger, SDL_Event pointer[2]) {
    size2_t win = re.GetWindowSize();
    vec2_t pos = { finger->x * win.width, finger->y * win.height };
    int32_t slot = -1;

    if (!touch_is_direct(finger->touchId) || win.width <= 0 || win.height <= 0) return 0;
    if (touch_pan.count && touch_pan.device != finger->touchId) return 0;
    FOR_LOOP(i, touch_pan.count) if (touch_pan.id[i] == finger->fingerId) slot = (int32_t)i;

    switch (finger->type) {
        case SDL_FINGERDOWN:
            if (slot >= 0) return 0;
            if (touch_pan.count >= 2) {
                /* A third contact (even briefly) invalidates a two-finger tap. */
                touch_pan.tap_candidate = false;
                return 0;
            }
            if (!touch_pan.count) {
                touch_pan.device = finger->touchId;
                touch_pan.first_down_ms = finger->timestamp;
                touch_pan.gesture = touch_pan.panning = touch_pan.pinching = touch_pan.tap_candidate = false;
                touch_pan.first_moved = false;
                touch_pan.pointer_on_ui = CL_MenuActive() ||
                    CL_MouseOverGameplayUIAt((int)pos.x, (int)pos.y);
            }
            touch_pan.id[touch_pan.count] = finger->fingerId;
            touch_pan.pos[touch_pan.count] = pos;
            touch_pan.start_pos[touch_pan.count++] = pos;
            if (touch_pan.count == 1 && !touch_pan.mouse_buttons) {
                touch_pan.pointer_down = true;
                pointer[0] = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN,
                    .timestamp = finger->timestamp, .which = SDL_TOUCH_MOUSEID,
                    .button = SDL_BUTTON_LEFT, .x = (int)pos.x, .y = (int)pos.y } };
                return 1;
            }
            if (touch_pan.count == 2 && CL_GameplayInputReady() &&
                !touch_pan.mouse_buttons && !touch_pan.pointer_on_ui) {
                /* Never turn a prior single-finger drag into a right click. */
                bool first_dragged = CL_TouchMovedBeyondSlop(touch_pan.start_pos[0],
                                                            touch_pan.pos[0], win);
                touch_pan.tap_candidate = !touch_pan.gesture && !touch_pan.first_moved &&
                                          !first_dragged;
                touch_pan.gesture = true;
                touch_pan.pan_origin = touch_pan.tap_midpoint = CL_TouchPanCenter();
                touch_pan.pinch_start_span = touch_pan.pinch_last_span = CL_TouchSpan();
                touch_pan.pinching = false;
                touch_pan.pinch_reference[0] = touch_pan.pos[0];
                touch_pan.pinch_reference[1] = touch_pan.pos[1];
                touch_pan.start_pos[0] = touch_pan.pos[0];
                touch_pan.start_pos[1] = touch_pan.pos[1];
                input.select = false;
                cl.selection.in_progress = false;
                CL_EndMinimapDrag();
                if (touch_pan.pointer_down) {
                    touch_pan.pointer_down = false;
                    pointer[0] = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONUP,
                        .timestamp = finger->timestamp, .which = SDL_TOUCH_MOUSEID,
                        .button = SDL_BUTTON_LEFT, .x = (int)touch_pan.pos[0].x,
                        .y = (int)touch_pan.pos[0].y } };
                    return 1;
                }
            }
            return 0;
        case SDL_FINGERMOTION: {
            if (slot < 0) return 0;
            vec2_t previous = touch_pan.pos[slot];
            touch_pan.pos[slot] = pos;
            if (touch_pan.gesture && touch_pan.count == 2) {
                CL_TouchUpdatePinch(win);
                if (CL_TouchMovedBeyondSlop(touch_pan.start_pos[slot], pos, win)) {
                    touch_pan.tap_candidate = false;
                    if (!touch_pan.panning) {
                        /* Anchor to the original midpoint so crossing the tap
                         * threshold does not discard the first part of a drag. */
                        CL_BeginPan(touch_pan.pan_origin.x, touch_pan.pan_origin.y);
                        touch_pan.panning = camera_drag.active;
                    }
                }
                if (touch_pan.panning) {
                    vec2_t center = CL_TouchPanCenter();
                    CL_QueuePan(center.x, center.y);
                }
            } else if (touch_pan.gesture) {
                /* A finger can still travel after its partner has lifted. */
                if (CL_TouchMovedBeyondSlop(touch_pan.start_pos[slot], pos, win))
                    touch_pan.tap_candidate = false;
            } else if (slot == 0 && touch_pan.pointer_down) {
                if (CL_TouchMovedBeyondSlop(touch_pan.start_pos[0], pos, win))
                    touch_pan.first_moved = true;
                pointer[0] = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION,
                    .timestamp = finger->timestamp, .which = SDL_TOUCH_MOUSEID,
                    .x = (int)pos.x, .y = (int)pos.y,
                    .xrel = (int)(pos.x - previous.x), .yrel = (int)(pos.y - previous.y) } };
                return 1;
            }
            return 0;
        }
        case SDL_FINGERUP: {
            if (slot < 0) return 0;
            if (touch_pan.gesture &&
                CL_TouchMovedBeyondSlop(touch_pan.start_pos[slot], pos, win))
                touch_pan.tap_candidate = false;
            bool release = slot == 0 && touch_pan.pointer_down;
            touch_pan.id[slot] = touch_pan.id[touch_pan.count - 1];
            touch_pan.pos[slot] = touch_pan.pos[touch_pan.count - 1];
            touch_pan.start_pos[slot] = touch_pan.start_pos[touch_pan.count - 1];
            if (--touch_pan.count < 2 && touch_pan.gesture) {
                /* Flush the final pan/zoom when contacts lift in the same
                 * input poll. Never emit a click for an admitted pinch. */
                if (touch_pan.panning) {
                    CL_FlushPan();
                    CL_EndPan();
                    touch_pan.panning = false;
                }
                CL_FlushPinch();
                touch_pan.pinching = false;
            }
            bool right_tap = !touch_pan.count && touch_pan.gesture &&
                touch_pan.tap_candidate && !touch_pan.mouse_buttons &&
                (uint32_t)(finger->timestamp - touch_pan.first_down_ms) <= TOUCH_TWO_FINGER_TAP_MS &&
                CL_GameplayInputReady();
            vec2_t tap = touch_pan.tap_midpoint;
            if (!touch_pan.count) {
                touch_pan.gesture = touch_pan.tap_candidate = false;
                touch_pan.pointer_on_ui = false;
            }
            if (release) {
                touch_pan.pointer_down = false;
                pointer[0] = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONUP,
                    .timestamp = finger->timestamp, .which = SDL_TOUCH_MOUSEID,
                    .button = SDL_BUTTON_LEFT, .x = (int)pos.x, .y = (int)pos.y } };
                return 1;
            }
            if (right_tap) {
                pointer[0] = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN,
                    .timestamp = finger->timestamp, .which = SDL_TOUCH_MOUSEID,
                    .button = SDL_BUTTON_RIGHT, .x = (int)tap.x, .y = (int)tap.y } };
                pointer[1] = pointer[0];
                pointer[1].button.type = SDL_MOUSEBUTTONUP;
                return 2;
            }
            return 0;
        }
    }
    return 0;
}

/* `from` is " minimap" for a click there, which the game may take as a look rather than an order. */
static void CL_SendSmartPointCommand(float x, float y, cstring_t from) {
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "smartpoint %d %d%s%s", (int)x, (int)y, CL_HeldOrderWords(), from);
}

static void CL_SendSmartCommand(float x, float y) {
    uint32_t entnum;
    vec2_t minimap_point;
    vec3_t point;
    bool have_point = false;

    if (!CL_GameplayInputReady()) {
        return;
    }
    /* The minimap is authored HUD, but Smart-bound clicks there are point
     * orders rather than blocked UI clicks. Resolve it before the generic
     * HUD guard and reuse the ordinary Smart point-order command. */
    if (CL_TraceMinimap(x, y, &minimap_point)) {
        CL_SendSmartPointCommand(minimap_point.x, minimap_point.y, " minimap");
        return;
    }
    if (CL_MouseOverGameplayUI()) {
        return;
    }
    if (re.TraceEntity(&cl.viewDef, x, y, &entnum)) {
        /* Preserve the clicked ground point for walkable bridge fallback, but
         * keep entity picking first so repeated model clicks retain the stable
         * pre-bridge input path. */
        have_point = re.TraceLocation(&cl.viewDef, x, y, &point);
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        if (have_point)
            SZ_Printf(&cls.netchan.message, "smart %d %d %d%s", entnum, (int)point.x, (int)point.y, CL_HeldOrderWords());
        else
            SZ_Printf(&cls.netchan.message, "smart %d%s", entnum, CL_HeldOrderWords());
    } else if ((have_point = re.TraceLocation(&cl.viewDef, x, y, &point))) {
        CL_SendSmartPointCommand(point.x, point.y, "");
    }
}

static void IN_PanDown(void) {
    if (camera_drag.active)
        return;
    CL_BeginPan(mouse.origin.x, mouse.origin.y);
}

static void IN_PanUp(void) {
    CL_EndPan();
}

static void IN_SmartDown(void) {
    if (CL_GamepadKeyCommand(SDL_CONTROLLER_BUTTON_X, true)) return;
    if (!CL_GameplayInputReady()) {
        smart_click_active = false;
        return;
    }
    smart_click_active = true;
}

static void IN_SmartUp(void) {
    if (CL_GamepadKeyCommand(SDL_CONTROLLER_BUTTON_X, false)) return;
    if (!CL_GameplayInputReady()) {
        smart_click_active = false;
        return;
    }
    if (!smart_click_active) {
        return;
    }
    smart_click_active = false;
    CL_SendSmartCommand(mouse.origin.x, mouse.origin.y);
}

/* The game hears each camera key's press and release as `camera key <dir> <1|0>`, once per change (a second key on
 * the same direction or a held key adds nothing), and decides what it means; the client only scrolls. */
static void IN_CamKey(bool *held, cstring_t dir, bool down) {
    char cmd[32];
    if (*held != down && cls.state == ca_active) {
        snprintf(cmd, sizeof(cmd), "camera key %s %d", dir, down);
        Cmd_ForwardToServer(cmd);
    }
    *held = down;
}
static void IN_CamWestDown(void) { IN_CamKey(&cam_west, "west", true); }
static void IN_CamWestUp(void) { IN_CamKey(&cam_west, "west", false); }
static void IN_CamEastDown(void) { IN_CamKey(&cam_east, "east", true); }
static void IN_CamEastUp(void) { IN_CamKey(&cam_east, "east", false); }
static void IN_CamNorthDown(void) { IN_CamKey(&cam_north, "north", true); }
static void IN_CamNorthUp(void) { IN_CamKey(&cam_north, "north", false); }
static void IN_CamSouthDown(void) { IN_CamKey(&cam_south, "south", true); }
static void IN_CamSouthUp(void) { IN_CamKey(&cam_south, "south", false); }

/* `camera edge` is client-local input state. Other camera subcommands belong
 * to the game module, so forward them through the normal server command
 * path rather than duplicating camera simulation state in the client. */
static void CL_Camera_f(void) {
    if (Cmd_Argc() >= 2 && !strcasecmp(Cmd_Argv(1), "edge")) {
        if (Cmd_Argc() != 3 || (strcmp(Cmd_Argv(2), "0") && strcmp(Cmd_Argv(2), "1"))) {
            fprintf(stderr, "usage: camera edge <0|1>\n");
            return;
        }
        Cvar_Set("cl_camera_edge_scroll", Cmd_Argv(2));
        return;
    }
    if (Cmd_Argc() >= 2 && (!strcasecmp(Cmd_Argv(1), "move") ||
                            !strcasecmp(Cmd_Argv(1), "selected"))) {
        Cmd_ForwardToServer(Cmd_ArgsFrom(0));
        return;
    }
    fprintf(stderr, "usage: camera <move <x> <y>|edge <0|1>|selected>\n");
}

static void CL_RegisterCameraControls(void) {
    Cmd_AddCommand("+pan", IN_PanDown);
    Cmd_AddCommand("-pan", IN_PanUp);
    Cmd_AddCommand("+smart", IN_SmartDown);
    Cmd_AddCommand("-smart", IN_SmartUp);
    Cmd_AddCommand("+camwest", IN_CamWestDown);
    Cmd_AddCommand("-camwest", IN_CamWestUp);
    Cmd_AddCommand("+cameast", IN_CamEastDown);
    Cmd_AddCommand("-cameast", IN_CamEastUp);
    Cmd_AddCommand("+camnorth", IN_CamNorthDown);
    Cmd_AddCommand("-camnorth", IN_CamNorthUp);
    Cmd_AddCommand("+camsouth", IN_CamSouthDown);
    Cmd_AddCommand("-camsouth", IN_CamSouthUp);
    Cmd_AddCommand("camera", CL_Camera_f);
    /* cl_camera_edge_scroll and the two scroll speeds are Options rows, registered with CVAR_UI by Cvar_Init */
    Cvar_Get("cl_camera_edge_margin", "6", CVAR_ARCHIVE);
    Cvar_Get("cl_camera_far_edge_margin", "2", CVAR_ARCHIVE);
    Cvar_Get("cl_camera_pan_plane", "0", 0);
}

static bool CL_CanHoverableEntity(uint32_t entnum) {
    if (!entnum || entnum >= MAX_CLIENT_ENTITIES) {
        return false;
    }
    entityState_t const *state = &cl.ents[entnum].current;
    /* Names are an independent hover capability; requiring a bar hid name-only entities. */
    return CL_EntityAllowsWorldHover(state);
}

static void CL_UpdateHover(float x, float y) {
    uint32_t entnum = 0;
    bool trace_hit = false;

    if (!CL_GameplayInputReady()) {
        cl.hover_entity = 0;
        return;
    }
    if (!CL_MouseOverGameplayUIAt((int)x, (int)y)) {
        cl.pointer.world = (vec2_t){ x, y };
        cl.pointer.waits = false;
        /* A held structure takes the pointer: 1.29.2 marks no unit under it, with neither ring, name nor colour. */
        if (!cl.cursorEntity) trace_hit = re.TraceEntity(&cl.viewDef, x, y, &entnum);
    }
    if (trace_hit && (!Cvar_Integer("cl_hover_health_only", 1) || CL_CanHoverableEntity(entnum)))
        cl.hover_entity = entnum;
    else
        cl.hover_entity = 0;
    CL_UpdateCursor();
}

static void CL_MouseMotion(SDL_MouseMotionEvent const *motion) {
    CL_LookMotion(motion);
    if (!CL_GameplayInputReady()) {
        camera_drag.active = false;
        CL_EndMinimapDrag();
        cl.selection.in_progress = false;
        cl.hover_entity = 0;
        return;
    }
    if (camera_drag.active) {
        CL_QueuePan(motion->x, motion->y);
    }
    CL_UpdateMinimapDrag(motion->x, motion->y);
    if (cl.selection.in_progress && CL_SelectionLimit() > 1) {
        cl.selection.rect.w = motion->x - cl.selection.rect.x;
        cl.selection.rect.h = motion->y - cl.selection.rect.y;
        SCR_LayoutClampSelectionRect(&cl.selection.rect);
    }
}

/* Mouse-edge direction is shared by camera movement and cursor presentation. */
bool CL_MouseCaptured(void) { return camera_drag.active || input.look; }

vec2_t CL_MouseScroll(void) {
    vec2_t dir = {0};
    /* A replay's camera is the watched player's recorded one (issue #1326): the edge scrolled it and showed the scroll
     * cursor, though the replay bar keeps every key and click from the world. */
    /* Not before the pointer has been in the window (issue #1776): the origin starts at (0,0), inside the top-left
     * margins, and scrolled the camera up-left in a window the pointer never entered (a hidden run, another monitor)
     * or had left. 1.29.2 does not edge-scroll with the pointer outside its window. */
    if (!CL_GameplayInputReady() || CL_ReplayActive() || input.touch_pointer || input.look || camera_drag.active ||
        !input.inside || (gamepad.cursor.active && !CL_GamepadLeftPoints()) || Cvar_Value("cl_camera_edge_scroll", 0) == 0)
        return dir;
    size2_t win = re.GetWindowSize();
    float x = mouse.origin.x, y = mouse.origin.y, margin = Cvar_Value("cl_camera_edge_margin", 6);
    /* At fullscreen edges, SDL/Wayland can report the pointer a couple of
     * client pixels inside the right/bottom boundary even when it is at the
     * physical edge. Keep the left/top threshold unchanged and tolerate that
     * gap on the opposite boundaries. */
    float const far_edge_margin = MAX(MAX(0.0f, margin), Cvar_Value("cl_camera_far_edge_margin", 2));
    if (win.width <= 0 || win.height <= 0 || x < 0 || y < 0 || x >= win.width || y >= win.height)
        return dir;
    if (x <= margin) dir.x -= 1;
    if (x >= win.width - 1 - far_edge_margin) dir.x += 1;
    if (y <= margin) dir.y += 1;
    if (y >= win.height - 1 - far_edge_margin) dir.y -= 1;
    return dir;
}

/* Arrow and edge input follow the orbit yaw, so scrolling stays screen-relative after rotation. */
static void CL_ScrollFrame(void) {
    static uint32_t last_ms = 0;
    uint32_t now = SDL_GetTicks();
    float dt = (last_ms && now > last_ms) ? (now - last_ms) / 1000.0f : 0.0f;
    last_ms = now;
    if (dt > 0.1f) dt = 0.1f; /* clamp after a stall */
    if (Cvar_Integer("com_fixed_msec", 0) > 0) dt = Cvar_Integer("com_fixed_msec", 0) / 1000.0f;

    /* A server-authored modal owns input completely; terminate any world drag
     * that began before the modal arrived. */
    if (!CL_GameplayInputReady()) {
        cl.camera_prediction.scrolling = false;
        camera_drag.active = false;
        CL_EndMinimapDrag();
        cl.selection.in_progress = false;
        cl.hover_entity = 0;
        return;
    }
    /* Drag-pan takes over; don't fight it. */
    if (input.look || camera_drag.active || dt <= 0.0f) {
        if (input.look || camera_drag.active) cl.camera_prediction.scrolling = false;
        return;
    }

    float dx = 0.0f, dy = 0.0f;
    if (cam_west) dx -= 1.0f;
    if (cam_east) dx += 1.0f;
    if (cam_north) dy += 1.0f;
    if (cam_south) dy -= 1.0f;
    if (CL_GamepadConnected() && Cvar_Integer("cl_gamepad", 0) && !gamepad.y &&
        !gamepad.status_panel_mode && !gamepad.build_queue_mode &&
        !gamepad.left_stick_neutral_required &&
        !SCR_GamepadRadialActive()) {
        float const pan_scale = gamepad.lb && !gamepad.status_panel_mode && !gamepad.build_queue_mode
            ? Cvar_Value("cl_gamepad_fast_pan_multiplier", 5.0f) : 1.0f;
        bool const left = CL_GamepadLeftPoints();
        vec2_t const pan = left ? CL_PadCameraStick() : (vec2_t){ gamepad.lx, gamepad.ly };
        dx += CL_GamepadZooms() ? 0 : pan.x * pan_scale;
        dy -= CL_GamepadZooms() ? 0 : pan.y * pan_scale; /* SDL's Y points down, the game's north */
    }


    /* Arrows and the stick scroll at cl_camera_scroll_speed, the screen edge at its own speed (Options, Gameplay). */
    vec2_t edge = CL_MouseScroll();
    float const keys = Cvar_Value("cl_camera_scroll_speed", 0);
    float const mouse = Cvar_Value("cl_camera_mouse_scroll_speed", keys);
    dx = dx * keys + edge.x * mouse; dy = dy * keys + edge.y * mouse;

    if ((dx == 0.0f && dy == 0.0f) || (cl.playerstate.rdflags & RDF_CAMERA_LOCKED)) {
        cl.camera_prediction.scrolling = false;
        return;
    }

    vec2_t position;
    float step = dt;
    vec3_t dir = Vector3_rotateAroundAxis(&(vec3_t){dx, dy, 0}, &(vec3_t){0, 0, 1}, DEG2RAD(cl.viewDef.camerastate[0].viewangles.z));
    position.x = cl.viewDef.camerastate[0].origin.x + dir.x * step;
    position.y = cl.viewDef.camerastate[0].origin.y + dir.y * step;
    CL_SetCameraPosition(position);
    cl.camera_prediction.scrolling = true;
}



/* SDL2 function/arrow keys are 0x40000000+ and don't fit in keyCode_t. */
static keyCode_t CL_SDLKeyToKeyCode(int sym) {
    static struct { int sym; keyCode_t key; } const extra[] = {
        { SDLK_UP, K_UPARROW },
        { SDLK_DOWN, K_DOWNARROW },
        { SDLK_LEFT, K_LEFTARROW },
        { SDLK_RIGHT, K_RIGHTARROW },
        { SDLK_PAGEUP, K_PAGEUP },
        { SDLK_PAGEDOWN, K_PAGEDOWN },
        { SDLK_HOME, K_HOME },
        { SDLK_END, K_END },
        { SDLK_KP_ENTER, K_ENTER },
        { SDLK_LALT, K_LALT }, { SDLK_RALT, K_RALT },
        { SDLK_PRINTSCREEN, K_PRINTSCREEN },
        { SDLK_AC_BACK, K_ESCAPE },
    };
    if (sym >= SDLK_F1 && sym <= SDLK_F12)
        return (keyCode_t)(K_F1 + (sym - SDLK_F1));
    FOR_LOOP(i, sizeof(extra) / sizeof(*extra))
        if (extra[i].sym == sym) return extra[i].key;
    /* Unmapped SDLK_SCANCODE_MASK keys (CapsLock, NumLock, Shift, the pad's signs) and non-ASCII codes
     * must not truncate into ASCII letters/digits or K_F1..K_AUX32 (#2761). */
    return sym > 0 && sym < 128 ? (keyCode_t)sym : 0;
}

static uint32_t CL_BindMods(SDL_Keymod m) {
    uint32_t mods = 0;
    if (m & KMOD_CTRL) mods |= KEY_MOD_CTRL;
    if (m & KMOD_ALT) mods |= KEY_MOD_ALT;
    if (m & KMOD_SHIFT) mods |= KEY_MOD_SHIFT;
    return mods;
}

/* A key event's key and modifiers. SDL names a number pad key by its place (SDLK_KP_7), whatever NumLock says. With
 * NumLock the digits are keys of their own, never the plain digits that recall groups (#2761). Without it, or with
 * Shift, which Windows spends on the change, they are the arrow keys around the pad, as 1.29.2 reads them (#2961). */
static keyCode_t CL_EventKey(SDL_KeyboardEvent const *event, uint32_t *mods) {
    static keyCode_t const arrows[10] = { 0, K_END, K_DOWNARROW, K_PAGEDOWN, K_LEFTARROW, 0, K_RIGHTARROW, K_HOME,
                                          K_UPARROW, K_PAGEUP };
    static keyCode_t held[10]; /* what each pad key went down as: Shift or NumLock may change before it comes up */
    int const sym = event->keysym.sym, digit = sym == SDLK_KP_0 ? 0 : sym - SDLK_KP_1 + 1;
#ifdef __APPLE__
    bool const numlock = true; /* its keyboards have no NumLock: the pad always has digits */
#else
    bool const numlock = event->keysym.mod & KMOD_NUM;
#endif
    *mods = CL_BindMods(event->keysym.mod);
    if (digit < 0 || digit > 9) return CL_SDLKeyToKeyCode(sym);
    bool const arrow = !numlock || (*mods & KEY_MOD_SHIFT);
    if (arrow && numlock) *mods &= ~KEY_MOD_SHIFT;
    if (event->type == SDL_KEYDOWN && !event->repeat) held[digit] = arrow ? arrows[digit] : K_KP_0 + digit;
    return held[digit];
}

static void CL_InputKeyEvent(keyCode_t key, uint32_t mods, bool down, uint32_t time) {
    if (key == K_LALT || key == K_RALT) mods &= ~KEY_MOD_ALT;
    /* SDL may deliver a short press's down and up events in one poll pass; Key_Event runs each edge's binding at once
     * (Cbuf_ExecuteNow) before the next event can cancel held camera state. It used to run the buffer here, which also
     * spent a frame of a script's pending wait on every key edge. */
    /* an action is a command of the player's: not a held modifier, the camera's arrows or the wheel */
    if (down && key && cls.key_dest == key_game && cls.state == ca_active && key != K_LALT && key != K_RALT &&
        key != K_MWHEELUP && key != K_MWHEELDOWN && (key < K_UPARROW || key > K_RIGHTARROW)) CL_ApmAction(time);
    Key_Event(key, mods, down, time);
}

static void CL_InputKeyboard(SDL_KeyboardEvent const *event) {
    uint32_t mods;
    keyCode_t const key = CL_EventKey(event, &mods);
    CL_ScriptKeyboard(event->keysym.sym, event->type == SDL_KEYDOWN);
    CL_InputKeyEvent(key, mods, event->type == SDL_KEYDOWN, event->timestamp);
}

static void CL_ChatOpen(uint32_t mode);
static void CL_ChatTextInput(cstring_t text);
static void CL_ChatKey(SDL_Keycode sym);

/* SDL owns the authoritative window/display transition state.  Notify the
 * renderer only on events that can change the OpenGL drawable so it can
 * resync physical viewport/scissor dimensions without per-frame polling. */
static bool CL_WindowEvent(SDL_WindowEvent const *event) {
    if (event->event == SDL_WINDOWEVENT_CLOSE) {
        Com_Quit();
        return true;
    }
    switch (event->event) {
        case SDL_WINDOWEVENT_FOCUS_GAINED:
            input.focus = true;
            /* Rescan local maps when returning to a menu so pasted files appear without leaving the screen. */
            if (CL_MenuActive() && Cmd_Exists("menu_maps_refresh")) Cbuf_AddText("menu_maps_refresh\n");
            break;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            /* SDL may not deliver key-up events for held keys after focus is
             * lost. The server ignores this unless a Shift build chain exists. */
            CL_SendOrderQueueRelease();
            input.focus = false;
            CL_ResetInput();
            FOR_LOOP(i, sizeof(mouse_button_keys) / sizeof(*mouse_button_keys)) {
                if (mouse_button_keys[i])
                    CL_InputKeyEvent(mouse_button_keys[i], 0, false, event->timestamp);
            }
            memset(&touch_pan, 0, sizeof(touch_pan));
            pan_motion.pending = false;
            pinch_motion.pending = false;
            memset(mouse_button_keys, 0, sizeof(mouse_button_keys));
            break;
        case SDL_WINDOWEVENT_LEAVE:
            input.inside = false;
            break;
        case SDL_WINDOWEVENT_MOVED:
        case SDL_WINDOWEVENT_RESIZED:
        case SDL_WINDOWEVENT_SIZE_CHANGED:
#if SDL_VERSION_ATLEAST(2, 0, 18)
        case SDL_WINDOWEVENT_DISPLAY_CHANGED:
#endif
            re.WindowChanged();
            /* Mouse events later in this poll pass hit-test against the canvas; resolve it before them. */
            CL_CanvasWindowChanged();
            break;
        default:
            break;
    }
    return false;
}

static keyCode_t CL_MouseButtonKey(SDL_MouseButtonEvent const *button) {
    if (!button) return 0;
    switch (button->button) {
        case SDL_BUTTON_LEFT: return K_MOUSE1;
        case SDL_BUTTON_RIGHT: return K_MOUSE2;
        case SDL_BUTTON_MIDDLE: return K_MOUSE3;
        default: return 0;
    }
}

bool CL_MouseOverGameplayUI(void) {
    return CL_MouseOverGameplayUIAt((int)mouse.origin.x, (int)mouse.origin.y);
}

static bool CL_MouseOverGameplayUIAt(int x, int y) {
    return SCR_LayoutHitTest(x, y) || CL_WindowMouseOver(x, y);
}

/* Where on the screen the held structure stands in for the pointer. Over the HUD the pointer is back, but as in 1.29.2
 * a structure taken with a click on its button waits where the pointer left the world until it returns there. */
bool CL_PlacementPointer(vec2_t *at) {
    if (!cl.cursorEntity || !CL_GameplayInputReady()) return false;
    if (cl.pointer.waits) *at = cl.pointer.world;
    else if (CL_MouseOverGameplayUI()) return false;
    else *at = mouse.origin;
    return true;
}

bool CL_GameplayInputReady(void) { return cls.key_dest == key_game && CL_PointerInGame(); }

/* A drag or a directional navigation mode keeps ownership until it ends. */
static bool CL_GamepadPointerReady(void) {
    return input.focus && !gamepad.y && !SCR_GamepadRadialActive() && !gamepad.status_panel_mode &&
           !gamepad.build_queue_mode && !touch_pan.pointer_down && !touch_pan.gesture && !CL_MouseCaptured() &&
           !CL_ReplayActive() && !cl.loading_waiting && !CL_MovieActive() && (CL_GameplayInputReady() || CL_GamepadModal());
}

/* All pointers use the same menu, window and world precedence. Only a world motion needs a hover trace. */
static bool CL_PointerMotion(SDL_MouseMotionEvent const *motion) {
    int const x = motion->x, y = motion->y;
    uint32_t const mods = CL_BindMods(SDL_GetModState());
    SCR_PadCardPointerMoved();
    if (CL_MenuActive() && cls.key_dest == key_menu) {
        menu.MouseEvent(MENU_MOUSE_MOVE, x, y, 0, mods);
        return false;
    }
    if (cls.state != ca_active || CL_WindowMouseEventWithMods(MENU_MOUSE_MOVE, x, y, 0, mods)) return false;
    SCR_LayoutMouseEvent(&(layoutMouseEvent_t){ MENU_MOUSE_MOVE, x, y, 0, 0 });
    /* Only the touch midpoint may drive an active touch pan. */
    if (!touch_pan.gesture) CL_MouseMotion(motion);
    return true;
}

/* Dispatch immediately so a queued mouse event cannot overwrite a later aim point or lose fractional stick travel. */
static void CL_GamepadMotion(void) {
    SDL_MouseMotionEvent motion = { .type = SDL_MOUSEMOTION, .which = CL_GAMEPAD_MOUSE_ID,
        .x = (int)mouse.origin.x, .y = (int)mouse.origin.y };
    input.inside = true;
    input.touch_pointer = false;
#ifdef __SWITCH__
    SDL_WarpMouseInWindow(NULL, motion.x, motion.y); /* a Joy-Con used as a mouse goes on from here */
#endif
    if (CL_PointerMotion(&motion)) CL_UpdateHover(motion.x, motion.y);
}

/* The next event, with the mouse's motions that follow one another as one: a fast mouse sends sixteen in a frame, and
 * each was taken through all of the HUD to find what it is over. `ahead` is what was read past them. */
static bool CL_NextEvent(int (*poll_event)(SDL_Event *), SDL_Event *event, SDL_Event *ahead) {
    if (ahead->type) *event = *ahead, ahead->type = 0;
    else if (!poll_event(event)) return false;
    while (event->type == SDL_MOUSEMOTION && poll_event(ahead)) {
        if (ahead->type != SDL_MOUSEMOTION || ahead->motion.which != event->motion.which) return true;
        ahead->motion.xrel += event->motion.xrel, ahead->motion.yrel += event->motion.yrel;
        *event = *ahead;
    }
    ahead->type = 0;
    return true;
}

static void CL_InputEvents(int (*poll_event)(SDL_Event *)) {
    SDL_Event event, ahead = { 0 };
    /* Hover is presentation-only; ray-pick the last eligible motion after draining SDL input. */
    SDL_MouseMotionEvent hover_motion = { 0 };
    bool hover_update_pending = false;
    bool movie_input = CL_MovieActive();
    bool loading_input = cl.loading_waiting;

    mouse.event = UI_EVENT_NONE;
    mouse.wheel = 0;
    while (CL_NextEvent(poll_event, &event, &ahead)) {
        /* SDL turns SIGTERM and SIGINT (a logout, `kill`, Ctrl+C) into SDL_QUIT. Nothing here handled it, so the game
         * ran on until SIGKILL; it quits now as the window's close button and Alt+F4 do, telling a LAN host first. */
        if (event.type == SDL_QUIT) {
            Cmd_ExecuteString("quit");
            return;
        }
        /* B or + skips a movie. A, which started it, does not: a second press of it would end it at once. */
        if (movie_input && event.type == SDL_CONTROLLERBUTTONDOWN) {
            SDL_GameControllerButton const button = CL_GamepadFace((SDL_GameControllerButton)event.cbutton.button);
            if (button == SDL_CONTROLLER_BUTTON_B || button == SDL_CONTROLLER_BUTTON_START) CL_MovieKeyEvent(K_ESCAPE, true);
            continue;
        }
        if (CL_GamepadEvent(&event)) continue;
        CL_GamepadHandleARelease(&event);
        /* Y owns the radial-menu interaction. Ignore physical mouse movement
         * until release so it cannot move the cursor beneath the overlay. */
        if ((gamepad.y || SCR_GamepadRadialActive()) && event.type == SDL_MOUSEMOTION) continue;
        if (loading_input) {
            if (event.type == SDL_FINGERDOWN || event.type == SDL_MOUSEBUTTONDOWN ||
                (event.type == SDL_KEYDOWN && !event.key.repeat))
                CL_ContinueLoading(event.common.timestamp);
            /* Consume the acknowledgement and its queued input, never issue a world order. */
            if (event.type != SDL_WINDOWEVENT && event.type != SDL_QUIT) continue;
        }
        if (movie_input) {
            switch (event.type) {
                case SDL_KEYDOWN:
                case SDL_KEYUP:
                    CL_InputKeyboard(&event.key);
                    break;
                case SDL_MOUSEMOTION:
                    mouse.origin.x = event.motion.x;
                    mouse.origin.y = event.motion.y;
                    break;
                case SDL_WINDOWEVENT:
                    if (CL_WindowEvent(&event.window)) return;
                    break;
                default:
                    break;
            }
            continue;
        }
        /* Do not process platform-generated touch mouse events a second time.
         * Only our translated contact events enter the common mouse path. */
        bool translated_touch = event.type == SDL_FINGERDOWN ||
                                event.type == SDL_FINGERMOTION || event.type == SDL_FINGERUP;
        SDL_Event pointer[2];
        uint32_t pointer_count = 1;
        if (translated_touch) {
            pointer_count = CL_TouchFingerEvent(&event.tfinger, pointer);
        } else {
            pointer[0] = event;
        }
        /* Run both edges of a translated right click immediately, even when
         * both fingers rise before the next game frame. */
        FOR_LOOP(pointer_index, pointer_count) {
        SDL_Event event = pointer[pointer_index];
        if (!translated_touch &&
            ((event.type == SDL_MOUSEMOTION && event.motion.which == SDL_TOUCH_MOUSEID) ||
             ((event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) &&
              event.button.which == SDL_TOUCH_MOUSEID))) continue;
        /* A drag can have only one owner in the existing mouse UI contract.
         * Let the current press complete before the other pointer takes over. */
        if (!translated_touch && touch_pan.pointer_down &&
            (event.type == SDL_MOUSEMOTION || event.type == SDL_MOUSEBUTTONDOWN ||
             event.type == SDL_MOUSEBUTTONUP)) continue;
        if (CL_ReplayInputEvent(&event)) continue; /* a replay's controls; nothing else plays while watching */
        switch(event.type) {
            case SDL_MOUSEBUTTONDOWN:
                {
                    if (!translated_touch && event.button.button < 32) {
                        touch_pan.mouse_buttons |= 1u << event.button.button;
                        if (touch_pan.gesture) touch_pan.tap_candidate = false;
                    }
                    keyCode_t mousevt = CL_MouseButtonKey(&event.button);
                    input.touch_pointer = translated_touch;
                    mouse.origin.x = event.button.x;
                    mouse.origin.y = event.button.y;
                    CL_ScriptMouseButton(event.button.button, true);
                    if (mousevt && cls.key_dest != key_console) {
                        mouse_button_keys[event.button.button] = mousevt;
                        CL_InputKeyEvent(mousevt, CL_BindMods(SDL_GetModState()), true, event.button.timestamp);
                    }
                }
                break;
            case SDL_MOUSEBUTTONUP:
                {
                    if (!translated_touch && event.button.button < 32)
                        touch_pan.mouse_buttons &= ~(1u << event.button.button);
                    input.touch_pointer = translated_touch;
                    keyCode_t mousevt = event.button.button < sizeof(mouse_button_keys) / sizeof(*mouse_button_keys)
                                      ? mouse_button_keys[event.button.button]
                                      : 0;
                    mouse.origin.x = event.button.x;
                    mouse.origin.y = event.button.y;
                    CL_ScriptMouseButton(event.button.button, false);
                    if (mousevt && cls.key_dest != key_console) {
                        CL_InputKeyEvent(mousevt, CL_BindMods(SDL_GetModState()), false, event.button.timestamp);
                        mouse_button_keys[event.button.button] = 0;
                    }
                }
                break;
            case SDL_MOUSEMOTION:
                input.touch_pointer = translated_touch;
                if (event.motion.which != CL_GAMEPAD_MOUSE_ID) gamepad.cursor = (padCursor_t){0};
                input.inside = true;
                mouse.origin.x = event.motion.x;
                mouse.origin.y = event.motion.y;
                break;
            case SDL_MOUSEWHEEL:
                {
                    if (event.wheel.which != CL_GAMEPAD_MOUSE_ID && !touch_pan.pointer_down) {
                        int x, y;
                        SDL_GetMouseState(&x, &y);
                        mouse.origin.x = x;
                        mouse.origin.y = y;
                    }
                    mouse.wheel += event.wheel.y;
                }
                break;
        }
        
        switch(event.type) {
            case SDL_TEXTINPUT:
                if (cls.key_dest == key_message) CL_ChatTextInput(event.text.text);
                else if (cls.key_dest == key_console) CON_TextInput(event.text.text);
                else if (CL_MenuActive() && cls.key_dest == key_menu) menu.TextInput(event.text.text);
                else if (cls.state == ca_active && cls.key_dest == key_game && !CL_WindowTextInput(event.text.text))
                    CL_FrameTextInput(event.text.text);
                break;
            case SDL_KEYDOWN:
                if (cls.key_dest == key_game) pad_speaks = false; /* the chat may be typed on the screen */
                if (cls.key_dest == key_message) {
                    if (cls.state != ca_active) CL_ChatClose(false);
                    else CL_ChatKey(event.key.keysym.sym);
                    break;
                }
                if (event.key.keysym.sym == SDLK_BACKQUOTE) {
                    CON_ToggleConsole();
                    break;
                }
                if (cls.key_dest == key_console) {
                    CON_KeyEvent(event.key.keysym.sym, true);
                    break;
                }
                /* SDL key-repeat is not a deliberate second press; skip it for
                 * gameplay so held number binds cannot double-tap a control group. */
                if (cls.key_dest == key_game && event.key.repeat) {
                    /* Only the focused transient editor receives repeated key-downs.
                     * SDL_TEXTINPUT already repeats printable characters; gameplay
                     * binds and control-group double-taps must not repeat. */
                    if (CL_WindowTextInputActive()) {
                        uint32_t mods;
                        keyCode_t const key = CL_EventKey(&event.key, &mods);
                        CL_WindowEditRepeat(key, mods);
                    } else if (CL_FrameEditActive()) {
                        uint32_t mods;
                        keyCode_t const key = CL_EventKey(&event.key, &mods);
                        if (key != K_ENTER) CL_FrameEditKey(key, mods);
                    }
                    break;
                }
                if (cls.key_dest == key_game && CL_MinimapKeyEvent(event.key.keysym.sym, event.key.repeat != 0)) {
                    break;
                }
                CL_InputKeyboard(&event.key);
                break;
            case SDL_KEYUP:
                CL_SendOrderQueueReleaseOnShiftUp(event.key.keysym.sym, event.key.keysym.mod);
                if (cls.key_dest == key_console || event.key.keysym.sym == SDLK_BACKQUOTE) {
                    CON_KeyEvent(event.key.keysym.sym, false);
                    break;
                }
                CL_InputKeyboard(&event.key);
                break;
            case SDL_MOUSEBUTTONDOWN:
                mouse.origin.x = event.button.x;
                mouse.origin.y = event.button.y;
                mouse.button = event.button.button;
                if (CL_MenuActive() && cls.key_dest == key_menu) {
                    menu.MouseEvent(MENU_MOUSE_DOWN, event.button.x, event.button.y, event.button.button,
                                    CL_BindMods(SDL_GetModState()));
                    break;
                }
                if (cls.state != ca_active) break;
                if (CL_WindowMouseEventWithMods(MENU_MOUSE_DOWN, event.button.x, event.button.y,
                                                event.button.button, CL_BindMods(SDL_GetModState()))) break;
                if (SCR_LayoutMouseEvent(&(layoutMouseEvent_t){ MENU_MOUSE_DOWN, event.button.x, event.button.y, event.button.button, CL_BindMods(SDL_GetModState()) })) break;
                if (event.button.button == SDL_BUTTON_LEFT) {
                    mouse.event = UI_LEFT_MOUSE_DOWN;
                } else if (event.button.button == SDL_BUTTON_RIGHT) {
                    mouse.event = UI_RIGHT_MOUSE_DOWN;
                }
                break;
            case SDL_MOUSEBUTTONUP:
                mouse.origin.x = event.button.x;
                mouse.origin.y = event.button.y;
                mouse.button = 0;
                if (CL_MenuActive() && cls.key_dest == key_menu) {
                    menu.MouseEvent(MENU_MOUSE_UP, event.button.x, event.button.y, event.button.button,
                                    CL_BindMods(SDL_GetModState()));
                    break;
                }
                if (cls.state != ca_active) break;
                if (CL_WindowMouseEventWithMods(MENU_MOUSE_UP, event.button.x, event.button.y,
                                                event.button.button, CL_BindMods(SDL_GetModState()))) break;
                if (SCR_LayoutMouseEvent(&(layoutMouseEvent_t){ MENU_MOUSE_UP, event.button.x, event.button.y, event.button.button, CL_BindMods(SDL_GetModState()) })) break;
                if (event.button.button == SDL_BUTTON_LEFT) {
                    mouse.event = UI_LEFT_MOUSE_UP;
                } else if (event.button.button == SDL_BUTTON_RIGHT) {
                    mouse.event = UI_RIGHT_MOUSE_UP;
                }
                break;
            case SDL_MOUSEMOTION:
                if (!CL_PointerMotion(&event.motion)) break;
                hover_motion = event.motion; hover_update_pending = true;
                break;
            case SDL_MOUSEWHEEL:
                {
                    int x, y, n;
                    keyCode_t wheelkey;
                    if (event.wheel.which == CL_GAMEPAD_MOUSE_ID) {
                        x = (int)mouse.origin.x;
                        y = (int)mouse.origin.y;
                    } else {
                        SDL_GetMouseState(&x, &y);
                    }
                    if (CL_MenuActive() && cls.key_dest == key_menu) {
                        menu.MouseEvent(MENU_MOUSE_SCROLL, x, y, MENU_MOUSE_PARAM(event.wheel.x, event.wheel.y),
                                        CL_BindMods(SDL_GetModState()));
                        break;
                    }
                    if (cls.state != ca_active) break;
                    if (CL_WindowMouseEventWithMods(MENU_MOUSE_SCROLL, x, y,
                            MENU_MOUSE_PARAM(event.wheel.x, event.wheel.y), CL_BindMods(SDL_GetModState()))) break;
                    SCR_LayoutMouseEvent(&(layoutMouseEvent_t){ MENU_MOUSE_SCROLL, x, y, MENU_MOUSE_PARAM(event.wheel.x, event.wheel.y), 0 });
                    /* Discrete wheel ticks are bindable keys (MWHEELUP / MWHEELDOWN). */
                    if (cls.key_dest == key_console || event.wheel.y == 0)
                        break;
                    wheelkey = event.wheel.y > 0 ? K_MWHEELUP : K_MWHEELDOWN;
                    n = event.wheel.y > 0 ? event.wheel.y : -event.wheel.y;
                    FOR_LOOP(i, n) {
                        CL_InputKeyEvent(wheelkey, CL_BindMods(SDL_GetModState()), true, event.wheel.timestamp);
                        CL_InputKeyEvent(wheelkey, CL_BindMods(SDL_GetModState()), false, event.wheel.timestamp);
                    }
                }
                break;
            case SDL_DROPFILE:
                if (event.drop.file) {
                    if (CL_MenuActive()) CL_ImportDroppedMap(event.drop.file);
                    SDL_free(event.drop.file);
                }
                break;
            case SDL_WINDOWEVENT:
                if (CL_WindowEvent(&event.window)) return;
                break;
        }
        } /* translated pointer edges */
    }
    CL_FlushPan();
    CL_FlushPinch();
    if (hover_update_pending && !gamepad.cursor.active) CL_UpdateHover((float)hover_motion.x, (float)hover_motion.y);
    CL_InputFrame();
    CL_ReportPointer();
    CL_ScriptMousePlace();
}

void CL_Input(void) {
    CL_InputEvents(CL_ScriptedInputPoll);
}

bool CL_InputFocused(void) { return input.focus; }

static char chat_text[200];
/* The open line editor, as Quake 2's two: 0 messagemode sends the line with say, 1 messagemode2 with say_all. The
 * game gives each its own prompt (UI_STAT_CLIENT_MESSAGE_TEXT, whose value names the editor). */
static uint32_t chat_mode;

bool CL_ChatActive(void) { return cls.key_dest == key_message; }
cstring_t CL_ChatText(void) { return chat_text; }
uint32_t CL_ChatMode(void) { return chat_mode; }

static void CL_SetSDLTextInput(bool enabled);
static void CL_SetSDLTextInputRect(rect_t const *rect);
static bool cl_menu_text_input;

static void CL_ChatOpen(uint32_t mode) {
    size2_t const win = CL_Canvas()->window;
    rect_t const bar = { 0.0f, (float)win.height * 0.85f, (float)win.width, (float)win.height * 0.15f };
    chat_text[0] = '\0';
    chat_mode = mode;
    cls.key_dest = key_message;
    CL_SetSDLTextInputRect(&bar);
    CL_SetSDLTextInput(true);
}

/* Games opt into the generic message editors through their own key bindings. */
static void CL_ChatOpenMode(uint32_t mode) {
    if (cls.state != ca_active || cls.key_dest != key_game ||
        CL_WindowTextInputActive() || CL_WindowPresentationActive()) return;
    CL_ChatOpen(mode);
}
static void CL_ChatOpen_f(void) { CL_ChatOpenMode(0); }
static void CL_ChatOpen2_f(void) { CL_ChatOpenMode(1); }

static void CL_ChatClose(bool send) {
    if (send && chat_text[0] && cls.state == ca_active) {
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "%s %s", chat_mode ? "say_all" : "say", chat_text);
    }
    chat_text[0] = '\0';
    cls.key_dest = key_game;
    CL_SetSDLTextInput(CL_WindowTextInputActive() || CL_FrameEditActive());
}

/* Clears any open in-game chat input buffer on map transition or disconnect (#2781; previously CL_ClearState left
 * chat_text and key_message active into a fresh match). */
void CL_ChatReset(void) {
    chat_text[0] = '\0';
    chat_mode = 0;
    if (cls.key_dest == key_message) {
        cls.key_dest = key_game;
        CL_SetSDLTextInput(CL_WindowTextInputActive() || CL_FrameEditActive());
    }
}

static void CL_ChatTextInput(cstring_t text) {
    size_t used = strlen(chat_text);
    for (; text && *text && used + 1 < sizeof(chat_text); text++) {
        /* Keep printable quotes and spaces intact as retail does (#2760); only reject line breaks. */
        if (*text == '\n' || *text == '\r') continue;
        chat_text[used++] = *text;
    }
    chat_text[used] = '\0';
}

static void CL_ChatKey(SDL_Keycode sym) {
    size_t used = strlen(chat_text);
    switch (sym) {
        case SDLK_RETURN: case SDLK_KP_ENTER: CL_ChatClose(true); break;
        case SDLK_ESCAPE: case SDLK_CANCEL: CL_ChatClose(false); break; /* Cancel: the screen keyboard was put away */
        case SDLK_BACKSPACE:
            /* Step over UTF-8 continuation bytes so Polish letters erase whole. */
            while (used && ((unsigned char)chat_text[used - 1] & 0xC0) == 0x80) used--;
            if (used) used--;
            chat_text[used] = '\0';
            break;
        default: break;
    }
}

static void CL_SetSDLTextInputRect(rect_t const *rect) {
    if (!rect || rect->w <= 0.0f || rect->h <= 0.0f) return;
    SDL_Rect r = { (int)rect->x, (int)rect->y, (int)rect->w, (int)rect->h };
    SDL_SetTextInputRect(&r);
}

static void CL_SetSDLTextInput(bool enabled) {
    /* Avoid restarting an active SDL text session on every player snapshot.
     * Apart from needless churn, repeatedly toggling this can disrupt IME
     * composition on platforms that use it. */
    if (enabled) {
        if (!SDL_IsTextInputActive()) SDL_StartTextInput();
    } else if (SDL_IsTextInputActive()) {
        SDL_StopTextInput();
    }
}

void CL_SetTransientTextInput(bool enabled) {
    if (cls.key_dest != key_game) return;
    CL_SetSDLTextInput(enabled);
}

void CL_SetMenuTextInput(bool enabled, rect_t const *rect) {
    cl_menu_text_input = enabled;
    if (cls.key_dest != key_menu) return;
    if (enabled) CL_SetSDLTextInputRect(rect);
    CL_SetSDLTextInput(enabled);
}

bool CL_MenuTextInputActive(void) { return cl_menu_text_input; }

void CL_SetMenuBindings(void) {
    if (CON_SetReturnKeyDest(key_menu)) return; /* the console stays open and closes to the menu */
    cls.key_dest = key_menu;
    CL_SetSDLTextInput(cl_menu_text_input);
}

void CL_SetGameplayInput(void) {
    if (cls.key_dest != key_game) {
        fprintf(stderr, "CL_SetGameplayInput: switching key_dest %d -> key_game\n", cls.key_dest);
    }
    cls.key_dest = key_game;
    /* CL_ParsePlayerInfo reaffirms gameplay input on ordinary snapshots. Do
     * not let that stop SDL_TEXTINPUT while a transient gameplay edit box
     * still owns text focus. */
    CL_SetSDLTextInput(CL_WindowTextInputActive() || CL_FrameEditActive());
}

void CL_SetGameplayBindings(void) {
    CL_SetGameplayInput();
    cls.netchan.remote_address.type = NA_LOOPBACK;
}

static void CL_ResetSelectClickChain(void) {
    input.last_select_entity = 0;
    input.last_select_ms = 0;
}

static void CL_SendSameTypeSelection(uint32_t anchor, bool add) {
    static uint32_t visible[MAX_CLIENT_ENTITIES];
    size2_t const window = re.GetWindowSize();
    rect_t const viewport = {
        .x = cl.viewDef.viewport.x * window.width,
        .y = (1.0f - (cl.viewDef.viewport.y + cl.viewDef.viewport.h)) * window.height,
        .w = cl.viewDef.viewport.w * window.width,
        .h = cl.viewDef.viewport.h * window.height,
    };
    uint32_t const visible_count = re.EntitiesInRect(&cl.viewDef, &viewport, MAX_CLIENT_ENTITIES, visible);
    char command[1024];
    /* "select ANCHOR sametype" takes three parser words. Reserve one more for an additive request. */
    uint32_t const reserved = add ? 4 : 3;
    cstring_t const tail = add ? " queue" : "";

    if (!CL_GameBuildSameTypeSelection(&(gameSameTypeSelection_t){
            .anchor = anchor, .visible = visible, .visible_count = visible_count,
            .limit = MIN(CL_SelectionLimit(), MAX_CMDARGS - reserved), .command = command,
            .command_size = sizeof(command) - strlen(tail) })) return;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s%s", command, tail);

    /* An additive gather keeps the current hint until the authoritative membership arrives. */
    if (!add) {
        cl.selection.num_selected = 1;
        cl.selection.entity_nums[0] = anchor;
    }
}

void IN_SelectDown(void) {
    if (CL_GamepadKeyCommand(SDL_CONTROLLER_BUTTON_A, true)) return;
    input.select = false;
    input.down = mouse.origin;
    if (!CL_GameplayInputReady()) {
        CL_ResetSelectClickChain();
        cl.selection.in_progress = false;
        return;
    }
    /* Minimap focus precedes world selection and its HUD blocker, regardless of selection capacity. */
    if (CL_TryMinimapClick(mouse.origin.x, mouse.origin.y)) {
        CL_ResetSelectClickChain();
        cl.selection.in_progress = false;
        return;
    }
    if (CL_MouseOverGameplayUI()) {
        CL_ResetSelectClickChain();
        return;
    }
    input.select = true;
    if (CL_SelectionLimit() == 1) return;
    cl.selection.in_progress = true;
    cl.selection.rect.x = mouse.origin.x;
    cl.selection.rect.y = mouse.origin.y;
    cl.selection.rect.w = 0;
    cl.selection.rect.h = 0;

    if (CL_MouseOverGameplayUI()) {
        cl.selection.in_progress = false;
    }
}

void IN_SelectUp(void) {
    if (CL_GamepadKeyCommand(SDL_CONTROLLER_BUTTON_A, false)) return;
    bool held = input.select;
    input.select = false;
    /* Release the shared drag before either selection path can return. */
    CL_EndMinimapDrag();
    if (CL_SelectionLimit() == 1) {
        if (!held || !CL_GameplayInputReady() || CL_MouseOverGameplayUI()) return;
        vec2_t delta = { mouse.origin.x - input.down.x, mouse.origin.y - input.down.y };
        if (!CL_ClickTravel(delta) || (input.look && !CL_ClickTravel(input.travel))) return;
        uint32_t entnum = 0;
        bool hit = re.TraceEntity(&cl.viewDef, mouse.origin.x, mouse.origin.y, &entnum);
        CL_ApplySelection(&entnum, hit ? 1 : 0);
        return;
    }
    if (!CL_GameplayInputReady()) {
        cl.selection.in_progress = false;
        return;
    }
    if (!cl.selection.in_progress)
        return;
    rect_t const r = cl.selection.rect;
    cl.selection.in_progress = false;
    uint32_t entnum;
    vec3_t point;
    if (fabs(r.w)+fabs(r.h) < 10) {
        SDL_Keymod const mods = SDL_GetModState();
        bool const queue = (mods & (KMOD_LSHIFT | KMOD_RSHIFT)) != 0;
        bool const location_target =
            (cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] & CURSOR_INPUT_LOCATION_POINT) != 0;
        if (location_target) {
            if (CL_PlacementPoint(r.x, r.y, &point)) {
                CL_ResetSelectClickChain();
                MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                SZ_Printf(&cls.netchan.message, "point %d %d%s", (int)point.x, (int)point.y, CL_HeldOrderWords());
            } else {
                CL_ResetSelectClickChain();
            }
            return;
        }
        if (CL_TraceClick(r.x, r.y, &entnum)) {
            bool const same_type_enabled = Cvar_Integer("cl_same_type_select", 0) != 0;
            bool const ctrl_same_type = same_type_enabled && (mods & KMOD_CTRL);
            bool const double_click_same_type = same_type_enabled &&
                input.last_select_entity == entnum &&
                (uint32_t)(cl.time - input.last_select_ms) < BZ_SELECT_DOUBLE_CLICK_MS;

            if (ctrl_same_type || double_click_same_type) {
                CL_SendSameTypeSelection(entnum, queue);
            } else {
                /* The ground under the cursor goes along: the game decides whether a command takes the entity or
                 * the ground behind it (a bridge's deck, Move on a tree). */
                bool const ground = re.TraceLocation(&cl.viewDef, r.x, r.y, &point);
                MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                if (ground)
                    SZ_Printf(&cls.netchan.message, queue ? "select %d queue at %d %d" : "select %d at %d %d",
                              entnum, (int)point.x, (int)point.y);
                else
                    SZ_Printf(&cls.netchan.message, queue ? "select %d queue" : "select %d", entnum);

                /* The game resolves whether this click is command targeting or a
                 * selection change. Keep the local cache as a best-effort hint;
                 * authoritative game selection remains server-owned. */
                cl.selection.num_selected = 1;
                cl.selection.entity_nums[0] = entnum;
            }
            input.last_select_entity = entnum;
            input.last_select_ms = cl.time;
        } else if (re.TraceLocation(&cl.viewDef, r.x, r.y, &point)){
            CL_ResetSelectClickChain();
            MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
            SZ_Printf(&cls.netchan.message, "point %d %d%s", (int)point.x, (int)point.y, CL_HeldOrderWords());
        } else {
            CL_ResetSelectClickChain();
        }
    } else {
        CL_ResetSelectClickChain();
        uint32_t selected[MAX_SELECTED_ENTITIES] = { 0 };
        uint32_t num = re.EntitiesInRect(&cl.viewDef, &cl.selection.rect,
                                         CL_SELECTION_CANDIDATE_LIMIT, selected);
        if (num == 0)
            return;
        /* Shift+drag asks the game to add the box to the selection. The client used to merge the two itself, so a
         * box of foreign units could never replace the selection the way the game's box rule says. */
        CL_SelectBox(selected, num, SDL_GetModState() & (KMOD_LSHIFT | KMOD_RSHIFT));
    }
}

/* Mouse wheel, keys, and pinch all obey the same game-selected player zoom
 * limits. Scripted/JASS camera fields deliberately use a separate path. */
static void CL_ApplyPlayerZoom(float dist, bool block_over_ui) {
    float min_dist = Cvar_Value("camera_min_distance", 0.0f);
    float max_dist = Cvar_Value("camera_max_distance", 0.0f);
    float user_default, user_maximum;
    gameCameraZoomPolicy_t policy;

    if (!CL_GameplayInputReady() || (block_over_ui && CL_MouseOverGameplayUI()) ||
        !isfinite(dist)) return;
    if (CL_GameCameraPreferences(&user_default, &user_maximum) &&
        CL_GameCameraZoomPolicy(&policy, user_default, user_maximum)) {
        min_dist = policy.minimum;
        max_dist = policy.maximum;
    }
    if (max_dist > min_dist)
        dist = MAX(min_dist, MIN(max_dist, dist));
    CL_SendView(cl.viewDef.camerastate[0].viewangles, MAX(0, dist));
}

/* Negative wheel/keyboard steps zoom out. */
static void CL_ZoomSteps(float steps, bool block_over_ui) {
    CL_ApplyPlayerZoom(cl.viewDef.camerastate[0].distance -
                       steps * Cvar_Value("zoom_speed", 1.0f), block_over_ui);
}

/* Increasing finger separation zooms in; decreasing separation zooms out.
 * Scale relative to current camera distance so this works with both WC3 and
 * games with different camera-distance units. */
static void CL_ZoomRatio(float ratio) {
    float sensitivity = Cvar_Value("cl_touch_pinch_sensitivity", 1.0f);
    if (!isfinite(sensitivity) || !isfinite(ratio) || ratio <= 0.0f) return;
    sensitivity = MAX(0.0f, MIN(4.0f, sensitivity));
    if (sensitivity == 0.0f) return;
    CL_ApplyPlayerZoom(cl.viewDef.camerastate[0].distance * powf(ratio, sensitivity), false);
}

static void CL_Zoom_f(void) {
    float steps = Cmd_Argc() > 1 ? (float)atof(Cmd_Argv(1)) : 1.0f;
    CL_ZoomSteps(steps, true);
}

static void CL_ZoomKey_f(void) {
    float steps = Cmd_Argc() > 1 ? (float)atof(Cmd_Argv(1)) : 1.0f;
    CL_ZoomSteps(steps, false);
}

/* Player-facing reset (WC3 F5) uses the same effective default policy as
 * interactive zoom.  It deliberately does not call a JASS camera native. */
static void CL_ZoomDefault_f(void) {
    gameCameraZoomPolicy_t policy;
    gameCamera_t camera;
    float user_default, user_maximum;
    float dist;

    if (!CL_GameplayInputReady()) { gamepad.last_a_released = 0; return; }
    if (CL_GameCameraPreferences(&user_default, &user_maximum) &&
        CL_GameCameraZoomPolicy(&policy, user_default, user_maximum)) dist = policy.default_distance;
    else if (CL_GameDefaultCamera(&camera)) dist = camera.distance;
    else return;
    CL_SendView(cl.viewDef.camerastate[0].viewangles, MAX(0, dist));
}

void CL_ForwardToServer_f(void) {
    extern cstring_t current_command;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", current_command+4);
}

/* The controller settings are shared by native SDL pads and the browser sampler. */
static void CL_RegisterGamepad(void) {
    static cstring_t const gamepad_action_cvars[] = {
        "cl_gamepad_dpad_up_action", "cl_gamepad_dpad_right_action",
        "cl_gamepad_dpad_down_action", "cl_gamepad_dpad_left_action",
        "cl_gamepad_start_dpad_up_action", "cl_gamepad_start_dpad_right_action",
        "cl_gamepad_start_dpad_down_action", "cl_gamepad_start_dpad_left_action",
        "cl_gamepad_start_left_shoulder_action", "cl_gamepad_start_right_shoulder_action",
        "cl_gamepad_start_left_trigger_action", "cl_gamepad_start_right_trigger_action",
        "cl_gamepad_start_tap_action", "cl_gamepad_start_double_action",
        "cl_gamepad_left_trigger_tap_action", "cl_gamepad_right_trigger_tap_action",
        "cl_gamepad_repeat_cast_action",
    };
    static cstring_t const gamepad_point_cvars[] = {
        "cl_gamepad_dpad_up_cursor_point", "cl_gamepad_dpad_right_cursor_point",
        "cl_gamepad_dpad_down_cursor_point", "cl_gamepad_dpad_left_cursor_point",
    };
    Cvar_Get("cl_gamepad", "0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_nintendo", "0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_radial_hold_confirm", "1", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_deadzone", "0.2", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_hold_ms", "180", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_double_ms", "350", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_group_hold_ms", "550", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_paint_radius", "72", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_zoom_rate", "3.0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_cursor", "0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_cursor_min", "0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_touchpad", "1", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_labels", "0", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_menu_cursor_speed", "600", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_menu_scroll_rate", "10", CVAR_ARCHIVE);
    Cvar_Get("cl_gamepad_fast_pan_multiplier", "5.0", CVAR_ARCHIVE);
    FOR_LOOP(i, sizeof(gamepad_action_cvars) / sizeof(gamepad_action_cvars[0]))
        Cvar_Get(gamepad_action_cvars[i], "", CVAR_ARCHIVE);
    FOR_LOOP(i, sizeof(gamepad_point_cvars) / sizeof(gamepad_point_cvars[0]))
        Cvar_Get(gamepad_point_cvars[i], "0", CVAR_ARCHIVE);
    Cmd_AddCommand("padcursor", CL_GamepadCursor_f);
    Cmd_AddCommand("padslot", CL_GamepadSlot_f);
    Cmd_AddCommand("padcard", CL_PadCard_f);
    CL_RegisterPadLayers();
}

void CL_InitInput(void) {
    /* Route direct SDL fingers ourselves; SDL's synthetic mouse/touch stream
     * otherwise races real pointer input on hybrid laptops and browsers. */
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
    fprintf(stderr, "Input initialization.\n");
    CL_RegisterGamepad();
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
#ifndef __EMSCRIPTEN__
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0) {
        SDL_GameControllerEventState(SDL_ENABLE);
        SDL_JoystickEventState(SDL_ENABLE);
        FOR_LOOP(i, SDL_NumJoysticks()) CL_GamepadOpen(i);
    }
#endif
    fprintf(stderr, "%d joysticks were found.\n", SDL_NumJoysticks());
    fprintf(stderr, "Input initialized.\n\n");

    Cmd_AddCommand("+select", IN_SelectDown);
    Cmd_AddCommand("-select", IN_SelectUp);
    Cmd_AddCommand("cmd", CL_ForwardToServer_f);
    Cmd_AddCommand("zoom", CL_Zoom_f);
    Cmd_AddCommand("zoomkey", CL_ZoomKey_f);
    Cmd_AddCommand("zoomdefault", CL_ZoomDefault_f);
    Cmd_AddCommand("messagemode", CL_ChatOpen_f);
    Cmd_AddCommand("messagemode2", CL_ChatOpen2_f);
#ifndef __EMSCRIPTEN__
    /* Raw SDL joystick mappings are native-only; browsers use Web_Gamepad. */
    Cvar_Get("in_joystick", "1", CVAR_ARCHIVE);
    Cvar_Get("joy_name", "joystick", 0);
    Cvar_Get("joy_advanced", "0", 0);
    FOR_LOOP(i, JOY_MAX_AXES) {
        char name[24];
        snprintf(name, sizeof(name), "joy_advaxis%d", (int)i);
        Cvar_Get(name, "0", 0);
    }
    for (int c = 1; c <= 5; c++) {
        char name[40];
        snprintf(name, sizeof(name), "joy_%sthreshold", joy_control_names[c]);
        Cvar_Get(name, "0.15", 0);
        snprintf(name, sizeof(name), "joy_%ssensitivity", joy_control_names[c]);
        Cvar_Get(name, "1", 0);
    }
    Cmd_AddCommand("joy_advancedupdate", CL_JoyAdvancedUpdate_f);
    CL_JoyAdvancedUpdate_f();
#endif
    Cvar_Get("zoom_speed", "1.0", CVAR_ARCHIVE);
    Cvar_Get("cl_touch_pinch_sensitivity", "0.3", CVAR_ARCHIVE);
    CL_ControlGroupsInit();
    CL_RegisterCameraControls();
    {
        static char gamepad_cmd_names[2][sizeof(gamepad_commands) / sizeof(*gamepad_commands)][20];
        FOR_LOOP(i, sizeof(gamepad_commands) / sizeof(*gamepad_commands)) {
            snprintf(gamepad_cmd_names[0][i], 20, "+%s", gamepad_commands[i].name);
            snprintf(gamepad_cmd_names[1][i], 20, "-%s", gamepad_commands[i].name);
            Cmd_AddCommand(gamepad_cmd_names[0][i], CL_GamepadCommand_f);
            Cmd_AddCommand(gamepad_cmd_names[1][i], CL_GamepadCommand_f);
        }
    }
    if (getenv("OWW_UI_TEST") && !strcmp(getenv("OWW_UI_TEST"), "1")) CL_AddUITestCommands();
    Cmd_AddCommand("+attack", IN_AttackDown); Cmd_AddCommand("-attack", IN_AttackUp);
    Cmd_AddCommand("+look", IN_LookDown); Cmd_AddCommand("-look", IN_LookUp);
    Cmd_AddCommand("+forward", IN_ForwardDown); Cmd_AddCommand("-forward", IN_ForwardUp);
    Cmd_AddCommand("+back", IN_BackDown); Cmd_AddCommand("-back", IN_BackUp);
    Cmd_AddCommand("+moveleft", IN_MoveLeftDown); Cmd_AddCommand("-moveleft", IN_MoveLeftUp);
    Cmd_AddCommand("+moveright", IN_MoveRightDown); Cmd_AddCommand("-moveright", IN_MoveRightUp);
    Cvar_Get("cl_selection_limit", "64", 0);
    Cvar_Get("cl_same_type_select", "0", 0);
    Cvar_Get("cl_group_focus", "1", 0);
    Cvar_Get("cl_hover_health_only", "1", 0);
    Cmd_AddCommand("+entityoverlaya", IN_OverlayADown); Cmd_AddCommand("-entityoverlaya", IN_OverlayAUp);
    Cmd_AddCommand("+entityoverlayb", IN_OverlayBDown); Cmd_AddCommand("-entityoverlayb", IN_OverlayBUp);
    Cmd_AddCommand("+entityoverlayall", IN_OverlayAllDown); Cmd_AddCommand("-entityoverlayall", IN_OverlayAllUp);
    Cvar_Get("cl_context_cursor", "0", 0);
    Cvar_Get("cl_look_command", "", 0);
    Cvar_Get("cl_move_mouse", "0", 0);
    Cvar_Get("cl_mouse_speed", "0.18", CVAR_ARCHIVE);
    Cvar_Get("cl_camera_min_pitch", "-85", 0);
    Cvar_Get("cl_camera_max_pitch", "85", 0);
    Cvar_Get("cl_click_threshold", "10", 0);
    /* Old configs store pitch as wrapped negative degrees; convert the interval once at startup. */
    float lo = Cvar_Value("cl_camera_min_pitch", -85), hi = Cvar_Value("cl_camera_max_pitch", 85);
    if (lo > 180 || hi > 180) {
        if (lo > 180) lo = 360 - lo;
        if (hi > 180) hi = 360 - hi;
        Cvar_SetValue("cl_camera_min_pitch", MIN(lo, hi));
        Cvar_SetValue("cl_camera_max_pitch", MAX(lo, hi));
        fprintf(stderr, "Input: converted legacy wrapped camera pitch limits to Euler degrees\n");
    }
}

#ifdef BZ_TESTS
#include "shared/test.h"
void CL_ParseLayout(sizeBuf_t *msg);
TEST(client_input, gamepad_bulk_selection_contains_only_nonbuilding_units) {
    entityState_t unit = { .flags = EF_UNIT };
    entityState_t gatherer = { .flags = EF_UNIT | EF_GATHERING };
    entityState_t building = { .flags = EF_UNIT | EF_BUILDING };
    entityState_t prop = { .flags = 0 };

    T_ASSERT(CL_GamepadBulkSelectCandidate(&unit, false));
    T_ASSERT(!CL_GamepadBulkSelectCandidate(&gatherer, false));
    T_ASSERT(CL_GamepadBulkSelectCandidate(&gatherer, true));
    T_ASSERT(!CL_GamepadBulkSelectCandidate(&building, true));
    T_ASSERT(!CL_GamepadBulkSelectCandidate(&prop, true));
    T_ASSERT(!CL_GamepadBulkSelectCandidate(NULL, true));
}

static uint32_t pan_terrain, pan_plane;
static bool CL_TestTerrain(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; (void)x; (void)y;
    pan_terrain++; *point = (vec3_t){ 1, 2, 3 }; return true;
}
static bool CL_TestPlane(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; (void)x; (void)y;
    pan_plane++; *point = (vec3_t){ 4, 5, 6 }; return true;
}
static bool CL_TestSmartEntity(viewDef_t const *view, float x, float y, uint32_t *number) {
    (void)view; (void)x; (void)y; *number = 42; return true;
}
static bool CL_TestSelectEntity(viewDef_t const *view, float x, float y, uint32_t *number) {
    (void)view; (void)x; (void)y; *number = 7; return true;
}
static bool CL_TestSmartLocation(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; (void)x; (void)y; *point = (vec3_t){ 123, 456, 0 }; return true;
}
static bool CL_TestNoLocation(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; (void)x; (void)y; (void)point; return false;
}
static bool CL_TestMinimap(float x, float y, vec2_t *point) {
    (void)y; *point = (vec2_t){ 300, 400 }; return x >= 0 && x <= 100 && y >= 0 && y <= 100;
}
static bool CL_TestNoMinimap(float x, float y, vec2_t *point) {
    (void)x; (void)y; (void)point; return false;
}
static rect_t same_type_rect;
static uint32_t CL_TestEntitiesInRect(viewDef_t const *view, rect_t const *rect, uint32_t max, uint32_t *array) {
    (void)view;
    same_type_rect = *rect;
    T_ASSERT(max >= 3);
    array[0] = 7; array[1] = 8; array[2] = 9;
    return 3;
}
static uint32_t CL_TestNoEntitiesInRect(viewDef_t const *view, rect_t const *rect, uint32_t max, uint32_t *array) {
    (void)view; (void)rect; (void)max; (void)array;
    return 0;
}
static uint32_t marquee_test_capacity, marquee_test_hits;
static uint32_t CL_TestManyEntitiesInRect(viewDef_t const *view, rect_t const *rect, uint32_t max, uint32_t *array) {
    (void)view;
    (void)rect;
    marquee_test_capacity = max;
    uint32_t const count = MIN(max, marquee_test_hits);
    FOR_LOOP(i, count) array[i] = i + 1;
    return count;
}
/* Parse "select N N N..." into its candidate numbers and return how many were sent. */
static uint32_t CL_TestSelectCandidates(cstring_t command, uint32_t *out, uint32_t max_out) {
    uint32_t count = 0;
    cstring_t cursor = command + 6;
    T_ASSERT(!strncmp(command, "select", 6));
    while (*cursor == ' ') {
        char *end;
        uint32_t const value = (uint32_t)strtoul(cursor + 1, &end, 10);
        T_ASSERT(end > cursor + 1);
        if (count < max_out) out[count] = value;
        count++;
        cursor = end;
    }
    T_EQ(*cursor, '\0');
    return count;
}
/* Checks that command ends in the optional words tail (" box queue") and cuts them off for CL_TestSelectCandidates. */
static bool CL_TestCutTail(char *command, cstring_t tail) {
    size_t const len = strlen(command), n = strlen(tail);
    if (len < n || strcmp(command + len - n, tail)) return false;
    command[len - n] = '\0';
    return true;
}
static void CL_TestMarqueeRelease(uint32_t hits, uint32_t num_selected, uint32_t const *selected, SDL_Keymod mods,
                                  char command[512]) {
    static uint8_t data[1024];
    re.EntitiesInRect = CL_TestManyEntitiesInRect;
    cls.state = ca_active;
    cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input = (__typeof__(input)){ .focus = true };
    cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 100, .y = 100, .w = 200, .h = 200 };
    cl.selection.num_selected = num_selected;
    FOR_LOOP(i, num_selected) cl.selection.entity_nums[i] = selected[i];
    SDL_SetModState(mods);
    marquee_test_capacity = 0;
    marquee_test_hits = hits;
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    IN_SelectUp();

    T_EQ(marquee_test_capacity, CL_SELECTION_CANDIDATE_LIMIT);
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadStringN(&cls.netchan.message, command, 512);
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
}
static bool CL_TestCameraUsesTerrainHeight(void) { return false; }
static size2_t CL_TestWindowSize(void) { return (size2_t){ 1024, 768 }; }
static void CL_TestInputScene(rect_t const *scene) { (void)scene; }
/* The canvas and the command buffer outlive a test, and a test that feeds SDL events reads both. Pixels reach the
 * layout through the canvas: a 16:9 window (wc3_multiboard_layout.*) or the menu's policy
 * (client_session.menu_rebuild_*) left by an earlier test moved every hit test, so this resolves the 1024x768 test
 * window's canvas; the caller restores re. Bindings run through the command buffer: a disconnect's queued
 * "menu_disconnected" (client_session.rejoin_*, client_session.udp_connect_*) or a rebuild's "menu_main" ran inside
 * the first key event and went to the server, so this drops what an earlier test left queued. */
static void CL_TestInputStart(void) {
    re.GetWindowSize = CL_TestWindowSize; re.SetUIScene = CL_TestInputScene;
    CL_CanvasInit();
    Cbuf_CopyToDefer(); Cbuf_ClearDefer();
}

static int smart_trace_order;
static bool CL_TestSmartEntityOrder(viewDef_t const *view, float x, float y, uint32_t *number) {
    (void)view; (void)x; (void)y; smart_trace_order = 1; *number = 42; return true;
}
static bool CL_TestSmartLocationOrder(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; (void)x; (void)y; T_ASSERT(smart_trace_order == 1); *point = (vec3_t){ 123, 456, 0 }; return true;
}

TEST(client_input, marquee_submits_candidates_beyond_local_selection_limit) {
    __typeof__(input) old_input = input;
    __typeof__(cl.selection) old_sel = cl.selection;
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    viewDef_t old_view = cl.viewDef;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int old_limit = Cvar_Integer("cl_selection_limit", 64);
    SDL_Keymod old_mod = SDL_GetModState();
    char command[512];
    uint32_t candidates[MAX_SELECTED_ENTITIES];

    Cvar_Set("cl_selection_limit", "24");

    /* 30 eligible hits: the local cache keeps 24, the server receives all 30, marked as a box so the game narrows a
     * box of structures to one type (a control-group recall sends no "box"). */
    CL_TestMarqueeRelease(30, 0, NULL, KMOD_NONE, command);
    T_EQ(cl.selection.num_selected, 24);
    T_ASSERT(CL_TestCutTail(command, " box"));
    T_EQ(CL_TestSelectCandidates(command, candidates, MAX_SELECTED_ENTITIES), 30);
    T_EQ(candidates[0], 1);
    T_EQ(candidates[29], 30);

    /* 70 hits: the command parser has 64 tokens and "box" takes one, so the marquee asks the renderer for 63 and
     * sends 62. */
    CL_TestMarqueeRelease(70, 0, NULL, KMOD_NONE, command);
    T_EQ(cl.selection.num_selected, 24);
    T_ASSERT(CL_TestCutTail(command, " box"));
    T_EQ(CL_TestSelectCandidates(command, candidates, MAX_SELECTED_ENTITIES), CL_SELECTION_CANDIDATE_LIMIT - 1);
    T_EQ(candidates[CL_SELECTION_CANDIDATE_LIMIT - 2], CL_SELECTION_CANDIDATE_LIMIT - 1);

    input = old_input;
    cl.selection = old_sel;
    cl.viewDef = old_view;
    re = saved;
    cls.netchan.message = old_msg;
    cls.state = old_state;
    cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_selection_limit", old_limit);
    SDL_SetModState(old_mod);
}

TEST(client_input, shift_marquee_sends_box_hits_with_queue_for_the_game_to_add) {
    __typeof__(input) old_input = input;
    __typeof__(cl.selection) old_sel = cl.selection;
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    viewDef_t old_view = cl.viewDef;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int old_limit = Cvar_Integer("cl_selection_limit", 64);
    SDL_Keymod old_mod = SDL_GetModState();
    char command[512];
    uint32_t candidates[MAX_SELECTED_ENTITIES];
    uint32_t existing[10] = { 1000, 1001, 1002, 1003, 1004, 1005, 1006, 1007, 1008, 3 };

    Cvar_Set("cl_selection_limit", "24");

    /* Shift+drag sends only the box's hits, ending in "box queue", and leaves the current selection to the game's
     * answer. Each word takes one of the parser's 64 tokens, so 70 hits send 61. */
    CL_TestMarqueeRelease(70, 10, existing, KMOD_LSHIFT, command);
    T_EQ(cl.selection.num_selected, 10);
    FOR_LOOP(i, 10) T_EQ(cl.selection.entity_nums[i], existing[i]);
    T_ASSERT(CL_TestCutTail(command, " box queue"));
    T_EQ(CL_TestSelectCandidates(command, candidates, MAX_SELECTED_ENTITIES), CL_SELECTION_CANDIDATE_LIMIT - 2);
    T_EQ(candidates[0], 1);
    T_EQ(candidates[CL_SELECTION_CANDIDATE_LIMIT - 3], CL_SELECTION_CANDIDATE_LIMIT - 2);

    /* A small box sends every hit. */
    CL_TestMarqueeRelease(5, 10, existing, KMOD_LSHIFT, command);
    T_STREQ(command, "select 1 2 3 4 5 box queue");

    input = old_input;
    cl.selection = old_sel;
    cl.viewDef = old_view;
    re = saved;
    cls.netchan.message = old_msg;
    cls.state = old_state;
    cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_selection_limit", old_limit);
    SDL_SetModState(old_mod);
}

/* Exercise the wire command without letting transient input state leak into later suites. */

TEST(client_input, same_type_selection_click_paths_use_visible_matching_candidates) {
    uint8_t data[256];
    __typeof__(input) old_input = input;
    __typeof__(cl.selection) old_sel = cl.selection;
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    viewDef_t old_view = cl.viewDef;
    uint32_t old_time = cl.time;
    uint32_t old_class[3] = { cl.ents[7].current.class_id, cl.ents[8].current.class_id,
                           cl.ents[9].current.class_id };
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int old_limit = Cvar_Integer("cl_selection_limit", 64);
    int old_same_type = Cvar_Integer("cl_same_type_select", 0);
    SDL_Keymod old_mod = SDL_GetModState();
    char command[128];

    re.TraceEntity = CL_TestSelectEntity; re.EntitiesInRect = CL_TestEntitiesInRect;
    re.GetWindowSize = CL_TestWindowSize; re.TraceLocation = CL_TestSmartLocation;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input = (__typeof__(input)){ .focus = true };
    Cvar_Set("cl_selection_limit", "64"); Cvar_Set("cl_same_type_select", "1");
    cl.viewDef.viewport = (rect_t){ .x = 0.1f, .y = 0.2f, .w = 0.5f, .h = 0.6f };
    cl.ents[7].current.class_id = 0x11111111u;
    cl.ents[8].current.class_id = 0x11111111u;
    cl.ents[9].current.class_id = 0x22222222u;

    /* First ordinary click establishes the double-click anchor. */
    SDL_SetModState(KMOD_NONE); cl.time = 1000;
    input.select = true; cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200, .w = 0, .h = 0 };
    SZ_Init(&cls.netchan.message, data, sizeof(data)); IN_SelectUp();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command); T_STREQ(command, "select 7 at 123 456");

    /* A second click inside the 500 ms window expands to same-type units. */
    cl.time = 1200; input.select = true; cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200, .w = 0, .h = 0 };
    SZ_Init(&cls.netchan.message, data, sizeof(data)); IN_SelectUp();
    T_FEQ(same_type_rect.x, 102.4f, 0.01f); T_FEQ(same_type_rect.y, 153.6f, 0.01f);
    T_FEQ(same_type_rect.w, 512.0f, 0.01f); T_FEQ(same_type_rect.h, 460.8f, 0.01f);
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command); T_STREQ(command, "select 7 sametype 8");

    /* Ctrl+click takes the same path without needing a previous click. */
    CL_ResetSelectClickChain(); SDL_SetModState(KMOD_LCTRL); cl.time = 2000;
    input.select = true; cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200, .w = 0, .h = 0 };
    SZ_Init(&cls.netchan.message, data, sizeof(data)); IN_SelectUp();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command); T_STREQ(command, "select 7 sametype 8");
    T_EQ(cl.selection.num_selected, 1); T_EQ(cl.selection.entity_nums[0], 7);

    /* A single Ctrl+Shift click gathers visible peers without replacing the current selection. */
    CL_ResetSelectClickChain(); SDL_SetModState(KMOD_LCTRL | KMOD_LSHIFT); cl.time = 2200;
    input.select = true; cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200, .w = 0, .h = 0 };
    SZ_Init(&cls.netchan.message, data, sizeof(data)); IN_SelectUp();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command); T_STREQ(command, "select 7 sametype 8 queue");
    T_EQ(input.last_select_entity, 7);

    input = old_input; cl.selection = old_sel; cl.viewDef = old_view; cl.time = old_time; re = saved;
    cl.ents[7].current.class_id = old_class[0]; cl.ents[8].current.class_id = old_class[1];
    cl.ents[9].current.class_id = old_class[2]; cls.netchan.message = old_msg;
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_selection_limit", old_limit); Cvar_SetValue("cl_same_type_select", old_same_type);
    SDL_SetModState(old_mod);
}

#include "cl_shift_double_select_test.inc"

TEST(client_input, point_only_target_click_over_entity_sends_ground_point) {
    uint8_t data[128];
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    __typeof__(cl.selection) old_selection = cl.selection;
    __typeof__(input) old_input = input;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    uint32_t old_cursor_flags = cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS];
    SDL_Keymod old_mod = SDL_GetModState();
    char command[64];

    re.TraceEntity = CL_TestSelectEntity;
    re.TraceLocation = CL_TestSmartLocation;
    cls.state = ca_active; cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = CURSOR_INPUT_LOCATION_POINT;
    input = (__typeof__(input)){ .focus = true, .select = true };
    cl.selection.in_progress = true;
    cl.selection.rect = (rect_t){ .x = 200, .y = 200, .w = 0, .h = 0 };
    SDL_SetModState(KMOD_NONE);
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    IN_SelectUp();

    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "point 123 456");
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);

    re = saved; cls.netchan.message = old_msg; cl.selection = old_selection; input = old_input;
    cls.state = old_state; cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = old_cursor_flags;
    SDL_SetModState(old_mod);
}

TEST(client_input, final_shift_release_notifies_game_order_queue) {
    uint8_t data[128];
    sizeBuf_t old_msg = cls.netchan.message;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus;
    SDL_Keymod old_mod = SDL_GetModState();
    cstring_t release_command = CL_GameOrderQueueReleaseCommand();
    char command[64];

    cls.state = ca_active;
    cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true;

    SDL_SetModState(KMOD_NONE);
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendOrderQueueReleaseOnShiftUp(SDLK_LSHIFT, KMOD_LSHIFT);
    if (release_command) {
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, release_command);
    } else T_EQ(cls.netchan.message.cursize, 0);

    SDL_SetModState(KMOD_RSHIFT);
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendOrderQueueReleaseOnShiftUp(SDLK_LSHIFT, KMOD_LSHIFT | KMOD_RSHIFT);
    T_EQ(cls.netchan.message.cursize, 0);

    SDL_SetModState(KMOD_NONE);
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendOrderQueueReleaseOnShiftUp(SDLK_a, KMOD_NONE);
    T_EQ(cls.netchan.message.cursize, 0);

    cls.netchan.message = old_msg;
    cls.state = old_state;
    cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    input.focus = old_focus;
    SDL_SetModState(old_mod);
}

TEST(client_input, entity_overlay_bindings_hold_categories_and_both_alt_keys) {
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus, add = !Cmd_Exists("+entityoverlayall");
    float old_default = Cvar_Value("cl_entity_overlay_default", 0);
    char left[80], right[80], bracket[80], bracket_right[80];
    strlcpy(left, Key_GetBinding(K_LALT, 0), sizeof(left));
    strlcpy(right, Key_GetBinding(K_RALT, 0), sizeof(right));
    strlcpy(bracket, Key_GetBinding('[', 0), sizeof(bracket));
    strlcpy(bracket_right, Key_GetBinding(']', 0), sizeof(bracket_right));
    if (add) {
        Cmd_AddCommand("+entityoverlayall", IN_OverlayAllDown); Cmd_AddCommand("-entityoverlayall", IN_OverlayAllUp);
        Cmd_AddCommand("+entityoverlaya", IN_OverlayADown); Cmd_AddCommand("-entityoverlaya", IN_OverlayAUp);
        Cmd_AddCommand("+entityoverlayb", IN_OverlayBDown); Cmd_AddCommand("-entityoverlayb", IN_OverlayBUp);
    }
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true; overlay_a = overlay_b = false; overlay_all_keys = 0;
    Cvar_SetValue("cl_entity_overlay_default", 0);
    Key_SetBinding(K_LALT, 0, "+entityoverlayall");
    Key_SetBinding(K_RALT, 0, "+entityoverlayall");
    Key_SetBinding('[', 0, "+entityoverlaya");
    Key_SetBinding(']', 0, "+entityoverlayb");
    CL_InputKeyEvent('[', 0, true, 10); T_EQ(CL_EntityOverlayMask(), EF_OVERLAY_A);
    CL_InputKeyEvent(']', 0, true, 10); T_EQ(CL_EntityOverlayMask(), EF_OVERLAY_A | EF_OVERLAY_B);
    CL_InputKeyEvent(']', 0, false, 10); T_EQ(CL_EntityOverlayMask(), EF_OVERLAY_A);
    CL_InputKeyEvent(K_LALT, KEY_MOD_ALT, true, 11);
    CL_InputKeyEvent(K_RALT, KEY_MOD_ALT, true, 12);
    T_EQ(CL_EntityOverlayMask(), EF_OVERLAY_A | EF_OVERLAY_B | EF_OVERLAY_C);
    CL_InputKeyEvent(K_LALT, KEY_MOD_ALT, false, 13); T_ASSERT(CL_EntityOverlayAllHeld());
    CL_InputKeyEvent(K_RALT, 0, false, 14); T_ASSERT(!CL_EntityOverlayAllHeld());
    T_EQ(CL_EntityOverlayMask(), EF_OVERLAY_A);
    CL_InputKeyEvent('[', 0, false, 15); T_EQ(CL_EntityOverlayMask(), 0);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_LALT), K_LALT);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_RALT), K_RALT);
    Key_SetBinding(K_LALT, 0, left); Key_SetBinding(K_RALT, 0, right); Key_SetBinding('[', 0, bracket);
    Key_SetBinding(']', 0, bracket_right);
    if (add) {
        Cmd_RemoveCommand("+entityoverlayall"); Cmd_RemoveCommand("-entityoverlayall");
        Cmd_RemoveCommand("+entityoverlaya"); Cmd_RemoveCommand("-entityoverlaya");
        Cmd_RemoveCommand("+entityoverlayb"); Cmd_RemoveCommand("-entityoverlayb");
    }
    overlay_a = overlay_b = false; overlay_all_keys = 0;
    Cvar_SetValue("cl_entity_overlay_default", old_default);
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui; input.focus = old_focus;
}

TEST(client_input, message_mode_is_opened_by_game_binding) {
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus;
    bool add_command = !Cmd_Exists("messagemode");
    char old_binding[80];

    strlcpy(old_binding, Key_GetBinding(K_ENTER, 0), sizeof(old_binding));
    if (add_command) Cmd_AddCommand("messagemode", CL_ChatOpen_f);
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true;
    Key_SetBinding(K_ENTER, 0, "");
    CL_InputKeyEvent(K_ENTER, 0, true, 10);
    T_ASSERT(!CL_ChatActive());
    CL_InputKeyEvent(K_ENTER, 0, false, 11);
    Key_SetBinding(K_ENTER, 0, "messagemode");
    CL_InputKeyEvent(K_ENTER, 0, true, 12);
    T_ASSERT(CL_ChatActive());
    CL_ChatTextInput("hello");
    T_STREQ(SCR_GetStringValue(&MAKE(uiFrame_t, .stat = UI_STAT_CLIENT_MESSAGE_TEXT, .text = "Message: ")),
            "Message: hello_");
    CL_ChatKey(SDLK_ESCAPE);
    T_ASSERT(!CL_ChatActive());
    CL_InputKeyEvent(K_ENTER, 0, false, 13);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_KP_ENTER), K_ENTER);
    Key_SetBinding(K_ENTER, 0, old_binding);
    if (add_command) Cmd_RemoveCommand("messagemode");
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    input.focus = old_focus;
}

/* A chat line without a keyboard, as on a Switch 2 after its screen keyboard was put away, had no way out. */
TEST(client_input, controller_ends_an_open_chat_line) {
    static struct { int key; bool send; } const ends[] = {
        { K_JOY_B, false }, { K_JOY_X, false }, { K_JOY_BACK, false }, { K_JOY_A, true }, { K_JOY_START, true },
    };
    int const old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    sizeBuf_t const old_message = cls.netchan.message;
    uint8_t data[64];
    cls.state = ca_active; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    FOR_LOOP(i, sizeof(ends) / sizeof(*ends)) {
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        CL_ChatOpen(0);
        CL_ChatTextInput("hi");
        CL_GamepadKey(ends[i].key, true, 10);
        T_ASSERT(!CL_ChatActive());
        T_EQ(cls.netchan.message.cursize > 0, ends[i].send);
        T_ASSERT(!gamepad_bind_held[ends[i].key][0] && !gamepad.start); /* and does nothing else */
        CL_GamepadKey(ends[i].key, false, 20);
    }
    CL_ChatOpen(0);
    CL_ChatKey(SDLK_CANCEL);
    T_ASSERT(!CL_ChatActive());
    cls.netchan.message = old_message;
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
}

/* 1.29.2's F12 opens the Message Log ("Log (F12)" on the top bar) and Print Screen takes the screenshot (#1872). The
 * shipped config.cfg bound F12 to "screenshot", and Print Screen had no key code: SDL's key fell outside keyCode_t. */
TEST(client_input, f12_opens_the_log_and_print_screen_takes_the_screenshot) {
    char path[MAX_PATHLEN], line[256], old_binding[80];
    bool f12 = false, print = false;
    FILE *cfg;

    T_EQ(CL_SDLKeyToKeyCode(SDLK_PRINTSCREEN), K_PRINTSCREEN);
    strlcpy(old_binding, Key_GetBinding(K_PRINTSCREEN, 0), sizeof(old_binding));
    Cmd_ExecuteString("bind PRINTSCREEN \"screenshot\"");
    T_STREQ(Key_GetBinding(K_PRINTSCREEN, 0), "screenshot");
    Key_SetBinding(K_PRINTSCREEN, 0, old_binding);
    snprintf(path, sizeof(path), "%s/%s/config.cfg", FS_BasePath(), BZ_GAME);
    cfg = fopen(path, "r");
    T_NOT_NULL(cfg);
    while (cfg && fgets(line, sizeof(line), cfg)) {
        f12 |= !strcmp(line, "bind F12 \"cmd log\"\n");
        print |= !strcmp(line, "bind PRINTSCREEN \"screenshot\"\n");
    }
    if (cfg) fclose(cfg);
    T_ASSERT(f12);
    T_ASSERT(print);
}

#define CL_TEST_KEY(event, key, held) ((SDL_KeyboardEvent){ .type = (event), .keysym = { .sym = (key), .mod = (held) } })

/* 1.29.2 uses a Hero's items with the number pad: 7 8, 4 5 and 1 2 stand as the six slots do (#2961). The digits have
 * key codes of their own, so they never recall a control group as the plain digits do (#2761). */
TEST(client_input, number_pad_digits_are_keys_of_their_own) {
    static int const pad[] = { SDLK_KP_0, SDLK_KP_1, SDLK_KP_2, SDLK_KP_3, SDLK_KP_4,
                               SDLK_KP_5, SDLK_KP_6, SDLK_KP_7, SDLK_KP_8, SDLK_KP_9 };
    FOR_LOOP(i, 10) {
        uint32_t mods = 0;
        T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, pad[i], KMOD_NUM), &mods), K_KP_0 + i);
        T_EQ(mods, 0);
        T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, pad[i], KMOD_NUM | KMOD_LCTRL), &mods), K_KP_0 + i);
        T_EQ(mods, KEY_MOD_CTRL);
        T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, '0' + (int)i, 0), &mods), '0' + i);
    }
}

/* With NumLock off, or Shift held, the pad is the arrow keys around it: in 1.29.2 4 scrolled the camera left then and
 * used no item. Shift is spent on that, so the plain key's binding answers. */
TEST(client_input, number_pad_without_numlock_or_with_shift_is_the_arrow_keys) {
    static struct { int sym; uint32_t key; } const pad[] = {
        { SDLK_KP_0, 0 }, { SDLK_KP_1, K_END }, { SDLK_KP_2, K_DOWNARROW }, { SDLK_KP_3, K_PAGEDOWN },
        { SDLK_KP_4, K_LEFTARROW }, { SDLK_KP_5, 0 }, { SDLK_KP_6, K_RIGHTARROW }, { SDLK_KP_7, K_HOME },
        { SDLK_KP_8, K_UPARROW }, { SDLK_KP_9, K_PAGEUP },
    };
    FOR_LOOP(i, sizeof(pad) / sizeof(*pad)) {
        uint32_t mods = 0;
#ifndef __APPLE__ /* no NumLock there: the pad always has digits */
        T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, pad[i].sym, 0), &mods), pad[i].key);
        T_EQ(mods, 0);
#endif
        T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, pad[i].sym, KMOD_NUM | KMOD_LSHIFT), &mods), pad[i].key);
        T_EQ(mods, 0);
    }
}

/* Shift let go before the pad's 4: the key that started the scroll has to be the one that ends it. */
TEST(client_input, number_pad_key_comes_up_as_it_went_down) {
    uint32_t mods = 0;
    T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, SDLK_KP_4, KMOD_NUM | KMOD_LSHIFT), &mods), K_LEFTARROW);
    T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYUP, SDLK_KP_4, KMOD_NUM), &mods), K_LEFTARROW);
    T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYDOWN, SDLK_KP_4, KMOD_NUM), &mods), K_KP_4);
    T_EQ(CL_EventKey(&CL_TEST_KEY(SDL_KEYUP, SDLK_KP_4, KMOD_NUM | KMOD_LSHIFT), &mods), K_KP_4);
}

/* The shipped keys, with the layout measured in 1.29.2 (docs/games/warcraft-3/inventory-size.md). Ctrl and Alt use
 * nothing there. */
TEST(client_input, number_pad_uses_the_six_item_slots) {
    static cstring_t const keys[] = { "KP_7", "KP_8", "KP_4", "KP_5", "KP_1", "KP_2" };
    char path[MAX_PATHLEN], line[256], want[64];
    uint32_t found = 0, binds = 0;
    FILE *cfg;
    snprintf(path, sizeof(path), "%s/%s/config.cfg", FS_BasePath(), BZ_GAME);
    cfg = fopen(path, "r");
    T_NOT_NULL(cfg);
    while (cfg && fgets(line, sizeof(line), cfg)) {
        binds += strstr(line, "KP_") != NULL && !strncmp(line, "bind ", 5);
        FOR_LOOP(i, 6) {
            snprintf(want, sizeof(want), "bind %s \"cmd inventory %u\"\n", keys[i], (unsigned)i);
            if (!strcmp(line, want)) found |= 1u << i;
        }
    }
    if (cfg) fclose(cfg);
    T_EQ(found, 0x3F);
    T_EQ(binds, 6);
}

/* Unmapped SDL scancode-masked keys (CapsLock, NumLock, the pad's other keys, Shift) and non-ASCII
 * Latin-1 keys (German umlauts) must return 0 rather than truncating into ASCII/K_AUX. */
TEST(client_input, unmapped_sdl_keys_do_not_alias_ascii_or_aux) {
    T_EQ(CL_SDLKeyToKeyCode(SDLK_CAPSLOCK), 0);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_NUMLOCKCLEAR), 0);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_KP_PERIOD), 0);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_KP_PLUS), 0);
    T_EQ(CL_SDLKeyToKeyCode(SDLK_LSHIFT), 0);
    T_EQ(CL_SDLKeyToKeyCode(0xE4), 0); /* German 'ä'; must not alias K_AUX8 */
    T_EQ(CL_SDLKeyToKeyCode(SDLK_AC_BACK), K_ESCAPE); /* Android hardware/gesture Back */
}

/* Shift+Enter opens the second editor (messagemode2): only the prompt the game authored for it (value 1) shows, and
 * the line leaves as say_all, as Enter's leaves as say (issue #571). */
TEST(client_input, message_mode_two_has_its_own_prompt_and_command) {
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus, add_command = !Cmd_Exists("messagemode2");
    sizeBuf_t old_msg = cls.netchan.message;
    uint8_t data[64];
    char old_binding[80];
    uiFrame_t const enter = { .stat = UI_STAT_CLIENT_MESSAGE_TEXT, .text = "To Allies: " };
    uiFrame_t const shift = { .stat = UI_STAT_CLIENT_MESSAGE_TEXT, .text = "To All: ", .value = 1 };

    strlcpy(old_binding, Key_GetBinding(K_ENTER, KEY_MOD_SHIFT), sizeof(old_binding));
    /* The send executes the command buffer, so a line an earlier test queued (CL_RebuildMenu's menu_main, a rejoin's
     * connect) went to the server ahead of say_all; it showed once the parallel unity shards changed the test order. */
    Cbuf_Clear();
    if (add_command) Cmd_AddCommand("messagemode2", CL_ChatOpen2_f);
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    Key_SetBinding(K_ENTER, KEY_MOD_SHIFT, "messagemode2");
    CL_InputKeyEvent(K_ENTER, KEY_MOD_SHIFT, true, 10);
    T_ASSERT(CL_ChatActive());
    CL_ChatTextInput("gg");
    T_STREQ(SCR_GetStringValue(&shift), "To All: gg_");
    T_STREQ(SCR_GetStringValue(&enter), "");
    CL_ChatKey(SDLK_RETURN);
    T_ASSERT(!CL_ChatActive());
    T_EQ(data[0], clc_stringcmd);
    T_STREQ((char const *)data + 1, "say_all gg");
    CL_InputKeyEvent(K_ENTER, KEY_MOD_SHIFT, false, 11);
    Key_SetBinding(K_ENTER, KEY_MOD_SHIFT, old_binding);
    if (add_command) Cmd_RemoveCommand("messagemode2");
    cls.netchan.message = old_msg;
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    input.focus = old_focus;
}

/* Retail chat allows double quotes, double spaces, and double slashes; only line breaks are rejected (#2760). */
TEST(client_input, chat_input_preserves_quotes_and_spacing) {
    int old_state = cls.state, old_dest = cls.key_dest;
    sizeBuf_t old_msg = cls.netchan.message;
    uint8_t data[128];

    cls.state = ca_active; cls.key_dest = key_game;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_ChatOpen(0);
    CL_ChatTextInput("say \"hi\"  a//b\r\n");
    T_STREQ(CL_ChatText(), "say \"hi\"  a//b");
    CL_ChatKey(SDLK_RETURN);
    T_EQ(data[0], clc_stringcmd);
    T_STREQ((char const *)data + 1, "say say \"hi\"  a//b");
    cls.netchan.message = old_msg;
    cls.state = old_state; cls.key_dest = old_dest;
}

static void ci_noop_register_map(cstring_t name) { (void)name; }

TEST(client_input, clear_state_resets_open_chat_buffer) {
    int old_state = cls.state, old_dest = cls.key_dest;
    void (*old_reg)(cstring_t) = re.RegisterMap;
    re.RegisterMap = ci_noop_register_map;
    cls.state = ca_active;
    cls.key_dest = key_game;
    CL_ChatOpen(1);
    CL_ChatTextInput("stale draft");
    T_ASSERT(CL_ChatActive());
    T_STREQ(CL_ChatText(), "stale draft");
    T_EQ(CL_ChatMode(), 1u);

    CL_ClearState();

    T_ASSERT(!CL_ChatActive());
    T_STREQ(CL_ChatText(), "");
    T_EQ(CL_ChatMode(), 0u);
    re.RegisterMap = old_reg;
    cls.state = old_state;
    cls.key_dest = old_dest;
}

TEST(client_input, zoom_reset_returns_to_default_after_zooming_in) {
    uint8_t data[128];
    sizeBuf_t old_msg = cls.netchan.message;
    viewDef_t old_view = cl.viewDef;
    __typeof__(cl.camera_prediction) old_prediction = cl.camera_prediction;
    __typeof__(gamepad) old_gamepad = gamepad;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus;
    bool add_command = !Cmd_Exists("zoomdefault");

    if (add_command) Cmd_AddCommand("zoomdefault", CL_ZoomDefault_f);
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true;
    gamepad.down_dpad[0] = true;
    cl.viewDef.camerastate[0].distance = cl.viewDef.camerastate[1].distance = 1200.0f;
    cl.viewDef.camerastate[0].viewangles = (vec3_t){ 10, 0, 20 };
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_GamepadRightStick(true); Cbuf_Execute();

    T_FEQ(cl.viewDef.camerastate[0].distance, 1650.0f, 0.001f);
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
    inputCmd_t cmd;
    T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd));
    T_EQ(cmd.action, BZ_INPUT_VIEW);
    T_FEQ(cmd.view.distance, 1650.0f, 0.001f);

    cls.netchan.message = old_msg; cl.viewDef = old_view; cl.camera_prediction = old_prediction;
    gamepad = old_gamepad;
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    input.focus = old_focus;
    if (add_command) Cmd_RemoveCommand("zoomdefault");
}

static void CL_TestOrderQueueReleaseMessage(void) {
    cstring_t command = CL_GameOrderQueueReleaseCommand();
    char text[64];
    if (!command) { T_EQ(cls.netchan.message.cursize, 0); return; }
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, text);
    T_STREQ(text, command);
}

TEST(client_input, shift_release_reaches_game_when_console_owns_keyup) {
    uint8_t data[128];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    SDL_Event event = { .key = { .type = SDL_KEYUP, .keysym.sym = SDLK_LSHIFT, .keysym.mod = KMOD_LSHIFT } };
    SDL_Keymod old_mod = SDL_GetModState();

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    input = (__typeof__(input)){ .focus = true };
    cls.state = ca_active; cls.key_dest = key_console; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    T_EQ(SDL_PushEvent(&event), 1); CL_Input();
    CL_TestOrderQueueReleaseMessage();

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    cl = *old_cl; MemFree(old_cl); cls = old_cls; input = old_input; mouse = old_mouse;
    SDL_SetModState(old_mod);
}

TEST(client_input, focus_loss_releases_game_order_queue) {
    uint8_t data[128];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    SDL_Event event = { .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_LOST } };
    SDL_Keymod old_mod = SDL_GetModState();

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    input = (__typeof__(input)){ .focus = true };
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    T_EQ(SDL_PushEvent(&event), 1); CL_Input();
    CL_TestOrderQueueReleaseMessage();
    T_ASSERT(!input.focus);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    cl = *old_cl; MemFree(old_cl); cls = old_cls; input = old_input; mouse = old_mouse;
    SDL_SetModState(old_mod);
}

TEST(client_input, smart_entity_click_preserves_ground_point) {
    uint8_t data[256];
    __typeof__(cl.selection) old_sel = cl.selection;
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus;
    SDL_Keymod old_mod = SDL_GetModState();
    char command[128];

    re.TraceMinimap = CL_TestNoMinimap; re.TraceEntity = CL_TestSmartEntity; re.TraceLocation = CL_TestSmartLocation;
    re.GetWindowSize = CL_TestWindowSize;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true; cl.selection.num_selected = 0;
    FOR_LOOP(i, 2) {
        SDL_SetModState(i ? KMOD_LSHIFT : KMOD_NONE);
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        CL_SendSmartCommand(10, 20);
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, i ? "smart 42 123 456 queue" : "smart 42 123 456");
        T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    }
    SDL_SetModState(KMOD_NONE);
    SZ_Init(&cls.netchan.message, data, sizeof(data)); re.TraceLocation = CL_TestNoLocation;
    CL_SendSmartCommand(10, 20);
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "smart 42");
    cl.selection = old_sel; re = saved; cls.netchan.message = old_msg;
    cls.state = old_state; cls.key_dest = old_dest; input.focus = old_focus;
    cl.playerstate.client_ui_state = old_ui; SDL_SetModState(old_mod);
}

TEST(client_input, smart_entity_trace_precedes_ground_trace) {
    uint8_t data[256];
    refExport_t saved = re;
    sizeBuf_t old_msg = cls.netchan.message;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    bool old_focus = input.focus;

    re.TraceMinimap = CL_TestNoMinimap; re.TraceEntity = CL_TestSmartEntityOrder; re.TraceLocation = CL_TestSmartLocationOrder;
    re.GetWindowSize = CL_TestWindowSize;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true; smart_trace_order = 0;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_SendSmartCommand(10, 20);
    T_EQ(smart_trace_order, 1);
    re = saved; cls.netchan.message = old_msg; cls.state = old_state; cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui; input.focus = old_focus;
}

TEST(client_input, select_click_on_ground_surface_carries_traced_point) {
    uint8_t data[256];
    refExport_t saved = re;
    sizeBuf_t old_msg = cls.netchan.message;
    __typeof__(cl.selection) old_sel = cl.selection;
    __typeof__(input) old_input = input;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int old_flags = cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS];
    uint32_t const old_ent_flags = cl.ents[42].current.flags;
    float const old_limit = Cvar_Value("cl_selection_limit", 0);
    SDL_Keymod old_mod = SDL_GetModState();
    char command[128];

    re.TraceEntity = CL_TestSmartEntity; re.TraceLocation = CL_TestSmartLocation;
    re.GetWindowSize = CL_TestWindowSize;
    Cvar_SetValue("cl_selection_limit", 12);
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = 0;
    cl.ents[42].current.flags |= EF_GROUND_SURFACE;
    FOR_LOOP(i, 2) {
        input = (__typeof__(input)){ .focus = true, .select = true };
        SDL_SetModState(i ? KMOD_LSHIFT : KMOD_NONE);
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        cl.selection.in_progress = true;
        cl.selection.rect = MAKE(rect_t, 10, 20, 0, 0);
        IN_SelectUp();
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, i ? "select 42 queue at 123 456" : "select 42 at 123 456");
    }
    cl.ents[42].current.flags = old_ent_flags;
    Cvar_SetValue("cl_selection_limit", old_limit);
    re = saved; cls.netchan.message = old_msg; cl.selection = old_sel; input = old_input;
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = old_flags;
    SDL_SetModState(old_mod);
}

/* A remote client owns its collision world; input tests cannot borrow a previous game-module fixture. */
static void CL_TestWorldBounds(bool set) {
#ifdef BZ_CLIENT_WORLD
    extern void CM_SetupTestWorldBounds(box2_t const *bounds);
    box2_t bounds = { .min = { 0, 0 }, .max = { 1024, 768 } };
    CM_SetupTestWorldBounds(set ? &bounds : NULL);
#else
    (void)set;
#endif
}

TEST(client_input, quick_arrow_press_is_sampled_before_release) {
    uint8_t data[256];
    /* On the heap: the client state holds a record per entity slot, about 8 MB at 32768 slots, and a copy on the
     * stack overflowed Linux's 8 MB stack. */
    struct client_state *old_cl = malloc(sizeof(cl));
    T_NOT_NULL(old_cl);
    if (!old_cl) return;
    *old_cl = cl;
    struct client_static old_cls = cls;
    refExport_t saved = re;
    __typeof__(input) old_input = input;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    float old_speed = Cvar_Value("cl_camera_scroll_speed", 0);
    bool add_down = !Cmd_Exists("+camwest"), add_up = !Cmd_Exists("-camwest");
    UINAME old_bind;

    CL_TestWorldBounds(true);
    if (add_down) Cmd_AddCommand("+camwest", IN_CamWestDown);
    if (add_up) Cmd_AddCommand("-camwest", IN_CamWestUp);
    strlcpy(old_bind, Key_GetBinding(K_LEFTARROW, 0), sizeof(old_bind));
    Key_SetBinding(K_LEFTARROW, 0, "+camwest");
    re.GetWindowSize = CL_TestWindowSize; re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cl.viewDef.camerastate[0].origin = (vec3_t){0}; cl.viewDef.camerastate[0].viewangles = (vec3_t){0};
    input = (__typeof__(input)){ .focus = true, .last_ms = SDL_GetTicks() - 16 };
    Cvar_SetValue("cl_camera_scroll_speed", 1400);
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_InputKeyEvent(K_LEFTARROW, 0, true, 0); CL_Input();
    T_ASSERT(cam_west);
    T_STREQ(Key_GetBinding(K_LEFTARROW, 0), "+camwest");
    Cbuf_AddText("-camwest\n"); Cbuf_Execute();
    T_ASSERT(!cam_west);

    cl = *old_cl; cls = old_cls; re = saved; input = old_input;
    free(old_cl);
    cls.state = old_state; cls.key_dest = old_dest; cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_camera_scroll_speed", old_speed);
    if (add_down) Cmd_RemoveCommand("+camwest");
    if (add_up) Cmd_RemoveCommand("-camwest");
    Key_SetBinding(K_LEFTARROW, 0, old_bind);
    CL_TestWorldBounds(false);
}

/* The camera keys reach the game as `camera key <dir> <1|0>` once per change: a held key or a second press of the same
 * direction adds nothing, as 1.29.2 fires one EVENT_PLAYER_ARROW_*_DOWN per press (issue #865). */
TEST(client_input, camera_keys_tell_the_game_each_press_and_release) {
    uint8_t data[256];
    char command[64];
    sizeBuf_t old_msg = cls.netchan.message;
    int old_state = cls.state;
    bool old_west = cam_west;
    cstring_t const want[] = { "camera key west 1", "camera key west 0" };

    cls.state = ca_active, cam_west = false;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    IN_CamWestDown(); IN_CamWestDown(); IN_CamWestUp(); IN_CamWestUp();
    cls.netchan.message.readcount = 0;
    FOR_LOOP(i, 2) {
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, want[i]);
    }
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    cls.state = ca_connected;
    SZ_Clear(&cls.netchan.message);
    IN_CamWestDown(); IN_CamWestUp();
    T_EQ(cls.netchan.message.cursize, 0);
    cls.netchan.message = old_msg, cls.state = old_state, cam_west = old_west;
}

/* Minimap focus is shared input: selection capacity cannot change its packet or drag lifecycle. */
TEST(client_input, minimap_focus_and_release_are_selection_independent) {
    CL_TestWorldBounds(true);
    uint8_t data[256];
    __typeof__(cl.selection) old_sel = cl.selection;
    __typeof__(cl.camera_prediction) old_pred = cl.camera_prediction;
    __typeof__(input) old_input = input;
    viewDef_t old_view = cl.viewDef;
    mouseEvent_t old_mouse = mouse;
    sizeBuf_t old_msg = cls.netchan.message;
    refExport_t saved = re;
    int old_state = cls.state, old_dest = cls.key_dest, old_ui = cl.playerstate.client_ui_state;
    int old_limit = Cvar_Integer("cl_selection_limit", 64);
    vec2_t expected = CL_ClampCameraPosition((vec2_t){ 300, 400 });
    inputCmd_t cmd;

    re.TraceMinimap = CL_TestMinimap; re.GetWindowSize = CL_TestWindowSize;
    re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    input.focus = true; input.select = false; cl.selection.in_progress = false;
    mouse.origin = (vec2_t){ 10, 20 };
    FOR_LOOP(i, 2) {
        Cvar_SetValue("cl_selection_limit", i ? 64 : 1);
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        IN_SelectDown();
        T_ASSERT(!input.select && !cl.selection.in_progress);
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
        T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd));
        T_EQ(cmd.action, BZ_INPUT_FOCUS);
        T_FEQ(cmd.focus.x, expected.x, 0.001f); T_FEQ(cmd.focus.y, expected.y, 0.001f);
        T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
        FOR_LOOP(j, 2) {
            T_FEQ(cl.viewDef.camerastate[j].origin.x, expected.x, 0.001f);
            T_FEQ(cl.viewDef.camerastate[j].origin.y, expected.y, 0.001f);
        }
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        CL_UpdateMinimapDrag(30, 40);
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
        T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd));
        T_EQ(cmd.action, BZ_INPUT_FOCUS);
        IN_SelectUp();
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        CL_UpdateMinimapDrag(50, 60);
        T_EQ(cls.netchan.message.cursize, 0);
        T_ASSERT(!CL_TryMinimapClick(-1, 20));
        CL_UpdateMinimapDrag(50, 60);
        T_EQ(cls.netchan.message.cursize, 0);
        cls.key_dest = key_menu;
        IN_SelectDown(); IN_SelectUp();
        T_EQ(cls.netchan.message.cursize, 0);
        cls.key_dest = key_game;
    }
    cl.selection = old_sel; cl.camera_prediction = old_pred; cl.viewDef = old_view;
    input = old_input; mouse = old_mouse;
    Cvar_SetValue("cl_selection_limit", old_limit);
    re = saved; cls.netchan.message = old_msg; cls.state = old_state; cls.key_dest = old_dest;
    cl.playerstate.client_ui_state = old_ui;
    CL_TestWorldBounds(false);
}

static uint32_t hover_trace_calls;
static vec2_t hover_trace_point;
static bool CL_TestHoverEntity(viewDef_t const *view, float x, float y, uint32_t *number) {
    (void)view; hover_trace_calls++; hover_trace_point = (vec2_t){ x, y }; *number = 7; return true;
}

TEST(client_input, name_only_entity_survives_default_hover_filter) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t saved = re;
    float old_hover_only = Cvar_Value("cl_hover_health_only", 1);
    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.TraceEntity = CL_TestHoverEntity; re.GetWindowSize = CL_TestWindowSize;
    Cvar_SetValue("cl_hover_health_only", 1);
    cl.ents[7].current = (entityState_t){ .number = 7, .model = 1, .name = 1 };
    cl.ents[7].current.stats[ENT_HEALTH] = 1;
    T_ASSERT(CL_EntityAllowsWorldHover(&cl.ents[7].current));
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 7);
    cl.ents[7].current.name = 0;
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 0);
    /* The player's own invulnerable building has neither a label nor a bar; the pointer still rings it. */
    cl.ents[7].current.flags = EF_OVERLAY_A;
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 7);
    cl.ents[7].current.flags = EF_HOVER_HEALTH;
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 7);
    /* A held structure takes the pointer, and the world remembers where it was (#2769). */
    entityState_t held = { .model = 1 };
    cl.cursorEntity = &held; cl.pointer.waits = true;
    CL_UpdateHover(103, 204);
    T_EQ(cl.hover_entity, 0);
    T_FEQ(cl.pointer.world.x, 103, 0.001f);
    T_ASSERT(!cl.pointer.waits);
    cl.cursorEntity = NULL;
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 7);
    cl.ents[7].current.flags |= EF_NOT_SELECTABLE;
    CL_UpdateHover(101, 202);
    T_EQ(cl.hover_entity, 0);
    cl = *old_cl; MemFree(old_cl); cls = old_cls; re = saved;
    Cvar_SetValue("cl_hover_health_only", old_hover_only);
}

TEST(client_input, hover_trace_coalesces_mouse_motion_in_input_pump) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t saved = re;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    float old_hover_only = Cvar_Value("cl_hover_health_only", 1);
    float old_context_cursor = Cvar_Value("cl_context_cursor", 0);
    SDL_Event events[] = {
        { .motion = { .type = SDL_MOUSEMOTION, .x = 101, .y = 202 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 303, .y = 404 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 505, .y = 606 } },
    };

    memcpy(old_cl, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    input = (__typeof__(input)){ .focus = true };
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.TraceEntity = CL_TestHoverEntity; re.GetWindowSize = CL_TestWindowSize;
    Cvar_SetValue("cl_hover_health_only", 0); Cvar_SetValue("cl_context_cursor", 0);
    hover_trace_calls = 0; hover_trace_point = (vec2_t){ 0 };
    FOR_LOOP(i, sizeof(events) / sizeof(events[0])) T_EQ(SDL_PushEvent(&events[i]), 1);
    CL_Input();
    T_EQ(hover_trace_calls, 1); T_FEQ(hover_trace_point.x, 505, 0.001f);
    T_FEQ(hover_trace_point.y, 606, 0.001f); T_EQ(cl.hover_entity, 7);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    cl = *old_cl; MemFree(old_cl); cls = old_cls; re = saved; input = old_input; mouse = old_mouse;
    Cvar_SetValue("cl_hover_health_only", old_hover_only); Cvar_SetValue("cl_context_cursor", old_context_cursor);
}

/* Keep the SDL queue, key binding, layout hit test and command buffer in the regression path. */
static uint32_t test_menu_mouse, test_menu_text, test_menu_keys;
static uint32_t test_gamepad_menu_navigations;
static bool CL_TestMenuGamepadNavigate(int direction, int x, int y, int *out_x, int *out_y) {
    test_gamepad_menu_navigations++;
    *out_x = x + (direction + 1) * 10;
    *out_y = y + (direction + 1) * 20;
    return true;
}
static bool CL_TestMenuMouse(menuMouseEvent_t event, int x, int y, int32_t param, uint32_t mods) {
    (void)event; (void)x; (void)y; (void)param; (void)mods; test_menu_mouse++; return false;
}
static void CL_TestMenuText(cstring_t text) { T_STREQ(text, "test"); test_menu_text++; }
static void CL_TestMenuKey(int key, uint32_t mods, bool down, uint32_t time) { (void)key; (void)mods; (void)down; (void)time; test_menu_keys++; }
static int CL_TestPollMenuEvent(SDL_Event *event) {
    int result = SDL_PollEvent(event);
    /* SDL2-compat cannot convert pushed SDL_TEXTINPUT to SDL3 and can crash.
     * Queue a marker instead, then supply the text at the polling boundary so
     * the real input pump still checks its ordering and menu/world routing. */
    if (result && event->type == SDL_USEREVENT && event->user.data1 == &test_menu_text)
        *event = (SDL_Event){ .text = { .type = SDL_TEXTINPUT, .text = "test" } };
    return result;
}
TEST(client_input, menu_sdl_input_is_exclusive_with_world_presentation) {
    struct client_state *old = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    menuExport_t old_menu = menu;
    UINAME click_bind, key_bind;
    mouseEvent_t old_mouse = mouse;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    SDL_Event events[] = {
        { .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 10, .y = 20 } },
        { .button = { .type = SDL_MOUSEBUTTONUP, .button = SDL_BUTTON_LEFT, .x = 10, .y = 20 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 10, .y = 20 } },
        { .wheel = { .type = SDL_MOUSEWHEEL, .y = 1 } },
        { .user = { .type = SDL_USEREVENT, .data1 = &test_menu_text } },
        { .key = { .type = SDL_KEYDOWN, .keysym.sym = SDLK_F12 } },
    };
    memcpy(old, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){0}; cls.key_dest = key_menu;
    menu.MouseEvent = CL_TestMenuMouse; menu.TextInput = CL_TestMenuText; menu.KeyEvent = CL_TestMenuKey;
    re.GetWindowSize = CL_TestWindowSize;
    strlcpy(click_bind, Key_GetBinding(K_MOUSE1, 0), sizeof(click_bind));
    strlcpy(key_bind, Key_GetBinding(K_F12, 0), sizeof(key_bind));
    Key_SetBinding(K_MOUSE1, 0, ""); Key_SetBinding(K_F12, 0, "");
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    test_menu_mouse = test_menu_text = test_menu_keys = 0;
    FOR_LOOP(mode, 3) {
        cls.state = mode == 0 ? ca_active : mode == 1 ? ca_connected : ca_disconnected;
        cl.playerstate.client_ui_state = mode == 1 ? CLIENT_UI_LOADING : CLIENT_UI_GAME;
        FOR_LOOP(i, sizeof(events) / sizeof(events[0])) T_EQ(SDL_PushEvent(&events[i]), 1);
        CL_InputEvents(CL_TestPollMenuEvent);
        if (mode < 2) {
            T_EQ(test_menu_mouse, 0); T_EQ(test_menu_text, 0); T_EQ(test_menu_keys, 0);
        } else {
            T_EQ(test_menu_mouse, 4); T_EQ(test_menu_text, 1); T_ASSERT(test_menu_keys > 0);
        }
    }
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    Key_SetBinding(K_MOUSE1, 0, click_bind); Key_SetBinding(K_F12, 0, key_bind); mouse = old_mouse;
    memcpy(&cl, old, sizeof(cl)); MemFree(old); cls = old_cls; menu = old_menu; re = old_re; input = old_input;
}

static uint32_t test_maps_refresh_calls;
static PATHSTR test_map_imported_arg;
static SDL_Event test_drop_events[6];
static int test_drop_cursor, test_drop_count;
static void CL_TestMapsRefresh_f(void) { test_maps_refresh_calls++; }
static void CL_TestMapImported_f(void) { snprintf(test_map_imported_arg, sizeof(test_map_imported_arg), "%s", Cmd_Argv(1)); }
static int CL_TestPollDropEvents(SDL_Event *event) {
    if (test_drop_cursor >= test_drop_count) return 0;
    *event = test_drop_events[test_drop_cursor++];
    return 1;
}

/* Motions in a row are one, with all of their travel; a click between two of them still finds the pointer where it was. */
TEST(client_input, motions_in_a_row_are_one) {
    SDL_Event event, ahead = { 0 };
    SDL_Event const events[] = {
        { .motion = { .type = SDL_MOUSEMOTION, .x = 10, .y = 20, .xrel = 1, .yrel = -2 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 13, .y = 25, .xrel = 3, .yrel = 5 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 14, .y = 26, .xrel = 1, .yrel = 1 } },
        { .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 14, .y = 26 } },
        { .motion = { .type = SDL_MOUSEMOTION, .x = 50, .y = 60, .xrel = 36, .yrel = 34 } },
        { .motion = { .type = SDL_MOUSEMOTION, .which = CL_GAMEPAD_MOUSE_ID, .x = 70, .y = 80 } },
    };
    _Static_assert(sizeof(events) <= sizeof(test_drop_events), "the queue holds them");
    memcpy(test_drop_events, events, sizeof(events));
    test_drop_cursor = 0; test_drop_count = sizeof(events) / sizeof(*events);
    T_ASSERT(CL_NextEvent(CL_TestPollDropEvents, &event, &ahead));
    T_EQ(event.motion.x, 14); T_EQ(event.motion.y, 26); T_EQ(event.motion.xrel, 5); T_EQ(event.motion.yrel, 4);
    T_ASSERT(CL_NextEvent(CL_TestPollDropEvents, &event, &ahead));
    T_EQ(event.type, (uint32_t)SDL_MOUSEBUTTONDOWN);
    T_ASSERT(CL_NextEvent(CL_TestPollDropEvents, &event, &ahead));
    T_EQ(event.motion.x, 50); T_EQ(event.motion.xrel, 36);
    T_ASSERT(CL_NextEvent(CL_TestPollDropEvents, &event, &ahead));
    T_EQ(event.motion.which, (uint32_t)CL_GAMEPAD_MOUSE_ID); T_EQ(event.motion.x, 70);
    T_ASSERT(!CL_NextEvent(CL_TestPollDropEvents, &event, &ahead));
}

TEST(client_input, focus_gained_refreshes_maps_and_dropfile_imports_only_in_menu) {
    struct client_state *old = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    char old_home[MAX_PATHLEN], home[MAX_PATHLEN], src_dir[MAX_PATHLEN], src_file[MAX_PATHLEN + 32], dst_file[MAX_PATHLEN + 32];
    bool const had_refresh = Cmd_Exists("menu_maps_refresh"), had_import = Cmd_Exists("menu_map_imported");

    memcpy(old, &cl, sizeof(cl)); memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){0};
    cls.key_dest = key_menu;
    re.GetWindowSize = CL_TestWindowSize;
    snprintf(old_home, sizeof(old_home), "%s", FS_HomePath());
    snprintf(home, sizeof(home), "%s", Test_TempPath("cl-drop-home"));
    snprintf(src_dir, sizeof(src_dir), "%s", Test_TempPath("cl-drop-src"));
    FS_SetHomeDirectory(src_dir);
    FS_SetHomeDirectory(home);
    snprintf(src_file, sizeof(src_file), "%s/Dropped.w3x", src_dir);
    {
        FILE *f = fopen(src_file, "wb");
        T_NOT_NULL(f);
        if (f) {
            T_EQ(fwrite("HM3Wdrop-test", 1, 13, f), 13);
            fclose(f);
        }
    }
    if (!had_refresh) Cmd_AddCommand("menu_maps_refresh", CL_TestMapsRefresh_f);
    if (!had_import) Cmd_AddCommand("menu_map_imported", CL_TestMapImported_f);
    test_maps_refresh_calls = 0;
    test_map_imported_arg[0] = '\0';

    /* Active gameplay ignores both focus-refresh and dropped map files. */
    cls.state = ca_active;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    test_drop_events[0] = (SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_GAINED } };
    test_drop_events[1] = (SDL_Event){ .drop = { .type = SDL_DROPFILE, .file = SDL_strdup(src_file) } };
    test_drop_cursor = 0; test_drop_count = 2;
    CL_InputEvents(CL_TestPollDropEvents);
    Cbuf_Execute();
    T_EQ(test_maps_refresh_calls, 0u);
    T_STREQ(test_map_imported_arg, "");

    /* Menu state triggers focus-refresh and imports dropped maps. */
    cls.state = ca_disconnected;
    test_drop_events[0] = (SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_GAINED } };
    test_drop_events[1] = (SDL_Event){ .drop = { .type = SDL_DROPFILE, .file = SDL_strdup(src_file) } };
    test_drop_cursor = 0; test_drop_count = 2;
    CL_InputEvents(CL_TestPollDropEvents);
    Cbuf_Execute();
    if (!had_refresh) T_EQ(test_maps_refresh_calls, 1u);
    if (!had_import) T_STREQ(test_map_imported_arg, "Maps\\Dropped.w3x");

    snprintf(dst_file, sizeof(dst_file), "%s/Maps/Dropped.w3x", home);
    remove(dst_file);
    remove(src_file);
    if (!had_refresh) Cmd_RemoveCommand("menu_maps_refresh");
    if (!had_import) Cmd_RemoveCommand("menu_map_imported");
    FS_SetHomeDirectory(old_home);
    memcpy(&cl, old, sizeof(cl)); MemFree(old); cls = old_cls; re = old_re; input = old_input;
}

/* SIGTERM and SIGINT reach the game as SDL_QUIT (SDL's own signal handler): a logout or `kill` has to end it as the
 * window's close button does, on the main menu as in a game or while a map loads. */
static uint32_t test_quits, test_quit_events;
static void CL_TestQuit_f(void) { test_quits++; }
/* One SDL_QUIT per call of the test: SDL's queue keeps a second quit pushed right after the first pending. */
static int CL_TestPollQuit(SDL_Event *event) {
    if (!test_quit_events) return 0;
    return test_quit_events--, *event = (SDL_Event){ .quit = { .type = SDL_QUIT } }, 1;
}
TEST(client_input, sdl_quit_runs_quit) {
    struct client_static old_cls = cls;
    bool const had = Cmd_Exists("quit");
    Cmd_RemoveCommand("quit"); Cmd_AddCommand("quit", CL_TestQuit_f);
    test_quits = 0;
    FOR_LOOP(loading, 2) {
        cls.state = ca_disconnected, cls.key_dest = key_menu, cl.loading_waiting = loading, test_quit_events = 1;
        CL_InputEvents(CL_TestPollQuit);
        T_EQ(test_quits, loading + 1);
    }
    cl.loading_waiting = false, cls = old_cls;
    /* The client's own "quit" (CL_Quit_f, static in cl_main.c) is CL_Shutdown and Com_Quit, and Com_Quit shuts the
     * client down itself: put back the same ending for the tests that run after this one. */
    Cmd_RemoveCommand("quit");
    if (had) Cmd_AddCommand("quit", Com_Quit);
}

TEST(client_input, gamepad_dpad_moves_pointer_through_start_menu_controls) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    menuExport_t old_menu = menu;
    __typeof__(gamepad) old_gamepad = gamepad;
    mouseEvent_t old_mouse = mouse;
    SDL_Event event;

    gamepad = (__typeof__(gamepad)){0};
    cls.state = ca_disconnected;
    cls.key_dest = key_menu;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    menu.GamepadNavigate = CL_TestMenuGamepadNavigate;
    test_gamepad_menu_navigations = 0;
    mouse.origin = (vec2_t){ 100, 200 };
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);

    CL_GamepadDpad(0, true, 100);
    T_EQ(test_gamepad_menu_navigations, 1);
    T_FEQ(mouse.origin.x, 110, 0.001f);
    T_FEQ(mouse.origin.y, 220, 0.001f);
    T_EQ(SDL_PollEvent(&event), 1);
    T_EQ(event.type, SDL_MOUSEMOTION);
    T_EQ(event.motion.x, 110);
    T_EQ(event.motion.y, 220);
    CL_GamepadDpad(0, false, 101);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    cls = old_cls;
    memcpy(&cl, old_cl, sizeof(cl));
    MemFree(old_cl);
    menu = old_menu;
    gamepad = old_gamepad;
    mouse = old_mouse;
}

TEST(client_input, gamepad_start_tap_opens_menu_and_start_rb_uses_chord) {
    __typeof__(gamepad) old_gamepad = gamepad;
    char old_tap_action[CMDARG_LEN], old_rb_action[CMDARG_LEN];
    cstring_t tap_action = Cvar_String("cl_gamepad_start_tap_action", "");
    cstring_t rb_action = Cvar_String("cl_gamepad_start_right_shoulder_action", "");

    strlcpy(old_tap_action, tap_action ? tap_action : "", sizeof(old_tap_action));
    strlcpy(old_rb_action, rb_action ? rb_action : "", sizeof(old_rb_action));
    Cvar_Set("cl_gamepad_start_tap_action", "set cl_gamepad_start_test 1");
    Cvar_Set("cl_gamepad_start_right_shoulder_action", "set cl_gamepad_start_test 2");
    Cvar_Set("cl_gamepad_start_test", "0");
    gamepad = (__typeof__(gamepad)){ .status_panel_mode = true };

    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, true, 100);
    T_STREQ(Cvar_String("cl_gamepad_start_test", NULL), "0");
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, false, 110);
    T_STREQ(Cvar_String("cl_gamepad_start_test", NULL), "1");

    Cvar_Set("cl_gamepad_start_test", "0");
    gamepad = (__typeof__(gamepad)){ .status_panel_mode = true };
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, true, 200);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, true, 210);
    T_STREQ(Cvar_String("cl_gamepad_start_test", NULL), "2");
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, false, 220);
    CL_GamepadRole(SDL_CONTROLLER_BUTTON_START, false, 230);
    T_STREQ(Cvar_String("cl_gamepad_start_test", NULL), "2");

    Cvar_Set("cl_gamepad_start_tap_action", old_tap_action);
    Cvar_Set("cl_gamepad_start_right_shoulder_action", old_rb_action);
    Cvar_Set("cl_gamepad_start_test", "0");
    gamepad = old_gamepad;
}

TEST(client_input, gamepad_reset_cancels_pending_modal_a_release) {
    __typeof__(gamepad) old_gamepad = gamepad;
    bool old_pointer_down = gamepad_a_pointer_down;
    bool old_release_pending = gamepad_a_release_pending;
    bool old_cancel_release = gamepad_a_cancel_release;
    mouseEvent_t old_mouse = mouse;
    SDL_Event event;

    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    gamepad = (__typeof__(gamepad)){0};

    /* The A-up can already be queued when device removal is handled. */
    gamepad_a_pointer_down = true;
    gamepad_a_release_pending = true;
    gamepad_a_cancel_release = false;
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONUP, .which = CL_GAMEPAD_MOUSE_ID,
        .button = SDL_BUTTON_LEFT, .x = 400, .y = 300 } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_GamepadReset();
    T_ASSERT(gamepad_a_cancel_release);
    T_EQ(SDL_PollEvent(&event), 1);
    CL_GamepadHandleARelease(&event);
    T_EQ(event.type, SDL_MOUSEBUTTONUP);
    T_EQ(event.button.x, -1);
    T_EQ(event.button.y, -1);
    T_ASSERT(!gamepad_a_pointer_down);
    T_ASSERT(!gamepad_a_release_pending);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    gamepad = old_gamepad;
    gamepad_a_pointer_down = old_pointer_down;
    gamepad_a_release_pending = old_release_pending;
    gamepad_a_cancel_release = old_cancel_release;
    mouse = old_mouse;
}

TEST(client_input, minimap_sdl_click_drag_release_over_hud) {
    CL_TestWorldBounds(true);
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    SDL_Keymod old_mod = SDL_GetModState();
    UINAME select_binding, smart_binding;
    uint8_t data[512], packet[512];
    sizeBuf_t msg;
    uiFrame_t empty = { 0 }, frame = { .number = 1, .flags.type = FT_TEXTURE,
        .size = { UI_BASE_WIDTH, UI_BASE_HEIGHT }, .tooltip = "Minimap" };
    SDL_Event event = { .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 10, .y = 20 } };
    float old_edge = Cvar_Value("cl_camera_edge_scroll", 0), old_cursor = Cvar_Value("cl_context_cursor", 0);
    bool add_select_down = !Cmd_Exists("+select"), add_select_up = !Cmd_Exists("-select");
    bool add_smart_down = !Cmd_Exists("+smart"), add_smart_up = !Cmd_Exists("-smart");
    inputCmd_t cmd = { 0 };
    char command[128];

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(select_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(select_binding));
    strlcpy(smart_binding, Key_GetBinding(K_MOUSE2, 0), sizeof(smart_binding));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    if (add_select_down) Cmd_AddCommand("+select", IN_SelectDown);
    if (add_select_up) Cmd_AddCommand("-select", IN_SelectUp);
    if (add_smart_down) Cmd_AddCommand("+smart", IN_SmartDown);
    if (add_smart_up) Cmd_AddCommand("-smart", IN_SmartUp);
    Key_SetBinding(K_MOUSE1, 0, "+select"); Key_SetBinding(K_MOUSE2, 0, "+smart");
    SDL_SetModState(KMOD_NONE);
    Cvar_Set("cl_camera_edge_scroll", "0"); Cvar_Set("cl_context_cursor", "0");
    memset(&cl, 0, sizeof(cl)); input = (__typeof__(input)){ .focus = true };
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.TraceMinimap = CL_TestMinimap; CL_TestInputStart();
    re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    SZ_Init(&msg, packet, sizeof(packet));
    MSG_WriteByte(&msg, LAYER_CONSOLE);
    MSG_WriteDeltaUIFrame(&msg, &empty, &frame, true); MSG_WriteByte(&msg, 0);
    MSG_WriteLong(&msg, 0); MSG_WriteShort(&msg, 0);
    CL_ParseLayout(&msg);
    T_ASSERT(SCR_LayoutHitTest(10, 20));
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
    T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd)); T_EQ(cmd.action, BZ_INPUT_FOCUS);
    vec2_t expected = CL_ClampCameraPosition((vec2_t){ 300, 400 });
    T_FEQ(cmd.focus.x, expected.x, 0.001f); T_FEQ(cmd.focus.y, expected.y, 0.001f);
    T_ASSERT(!input.select && !cl.selection.in_progress);
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);

    event = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 30, .y = 40 } };
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
    T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd)); T_EQ(cmd.action, BZ_INPUT_FOCUS);
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONUP, .button = SDL_BUTTON_LEFT, .x = 30, .y = 40 } };
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    event = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 50, .y = 60 } };
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0);

    /* Minimap right-click bypasses the HUD blocker and uses the normal Smart
     * point-order path. Shift preserves the existing queued-order suffix; Ctrl, with Subgroup order modifier key on,
     * narrows the order to the Tab subgroup (selection-rules.md#subgroup-orders). */
    FOR_LOOP(j, 2) { cl.viewDef.camerastate[j].origin.x = 111; cl.viewDef.camerastate[j].origin.y = 222; }
    FOR_LOOP(i, 4) {
        static cstring_t const expect[4] = {
            "smartpoint 300 400 minimap",
            "smartpoint 300 400 queue minimap",
            "smartpoint 300 400 subgroup minimap",
            "smartpoint 300 400 minimap",
        };
        Cvar_Set("cl_subgroup_order", i == 2 ? "1" : "0");
        SDL_SetModState(i >= 2 ? KMOD_LCTRL : i ? KMOD_LSHIFT : KMOD_NONE);
        SZ_Init(&cls.netchan.message, data, sizeof(data));
        event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_RIGHT, .x = 10, .y = 20 } };
        T_EQ(SDL_PushEvent(&event), 1);
        event.type = SDL_MOUSEBUTTONUP;
        T_EQ(SDL_PushEvent(&event), 1);
        CL_Input(); Cbuf_Execute();
        T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
        MSG_ReadString(&cls.netchan.message, command);
        T_STREQ(command, expect[i]);
        T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
        FOR_LOOP(j, 2) {
            T_FEQ(cl.viewDef.camerastate[j].origin.x, 111, 0.001f);
            T_FEQ(cl.viewDef.camerastate[j].origin.y, 222, 0.001f);
        }
    }
    SDL_SetModState(KMOD_NONE);
    Cvar_Set("cl_subgroup_order", "0");
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    /* Other HUD pixels must not become world selection, camera focus, or Smart orders. */
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 500, .y = 100 } };
    T_ASSERT(SCR_LayoutHitTest(500, 100));
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    event.type = SDL_MOUSEBUTTONUP;
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0); T_ASSERT(!cl.selection.in_progress);
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_RIGHT, .x = 500, .y = 100 } };
    T_EQ(SDL_PushEvent(&event), 1);
    event.type = SDL_MOUSEBUTTONUP;
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0);

    /* A real modal layout must still prevent the same bound click from moving the camera or issuing an order. */
    SCR_SetLayoutLayer(LAYER_GAME_RESULT, cl.layout[LAYER_CONSOLE]);
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 10, .y = 20 } };
    T_ASSERT(SCR_LayoutModalActive());
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    event.type = SDL_MOUSEBUTTONUP;
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0);
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_RIGHT, .x = 10, .y = 20 } };
    T_EQ(SDL_PushEvent(&event), 1);
    event.type = SDL_MOUSEBUTTONUP;
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0);
    MemFree(cl.layout[LAYER_CONSOLE]);
    cl = *old_cl; MemFree(old_cl); cls = old_cls; re = old_re; input = old_input; mouse = old_mouse;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    Key_SetBinding(K_MOUSE1, 0, select_binding); Key_SetBinding(K_MOUSE2, 0, smart_binding);
    SDL_SetModState(old_mod);
    if (add_select_down) Cmd_RemoveCommand("+select");
    if (add_select_up) Cmd_RemoveCommand("-select");
    if (add_smart_down) Cmd_RemoveCommand("+smart");
    if (add_smart_up) Cmd_RemoveCommand("-smart");
    Cvar_SetValue("cl_camera_edge_scroll", old_edge); Cvar_SetValue("cl_context_cursor", old_cursor);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    CL_TestWorldBounds(false);
}

static bool CL_TestTouchDirect(SDL_TouchID touch) { (void)touch; return true; }
static bool CL_TestScreenGround(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view; *point = (vec3_t){ x, 768 - y, 0 }; return true;
}
static uint32_t CL_TestCountFocus(sizeBuf_t *msg, inputCmd_t *last) {
    uint32_t n = 0;
    inputCmd_t cmd;
    while (msg->readcount < msg->cursize) {
        int type = MSG_ReadByte(msg);
        if (type != clc_input) return UINT32_MAX;
        T_ASSERT(MSG_ReadInput(msg, &cmd));
        if (cmd.action == BZ_INPUT_FOCUS) { n++; *last = cmd; }
    }
    return n;
}

/* Cursor feedback follows mouse intent even when keyboard/drag/modal input changes. */
TEST(client_input, edge_scroll_cursor_lifecycle) {
    struct client_state *saved = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    float old_edge = Cvar_Value("cl_camera_edge_scroll", 0), old_margin = Cvar_Value("cl_camera_edge_margin", 6);
    float old_far_margin = Cvar_Value("cl_camera_far_edge_margin", 2);
    __typeof__(camera_drag) old_drag = camera_drag;
    bool old_west = cam_west;
    memcpy(saved, &cl, sizeof(cl));
    memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){ .focus = true, .inside = true };
    cls.state = ca_active; cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.GetWindowSize = CL_TestWindowSize;
    Cvar_Set("cl_camera_edge_scroll", "1"); Cvar_Set("cl_camera_edge_margin", "0");
    camera_drag.active = false;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    /* Corners select one diagonal; keys do not affect cursor direction. */
    FOR_LOOP(y, 3) FOR_LOOP(x, 3) {
        mouse.origin = (vec2_t){x * 511.5f, y * 383.5f};
        vec2_t dir = CL_MouseScroll();
        T_FEQ(dir.x, (int)x - 1, 0.001f);
        T_FEQ(dir.y, 1 - (int)y, 0.001f);
    }
    mouse.origin = (vec2_t){1020, 384};
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    mouse.origin.x = 1021;
    T_FEQ(CL_MouseScroll().x, 1, 0.001f);
    T_ASSERT(!CL_MouseCaptured());
    camera_drag.active = true;
    T_ASSERT(CL_MouseCaptured());
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    camera_drag.active = false; input.look = true;
    T_ASSERT(CL_MouseCaptured());
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    input.look = false;
    cam_west = true; mouse.origin = (vec2_t){512, 384};
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    mouse.origin = (vec2_t){0, 384};
    input.touch_pointer = true;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    input.touch_pointer = false; input.focus = false;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    input.focus = true; cls.key_dest = key_console;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_CINEMATIC;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    Cvar_Set("cl_camera_edge_scroll", "0");
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    Cvar_Set("cl_camera_edge_scroll", "1");
    mouse.origin.x = -1;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    mouse.origin.x = 1024;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    cl = *saved; MemFree(saved); cls = old_cls; re = old_re; input = old_input; mouse = old_mouse;
    cam_west = old_west; camera_drag = old_drag;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    Cvar_SetValue("cl_camera_edge_scroll", old_edge); Cvar_SetValue("cl_camera_edge_margin", old_margin);
    Cvar_SetValue("cl_camera_far_edge_margin", old_far_margin);
}

/* Issue #1776: with the pointer never in the window, the origin's (0,0) scrolled the camera up-left in every hidden
 * run; a pointer that left the window kept scrolling toward the edge it left by. Events arrive in the console so
 * the hover pick (renderer) stays out of it. */
TEST(client_input, edge_scroll_waits_for_the_pointer_in_the_window) {
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    float old_edge = Cvar_Value("cl_camera_edge_scroll", 0), old_margin = Cvar_Value("cl_camera_edge_margin", 6);
    int old_ui = cl.playerstate.client_ui_state;
    CL_TestInputStart();
    input = (__typeof__(input)){ .focus = true };
    mouse.origin = (vec2_t){ 0, 0 };
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    Cvar_Set("cl_camera_edge_scroll", "1"); Cvar_Set("cl_camera_edge_margin", "6");
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    T_FEQ(CL_MouseScroll().y, 0, 0.001f);
    cls.key_dest = key_console;
    test_drop_events[0] = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 0, .y = 384 } };
    test_drop_cursor = 0; test_drop_count = 1;
    CL_InputEvents(CL_TestPollDropEvents);
    cls.key_dest = key_game;
    T_FEQ(CL_MouseScroll().x, -1, 0.001f);
    cls.key_dest = key_console;
    test_drop_events[0] = (SDL_Event){ .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_LEAVE } };
    test_drop_cursor = 0; test_drop_count = 1;
    CL_InputEvents(CL_TestPollDropEvents);
    cls.key_dest = key_game;
    T_FEQ(CL_MouseScroll().x, 0, 0.001f);
    cls = old_cls; re = old_re; input = old_input; mouse = old_mouse; cl.playerstate.client_ui_state = old_ui;
    Cvar_SetValue("cl_camera_edge_scroll", old_edge); Cvar_SetValue("cl_camera_edge_margin", old_margin);
}

/* Direct touches own their single-finger click without SDL's mouse synthesis.
 * Two fingers cancel that selection and pan, while real mouse motion works again
 * immediately after release. */
TEST(client_input, two_finger_touch_pans_camera) {
    CL_TestWorldBounds(true);
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    mouseEvent_t old_mouse = mouse;
    bool (*old_direct)(SDL_TouchID) = touch_is_direct;
    UINAME select_binding;
    float old_edge = Cvar_Value("cl_camera_edge_scroll", 0), old_speed = Cvar_Value("cl_camera_scroll_speed", 0);
    float old_pace = Cvar_Value("cl_camera_mouse_scroll_speed", 1400);
    bool add_select_down = !Cmd_Exists("+select"), add_select_up = !Cmd_Exists("-select");
    uint8_t data[512];
    inputCmd_t focus = { 0 };
    SDL_Event event;

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(select_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(select_binding));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    if (add_select_down) Cmd_AddCommand("+select", IN_SelectDown);
    if (add_select_up) Cmd_AddCommand("-select", IN_SelectUp);
    Key_SetBinding(K_MOUSE1, 0, "+select");
    Cvar_Set("cl_camera_edge_scroll", "0");
    memset(&cl, 0, sizeof(cl)); input = (__typeof__(input)){ .focus = true };
    memset(&touch_pan, 0, sizeof(touch_pan)); touch_is_direct = CL_TestTouchDirect;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.TraceMinimap = CL_TestNoMinimap; CL_TestInputStart();
    re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    re.TraceLocation = CL_TestScreenGround; re.TraceEntity = CL_TestSelectEntity;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    FOR_LOOP(j, 2) { cl.viewDef.camerastate[j].origin.x = 500; cl.viewDef.camerastate[j].origin.y = 400; }
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    /* First finger is routed into the normal UI/binding path even when SDL
     * produces no synthetic mouse events. */
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERDOWN, .touchId = 1, .fingerId = 1, .x = 0.4f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_Input(); Cbuf_Execute();
    T_ASSERT(input.select && !camera_drag.active && touch_pan.pointer_down);
    T_FEQ(mouse.origin.x, 409, 1.0f); T_FEQ(mouse.origin.y, 384, 1.0f);
    /* A backend-emitted touch mouse event must not double-press. */
    event = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .which = SDL_TOUCH_MOUSEID,
        .button = SDL_BUTTON_LEFT, .x = 900, .y = 700 } };
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_ASSERT(input.select && touch_pan.pointer_down);
    T_FEQ(mouse.origin.x, 409, 1.0f);

    /* Second finger cancels selection; a short stationary gesture is still a tap. */
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERDOWN, .touchId = 1, .fingerId = 2, .x = 0.6f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    T_ASSERT(!input.select && !cl.selection.in_progress && touch_pan.gesture &&
             !camera_drag.active && !touch_pan.pointer_down);

    /* Both fingers report motion in one input pass (one event each per frame)
     * and drag the midpoint 102.4px right: the pan must apply once, since the
     * trace still uses the last rendered view matrix. The first finger's
     * synthetic motion must not pan on its own. */
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERMOTION, .touchId = 1, .fingerId = 1, .x = 0.5f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    event = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .which = SDL_TOUCH_MOUSEID, .x = 900, .y = 700 } };
    T_EQ(SDL_PushEvent(&event), 1);
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERMOTION, .touchId = 1, .fingerId = 2, .x = 0.7f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_Input(); Cbuf_Execute();
    T_ASSERT(camera_drag.active && !touch_pan.tap_candidate);
    T_EQ(CL_TestCountFocus(&cls.netchan.message, &focus), 1);
    vec2_t expected = CL_ClampCameraPosition((vec2_t){ 500 + 512 - 614.4f, 400 });
    T_FEQ(focus.focus.x, expected.x, 0.01f); T_FEQ(focus.focus.y, expected.y, 0.01f);

    /* Lifting ends the pan without turning the first touch into a click. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERUP, .touchId = 1, .fingerId = 1, .x = 0.5f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERUP, .touchId = 1, .fingerId = 2, .x = 0.6f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_Input(); Cbuf_Execute();
    T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(!camera_drag.active && !touch_pan.count && !touch_pan.gesture);

    /* Edge scroll: a touch cursor at the edge stays put, a real mouse scrolls. */
    Cvar_Set("cl_camera_edge_scroll", "1"); Cvar_Set("cl_camera_scroll_speed", "1000");
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    event = (SDL_Event){ .tfinger = { .type = SDL_FINGERDOWN, .touchId = 1, .fingerId = 3, .x = 0, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_Input(); SDL_Delay(5); CL_Input(); Cbuf_Execute();
    T_EQ(CL_TestCountFocus(&cls.netchan.message, &focus), 0);
    event.type = SDL_FINGERUP;
    T_EQ(SDL_PushEvent(&event), 1); CL_Input(); Cbuf_Execute();
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    event = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 0, .y = 384 } };
    T_EQ(SDL_PushEvent(&event), 1);
    CL_Input(); SDL_Delay(5); CL_Input(); Cbuf_Execute();
    T_ASSERT(CL_TestCountFocus(&cls.netchan.message, &focus) > 0);
    /* The edge has its own speed (Options, Gameplay, Mouse Scroll): at 0 it stays put while the arrows' is 1000. */
    Cvar_Set("cl_camera_mouse_scroll_speed", "0");
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_Input(); SDL_Delay(5); CL_Input(); Cbuf_Execute();
    T_EQ(CL_TestCountFocus(&cls.netchan.message, &focus), 0);
    Cvar_SetValue("cl_camera_mouse_scroll_speed", old_pace);

    cl = *old_cl; MemFree(old_cl); cls = old_cls; re = old_re; input = old_input; mouse = old_mouse;
    touch_is_direct = old_direct; memset(&touch_pan, 0, sizeof(touch_pan)); pan_motion.pending = false;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    Key_SetBinding(K_MOUSE1, 0, select_binding);
    if (add_select_down) Cmd_RemoveCommand("+select");
    if (add_select_up) Cmd_RemoveCommand("-select");
    Cvar_SetValue("cl_camera_edge_scroll", old_edge); Cvar_SetValue("cl_camera_scroll_speed", old_speed);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    CL_TestWorldBounds(false);
}

/* These tests inject only SDL_FINGER* events. The game must not depend on
 * SDL creating synthetic mouse clicks on any native or browser backend. */
static uint32_t cl_test_finger_timestamp;
static int SDLCALL CL_TestFingerTimestampFilter(void *userdata, SDL_Event *event) {
    (void)userdata;
    if (event->type == SDL_FINGERDOWN || event->type == SDL_FINGERMOTION ||
        event->type == SDL_FINGERUP)
        event->tfinger.timestamp = cl_test_finger_timestamp;
    return 1;
}

static void CL_TestPushFinger(uint32_t type, SDL_FingerID id, float x, float y, uint32_t ms) {
    SDL_Event event = { .tfinger = { .type = type, .timestamp = ms,
                                    .touchId = 1, .fingerId = id, .x = x, .y = y } };
    cl_test_finger_timestamp = ms;
    T_EQ(SDL_PushEvent(&event), 1);
}

TEST(client_input, two_finger_tap_sends_right_click) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    __typeof__(touch_pan) old_touch = touch_pan;
    mouseEvent_t old_mouse = mouse;
    bool (*old_direct)(SDL_TouchID) = touch_is_direct;
    UINAME select_binding, smart_binding;
    bool add_select_down = !Cmd_Exists("+select"), add_select_up = !Cmd_Exists("-select");
    bool add_smart_down = !Cmd_Exists("+smart"), add_smart_up = !Cmd_Exists("-smart");
    SDL_EventFilter old_event_filter = NULL;
    void *old_event_filter_data = NULL;
    bool had_event_filter;
    uint8_t data[512];
    char command[128];

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(select_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(select_binding));
    strlcpy(smart_binding, Key_GetBinding(K_MOUSE2, 0), sizeof(smart_binding));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    had_event_filter = SDL_GetEventFilter(&old_event_filter, &old_event_filter_data);
    SDL_SetEventFilter(CL_TestFingerTimestampFilter, NULL);
    if (add_select_down) Cmd_AddCommand("+select", IN_SelectDown);
    if (add_select_up) Cmd_AddCommand("-select", IN_SelectUp);
    if (add_smart_down) Cmd_AddCommand("+smart", IN_SmartDown);
    if (add_smart_up) Cmd_AddCommand("-smart", IN_SmartUp);
    Key_SetBinding(K_MOUSE1, 0, "+select"); Key_SetBinding(K_MOUSE2, 0, "+smart");
    memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){ .focus = true };
    memset(&touch_pan, 0, sizeof(touch_pan)); touch_is_direct = CL_TestTouchDirect;
    cls.state = ca_active; cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    CL_TestInputStart();
    re.TraceMinimap = CL_TestNoMinimap;
    re.TraceEntity = CL_TestSelectEntity;
    re.TraceLocation = CL_TestScreenGround;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    /* Minor finger jitter must not pan, and the normal Smart binding must
     * receive one right click at the contact midpoint after both lift. */
    CL_TestPushFinger(SDL_FINGERDOWN, 1, .4f, .5f, 1000);
    CL_TestPushFinger(SDL_FINGERDOWN, 2, .6f, .5f, 1030);
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .405f, .5f, 1050);
    CL_TestPushFinger(SDL_FINGERUP, 1, .405f, .5f, 1090);
    CL_Input();
    T_ASSERT(touch_pan.gesture && touch_pan.count == 1 && !camera_drag.active);
    T_EQ(cls.netchan.message.cursize, 0);
    CL_TestPushFinger(SDL_FINGERUP, 2, .6f, .5f, 1130);
    CL_Input();
    T_ASSERT(!touch_pan.gesture && !touch_pan.count && !input.select && !smart_click_active);
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "smart 7 512 384");
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    T_FEQ(mouse.origin.x, 512, 0.1f);
    T_FEQ(mouse.origin.y, 384, 0.1f);

    /* The other finger-up order produces exactly the same single click. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_TestPushFinger(SDL_FINGERDOWN, 3, .4f, .5f, 2000);
    CL_TestPushFinger(SDL_FINGERDOWN, 4, .6f, .5f, 2020);
    CL_TestPushFinger(SDL_FINGERUP, 4, .6f, .5f, 2070);
    CL_TestPushFinger(SDL_FINGERUP, 3, .4f, .5f, 2100);
    CL_Input();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    MSG_ReadString(&cls.netchan.message, command);
    T_STREQ(command, "smart 7 512 384");
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);

    /* A long stationary two-finger hold cannot accidentally right-click. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_TestPushFinger(SDL_FINGERDOWN, 5, .4f, .5f, 3000);
    CL_TestPushFinger(SDL_FINGERDOWN, 6, .6f, .5f, 3050);
    CL_TestPushFinger(SDL_FINGERUP, 5, .4f, .5f, 3420);
    CL_TestPushFinger(SDL_FINGERUP, 6, .6f, .5f, 3480);
    CL_Input();
    T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(!camera_drag.active && !touch_pan.count);

    /* Even a momentary third contact disqualifies the gesture. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_TestPushFinger(SDL_FINGERDOWN, 7, .4f, .5f, 4000);
    CL_TestPushFinger(SDL_FINGERDOWN, 8, .6f, .5f, 4010);
    CL_TestPushFinger(SDL_FINGERDOWN, 9, .5f, .4f, 4020);
    CL_TestPushFinger(SDL_FINGERUP, 9, .5f, .4f, 4030);
    CL_TestPushFinger(SDL_FINGERUP, 7, .4f, .5f, 4040);
    CL_TestPushFinger(SDL_FINGERUP, 8, .6f, .5f, 4050);
    CL_Input();
    T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(!touch_pan.count);

    /* Returning to the initial position after a single-finger drag must not
     * turn the subsequent second contact into a right click. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_TestPushFinger(SDL_FINGERDOWN, 10, .4f, .5f, 5000);
    CL_TestPushFinger(SDL_FINGERMOTION, 10, .5f, .5f, 5010);
    CL_TestPushFinger(SDL_FINGERMOTION, 10, .4f, .5f, 5020);
    CL_TestPushFinger(SDL_FINGERDOWN, 11, .6f, .5f, 5030);
    CL_TestPushFinger(SDL_FINGERUP, 10, .4f, .5f, 5040);
    CL_TestPushFinger(SDL_FINGERUP, 11, .6f, .5f, 5050);
    CL_Input();
    T_EQ(cls.netchan.message.cursize, 0);

    /* A remaining contact's travel after the other finger lifts also
     * invalidates the right click, even if no motion was sent beforehand. */
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    CL_TestPushFinger(SDL_FINGERDOWN, 12, .4f, .5f, 6000);
    CL_TestPushFinger(SDL_FINGERDOWN, 13, .6f, .5f, 6020);
    CL_TestPushFinger(SDL_FINGERUP, 13, .6f, .5f, 6040);
    CL_TestPushFinger(SDL_FINGERUP, 12, .5f, .5f, 6050);
    CL_Input();
    T_EQ(cls.netchan.message.cursize, 0);
    T_ASSERT(!touch_pan.count);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_SetEventFilter(had_event_filter ? old_event_filter : NULL,
                       had_event_filter ? old_event_filter_data : NULL);
    Key_SetBinding(K_MOUSE1, 0, select_binding);
    Key_SetBinding(K_MOUSE2, 0, smart_binding);
    if (add_select_down) Cmd_RemoveCommand("+select");
    if (add_select_up) Cmd_RemoveCommand("-select");
    if (add_smart_down) Cmd_RemoveCommand("+smart");
    if (add_smart_up) Cmd_RemoveCommand("-smart");
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    input = old_input; touch_pan = old_touch; touch_is_direct = old_direct;
    mouse = old_mouse; re = old_re; cls = old_cls;
    cl = *old_cl; MemFree(old_cl);
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
}

/* Pinch operates through the same camera constraints as wheel/keyboard.
 * Feed actual SDL finger events, not a copy of the zoom calculation. */
TEST(client_input, two_finger_pinch_zoom_respects_camera_policy) {
    CL_TestWorldBounds(true);
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    __typeof__(touch_pan) old_touch = touch_pan;
    __typeof__(pinch_motion) old_pinch = pinch_motion;
    __typeof__(pan_motion) old_pan = pan_motion;
    __typeof__(camera_drag) old_drag = camera_drag;
    mouseEvent_t old_mouse = mouse;
    bool (*old_direct)(SDL_TouchID) = touch_is_direct;
    SDL_EventFilter old_event_filter = NULL;
    void *old_event_filter_data = NULL;
    bool had_event_filter;
    float old_sensitivity = Cvar_Value("cl_touch_pinch_sensitivity", 1.0f);
    float old_min = Cvar_Value("camera_min_distance", 0);
    float old_limit = Cvar_Value("camera_max_distance", 0);
    float old_max = Cvar_Value("wc3_camera_max_distance", 3000);
    float old_default = Cvar_Value("wc3_camera_default_distance", 1650);
    UINAME old_mouse1_binding, old_mouse2_binding;
    uint8_t data[4096];

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(old_mouse1_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(old_mouse1_binding));
    strlcpy(old_mouse2_binding, Key_GetBinding(K_MOUSE2, 0), sizeof(old_mouse2_binding));
    Key_SetBinding(K_MOUSE1, 0, ""); Key_SetBinding(K_MOUSE2, 0, "");
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    had_event_filter = SDL_GetEventFilter(&old_event_filter, &old_event_filter_data);
    SDL_SetEventFilter(CL_TestFingerTimestampFilter, NULL);
    memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){ .focus = true };
    memset(&touch_pan, 0, sizeof(touch_pan));
    pinch_motion.pending = pan_motion.pending = false;
    camera_drag.active = false;
    touch_is_direct = CL_TestTouchDirect;
    cls.state = ca_active; cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.GetWindowSize = CL_TestWindowSize;
    re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    re.TraceLocation = CL_TestScreenGround;
    re.TraceMinimap = CL_TestNoMinimap;
    re.TraceEntity = CL_TestSelectEntity;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    Cvar_Set("cl_touch_pinch_sensitivity", "1");
    Cvar_Set("camera_min_distance", "1250");
    Cvar_Set("camera_max_distance", "3000");
    Cvar_Set("wc3_camera_default_distance", "1650");
    Cvar_Set("wc3_camera_max_distance", "3000");
    FOR_LOOP(j, 2) cl.viewDef.camerastate[j].distance = 2000;
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    CL_TestPushFinger(SDL_FINGERDOWN, 1, .35f, .5f, 1000);
    CL_TestPushFinger(SDL_FINGERDOWN, 2, .65f, .5f, 1010);
    CL_Input();
    T_ASSERT(touch_pan.gesture && !touch_pan.pinching && touch_pan.tap_candidate);
    T_FEQ(cl.viewDef.camerastate[0].distance, 2000, 0.01f);
    /* Both contacts spread symmetrically: 0.30 -> 0.40 window widths.
     * Both motion edges arrive before one CL_Input flush. */
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .30f, .5f, 1020);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .70f, .5f, 1021);
    CL_Input();
    T_ASSERT(touch_pan.pinching && !touch_pan.tap_candidate);
    T_FEQ(cl.viewDef.camerastate[0].distance, 1500, 0.1f);
    T_FEQ(cl.viewDef.camerastate[1].distance, 1500, 0.1f);
    T_ASSERT(cl.camera_prediction.view);
    T_ASSERT(!pinch_motion.pending);

    /* Spreading farther stops at the game's minimum camera distance. */
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .25f, .5f, 1030);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .75f, .5f, 1031);
    CL_Input();
    T_FEQ(cl.viewDef.camerastate[0].distance, 1250, 0.1f);

    /* Closing past the camera maximum clamps through WC3 zoom policy. */
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .45f, .5f, 1040);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .55f, .5f, 1041);
    CL_Input();
    T_FEQ(cl.viewDef.camerastate[0].distance, 3000, 0.1f);
    T_FEQ(cl.viewDef.camerastate[1].distance, 3000, 0.1f);

    /* Ending a pinch does not emit a right-click or restart one-finger input. */
    CL_TestPushFinger(SDL_FINGERUP, 2, .55f, .5f, 1060);
    CL_TestPushFinger(SDL_FINGERUP, 1, .45f, .5f, 1070);
    CL_Input();
    T_ASSERT(!touch_pan.count && !touch_pan.pointer_down && !touch_pan.gesture);
    T_ASSERT(!pinch_motion.pending && !camera_drag.active);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    SDL_SetEventFilter(had_event_filter ? old_event_filter : NULL,
                       had_event_filter ? old_event_filter_data : NULL);
    Cvar_SetValue("cl_touch_pinch_sensitivity", old_sensitivity);
    Cvar_SetValue("camera_min_distance", old_min);
    Cvar_SetValue("camera_max_distance", old_limit);
    Cvar_SetValue("wc3_camera_default_distance", old_default);
    Cvar_SetValue("wc3_camera_max_distance", old_max);
    input = old_input; touch_pan = old_touch; pinch_motion = old_pinch;
    pan_motion = old_pan; camera_drag = old_drag; touch_is_direct = old_direct;
    Key_SetBinding(K_MOUSE1, 0, old_mouse1_binding);
    Key_SetBinding(K_MOUSE2, 0, old_mouse2_binding);
    mouse = old_mouse; re = old_re; cls = old_cls;
    cl = *old_cl; MemFree(old_cl);
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    CL_TestWorldBounds(false);
}

TEST(client_input, two_finger_translation_does_not_zoom_and_focus_cancels_pinch) {
    CL_TestWorldBounds(true);
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static old_cls = cls;
    refExport_t old_re = re;
    __typeof__(input) old_input = input;
    __typeof__(touch_pan) old_touch = touch_pan;
    __typeof__(pinch_motion) old_pinch = pinch_motion;
    __typeof__(pan_motion) old_pan = pan_motion;
    __typeof__(camera_drag) old_drag = camera_drag;
    mouseEvent_t old_mouse = mouse;
    bool (*old_direct)(SDL_TouchID) = touch_is_direct;
    SDL_EventFilter old_event_filter = NULL;
    void *old_event_filter_data = NULL;
    bool had_event_filter;
    UINAME old_mouse1_binding, old_mouse2_binding;
    uint8_t data[4096];
    SDL_Event focus_lost = { .window = { .type = SDL_WINDOWEVENT,
        .event = SDL_WINDOWEVENT_FOCUS_LOST, .timestamp = 1100 } };

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(old_mouse1_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(old_mouse1_binding));
    strlcpy(old_mouse2_binding, Key_GetBinding(K_MOUSE2, 0), sizeof(old_mouse2_binding));
    Key_SetBinding(K_MOUSE1, 0, ""); Key_SetBinding(K_MOUSE2, 0, "");
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    had_event_filter = SDL_GetEventFilter(&old_event_filter, &old_event_filter_data);
    SDL_SetEventFilter(CL_TestFingerTimestampFilter, NULL);
    memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){ .focus = true };
    memset(&touch_pan, 0, sizeof(touch_pan));
    pinch_motion.pending = pan_motion.pending = false;
    camera_drag.active = false;
    touch_is_direct = CL_TestTouchDirect;
    cls.state = ca_active; cls.key_dest = key_game;
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.GetWindowSize = CL_TestWindowSize;
    re.CameraUsesTerrainHeight = CL_TestCameraUsesTerrainHeight;
    re.TraceLocation = CL_TestScreenGround;
    re.TraceMinimap = CL_TestNoMinimap;
    re.TraceEntity = CL_TestSelectEntity;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    FOR_LOOP(j, 2) cl.viewDef.camerastate[j].distance = 2000;
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    /* Midpoint moves right, but net finger separation stays 0.2. Each
     * intermediate SDL motion changes it, so zoom must be coalesced. */
    CL_TestPushFinger(SDL_FINGERDOWN, 1, .4f, .5f, 1000);
    CL_TestPushFinger(SDL_FINGERDOWN, 2, .6f, .5f, 1010);
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .5f, .5f, 1020);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .7f, .5f, 1021);
    CL_Input();
    T_ASSERT(touch_pan.panning);
    T_FEQ(cl.viewDef.camerastate[0].distance, 2000, 0.1f);
    T_ASSERT(!pinch_motion.pending);

    /* SDL need not put both finger motions in the same poll: a pan with one
     * finger briefly ahead must never zoom, even after panning has started. */
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .58f, .5f, 1022);
    CL_Input();
    T_FEQ(cl.viewDef.camerastate[0].distance, 2000, 0.1f);
    T_ASSERT(!touch_pan.pinching);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .78f, .5f, 1023);
    CL_Input();
    T_FEQ(cl.viewDef.camerastate[0].distance, 2000, 0.1f);
    T_ASSERT(!touch_pan.pinching);

    /* A genuine opposing pinch after the pan must still zoom. */
    CL_TestPushFinger(SDL_FINGERMOTION, 1, .53f, .5f, 1024);
    CL_TestPushFinger(SDL_FINGERMOTION, 2, .83f, .5f, 1025);
    CL_Input();
    T_ASSERT(touch_pan.pinching);
    T_ASSERT(cl.viewDef.camerastate[0].distance < 2000);
    CL_TestPushFinger(SDL_FINGERUP, 1, .53f, .5f, 1030);
    CL_TestPushFinger(SDL_FINGERUP, 2, .83f, .5f, 1040);
    CL_Input();
    /* Reset the camera before the separate focus-loss scenario. */
    FOR_LOOP(j, 2) cl.viewDef.camerastate[j].distance = 2000;

    /* Focus loss drops a queued pinch even when both fingers are still down. */
    CL_TestPushFinger(SDL_FINGERDOWN, 3, .35f, .5f, 1050);
    CL_TestPushFinger(SDL_FINGERDOWN, 4, .65f, .5f, 1060);
    CL_TestPushFinger(SDL_FINGERMOTION, 3, .25f, .5f, 1070);
    T_EQ(SDL_PushEvent(&focus_lost), 1);
    CL_Input();
    T_FEQ(cl.viewDef.camerastate[0].distance, 2000, 0.1f);
    T_ASSERT(!pinch_motion.pending && !touch_pan.count && !camera_drag.active);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    SDL_SetEventFilter(had_event_filter ? old_event_filter : NULL,
                       had_event_filter ? old_event_filter_data : NULL);
    input = old_input; touch_pan = old_touch; pinch_motion = old_pinch;
    pan_motion = old_pan; camera_drag = old_drag; touch_is_direct = old_direct;
    Key_SetBinding(K_MOUSE1, 0, old_mouse1_binding);
    Key_SetBinding(K_MOUSE2, 0, old_mouse2_binding);
    mouse = old_mouse; re = old_re; cls = old_cls;
    cl = *old_cl; MemFree(old_cl);
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
    CL_TestWorldBounds(false);
}

/* Alternate mouse and direct touch without switching modes, and never let a
 * finger overwrite the coordinates of an active mouse drag. */
TEST(client_input, hybrid_mouse_and_touch_preserve_press_owner) {
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    uint8_t data[512];
    __typeof__(input) old_input = input;
    __typeof__(touch_pan) old_touch = touch_pan;
    mouseEvent_t old_mouse = mouse;
    refExport_t old_re = re;
    struct client_static old_cls = cls;
    bool (*old_direct)(SDL_TouchID) = touch_is_direct;
    UINAME select_binding;
    bool add_down = !Cmd_Exists("+select"), add_up = !Cmd_Exists("-select");
    SDL_Event e;

    memcpy(old_cl, &cl, sizeof(cl));
    strlcpy(select_binding, Key_GetBinding(K_MOUSE1, 0), sizeof(select_binding));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    if (add_down) Cmd_AddCommand("+select", IN_SelectDown);
    if (add_up) Cmd_AddCommand("-select", IN_SelectUp);
    Key_SetBinding(K_MOUSE1, 0, "+select");
    memset(&cl, 0, sizeof(cl));
    input = (__typeof__(input)){ .focus = true };
    memset(&touch_pan, 0, sizeof(touch_pan)); touch_is_direct = CL_TestTouchDirect;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    re.GetWindowSize = CL_TestWindowSize; re.TraceMinimap = CL_TestNoMinimap;
    re.TraceEntity = CL_TestSelectEntity; re.EntitiesInRect = CL_TestNoEntitiesInRect;
    re.TraceLocation = CL_TestNoLocation;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i);
    e = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONDOWN, .button = SDL_BUTTON_LEFT, .x = 200, .y = 210 } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_ASSERT(touch_pan.mouse_buttons && input.select);
    e = (SDL_Event){ .tfinger = { .type = SDL_FINGERDOWN, .touchId = 1, .fingerId = 1,
                                 .x = 0.8f, .y = 0.7f } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_ASSERT(!touch_pan.pointer_down && input.select);
    T_FEQ(mouse.origin.x, 200, 0.001f);
    e.type = SDL_FINGERUP;
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    e = (SDL_Event){ .button = { .type = SDL_MOUSEBUTTONUP, .button = SDL_BUTTON_LEFT,
                                .x = 200, .y = 210 } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_ASSERT(!input.select && !touch_pan.mouse_buttons);

    /* After mouse release, touch works without any input-mode transition. */
    e = (SDL_Event){ .tfinger = { .type = SDL_FINGERDOWN, .touchId = 1, .fingerId = 2,
                                 .x = 0.25f, .y = 0.5f } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_ASSERT(touch_pan.pointer_down && input.select);
    T_FEQ(mouse.origin.x, 256, 0.001f);
    /* Finger motion uses SDL window coordinates and the usual drag path. */
    e = (SDL_Event){ .tfinger = { .type = SDL_FINGERMOTION, .touchId = 1,
                                 .fingerId = 2, .x = 0.35f, .y = 0.55f } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_FEQ(mouse.origin.x, 358, 1.0f);
    /* Real mouse movement cannot steal an active touch selection. */
    e = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 900, .y = 700 } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_FEQ(mouse.origin.x, 358, 1.0f);
    e = (SDL_Event){ .tfinger = { .type = SDL_FINGERUP, .touchId = 1, .fingerId = 2,
                                 .x = 0.35f, .y = 0.55f } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_ASSERT(!input.select && !touch_pan.pointer_down);
    e = (SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 300, .y = 400 } };
    T_EQ(SDL_PushEvent(&e), 1); CL_Input();
    T_FEQ(mouse.origin.x, 300, 0.001f);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    Key_SetBinding(K_MOUSE1, 0, select_binding);
    if (add_down) Cmd_RemoveCommand("+select");
    if (add_up) Cmd_RemoveCommand("-select");
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    input = old_input; touch_pan = old_touch; touch_is_direct = old_direct;
    mouse = old_mouse; re = old_re; cls = old_cls;
    cl = *old_cl; MemFree(old_cl);
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
}

TEST(client_input, pan_uses_configured_surface) {
    refExport_t saved = re;
    float old = Cvar_Value("cl_camera_pan_plane", 0);
    vec3_t point;
    re.TraceLocation = CL_TestTerrain;
    re.TraceCameraPlane = CL_TestPlane;
    pan_terrain = pan_plane = 0;
    Cvar_Set("cl_camera_pan_plane", "0");
    T_ASSERT(CL_TracePan(0, 0, &point));
    T_EQ(pan_terrain, 1); T_EQ(pan_plane, 0); T_FEQ(point.z, 3, 0.001f);
    Cvar_Set("cl_camera_pan_plane", "1");
    T_ASSERT(CL_TracePan(0, 0, &point));
    T_EQ(pan_terrain, 1); T_EQ(pan_plane, 1); T_FEQ(point.z, 6, 0.001f);
    Cvar_SetValue("cl_camera_pan_plane", old);
    re = saved;
}
#endif

#ifdef BZ_TESTS
/* Losing gameplay ownership sends a release once and terminates every held control. */
TEST(client_input, modal_releases_movement_and_drags) {
    uint8_t data[64];
    sizeBuf_t old_msg = cls.netchan.message;
    int old_state = cls.state, old_dest = cls.key_dest;
    inputCmd_t cmd;
    SZ_Init(&cls.netchan.message, data, sizeof(data));
    cls.state = ca_active; cls.key_dest = key_menu;
    input.buttons = input.sent = BZ_MOVE_FORWARD;
    input.select = input.look = camera_drag.active = smart_click_active = true;
    cl.selection.in_progress = true; cam_west = true;
    /* Gameplay owned input last frame: an earlier test whose frame was not ready left the one-shot reset spent, and
     * this frame skipped the release it checks. */
    gamepad_unready_reset = false;
    CL_InputFrame();
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
    T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd));
    T_EQ(cmd.action, BZ_INPUT_MOVE); T_EQ(cmd.move.buttons, 0);
    T_ASSERT(!input.look && !input.select && !camera_drag.active && !smart_click_active && !cam_west);
    T_ASSERT(!cl.selection.in_progress);
    uint32_t size = cls.netchan.message.cursize;
    CL_InputFrame(); T_EQ(cls.netchan.message.cursize, size);
    cls.netchan.message = old_msg; cls.state = old_state; cls.key_dest = old_dest;
}

static struct { int calls, x, y, dy; } cl_test_wheel;
static bool CL_TestWheelMenuMouse(menuMouseEvent_t ev, int x, int y, int32_t param, uint32_t mods) {
    (void)mods;
    if (ev == MENU_MOUSE_SCROLL)
        cl_test_wheel.calls++, cl_test_wheel.x = x, cl_test_wheel.y = y, cl_test_wheel.dy += MENU_MOUSE_PARAM_Y(param);
    return true;
}

/* Right stick scrolls menus at the gamepad cursor without clobbering mouse.origin; menu text-input tracks focus. */
TEST(client_input, gamepad_right_stick_scrolls_menu_at_virtual_cursor) {
    struct client_static old_cls = cls;
    menuExport_t old_menu = menu;
    mouseEvent_t old_mouse = mouse;
    gamepadState_t old_pad = gamepad;
    bool old_menu_text = cl_menu_text_input;
    bool old_unready = gamepad_unready_reset;

    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0);
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    memset(&cl_test_wheel, 0, sizeof(cl_test_wheel));
    memset(&gamepad, 0, sizeof(gamepad));
    gamepad_unready_reset = true;
    cls.state = ca_disconnected;
    cls.key_dest = key_menu;
    menu.MouseEvent = CL_TestWheelMenuMouse;
    mouse.origin = (vec2_t){ 420.0f, 310.0f };

    /* Initial downward tilt fires one scroll-down notch immediately at the virtual cursor. */
    gamepad.ry = 1.0f;
    CL_GamepadModalScroll(0.016f);
    CL_Input();
    T_EQ(cl_test_wheel.calls, 1);
    T_EQ(cl_test_wheel.x, 420);
    T_EQ(cl_test_wheel.y, 310);
    T_EQ(cl_test_wheel.dy, -1);
    T_FEQ(mouse.origin.x, 420.0f, 0.001f);
    T_FEQ(mouse.origin.y, 310.0f, 0.001f);

    /* Holding the stick continues scrolling at cl_gamepad_menu_scroll_rate (10/s -> 2 notches in 0.25s). */
    CL_GamepadModalScroll(0.25f);
    CL_Input();
    T_EQ(cl_test_wheel.dy, -3);

    /* Returning to neutral then tilting up scrolls up immediately. */
    gamepad.ry = 0.0f;
    CL_GamepadModalScroll(0.016f);
    gamepad.ry = -1.0f;
    CL_GamepadModalScroll(0.016f);
    CL_Input();
    T_EQ(cl_test_wheel.dy, -2);

    /* Focus-driven menu text input state tracks edit-box focus rather than staying forced on across every menu. */
    CL_SetMenuTextInput(false, NULL);
    T_ASSERT(!CL_MenuTextInputActive());
    rect_t const box = { 100.0f, 200.0f, 240.0f, 32.0f };
    CL_SetMenuTextInput(true, &box);
    T_ASSERT(CL_MenuTextInputActive());
    CL_SetMenuTextInput(false, NULL);
    T_ASSERT(!CL_MenuTextInputActive());

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
    gamepad_unready_reset = old_unready;
    cl_menu_text_input = old_menu_text;
    gamepad = old_pad; mouse = old_mouse; menu = old_menu; cls = old_cls;
}
#include "cl_gamepad_test.inc"
#include "cl_gamepad_paddle_test.inc"
#include "cl_gamepad_trackpads_test.inc"
#include "cl_gamepad_layers_test.inc"
#include "cl_player_bindings_test.inc"
#endif
