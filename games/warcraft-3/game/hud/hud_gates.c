/*
 * hud_gates.c — what the client needs to gate a button by an edit box or a list (#843): the wire number of a frame
 * another names (uiEditBox_t.enterTarget and .enables, uiListBox_t.enables) and the colour a gated button's text
 * greys to (uiGlueTextButton_t.disabledText).
 */
#include "hud_local.h"

/* hud.c numbers frames as they are written, so a target has a number only once it went out before the frame naming
 * it; one that did not leaves that control without it, which is logged rather than dropped silently. */
uint32_t UI_WrittenTarget(frameDef_t const *frame, frameDef_t const *target) {
    uint32_t const number = target ? UI_GetWrittenFrameNumber(target) : 0;
    if (target && !number)
        fprintf(stderr, "UI: %s names %s, not written before it\n", frame->Name, target->Name);
    return number;
}

/* A disabled button's text is its FDF FontDisabledColor; the game paints it when it disables the button itself
 * (UI_BuildFrameForWrite), and the client when a gate does, which this hands it. */
color32_t UI_ButtonDisabledText(frameDef_t const *button) {
    frameDef_t const *label = UI_FindChildFrameType((frameDef_t *)button, FT_TEXT);
    return label ? label->Font.DisabledColor : (color32_t){ 0 };
}
