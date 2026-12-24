/*
 * g_arrow_keys.c — the arrow keys' player events, EVENT_PLAYER_ARROW_* (issue #865).
 *
 * The client scrolls the camera with its camera keys (the arrow keys, config.cfg's +camwest ...) and tells the game
 * of each press and release as `camera key <west|east|south|north> <1|0>`, once per change, never a key repeat. The
 * game fires the key's DOWN or UP event for that player, as 1.29.2 does: a tap fires DOWN then UP, a held key one
 * DOWN, and keys typed into an open chat box none, since the chat box takes them before any bind
 * (tools/parity/probes/arrow-keys.j, docs/games/warcraft-3/arrow-key-events.md).
 */
#include "g_local.h"

/* One camera key: the word the client sends and the events common.j numbers for it. */
typedef struct {
    cstring_t dir;
    EVENTTYPE down, up;
} arrowKey_t;

static arrowKey_t const arrow_keys[] = {
    { "west", EVENT_PLAYER_ARROW_LEFT_DOWN, EVENT_PLAYER_ARROW_LEFT_UP },
    { "east", EVENT_PLAYER_ARROW_RIGHT_DOWN, EVENT_PLAYER_ARROW_RIGHT_UP },
    { "south", EVENT_PLAYER_ARROW_DOWN_DOWN, EVENT_PLAYER_ARROW_DOWN_UP },
    { "north", EVENT_PLAYER_ARROW_UP_DOWN, EVENT_PLAYER_ARROW_UP_UP },
};

/* `camera key <dir> <1|0>` from ent's client; a word that names no key or state is refused with its usage. The
 * event names its player (gameEvent_t.player) so it reaches that player's triggers only, as a chat line does. */
void G_CameraKeyCommand(edict_t *ent, uint32_t argc, cstring_t argv[]) {
    bool const down = argc == 4 && !strcmp(argv[3], "1"), up = argc == 4 && !strcmp(argv[3], "0");
    gameEvent_t *evt;
    FOR_LOOP(i, sizeof(arrow_keys) / sizeof(*arrow_keys)) {
        if ((down || up) && !strcasecmp(argv[2], arrow_keys[i].dir)) {
            if ((evt = G_PublishEvent(ent, down ? arrow_keys[i].down : arrow_keys[i].up)))
                evt->player = ent->client->ps.number + 1;
            return;
        }
    }
    fprintf(stderr, "usage: camera key <west|east|south|north> <1|0>\n");
}
