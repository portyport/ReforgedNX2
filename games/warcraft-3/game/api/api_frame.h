#ifndef api_frame_h
#define api_frame_h

#include "jass/jass.h"
#include "../g_jass_frame.h"
#include "script/frame_events.h"
#include "script/frame_text.h"
#include "script/handle_reuse.h"

static uint32_t JassFramePush(jass_t *j, jassFrame_t *f) {
    return f ? jass_pushlighthandle(j, f, "framehandle") : jass_pushnullhandle(j, "framehandle");
}

static jassFrame_t *JassCheckFrame(jass_t *j, int idx) {
    return G_JassFrameFromHandle(jass_checkhandle(j, idx, "framehandle"));
}

/* What a native asks is answered as the player whose context runs has it. */
static jassFrame_t *JassReadFrame(jass_t *j, int idx) { return G_JassFrameRead(JassCheckFrame(j, idx)); }

static uint32_t JassCheckEnumHandle(jass_t *j, int idx, cstring_t type) {
    uint32_t const *val = jass_checkhandle(j, idx, type);
    return val ? *val : 0u;
}

uint32_t BlzLoadTOCFile(jass_t *j) {
    return jass_pushboolean(j, G_LoadTOCFile(jass_checkstring(j, 1)));
}

uint32_t BlzGetOriginFrame(jass_t *j) {
    uint32_t const *type = jass_checkhandle(j, 1, "originframetype");
    int32_t const index = jass_checkinteger(j, 2);
    return JassFramePush(j, type ? G_JassFrameGetOrigin((int32_t)*type, index) : NULL);
}

uint32_t BlzGetFrameByName(jass_t *j) {
    return JassFramePush(j, G_JassFrameByName(jass_checkstring(j, 1), jass_checkinteger(j, 2)));
}

uint32_t BlzCreateFrame(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    jassFrame_t *owner = JassCheckFrame(j, 2);
    int32_t priority = jass_checkinteger(j, 3);
    int32_t ctx = jass_checkinteger(j, 4);
    jassFrame_t *const frame = G_JassFrameCreate("FRAME", name, owner, NULL, priority, ctx);
    G_JassFrameCreateParts(frame, name);
    return JassFramePush(j, frame);
}

uint32_t BlzCreateSimpleFrame(jass_t *j) {
    cstring_t name = jass_checkstring(j, 1);
    jassFrame_t *owner = JassCheckFrame(j, 2);
    int32_t ctx = jass_checkinteger(j, 3);
    jassFrame_t *const frame = G_JassFrameCreate("SIMPLEFRAME", name, owner, NULL, 0, ctx);
    G_JassFrameCreateParts(frame, name);
    return JassFramePush(j, frame);
}

uint32_t BlzCreateFrameByType(jass_t *j) {
    cstring_t type_name = jass_checkstring(j, 1);
    cstring_t name = jass_checkstring(j, 2);
    jassFrame_t *owner = JassCheckFrame(j, 3);
    cstring_t inherits = jass_checkstring(j, 4);
    int32_t ctx = jass_checkinteger(j, 5);
    jassFrame_t *const frame = G_JassFrameCreate(type_name, name ? name : "", owner, inherits ? inherits : "", 0, ctx);
    G_JassFrameCreateParts(frame, inherits);
    return JassFramePush(j, frame);
}

uint32_t BlzDestroyFrame(jass_t *j) { G_JassFrameDestroy(JassCheckFrame(j, 1)); return 0; }
uint32_t BlzFrameGetName(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    return jass_pushstring(j, f ? f->name : "");
}
uint32_t BlzFrameGetParent(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    return JassFramePush(j, f ? G_JassFrameById(f->parent_id) : NULL);
}
uint32_t BlzFrameSetParent(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1), *p = JassCheckFrame(j, 2);
    G_JassFrameSetParent(f, p);
    return 0;
}
uint32_t BlzFrameGetChildrenCount(jass_t *j) {
    return jass_pushinteger(j, (int32_t)G_JassFrameChildrenCount(JassCheckFrame(j, 1)));
}
uint32_t BlzFrameGetChild(jass_t *j) {
    return JassFramePush(j, G_JassFrameGetChild(JassCheckFrame(j, 1), jass_checkinteger(j, 2)));
}

