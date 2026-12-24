/* api/api_mouse.inc: a script's view of the mouse (script/script_mouse.c), and the doodads by number (g_doodad.c). */

static bool JassIsMouseEvent(jassContext_t const *context) { return G_IsScriptMouseEvent((EVENTTYPE)context->eventType); }

uint32_t BlzGetTriggerPlayerMouseButton(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    if (!JassIsMouseEvent(context) || !context->dialog_id) return jass_pushnullhandle(j, "mousebuttontype");
    return JassPushMouseButtonTypeHandle(j, (int32_t)context->dialog_id);
}
/* 0 and null outside a mouse event, as 1.29.2 answers. */
uint32_t BlzGetTriggerPlayerMouseX(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    return jass_pushnumber(j, JassIsMouseEvent(context) ? context->point.x : 0.0f);
}
uint32_t BlzGetTriggerPlayerMouseY(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    return jass_pushnumber(j, JassIsMouseEvent(context) ? context->point.y : 0.0f);
}
uint32_t BlzGetTriggerPlayerMousePosition(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    if (!JassIsMouseEvent(context)) return jass_pushnullhandle(j, "location");
    API_ALLOC(vec2_t, location);
    *location = context->point;
    return 1;
}

/* These are asked of the local machine, so each player gets its own answer. */
static scriptPointer_t const *JassPointer(void) { return G_ScriptPointer(PLAYER_NUM(currentplayer)); }

uint32_t BlzIsMouseButtonPressed(jass_t *j) {
    API_EACH_PLAYER(BlzIsMouseButtonPressed);
    return jass_pushboolean(j, G_ScriptMouseHeld(PLAYER_NUM(currentplayer), JassCheckEnumHandle(j, 1, "mousebuttontype")));
}

/* Pixels count from the top left corner, frame units from the bottom left one of the 4:3 interface in the middle. */
#define SCRIPT_PIXELS_PER_UNIT (SCRIPT_SCREEN_HEIGHT / UI_BASE_HEIGHT)
#define SCRIPT_PIXEL_LEFT ((SCRIPT_SCREEN_WIDTH - UI_BASE_WIDTH * SCRIPT_PIXELS_PER_UNIT) * 0.5f)
static int32_t JassFrameToPixelX(float x) { return (int32_t)lroundf(SCRIPT_PIXEL_LEFT + x * SCRIPT_PIXELS_PER_UNIT); }
static int32_t JassFrameToPixelY(float y) { return (int32_t)lroundf(SCRIPT_SCREEN_HEIGHT - y * SCRIPT_PIXELS_PER_UNIT); }

uint32_t BlzGetMouseScreenPosX(jass_t *j) {
    API_EACH_PLAYER(BlzGetMouseScreenPosX);
    return jass_pushinteger(j, JassFrameToPixelX(JassPointer()->frame.x));
}
uint32_t BlzGetMouseScreenPosY(jass_t *j) {
    API_EACH_PLAYER(BlzGetMouseScreenPosY);
    return jass_pushinteger(j, JassFrameToPixelY(JassPointer()->frame.y));
}
uint32_t BlzPixelToFrameX(jass_t *j) {
    return jass_pushnumber(j, (jass_checkinteger(j, 1) - SCRIPT_PIXEL_LEFT) / SCRIPT_PIXELS_PER_UNIT);
}
uint32_t BlzPixelToFrameY(jass_t *j) {
    return jass_pushnumber(j, (SCRIPT_SCREEN_HEIGHT - jass_checkinteger(j, 1)) / SCRIPT_PIXELS_PER_UNIT);
}
uint32_t BlzFrameToPixelX(jass_t *j) { return jass_pushinteger(j, JassFrameToPixelX(jass_checknumber(j, 1))); }
uint32_t BlzFrameToPixelY(jass_t *j) { return jass_pushinteger(j, JassFrameToPixelY(jass_checknumber(j, 1))); }
uint32_t BlzGetLocalClientWidth(jass_t *j) { return jass_pushinteger(j, SCRIPT_SCREEN_WIDTH); }
uint32_t BlzGetLocalClientHeight(jass_t *j) { return jass_pushinteger(j, SCRIPT_SCREEN_HEIGHT); }

uint32_t BlzEnableCursor(jass_t *j) {
    API_EACH_PLAYER(BlzEnableCursor);
    gameClient_t *const client = PLAYER_CLIENT(currentplayer);
    if (jass_checkboolean(j, 1)) client->ps.rdflags &= ~RDF_NOCURSOR;
    else client->ps.rdflags |= RDF_NOCURSOR;
    return 0;
}
uint32_t BlzGetMouseFocusUnit(jass_t *j) {
    API_EACH_PLAYER(BlzGetMouseFocusUnit);
    edict_t *const unit = globals.edicts + JassPointer()->unit;
    if (!JassPointer()->unit || !unit->inuse || !(unit->s.flags & EF_UNIT)) return jass_pushnullhandle(j, "unit");
    return jass_pushlighthandle(j, unit, "unit");
}

