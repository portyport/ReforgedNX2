/* The verbs of the Handheld profile (share/warcraft-3/pad_handheld.cfg), which plays like a mouse and a keyboard:
 * +padlayer N   while held, the other buttons do what the binding column N says (1 Shift, 2 Ctrl, 4 Alt; two held layers
 *               add up). Tapped alone, the layer button does its own entry of that column.
 * +padmouse N   the left (1) or right (2) mouse button at the pointer, held as long as the button is
 * +padshift     Shift: queues orders, adds to the selection
 * +padgroup N   control group N: tapped selects it, held saves the selection in it
 * padcommand C  the command card's button with the command C (CmdAttack)
 * +padkey K     the keyboard's key K, named as `bind` names it, held as long as the button is
 * Their arguments come before the key and the time CL_GamepadRunBound adds. */
#define PAD_LAYER_TAP_MS 400

static int CL_PadVerbArg(int index) { return Cmd_Argc() > index ? atoi(Cmd_Argv(index)) : 0; }
static uint32_t CL_PadVerbTime(int index) {
    return Cmd_Argc() > index ? (uint32_t)strtoul(Cmd_Argv(index), NULL, 10) : SDL_GetTicks();
}

static void CL_PadLayer_f(void) {
    uint32_t const layer = CL_PadVerbArg(1) & KEY_MOD_MASK, time = CL_PadVerbTime(3);
    int const key = CL_PadVerbArg(2);
    if (!layer || (layer & (layer - 1)) || key <= 0 || key >= MAX_KEYS) return;
    if (Cmd_Argv(0)[0] == '+') {
        gamepad.layer_used = (gamepad.layer_used | gamepad.layers) & ~layer; /* one more button makes the others a hold */
        gamepad.layers |= layer;
        gamepad.layer_ms[layer >> 1] = time;
        return;
    }
    bool const tapped = gamepad.layers & ~gamepad.layer_used & layer && time - gamepad.layer_ms[layer >> 1] < PAD_LAYER_TAP_MS;
    gamepad.layers &= ~layer;
    cstring_t const own = Key_GetBinding((keyCode_t)key, layer);
    if (tapped && !gamepad.releasing && CL_GameplayInputReady() && *own && *own != '+') Cmd_ExecuteString(own);
}

/* B on the command card: autocast where the focused button has it, else out of the menu or off the card. */
static bool CL_PadCardLeave(uint32_t time) {
    if (!CL_PadCardReady() || !SCR_PadCardSteered()) return false;
    if (SCR_PadCardSecondary()) return true;
    if (!SCR_PadCardMenu()) return SCR_PadCardWant(false);
    CL_InputKeyEvent(K_ESCAPE, 0, true, time);
    CL_InputKeyEvent(K_ESCAPE, 0, false, time);
    return true;
}

static void CL_PadMouse_f(void) {
    bool const down = Cmd_Argv(0)[0] == '+', right = CL_PadVerbArg(1) == 2;
    uint32_t const bit = right ? 2 : 1;
    uint8_t const button = right ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT;
    if (down) {
        if (gamepad.mouse & bit) return;
        CL_GamepadPrepareCursor();
        if (right && CL_GamepadModal()) { /* a menu has no right button: back */
            CL_InputKeyEvent(K_ESCAPE, 0, true, CL_PadVerbTime(3));
            CL_InputKeyEvent(K_ESCAPE, 0, false, CL_PadVerbTime(3));
            return;
        }
        if (right && CL_PadCardLeave(CL_PadVerbTime(3))) return;
        if (!right && CL_PadCardTakesA()) {
            gamepad.card_a = true;
            SCR_PadCardHold(true);
            return;
        }
        gamepad.mouse |= bit;
        CL_GamepadDispatchPointer(SDL_MOUSEBUTTONDOWN, button, (int)mouse.origin.x, (int)mouse.origin.y);
        return;
    }
    if (!right && gamepad.card_a) {
        bool const press = CL_PadCardTakesA() && !gamepad.releasing;
        gamepad.card_a = false;
        SCR_PadCardHold(false);
        if (press) SCR_PadCardPress();
        return;
    }
    if (!(gamepad.mouse & bit)) return;
    gamepad.mouse &= ~bit;
    /* A pad that went away lets go beside every control, so nothing is pressed by it. */
    vec2_t const at = gamepad.releasing ? (vec2_t){ -1, -1 } : mouse.origin;
    CL_GamepadDispatchPointer(SDL_MOUSEBUTTONUP, button, (int)at.x, (int)at.y);
}

static void CL_PadShift_f(void) {
    SDL_Keymod const mods = SDL_GetModState();
    if (Cmd_Argv(0)[0] == '+') { SDL_SetModState(mods | KMOD_LSHIFT); return; }
    SDL_SetModState(mods & ~KMOD_LSHIFT);
    CL_SendOrderQueueReleaseOnShiftUp(SDLK_LSHIFT, mods);
}

