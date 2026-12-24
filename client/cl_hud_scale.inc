/* cl_hud_scale.inc: HUD Scale and HUD Sidepanels. The console's layers are laid out as authored and drawn, and picked,
 * grown about the screen edge each part is docked at, so their frames keep their places in one another and text grows
 * with them. Included by cl_scrn.c. */
#define HUD_SCALE_MIN 70 // percent
#define HUD_SCALE_MAX 125
#define HUD_DOCK_SPLIT 0.3f // UI units: a frame centred above this is docked at the top, one below at the bottom

static bool hud_canvas_scaled; // the renderer holds a grown canvas

static bool SCR_IsHudLayer(uint32_t layer) {
    return layer == LAYER_CONSOLE || layer == LAYER_COMMANDBAR || layer == LAYER_INFOPANEL ||
           layer == LAYER_INVENTORY || layer == LAYER_UNIT_SHORTCUTS || layer == LAYER_PORTRAIT;
}

/* No larger than keeps the 4:3 console inside the window. A cinematic borrows the portrait layer for a presentation
 * of its own, which stays as authored. */
float SCR_HudScale(void) {
    float const most = CL_Canvas()->scene.w / UI_BASE_WIDTH;
    int const percent = Cvar_Integer("cl_hud_scale", 100);
    float const k = (float)MAX(HUD_SCALE_MIN, MIN(percent, HUD_SCALE_MAX)) / 100.0f;
    return SCR_LayoutLayerVisible(LAYER_CINEMATIC) ? 1.0f : MIN(k, MAX(most, 1.0f));
}

/* The point of the screen that stays where it is as the part with this rectangle grows. */
static vec2_t SCR_HudPivot(uint32_t layer, rect_t const *at) {
    float const w = CL_Canvas()->scene.w, x = at->x + at->w * 0.5f, y = at->y + at->h * 0.5f;
    float const middle = w * 0.5f;
    if (layer == LAYER_UNIT_SHORTCUTS) return MAKE(vec2_t, 0, 0);
    /* The full-width HUD has parts docked at both sides as well. */
    float const px = !CL_Canvas()->full_width ? middle : x < w / 3 ? 0 : x > w * 2 / 3 ? w : middle;
    return MAKE(vec2_t, px, y > HUD_DOCK_SPLIT ? UI_BASE_HEIGHT : 0);
}

static float SCR_HudFactor(uint32_t layer) { return SCR_IsHudLayer(layer) ? SCR_HudScale() : 1.0f; }

/* A rectangle of the layout where it shows on the screen, in UI units. */
static rect_t SCR_HudRect(uint32_t layer, rect_t const *rect) {
    float const k = SCR_HudFactor(layer);
    vec2_t const p = SCR_HudPivot(layer, rect);
    return MAKE(rect_t, p.x + (rect->x - p.x) * k, p.y + (rect->y - p.y) * k, rect->w * k, rect->h * k);
}

/* The pointer in the layout's units, as this rectangle's part sees it. */
static vec2_t SCR_HudPoint(uint32_t layer, rect_t const *rect, vec2_t const *point) {
    float const k = SCR_HudFactor(layer);
    vec2_t const p = SCR_HudPivot(layer, rect);
    return MAKE(vec2_t, p.x + (point->x - p.x) / k, p.y + (point->y - p.y) / k);
}

/* Draws what follows as the part with this rectangle. NULL: the screen's own canvas again. */
static void SCR_HudCanvas(uint32_t layer, rect_t const *at) {
    float const k = at ? SCR_HudFactor(layer) : 1.0f;
    rect_t scene = CL_Canvas()->scene;
    if ((k == 1.0f && !hud_canvas_scaled) || !re.SetUIScene) return;
    hud_canvas_scaled = k != 1.0f;
    if (hud_canvas_scaled) {
        vec2_t const p = SCR_HudPivot(layer, at);
        scene.x = p.x * (1.0f - 1.0f / k), scene.y = p.y * (1.0f - 1.0f / k);
        scene.w /= k, scene.h /= k;
    }
    re.SetUIScene(&scene);
}

/* The minimap is docked at the bottom left of the console; the renderer keeps its rectangle in layout units. */
bool CL_TraceMinimap(float x, float y, vec2_t *world) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (SCR_HudScale() == 1.0f || !canvas->window.width || !canvas->window.height) return re.TraceMinimap(x, y, world);
    vec2_t const at = SCR_ScreenToUI((int)x, (int)y);
    rect_t const corner = { canvas->full_width ? 0 : canvas->scene.w * 0.5f, UI_BASE_HEIGHT, 0, 0 };
    vec2_t const layout = SCR_HudPoint(LAYER_CONSOLE, &corner, &at);
    return re.TraceMinimap(layout.x * canvas->window.width / canvas->scene.w,
                           layout.y * canvas->window.height / canvas->scene.h, world);
}

/* HUD Sidepanels: the wall art 3.0's console hangs outside the 4:3 root, left and right of it on a wide window. Off, and
 * always in the Reforged graphics: neither drawn nor in the pointer's way, and the map shows there. */
static bool SCR_HudSidepanel(uiFrame_t const *frame, uint32_t layer) {
    if (layer != LAYER_CONSOLE || frame->flags.type != FT_TEXTURE || CL_Canvas()->full_width ||
        (Cvar_Integer("cl_hud_sidepanels", 1) && !Cvar_Integer("fs_graphics", 0))) return false;
    rect_t const root = SCR_LayoutSceneRect(), *at = SCR_LayoutRect(frame);
    return at->w > 0.0f && (at->x + at->w <= root.x + 0.002f || at->x >= root.x + root.w - 0.002f);
}

#ifdef BZ_TESTS
#include "test.h"

/* A docked part grows about its own edge, and the pointer is taken back to where the layout has the button. */
TEST(client_hud, hud_scale_grows_from_the_dock_and_picks_back) {
    int const old = Cvar_Integer("cl_hud_scale", 100);
    rect_t const card = { UI_BASE_WIDTH * 0.5f, 0.5f, 0.04f, 0.04f }, bar = { 0.1f, 0.01f, 0.1f, 0.02f };
    Cvar_Set("cl_hud_scale", "80");
    float const k = SCR_HudScale();
    rect_t const shown = SCR_HudRect(LAYER_COMMANDBAR, &card), top = SCR_HudRect(LAYER_CONSOLE, &bar);
    vec2_t const at = { shown.x + shown.w * 0.5f, shown.y + shown.h * 0.5f };
    vec2_t const back = SCR_HudPoint(LAYER_COMMANDBAR, &card, &at);
    T_FEQ(k, 0.8f, 0.0001f);
    T_FEQ(UI_BASE_HEIGHT - shown.y, (UI_BASE_HEIGHT - card.y) * k, 0.0001f);
    T_FEQ(top.y, bar.y * k, 0.0001f);
    T_ASSERT(Rect_contains(&card, &back));
    T_FEQ(SCR_HudRect(LAYER_MESSAGE, &card).w, card.w, 0.0001f);
    Cvar_Set("cl_hud_scale", old == 100 ? "100" : "70");
}
#endif
