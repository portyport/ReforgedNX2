/* The mouse of a player, for the scripts that ask: BlzGetMouseScreenPosX, BlzIsMouseButtonPressed and the
 * EVENT_PLAYER_MOUSE_* events. As with the keys (script_keys.c), a client reports it only while RDF_SCRIPT_MOUSE is set. */
#include "script_mouse.h"

#define SCRIPT_MOUSE_BUTTONS 4 /* common.j's mousebuttontype: 1 left, 2 middle, 3 right */

static struct {
    scriptPointer_t at;
    struct {
        bool held;
        uint32_t pressed_at; /* level.time + 1, 0 for never: a click between two ticks still shows in the next one */
    } buttons[SCRIPT_MOUSE_BUTTONS];
} script_mice[MAX_PLAYERS];

bool G_IsScriptMouseEvent(EVENTTYPE type) { return type >= EVENT_PLAYER_MOUSE_DOWN && type <= EVENT_PLAYER_MOUSE_MOVE; }

void G_ScriptMouseListen(uint32_t player) {
    gameClient_t *const client = player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
    if (client) client->ps.rdflags |= RDF_SCRIPT_MOUSE;
}

void G_ResetScriptMouse(uint32_t player) {
    if (player < MAX_PLAYERS) memset(script_mice + player, 0, sizeof(*script_mice));
}

scriptPointer_t const *G_ScriptPointer(uint32_t player) {
    static scriptPointer_t const nowhere;
    G_ScriptMouseListen(player);
    return player < MAX_PLAYERS ? &script_mice[player].at : &nowhere;
}

bool G_ScriptMouseHeld(uint32_t player, uint32_t button) {
    if (player >= MAX_PLAYERS || button >= SCRIPT_MOUSE_BUTTONS) return false;
    G_ScriptMouseListen(player);
    uint32_t const pressed_at = script_mice[player].buttons[button].pressed_at;
    return script_mice[player].buttons[button].held || (pressed_at && level.time < pressed_at + FRAMETIME);
}

/* Only what happens on the world is an event; a click on the interface is not. */
static void G_TellMouseEvent(edict_t *ent, EVENTTYPE type, uint32_t button) {
    scriptPointer_t const *const at = &script_mice[ent->client->ps.number].at;
    bool awaited = false;
    if (!at->on_world) return;
    FOR_EACH_EVENT(registration)
        if (registration->trigger && registration->type == type && registration->subject == ent) awaited = true;
    gameEvent_t *const event = awaited ? G_PublishEvent(ent, type) : NULL;
    if (!event) return;
    event->dialog_id = button;
    event->player = ent->client->ps.number + 1;
    event->point = at->world, event->has_point = true;
}

void CMD_ScriptMouse(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc != 7 || ent->client->ps.number >= MAX_PLAYERS) return;
    scriptPointer_t *const at = &script_mice[ent->client->ps.number].at;
    uint32_t const unit = (uint32_t)strtoul(argv[6], NULL, 10);
    *at = (scriptPointer_t){
        .frame = { atoi(argv[1]) / 10000.0f, atoi(argv[2]) / 10000.0f }, .on_world = !strcmp(argv[3], "1"),
        .world = { (float)atoi(argv[4]), (float)atoi(argv[5]) }, .unit = unit < globals.num_edicts ? unit : 0,
    };
    G_TellMouseEvent(ent, EVENT_PLAYER_MOUSE_MOVE, 0);
}

void CMD_ScriptMouseButton(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc != 3 || ent->client->ps.number >= MAX_PLAYERS) return;
    uint32_t const player = ent->client->ps.number, button = (uint32_t)strtoul(argv[1], NULL, 10);
    bool const down = !strcmp(argv[2], "1");
    if (!button || button >= SCRIPT_MOUSE_BUTTONS || script_mice[player].buttons[button].held == down) return;
    script_mice[player].buttons[button].held = down;
    if (down) script_mice[player].buttons[button].pressed_at = level.time + 1;
    G_TellMouseEvent(ent, down ? EVENT_PLAYER_MOUSE_DOWN : EVENT_PLAYER_MOUSE_UP, button);
}
