#ifndef cl_input_local_h
#define cl_input_local_h

#include "client.h"
#include "ui_layout.h"

#include <SDL2/SDL.h>

/* Cmd_TokenizeString's 64-token limit includes the command name. */
#define CL_SELECTION_CANDIDATE_LIMIT (MAX_SELECTED_ENTITIES - 1u)

/* Controller input owns one relative touch contact. The pointer itself always lives in mouse.origin. */
typedef struct {
    vec2_t last;
    int pad, finger;
    bool touching, active;
} padCursor_t;

#define JOYCON_MOUSE_HINT "BZ_JOYCON_MOUSE" // also in port/switch2/src/nx_input.c
bool CL_PadCursorStick(padCursor_t *cursor, vec2_t stick, float dt);
#if !defined(__EMSCRIPTEN__) && SDL_VERSION_ATLEAST(2, 0, 14)
bool CL_PadCursorTouch(padCursor_t *cursor, SDL_ControllerTouchpadEvent const *event);
#endif

/* Commands share a typed controller contract; each game decides how its player can move. One goes out with the next
 * packet and is lost with it. */
static inline void CL_SendInput(inputCmd_t const *cmd) {
    MSG_WriteByte(&cls.netchan.message, clc_input);
    MSG_WriteInput(&cls.netchan.message, cmd);
}

bool CL_InputFocused(void);

/* The world and its HUD are there to be pointed at: the window has the focus, and no dialog, cinematic or loading screen
 * is up. An order needs the keyboard as well (CL_GameplayInputReady). */
static inline bool CL_PointerInGame(void) {
    return CL_InputFocused() && cls.state == ca_active && cl.playerstate.client_ui_state == CLIENT_UI_GAME &&
           !SCR_LayoutModalActive() && !CL_WindowModalActive();
}

cstring_t CL_HeldOrderWords(void);
void CL_UpdateCursorGrab(void);
void CL_SetCameraPosition(vec2_t position);

void CL_ResetInput(void);
uint32_t CL_SelectionLimit(void);
void CL_ApplySelection(uint32_t const *ids, uint32_t n);
void CL_ApplySelectionCandidates(uint32_t const *ids, uint32_t n);
void CL_SelectBox(uint32_t const *ids, uint32_t n, bool add);

/* Minimap click-to-move-camera. Returns true if the click was on the minimap
 * (and the camera was recentered). No-op / false without a minimap. */
bool CL_TryMinimapClick(float x, float y);
void CL_UpdateMinimapDrag(float x, float y);
void CL_EndMinimapDrag(void);
bool CL_MinimapKeyEvent(int key, bool repeat);

/* cl_script_keys.c: what a map that reads the keyboard is told; codes are Windows' virtual keys, common.j's oskeytype */
enum { SCRIPT_KEY_KEYBOARD = 1, SCRIPT_KEY_BUTTON = 2, SCRIPT_KEY_STICK = 4 };
uint32_t CL_ScriptKeyCode(SDL_Keycode sym);
void CL_ScriptKeyboard(SDL_Keycode sym, bool down);
bool CL_ScriptPadButton(int key, bool down); /* true when the button is the map's */
void CL_ScriptPadStick(vec2_t stick);
void CL_ReleaseScriptKeys(void);
/* cl_script_mouse.c: the same for the mouse; `button` is SDL's number, which is common.j's mousebuttontype */
void CL_ScriptMousePlace(void);
void CL_ScriptMouseButton(uint32_t button, bool down);
void CL_ReleaseScriptMouse(void);

/* cl_hud_options.inc: one key or mouse button pressed in a game, for Actions per minute; `time` is SDL's clock */
void CL_ApmAction(uint32_t time);

#endif
