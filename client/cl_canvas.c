/*
 * cl_canvas.c — UI canvas: the layer between SDL window geometry and everything drawn in authored UI units.
 *
 * Owns the scene the renderer projects, the HUD root the layout solver anchors to and the pointer mapping
 * (docs/architecture/ui-canvas.md).  Window changes re-resolve the canvas immediately, so every frame lays out
 * against the current window and nothing is remounted during an interactive resize.  The server is never told:
 * what it authors does not depend on the window.
 */
#include "client.h"
#include "common/ui_canvas.h"

static uiCanvas_t canvas;        // canvas for the current window; drives layout, projection and input every frame
static UICANVASPOLICY base_policy; // data-driven policy from CL_GameCanvasPolicy before full-width HUD override
static bool sent_full_width;     // last full-width HUD flag reported to the server (classic=false by default)

static cstring_t const canvas_policy_names[] = { "stretch", "expand", "expand-center" };

static bool CL_CanvasFullWidthMode(void) { return Cvar_Integer("ui_hud_mode", 0) != 0; }

static void CL_CanvasPush(void) {
    if (re.SetUIScene) re.SetUIScene(&canvas.scene);
}

static size2_t CL_CanvasWindowSize(void) {
    return re.GetWindowSize ? re.GetWindowSize() : (size2_t){ 0, 0 };
}

static void CL_CanvasSyncHud(void) {
    if (cls.state != ca_active || canvas.full_width == sent_full_width) return;
    sent_full_width = canvas.full_width;
    Cmd_ForwardToServer(sent_full_width ? "ui_hud 1" : "ui_hud 0");
}

/* The mounted archives decide the policy; an edition switch changes which archives are visible, so
 * CL_RebuildMenu resolves again. */
void CL_CanvasResolvePolicy(void) {
    UICANVASPOLICY policy = CL_GameCanvasPolicy();
    if (policy != base_policy) fprintf(stderr, "UI canvas: %s policy\n", canvas_policy_names[policy]);
    base_policy = policy;
    canvas = UI_ResolveCanvasMode(canvas.window, base_policy, CL_CanvasFullWidthMode());
    CL_CanvasPush();
}

void CL_CanvasInit(void) {
    base_policy = CL_GameCanvasPolicy();
    sent_full_width = false;
    canvas = UI_ResolveCanvasMode(CL_CanvasWindowSize(), base_policy, CL_CanvasFullWidthMode());
    fprintf(stderr, "UI canvas: %s policy\n", canvas_policy_names[canvas.policy]);
    CL_CanvasPush();
}

/* Re-resolve against the current window and hand the scene to the renderer.  SDL window events call it inside
 * CL_Input, before the same poll pass delivers the mouse events that hit-test against the canvas; the client
 * frame calls it too, for sizes that change without an event (vid_apply, platforms that resize silently) and
 * for live ui_hud_mode toggles.  Classic mode stays client-only and forwards nothing across 4:3 resizes. */
void CL_CanvasWindowChanged(void) {
    size2_t window = CL_CanvasWindowSize();
    if (!window.width || !window.height) return;
    canvas = UI_ResolveCanvasMode(window, base_policy, CL_CanvasFullWidthMode());
    CL_CanvasPush();
    CL_CanvasSyncHud();
}

/* Begin authors the HUD from scratch; report full-width mode ahead of begin when active so the first console
 * write already uses the Modern layout (classic clients default to 0 and send nothing). */
void CL_CanvasWriteHud(void) {
    size2_t window = CL_CanvasWindowSize();
    if (!window.width || !window.height) window = canvas.window;
    if (window.width && window.height) {
        canvas = UI_ResolveCanvasMode(window, base_policy, CL_CanvasFullWidthMode());
        CL_CanvasPush();
    }
    sent_full_width = canvas.full_width;
    if (!sent_full_width) return;
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    MSG_WriteString(&cls.netchan.message, "ui_hud 1");
}

uiCanvas_t const *CL_Canvas(void) { return &canvas; }
