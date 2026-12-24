/* The pointer and its buttons, told to a game whose map reads the mouse (RDF_SCRIPT_MOUSE). */
#include "cl_input_local.h"
#include "cl_replay.h"

#define SCRIPT_MOUSE_MSEC 33 /* between two places: three in a tick of the game, so a moving pointer is never a tick old */

static struct {
    char place[80];
    uint32_t at, buttons; /* the buttons the game was told of, 1 << SDL_BUTTON_* */
} script_mouse;

static bool CL_ScriptWantsMouse(void) {
    return cls.state == ca_active && (cl.playerstate.rdflags & RDF_SCRIPT_MOUSE) && !CL_ReplayActive();
}

/* `mouse <x> <y> <over> <world x> <world y> <entity>`: the place in ten thousandths of a frame unit from the bottom left
 * corner of the 4:3 interface; `over` is 1 where the pointer is on the world and not on the interface. */
static void CL_TellScriptMouse(void) {
    char place[sizeof(script_mouse.place)];
    vec2_t const at = CL_FramePoint((int)mouse.origin.x, (int)mouse.origin.y);
    vec3_t world = { 0 };
    bool const over = CL_GameplayInputReady() && !CL_MouseOverGameplayUI() &&
        re.TraceLocation(&cl.viewDef, mouse.origin.x, mouse.origin.y, &world);
    snprintf(place, sizeof(place), "mouse %d %d %d %d %d %u", (int)lroundf(at.x * 10000.0f), (int)lroundf(at.y * 10000.0f),
             over, (int)lroundf(world.x), (int)lroundf(world.y), over ? (unsigned)cl.hover_entity : 0u);
    if (!strcmp(place, script_mouse.place)) return;
    strlcpy(script_mouse.place, place, sizeof(script_mouse.place));
    Cmd_ForwardToServer(place);
}

/* Once a picture, after its input. */
void CL_ScriptMousePlace(void) {
    uint32_t const now = CL_RealTime();
    if (!CL_ScriptWantsMouse()) {
        *script_mouse.place = '\0';
        return;
    }
    if (*script_mouse.place && now - script_mouse.at < SCRIPT_MOUSE_MSEC) return;
    script_mouse.at = now;
    CL_TellScriptMouse();
}

/* A button is told where it is pressed. One let go of is always told; one goes down only in the game's own view. */
void CL_ScriptMouseButton(uint32_t button, bool down) {
    char command[24];
    uint32_t const bit = 1u << button;
    if (button < SDL_BUTTON_LEFT || button > SDL_BUTTON_RIGHT || !(script_mouse.buttons & bit) == !down) return;
    if (down && (!CL_ScriptWantsMouse() || !CL_GameplayInputReady())) return;
    script_mouse.buttons ^= bit;
    if (!CL_ScriptWantsMouse()) return;
    CL_TellScriptMouse();
    snprintf(command, sizeof(command), "mousebutton %u %d", (unsigned)button, down);
    Cmd_ForwardToServer(command);
}

void CL_ReleaseScriptMouse(void) {
    for (uint32_t button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_RIGHT; button++) CL_ScriptMouseButton(button, false);
}