uint32_t BlzFrameClearAllPoints(jass_t *j) { G_JassFrameClearAllPoints(JassCheckFrame(j, 1)); return 0; }
uint32_t BlzFrameSetAbsPoint(jass_t *j) {
    G_JassFrameSetAbsPoint(JassCheckFrame(j, 1), JassCheckEnumHandle(j, 2, "framepointtype"),
                           jass_checknumber(j, 3), jass_checknumber(j, 4));
    return 0;
}
uint32_t BlzFrameSetPoint(jass_t *j) {
    G_JassFrameSetPoint(JassCheckFrame(j, 1), JassCheckEnumHandle(j, 2, "framepointtype"),
                        JassCheckFrame(j, 3), JassCheckEnumHandle(j, 4, "framepointtype"),
                        jass_checknumber(j, 5), jass_checknumber(j, 6));
    return 0;
}
uint32_t BlzFrameSetAllPoints(jass_t *j) {
    G_JassFrameSetAllPoints(JassCheckFrame(j, 1), JassCheckFrame(j, 2));
    return 0;
}

uint32_t BlzFrameSetSize(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    G_JassFrameSetSize(f, jass_checknumber(j, 2), jass_checknumber(j, 3));
    return 0;
}
uint32_t BlzFrameGetWidth(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushnumber(j, f ? G_JassFrameSize(f).x : 0.0f);
}
uint32_t BlzFrameGetHeight(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushnumber(j, f ? G_JassFrameSize(f).y : 0.0f);
}
uint32_t BlzFrameSetScale(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    float const scale = jass_checknumber(j, 2);
    if (scale > 0.0f) JASS_FRAME_SET(f, scale, scale);
    return 0;
}
uint32_t BlzFrameSetLevel(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    if (f && f->level != jass_checkinteger(j, 2)) f->level = jass_checkinteger(j, 2), G_JassFrameReordered();
    return 0;
}

uint32_t BlzFrameSetText(jass_t *j) { G_JassFrameSetText(JassCheckFrame(j, 1), G_LevelString(jass_checkstring(j, 2))); return 0; }
uint32_t BlzFrameAddText(jass_t *j) { G_JassFrameAddText(JassCheckFrame(j, 1), G_LevelString(jass_checkstring(j, 2))); return 0; }
uint32_t BlzFrameGetText(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushstring(j, f ? f->text : "");
}
uint32_t BlzFrameSetTextSizeLimit(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    int32_t limit = jass_checkinteger(j, 2);
    JASS_FRAME_SET(f, text_size_limit, limit > 0 ? (uint32_t)limit : 0u);
    return 0;
}
uint32_t BlzFrameGetTextSizeLimit(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushinteger(j, f ? (int32_t)f->text_size_limit : 0);
}
uint32_t BlzFrameSetTextColor(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, text_color, (uint32_t)jass_checkinteger(j, 2));
    JASS_FRAME_SET(f, colored, true);
    return 0;
}
uint32_t BlzFrameSetTextAlignment(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, vert_align, (uint8_t)JassCheckEnumHandle(j, 2, "textaligntype"));
    JASS_FRAME_SET(f, horz_align, (uint8_t)JassCheckEnumHandle(j, 3, "textaligntype"));
    JASS_FRAME_SET(f, aligned, true);
    return 0;
}
uint32_t BlzFrameSetFont(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET_STRING(f, font, jass_checkstring(j, 2));
    JASS_FRAME_SET(f, font_height, jass_checknumber(j, 3));
    JASS_FRAME_SET(f, font_flags, jass_checkinteger(j, 4));
    return 0;
}

uint32_t BlzFrameSetVisible(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    G_JassFrameSetVisible(f, jass_checkboolean(j, 2));
    return 0;
}
uint32_t BlzFrameIsVisible(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushboolean(j, f && f->visible);
}
uint32_t BlzFrameSetEnable(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, enabled, jass_checkboolean(j, 2));
    return 0;
}
uint32_t BlzFrameGetEnable(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushboolean(j, f && f->enabled);
}
uint32_t BlzFrameSetAlpha(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    int32_t a = jass_checkinteger(j, 2);
    JASS_FRAME_SET(f, alpha, (uint8_t)(a < 0 ? 0 : (a > 255 ? 255 : a)));
    return 0;
}
uint32_t BlzFrameGetAlpha(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushinteger(j, f ? (int32_t)f->alpha : 0);
}
uint32_t BlzFrameSetFocus(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, focused, jass_checkboolean(j, 2));
    return 0;
}
uint32_t BlzFrameCageMouse(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, cage_mouse, jass_checkboolean(j, 2));
    return 0;
}