/* Doodads by number. The angles are radians, as the 3.0 maps use them. */
uint32_t BlzGetNumDoodads(jass_t *j) { return jass_pushinteger(j, (int32_t)G_NumDoodads()); }
#define JASS_DOODAD(NAME, PUSH, VALUE) \
uint32_t NAME(jass_t *j) { \
    doodadEntry_t const at = G_DoodadByIndex(jass_checkinteger(j, 1)); \
    return PUSH(j, at.ent ? VALUE : 0); \
}
JASS_DOODAD(BlzGetDoodadX, jass_pushnumber, at.ent->s.origin.x)
JASS_DOODAD(BlzGetDoodadY, jass_pushnumber, at.ent->s.origin.y)
JASS_DOODAD(BlzGetDoodadZ, jass_pushnumber, at.ent->s.origin.z)
JASS_DOODAD(BlzGetDoodadScaleX, jass_pushnumber, at.placement ? at.placement->scale.x : at.ent->s.scale)
JASS_DOODAD(BlzGetDoodadScaleY, jass_pushnumber, at.placement ? at.placement->scale.y : at.ent->s.scale)
JASS_DOODAD(BlzGetDoodadScaleZ, jass_pushnumber, at.placement ? at.placement->scale.z : at.ent->s.scale)
JASS_DOODAD(BlzGetDoodadYaw, jass_pushnumber, at.ent->facing)
JASS_DOODAD(BlzGetDoodadPitch, jass_pushnumber, at.placement ? at.placement->pitch : 0.0f)
JASS_DOODAD(BlzGetDoodadRoll, jass_pushnumber, at.placement ? at.placement->roll : 0.0f)
JASS_DOODAD(BlzGetDoodadVariation, jass_pushinteger, (int32_t)at.ent->variation)
JASS_DOODAD(BlzGetDoodadId, jass_pushinteger, (int32_t)at.ent->class_id)
JASS_QUIET(BlzGetDoodadIsUsingModelAxes, jass_pushboolean(j, false)) /* the order the lean is applied in; ours is one */

uint32_t BlzSetSingleDoodadAnimation(jass_t *j) {
    doodadEntry_t const at = G_DoodadByIndex(jass_checkinteger(j, 1));
    if (at.ent) G_DoodadSetAnimation(at.ent, jass_checkstring(j, 2), jass_checkboolean(j, 3));
    return 0;
}
uint32_t BlzSetSingleDoodadColor(jass_t *j) {
    doodadEntry_t const at = G_DoodadByIndex(jass_checkinteger(j, 1));
    uint32_t const *const color = jass_checkhandle(j, 2, "playercolor");
    if (at.ent && color) G_SetUnitColorOverride(at.ent, *color);
    return 0;
}
uint32_t SetDoodadColor(jass_t *j) {
    doodadAnimationRadiusParams_t const params = {
        .x = jass_checknumber(j, 1), .y = jass_checknumber(j, 2), .radius = jass_checknumber(j, 3),
        .doodad_id = (uint32_t)jass_checkinteger(j, 4), .nearest_only = jass_checkboolean(j, 5),
        .color = jass_checkhandle(j, 6, "playercolor") };
    if (params.color) G_SetDoodadAnimationRadius(&params);
    return 0;
}
uint32_t SetDoodadColorRect(jass_t *j) {
    uint32_t const *const color = jass_checkhandle(j, 3, "playercolor");
    if (color) G_SetDoodadColorRect(jass_checkhandle(j, 1, "rect"), (uint32_t)jass_checkinteger(j, 2), *color);
    return 0;
}

/* common.j's subanimtype numbers, from 11: the words a clip's name carries after its main one. */
static cstring_t const jass_sub_anims[] = {
    "rooted", "alternateex", "looping", "slam", "throw", "spiked", "fast", "spin", "ready", "channel", "defend", "victory",
    "turn", "left", "right", "fire", "flesh", "hit", "wounded", "light", "moderate", "severe", "critical", "complete",
    "gold", "lumber", "work", "talk", "first", "second", "third", "fourth", "fifth", "one", "two", "three", "four", "five",
    "small", "medium", "large", "upgrade", "drain", "fill", "chainlightning", "eattree", "puke", "flail", "off", "swim",
    "entangle", "berserk",
};
static uint32_t JassEffectSubAnim(jass_t *j, bool add) {
    edict_t *const effect = JassCheckEffect(j);
    uint32_t const at = JassCheckEnumHandle(j, 2, "subanimtype") - 11;
    if (effect && at < sizeof(jass_sub_anims) / sizeof(*jass_sub_anims))
        G_ScriptAddAnimationProperties(effect, jass_sub_anims[at], add);
    return 0;
}
uint32_t BlzSpecialEffectAddSubAnimation(jass_t *j) { return JassEffectSubAnim(j, true); }
uint32_t BlzSpecialEffectRemoveSubAnimation(jass_t *j) { return JassEffectSubAnim(j, false); }
uint32_t BlzSpecialEffectClearSubAnimations(jass_t *j) {
    edict_t *const effect = JassCheckEffect(j);
    FOR_LOOP(i, effect ? sizeof(jass_sub_anims) / sizeof(*jass_sub_anims) : 0)
        G_ScriptAddAnimationProperties(effect, jass_sub_anims[i], false);
    return 0;
}