static void CL_PadGroup_f(void) {
    int const group = CL_PadVerbArg(1);
    char command[24];
    if (group < 0 || group > 9) return;
    if (Cmd_Argv(0)[0] == '+') {
        gamepad.group = group + 1;
        gamepad.group_ms = CL_PadVerbTime(3);
        return;
    }
    if (gamepad.group != group + 1) return; /* saved already */
    gamepad.group = 0;
    if (gamepad.releasing || !CL_GameplayInputReady()) return;
    snprintf(command, sizeof(command), "group %d", group);
    Cmd_ExecuteString(command);
}

static void CL_PadCommand_f(void) {
    if (Cmd_Argc() == 2 && CL_GameplayInputReady() && CL_GamepadPointerReady()) SCR_GamepadPressCommand(Cmd_Argv(1));
}

static void CL_PadKey_f(void) {
    keyCode_t const key = Key_Named(Cmd_Argv(1));
    if (Cmd_Argc() < 2 || !key || key >= K_JOY_A) return;
    CL_InputKeyEvent(key, 0, Cmd_Argv(0)[0] == '+', CL_PadVerbTime(3));
}

/* The pointer's stick has a round dead zone, so a slow diagonal does not snap to a side. */
static vec2_t CL_PadPointerStick(void) {
    float const length = hypotf(gamepad.tilt.x, gamepad.tilt.y);
    float const dead = MIN(0.9f, MAX(0.0f, Cvar_Value("cl_gamepad_deadzone", 0.2f)));
    if (length <= dead) return (vec2_t){ 0 };
    float const scale = (length - dead) / (1.0f - dead) / length;
    return (vec2_t){ gamepad.tilt.x * scale, gamepad.tilt.y * scale };
}

/* cl_gamepad_camera 1: the camera's stick is the arrow keys, full speed from half its way on, in eight directions. */
static vec2_t CL_PadCameraStick(void) {
    if (Cvar_Integer("cl_gamepad_camera", 0) != 1) return (vec2_t){ gamepad.rx, gamepad.ry };
    float const dead = MIN(0.9f, MAX(0.0f, Cvar_Value("cl_gamepad_deadzone", 0.2f)));
    float const half = MAX(0.0f, (0.5f - dead) / (1.0f - dead)); /* rx and ry begin at the dead zone */
    return (vec2_t){ (gamepad.rx > half) - (gamepad.rx < -half), (gamepad.ry > half) - (gamepad.ry < -half) };
}

/* A Joy-Con 2 sliding on a table is the system's mouse: the console's SDL (port/switch2/src/nx_input.c) reads the hint,
 * its speed in percent, 0 for no mouse. */
static void CL_PadJoyConMouse(void) {
    static int told = -1;
    int const speed = Cvar_Integer("cl_joycon_mouse", 1) ? MIN(400, MAX(25, Cvar_Integer("cl_joycon_mouse_speed", 100))) : 0;
    char value[8];
    if (speed == told) return;
    told = speed;
    snprintf(value, sizeof(value), "%d", speed);
    SDL_SetHint(JOYCON_MOUSE_HINT, value);
}

/* Once a frame: a group button held long enough saves the group, and says so. */
static void CL_PadLayersFrame(void) {
    char text[32];
    if (!gamepad.group || !CL_GameplayInputReady() ||
        SDL_GetTicks() - gamepad.group_ms < (uint32_t)MAX(0, Cvar_Integer("cl_gamepad_group_hold_ms", 550))) return;
    snprintf(text, sizeof(text), "group assign %d", gamepad.group - 1);
    Cmd_ExecuteString(text);
    snprintf(text, sizeof(text), "Group %d saved", gamepad.group - 1);
    SCR_ShowLocalNotification(text);
    gamepad.group = 0;
}

static void CL_RegisterPadLayers(void) {
    Cvar_GetD("cl_gamepad_sticks", "0", CVAR_ARCHIVE | CVAR_UI,
              "0=the left stick moves the camera, the right one aims; 1=the left stick moves the pointer, the right one the camera");
    Cmd_AddCommand("+padkey", CL_PadKey_f); Cmd_AddCommand("-padkey", CL_PadKey_f);
    Cmd_AddCommand("+padlayer", CL_PadLayer_f); Cmd_AddCommand("-padlayer", CL_PadLayer_f);
    Cmd_AddCommand("+padmouse", CL_PadMouse_f); Cmd_AddCommand("-padmouse", CL_PadMouse_f);
    Cmd_AddCommand("+padshift", CL_PadShift_f); Cmd_AddCommand("-padshift", CL_PadShift_f);
    Cmd_AddCommand("+padgroup", CL_PadGroup_f); Cmd_AddCommand("-padgroup", CL_PadGroup_f);
    Cmd_AddCommand("padcommand", CL_PadCommand_f);
}
