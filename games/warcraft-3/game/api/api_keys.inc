/* api/api_keys.inc: a script's view of the keyboard (script/script_keys.c). */
#include "script/script_keys.h"

static bool JassIsKeyEvent(jassContext_t const *context) {
    return context->eventType == EVENT_PLAYER_KEY_DOWN || context->eventType == EVENT_PLAYER_KEY_UP;
}
uint32_t BlzGetTriggerPlayerKey(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    if (!JassIsKeyEvent(context)) return jass_pushnullhandle(j, "oskeytype");
    return JassPushOsKeyTypeHandle(j, (int32_t)context->dialog_id);
}
uint32_t BlzGetTriggerPlayerMetaKey(jass_t *j) {
    jassContext_t const *const context = jass_getcontext(j);
    return jass_pushinteger(j, JassIsKeyEvent(context) ? (int32_t)context->dialog_button_id : 0);
}
uint32_t BlzGetTriggerPlayerIsKeyDown(jass_t *j) {
    return jass_pushboolean(j, jass_getcontext(j)->eventType == EVENT_PLAYER_KEY_DOWN);
}
uint32_t BlzTriggerRegisterPlayerKeyEvent(jass_t *j) {
    trigger_t *const trigger = jass_checkhandle(j, 1, "trigger");
    player_t const *const player = jass_checkhandle(j, 2, "player");
    event_t *const event = !trigger || !player ? NULL :
        G_ScriptKeyListen(PLAYER_NUM(player), (uint32_t)JassCheckEnumHandle(j, 3, "oskeytype"),
                          (uint32_t)jass_checkinteger(j, 4), jass_checkboolean(j, 5));
    if (!event) return jass_pushnullhandle(j, "event");
    event->trigger = trigger;
    G_JoinJassEvent(trigger, event); /* its number goes back with the trigger's */
    return jass_pushlighthandle(j, G_EventHandle(event), "event");
}
/* These two are asked of the local machine, so each player gets its own answer. */
uint32_t BlzIsKeyPressed(jass_t *j) {
    API_EACH_PLAYER(BlzIsKeyPressed);
    return jass_pushboolean(j, G_ScriptKeyHeld(PLAYER_NUM(currentplayer), (uint32_t)JassCheckEnumHandle(j, 1, "oskeytype")));
}
uint32_t BlzIsMetaKeyPressed(jass_t *j) {
    API_EACH_PLAYER(BlzIsMetaKeyPressed);
    uint32_t const keys = (uint32_t)jass_checkinteger(j, 1);
    return jass_pushboolean(j, keys && (G_ScriptMetaKeys(PLAYER_NUM(currentplayer)) & keys) == keys);
}
