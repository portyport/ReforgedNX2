#ifndef UI_CANVAS_H
#define UI_CANVAS_H

#include "common/shared.h"
#include "common/ui_constants.h"

#define UI_CANVAS_FULL_WIDTH_MIN_W (UI_BASE_WIDTH + 0.03f) // UI units; minimum scene width so edge-docked wings and centered panel never overlap

/* One resolver for renderer projection, client layout/pointer coordinates and glue scenes.  Aspects at or
 * below UI_MIN_ASPECT keep the authored scene (narrower windows squash it, as retail does); wider windows
 * either keep stretching it (UI_CANVAS_STRETCH) or widen it to UI_BASE_HEIGHT * aspect.  In full-width HUD
 * mode, any aspect wide enough to separate the docked clusters widens the scene and sets full_width=true. */
static inline uiCanvas_t UI_ResolveCanvasMode(size2_t window, UICANVASPOLICY policy, bool full_width) {
    uiCanvas_t canvas = { .scene = { 0, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT }, .window = window, .policy = policy };
    float aspect = window.height ? (float)window.width / (float)window.height : 0.0f;
    float widened = aspect > UI_MIN_ASPECT ? UI_BASE_HEIGHT * aspect : UI_BASE_WIDTH;
    canvas.full_width = full_width && widened >= UI_CANVAS_FULL_WIDTH_MIN_W;
    if (canvas.full_width) canvas.policy = UI_CANVAS_EXPAND_CENTER;
    if (canvas.policy != UI_CANVAS_STRETCH && aspect > UI_MIN_ASPECT) canvas.scene.w = widened;
    canvas.root = canvas.scene;
    if (canvas.policy == UI_CANVAS_EXPAND_CENTER && canvas.scene.w > UI_BASE_WIDTH)
        canvas.root = MAKE(rect_t, (canvas.scene.w - UI_BASE_WIDTH) * 0.5f, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT);
    return canvas;
}

static inline uiCanvas_t UI_ResolveCanvas(size2_t window, UICANVASPOLICY policy) {
    return UI_ResolveCanvasMode(window, policy, false);
}

#endif