uint32_t BlzFrameSetValue(jass_t *j) { G_JassFrameSetValue(JassCheckFrame(j, 1), jass_checknumber(j, 2)); return 0; }
uint32_t BlzFrameGetValue(jass_t *j) {
    jassFrame_t *f = JassReadFrame(j, 1);
    return jass_pushnumber(j, f ? f->value : 0.0f);
}
uint32_t BlzFrameSetMinMaxValue(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, min_value, jass_checknumber(j, 2));
    JASS_FRAME_SET(f, max_value, jass_checknumber(j, 3));
    JASS_FRAME_SET(f, has_min_max, true);
    if (f) G_JassFrameSetValue(f, G_JassFrameRead(f)->value);
    return 0;
}
uint32_t BlzFrameSetStepSize(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, step_size, jass_checknumber(j, 2));
    return 0;
}

uint32_t BlzFrameSetTexture(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET_STRING(f, texture, jass_checkstring(j, 2));
    JASS_FRAME_SET(f, texture_flag, jass_checkinteger(j, 3));
    JASS_FRAME_SET(f, texture_blend, jass_checkboolean(j, 4));
    return 0;
}
uint32_t BlzFrameSetVertexColor(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, vertex_color, (uint32_t)jass_checkinteger(j, 2));
    return 0;
}
uint32_t BlzFrameSetModel(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET_STRING(f, model, jass_checkstring(j, 2));
    JASS_FRAME_SET(f, model_camera, jass_checkinteger(j, 3));
    return 0;
}
uint32_t BlzFrameSetSpriteAnimate(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1);
    JASS_FRAME_SET(f, sprite_anim, jass_checkinteger(j, 2));
    return 0;
}
uint32_t BlzFrameSetTooltip(jass_t *j) {
    jassFrame_t *f = JassCheckFrame(j, 1), *tip = JassCheckFrame(j, 2);
    G_JassFrameSetTooltip(f, tip);
    return 0;
}
uint32_t BlzEnableUIAutoPosition(jass_t *j) { (void)j; return 0; }

uint32_t BlzTriggerRegisterFrameEvent(jass_t *j) {
    trigger_t *trigger = jass_checkhandle(j, 1, "trigger");
    event_t *event = trigger ? G_JassFrameListen(JassCheckFrame(j, 2), JassCheckEnumHandle(j, 3, "frameeventtype")) : NULL;
    if (!event) return jass_pushnullhandle(j, "event");
    event->trigger = trigger;
    G_JoinJassEvent(trigger, event); /* its number goes back with the trigger's */
    return jass_pushlighthandle(j, G_EventHandle(event), "event");
}
/* Of the event the thread answers; a frame event keeps the frame and its kind where a dialog's keeps its own. */
static jassFrame_t *JassEventFrame(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    return context->eventType == EVENT_FRAME ? G_JassFrameByKey(context->dialog_id) : NULL;
}
uint32_t BlzGetTriggerFrame(jass_t *j) { return JassFramePush(j, JassEventFrame(j)); }
uint32_t BlzGetTriggerFrameEvent(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    if (context->eventType != EVENT_FRAME) return jass_pushnullhandle(j, "frameeventtype");
    int32_t *const kind = jass_newhandle(j, sizeof(*kind), "frameeventtype");
    *kind = (int32_t)context->dialog_button_id;
    return 1;
}
uint32_t BlzGetTriggerFrameValue(jass_t *j) {
    jassContext_t const *context = jass_getcontext(j);
    return jass_pushnumber(j, context->eventType == EVENT_FRAME ? context->eventAmount : 0.0f);
}
uint32_t BlzGetTriggerFrameText(jass_t *j) {
    player_t const *const player = jass_getcontext(j)->playerState; /* what he typed, not what the others have there */
    jassFrame_t *const f = JassEventFrame(j);
    return jass_pushstring(j, !f ? "" : (player ? G_JassFrameFor(f, PLAYER_NUM(player)) : f)->text);
}
uint32_t BlzFrameClick(jass_t *j) {
    G_JassFrameScriptClick(JassCheckFrame(j, 1), currentplayer);
    return 0;
}

#endif
