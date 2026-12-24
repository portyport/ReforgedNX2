/* The keys the player holds, told to a game whose map reads the keyboard (RDF_SCRIPT_KEYS). */
#include "cl_input_local.h"
#include "ui_layout.h"

/* Who holds a key: the keyboard, a button of the controller and its stick may do so at once. */
static uint8_t script_held[256]; /* by Windows virtual-key code: SCRIPT_KEY_* bits */

static void CL_HoldScriptKey(uint32_t code, uint32_t by, bool down) {
    char command[24];
    if (!code || code >= sizeof(script_held)) return;
    uint8_t const before = script_held[code], after = down ? before | by : before & ~by;
    script_held[code] = after;
    if (!before == !after || cls.state != ca_active) return;
    snprintf(command, sizeof(command), "key %u %d", (unsigned)code, after != 0);
    Cmd_ForwardToServer(command);
}

/* The keys that move: the number pad's, the arrows and what stands around them. */
static uint32_t CL_NavigationCode(SDL_Keycode sym) {
    static struct { SDL_Keycode sym; uint8_t code; } const codes[] = {
        { SDLK_BACKSPACE, 0x08 }, { SDLK_TAB, 0x09 }, { SDLK_RETURN, 0x0D }, { SDLK_PAUSE, 0x13 }, { SDLK_CAPSLOCK, 0x14 },
        { SDLK_ESCAPE, 0x1B }, { SDLK_SPACE, 0x20 }, { SDLK_PAGEUP, 0x21 }, { SDLK_PAGEDOWN, 0x22 }, { SDLK_END, 0x23 },
        { SDLK_HOME, 0x24 }, { SDLK_LEFT, 0x25 }, { SDLK_UP, 0x26 }, { SDLK_RIGHT, 0x27 }, { SDLK_DOWN, 0x28 },
        { SDLK_PRINTSCREEN, 0x2C }, { SDLK_INSERT, 0x2D }, { SDLK_DELETE, 0x2E }, { SDLK_LGUI, 0x5B }, { SDLK_RGUI, 0x5C },
        { SDLK_KP_0, 0x60 }, { SDLK_KP_MULTIPLY, 0x6A }, { SDLK_KP_PLUS, 0x6B }, { SDLK_KP_MINUS, 0x6D },
        { SDLK_KP_PERIOD, 0x6E }, { SDLK_KP_DIVIDE, 0x6F }, { SDLK_KP_ENTER, 0x0D }, { SDLK_LSHIFT, 0xA0 },
        { SDLK_RSHIFT, 0xA1 }, { SDLK_LCTRL, 0xA2 }, { SDLK_RCTRL, 0xA3 }, { SDLK_LALT, 0xA4 }, { SDLK_RALT, 0xA5 },
        { SDLK_SEMICOLON, 0xBA }, { SDLK_EQUALS, 0xBB }, { SDLK_COMMA, 0xBC }, { SDLK_MINUS, 0xBD }, { SDLK_PERIOD, 0xBE },
        { SDLK_SLASH, 0xBF }, { SDLK_LEFTBRACKET, 0xDB }, { SDLK_BACKSLASH, 0xDC }, { SDLK_RIGHTBRACKET, 0xDD },
        { SDLK_QUOTE, 0xDE },
    };
    FOR_LOOP(i, sizeof(codes) / sizeof(*codes)) if (codes[i].sym == sym) return codes[i].code;
    return 0;
}

uint32_t CL_ScriptKeyCode(SDL_Keycode sym) {
    if (sym >= SDLK_a && sym <= SDLK_z) return (uint32_t)('A' + (sym - SDLK_a));
    if (sym >= SDLK_0 && sym <= SDLK_9) return (uint32_t)('0' + (sym - SDLK_0));
    if (sym >= SDLK_KP_1 && sym <= SDLK_KP_9) return 0x61u + (uint32_t)(sym - SDLK_KP_1);
    if (sym >= SDLK_F1 && sym <= SDLK_F12) return 0x70u + (uint32_t)(sym - SDLK_F1);
    return CL_NavigationCode(sym);
}

/* A key let go of is always told; one goes down for the map only where it would play the game. */
void CL_ScriptKeyboard(SDL_Keycode sym, bool down) {
    if (down && (!(cl.playerstate.rdflags & RDF_SCRIPT_KEYS) || !CL_GameplayInputReady() || CL_FrameEditActive())) return;
    CL_HoldScriptKey(CL_ScriptKeyCode(sym), SCRIPT_KEY_KEYBOARD, down);
}

/* A map that hid the command card and reads the keyboard is played with its keys: the D-pad is the arrow keys, the
 * left stick and the triggers W, A, S and D. Everything else the controller does stays. */
static bool CL_PadPlaysKeys(void) {
    return (cl.playerstate.rdflags & RDF_SCRIPT_KEYS) && (cl.playerstate.uiflags & (1u << LAYER_COMMANDBAR)) &&
           CL_GameplayInputReady();
}

bool CL_ScriptPadButton(int key, bool down) {
    uint32_t const code = key == K_JOY_DPUP ? 0x26 : key == K_JOY_DPDOWN ? 0x28 : key == K_JOY_DPLEFT ? 0x25 :
                          key == K_JOY_DPRIGHT ? 0x27 : key == K_JOY_RT ? 'W' : key == K_JOY_LT ? 'S' : 0;
    if (!code || (down ? !CL_PadPlaysKeys() : !(script_held[code] & SCRIPT_KEY_BUTTON))) return false;
    CL_HoldScriptKey(code, SCRIPT_KEY_BUTTON, down);
    return true;
}

void CL_ScriptPadStick(vec2_t stick) {
    static struct { char code; int8_t x, y; } const ways[] = { { 'W', 0, -1 }, { 'A', -1, 0 }, { 'S', 0, 1 }, { 'D', 1, 0 } };
    bool const plays = (stick.x || stick.y) && CL_PadPlaysKeys();
    FOR_LOOP(i, 4) {
        uint8_t const code = (uint8_t)ways[i].code;
        float const push = stick.x * ways[i].x + stick.y * ways[i].y;
        /* It takes less to keep a key down than to press it, so a resting thumb does not make it flutter. */
        bool const down = plays && push > (script_held[code] & SCRIPT_KEY_STICK ? 0.3f : 0.45f);
        if (down != !!(script_held[code] & SCRIPT_KEY_STICK)) CL_HoldScriptKey(code, SCRIPT_KEY_STICK, down);
    }
}

void CL_ReleaseScriptKeys(void) {
    FOR_LOOP(code, sizeof(script_held))
        if (script_held[code]) CL_HoldScriptKey(code, SCRIPT_KEY_KEYBOARD | SCRIPT_KEY_BUTTON | SCRIPT_KEY_STICK, false);
}
