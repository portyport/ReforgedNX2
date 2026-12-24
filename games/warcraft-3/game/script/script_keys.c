/* The keys a player holds, for the scripts that ask: BlzTriggerRegisterPlayerKeyEvent and BlzIsKeyPressed. A client
 * reports its keys only while RDF_SCRIPT_KEYS is set for it, so a map that never asks costs nothing. */
#include "script_keys.h"
#include "core/map_control.h"
#include "jass/jass.h"

typedef struct {
    bool held;
    uint32_t pressed_at; /* level.time + 1, 0 for never: a tap between two ticks still shows in the next one */
} scriptKey_t;

static scriptKey_t script_keys[MAX_PLAYERS][SCRIPT_KEYS];

static void G_WatchScriptKeys(uint32_t player) {
    gameClient_t *const client = G_GetPlayerClientByNumber(player);
    if (client) client->ps.rdflags |= RDF_SCRIPT_KEYS;
}

void G_ResetScriptKeys(uint32_t player) {
    if (player < MAX_PLAYERS) memset(script_keys[player], 0, sizeof(script_keys[player]));
}

event_t *G_ScriptKeyListen(uint32_t player, uint32_t key, uint32_t meta, bool down) {
    event_t *event;
    if (player >= MAX_PLAYERS || !key || key >= SCRIPT_KEYS) return NULL;
    if (!(event = G_MakeEvent(down ? EVENT_PLAYER_KEY_DOWN : EVENT_PLAYER_KEY_UP))) return NULL;
    G_SetPlayerEventSubject(event, G_GetPlayerEntityByNumber(player));
    event->dialog_id = key, event->button_id = meta;
    G_WatchScriptKeys(player);
    return event;
}

static bool G_ScriptKeyDown(uint32_t player, uint32_t key) {
    scriptKey_t const *const at = &script_keys[player][key];
    return at->held || (at->pressed_at && level.time < at->pressed_at + FRAMETIME);
}

/* The codes of Shift, Ctrl and Alt mean either side's key. */
static bool G_ScriptKeyShown(uint32_t player, uint32_t key) {
    uint32_t const left = key >= 0x10 && key <= 0x12 ? 0xA0 + (key - 0x10) * 2 : key;
    return G_ScriptKeyDown(player, left) || (left != key && G_ScriptKeyDown(player, left + 1));
}

bool G_ScriptKeyHeld(uint32_t player, uint32_t key) {
    if (player >= MAX_PLAYERS || key >= SCRIPT_KEYS) return false;
    G_WatchScriptKeys(player);
    return G_ScriptKeyShown(player, key);
}

uint32_t G_ScriptMetaKeys(uint32_t player) {
    if (player >= MAX_PLAYERS) return 0;
    G_WatchScriptKeys(player);
    return (G_ScriptKeyShown(player, 0x10) ? SCRIPT_META_SHIFT : 0) | (G_ScriptKeyShown(player, 0x11) ? SCRIPT_META_CTRL : 0) |
           (G_ScriptKeyShown(player, 0x12) ? SCRIPT_META_ALT : 0) |
           (G_ScriptKeyShown(player, 0x5B) || G_ScriptKeyShown(player, 0x5C) ? SCRIPT_META_WINDOWS : 0);
}

void CMD_ScriptKey(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    if (!ent || !ent->client || argc != 3) return;
    uint32_t const player = ent->client->ps.number, key = (uint32_t)strtoul(argv[1], NULL, 10);
    bool const down = !strcmp(argv[2], "1");
    if (player >= MAX_PLAYERS || !key || key >= SCRIPT_KEYS || script_keys[player][key].held == down) return;
    script_keys[player][key].held = down;
    if (down) script_keys[player][key].pressed_at = level.time + 1;
    uint32_t const meta = G_ScriptMetaKeys(player);
    FOR_EACH_EVENT(registration) {
        if (!registration->trigger || registration->type != (down ? EVENT_PLAYER_KEY_DOWN : EVENT_PLAYER_KEY_UP)) continue;
        if (registration->subject != ent || registration->dialog_id != key || registration->button_id != meta) continue;
        gameEvent_t *const event = G_PublishEvent(ent, registration->type);
        if (!event) break;
        event->responseTo = registration;
        event->dialog_id = key, event->button_id = meta;
        event->player = player + 1;
    }
}
