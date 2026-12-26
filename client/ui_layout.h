/*
 * ui_layout.h — Server-authored layout system header.
 *
 * This header provides only what the layout draw system needs:
 * layout frames (uiFrame_t const *), renderer, player state, and constants.
 * It does NOT include FDF types (FRAMEDEF, uiFrameDef_s, etc.).
 */
#ifndef ui_layout_h
#define ui_layout_h

#include "common/shared.h"
#include "client/client.h"
#include "client/menu.h"
#include "client/model_matrix.h"

/* Layout frame draw function pointer */
typedef void (*layoutDrawFunc_t)(uiFrame_t const *frame, rect_t const *screen);

/* One mouse event for the authored layout; mods are the KEY_MOD_* bits held with it, which a command button's order
 * turns into words (CL_OrderModifierWords). */
typedef struct {
    menuMouseEvent_t event;
    int x, y;
    int32_t param;
    uint32_t mods;
} layoutMouseEvent_t;

/* Layout system functions (implemented in cl_unit_layout.c) */
void SCR_SetLayoutLayer(uint32_t layer, handle_t data);
void SCR_ClearLayoutLayer(uint32_t layer);
void SCR_ReleaseLayoutCameraEvents(uint32_t layer);
void SCR_ReleaseWindowCameraEvents(uintptr_t window_namespace);
void SCR_SetLayoutRoot(rect_t const *root);
rect_t SCR_LayoutSceneRect(void);
float SCR_UICanvasWidth(void);
vec2_t SCR_ScreenToUI(int x, int y);
bool SCR_LayoutFrameHasClickCommand(uiFrame_t const *frame);
void SCR_LayoutSendFrameCommand(uiFrame_t const *frame);
void SCR_LayoutSetPointer(handle_t layout, uint32_t number, bool down);
void SCR_LayoutPrepare(handle_t layout, rect_t const *root);
void SCR_WindowPrepare(handle_t layout, rect_t const *root);
void SCR_WindowSetCameraNamespace(uintptr_t window_namespace);
bool SCR_WindowLayoutIsCurrent(handle_t layout);
void SCR_LayoutDrawOverlay(handle_t layout);
bool SCR_LayoutHitTest(int x, int y);
bool SCR_LayoutFrameRowsVisible(uiFrame_t const *frame);
void SCR_LayoutPlaceFrame(uiFrame_t const *frame, rect_t const *rect);
void SCR_LayoutDrawFrame(uiFrame_t const *frame);
/* One frame outside any layout, at `screen`, with the pointer over it or its button held as told. */
void SCR_DrawKeptFrame(uiFrame_t const *frame, rect_t const *screen, bool hovered, bool held);
/* cl_frames.c: the frames svc_frames keeps, over the HUD and its panels and below messages and dialogs. */
void CL_ParseFrames(sizeBuf_t *msg);
void CL_ClearFrames(void);
void CL_DrawFrames(void);
bool CL_FramesBlock(vec2_t const *point);
vec2_t CL_FramePoint(int x, int y);
bool CL_FramesMouseEvent(menuMouseEvent_t event, int32_t button, vec2_t const *point);
uiFrame_t *CL_KeptFrame(uint32_t id, rect_t *at); /* NULL when it is not there; `at` on the canvas, or NULL */
void CL_FrameCommand(cstring_t format, ...) __attribute__((format(printf, 1, 2)));
/* cl_frame_input.c: sliders, boxes to type in and long texts among them. */
bool CL_FrameTakesInput(uiFrame_t const *f);
float CL_FrameValueShown(uint32_t id, uiFrame_t const *f);
void CL_FramePress(uint32_t id, vec2_t const *point); /* any frame, or 0 for none: a box loses the keys */
bool CL_FrameDrag(vec2_t const *point, bool up);
bool CL_FrameWheel(uint32_t id, int ticks);
void CL_FrameEditSent(uint32_t id, uiFrame_t const *f, bool had_focus);
bool CL_FrameEditActive(void);
bool CL_FrameEditKey(int key, uint32_t mods);
bool CL_FrameTextInput(cstring_t text);
void CL_BlurFrameEdit(bool tell);
void CL_DrawFrameEdit(uint32_t id, uiFrame_t const *f, rect_t const *at);
void CL_ClearFrameInput(void);
/* X in UI canvas units; returns nearest editable text byte offset. */
uint32_t SCR_LayoutEditCaretAt(uiFrame_t const *edit_frame, cstring_t value, float x);
bool SCR_LayoutModalActive(void);
void SCR_LayoutClampSelectionRect(rect_t *rect);
void SCR_DrawWorldMask(void);
void SCR_DrawLayout(void);
void SCR_DrawLoadingLayout(void);
bool SCR_LayoutMouseEvent(layoutMouseEvent_t const *event);
void SCR_RefreshLayoutHover(void);
bool SCR_LayoutScrollTextAreaAt(handle_t layout, vec2_t const *point, int wheel_y);
float SCR_LayoutTextAreaMaxScroll(uiFrame_t const *frame);
bool SCR_LayoutKeyEvent(int key, uint32_t mods);
/* Quick Cast (cl_quick_cast.c): a command button hotkey's prefix with the cursor's target, and its key's release. */
cstring_t CL_QuickCastPrefix(int key);
void CL_QuickCastRelease(int key, uint32_t mods);
bool CL_TraceClick(float x, float y, uint32_t *number); /* what a click there takes, the armed command heeded */
cstring_t CL_OrderModifierWords(uint32_t mods);
cstring_t CL_TooltipText(cstring_t text, bool details);
cstring_t CL_OptionText(cstring_t text);
rect_t CL_BriefTooltipRect(rect_t const *source, vec2_t size, vec2_t canvas);

/* Gamepad presentation reuses server-authored command frames and modal hit targets. */
enum { PAD_LABELS_XBOX, PAD_LABELS_SONY, PAD_LABELS_NINTENDO, PAD_LABELS_COUNT }; /* whose names the prompts use */
keyCode_t CL_GamepadSlotKey(int slot, int *labels);
int CL_GamepadLabelStyle(void);      /* PAD_LABELS_* */
bool CL_PadSpeaks(void);             /* texts name the controller's buttons, not the keyboard's keys */
uint32_t CL_GamepadHeldLayer(void);  /* the KEY_MOD_* column the held +padlayer buttons pick in a game, 0 for none */
keyCode_t CL_GamepadCommandKey(cstring_t command, int *labels); /* the button whose binding is that, in the held layer */
void SCR_GamepadPressSlot(int slot);
cstring_t SCR_GamepadSlotClick(int slot); /* the command of the card's button there, disabled or not; "" without one */
void SCR_PadPeek(cstring_t binding); /* frames what that binding presses, a "padslot N" or "cmd inventory N", and shows its
                                      * tooltip; NULL ends it */
void SCR_GamepadPressCommand(cstring_t name); /* the card's button "button <name>" */
bool CL_PadCardReady(void); /* no other mode of the controller owns the D-pad */
bool SCR_PadCardActive(void);
bool SCR_PadCardMenu(void);
bool SCR_PadCardSteered(void);
void SCR_PadCardPointerMoved(void);
void SCR_PadCardHold(bool down);
bool SCR_PadCardWant(bool want);
bool SCR_PadCardTakePointer(vec2_t pixels); /* the pointer rests on a button of the card: the focus goes there */
void SCR_PadCardMove(int direction);
void SCR_PadCardPress(void);
bool SCR_PadCardSecondary(void);
void SCR_GamepadBeginUIFrame(void);
void SCR_ShowLocalNotification(cstring_t text);
void SCR_GamepadRadialOpen(void);
void SCR_GamepadRadialSetAxis(float x, float y);
void SCR_GamepadRadialNextPage(void);
void SCR_GamepadRadialRelease(void);
bool SCR_GamepadRadialSecondaryClick(void);
void SCR_GamepadRadialCancel(void);
bool SCR_GamepadRadialActive(void);
bool SCR_GamepadNavigate(int direction, vec2_t from, vec2_t *to);
void SCR_GamepadSelectionCircle(vec2_t center, float radius, bool visible);
uint32_t SCR_GamepadFocusedSubgroup(uint32_t *entities, uint32_t capacity);
bool SCR_GamepadStatusPanelCursor(vec2_t *position);
bool SCR_GamepadStatusPanelMove(int direction, vec2_t *position);
bool SCR_GamepadBuildQueueCursor(vec2_t *position);
bool SCR_GamepadBuildQueueMove(int direction, vec2_t *position);


#endif /* ui_layout_h */
