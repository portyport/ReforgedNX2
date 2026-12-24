#ifndef WC3_SCRIPT_MOUSE_H
#define WC3_SCRIPT_MOUSE_H

#include "../g_local.h"

/* The picture a script counts pixels in; the interface's 0.6 high frame space fills its height. */
#define SCRIPT_SCREEN_WIDTH 1920
#define SCRIPT_SCREEN_HEIGHT 1080

typedef struct {
    vec2_t frame; /* in frame space, from the bottom left corner of the 4:3 interface */
    vec2_t world;
    uint32_t unit;   /* the entity under the pointer, 0 for none */
    bool on_world;   /* and not on the interface */
} scriptPointer_t;

/* What the natives answer for one player, whose client reports its mouse from then on. */
scriptPointer_t const *G_ScriptPointer(uint32_t player);
bool G_ScriptMouseHeld(uint32_t player, uint32_t button);
/* A trigger waits for one of the player's EVENT_PLAYER_MOUSE_* events. */
void G_ScriptMouseListen(uint32_t player);
bool G_IsScriptMouseEvent(EVENTTYPE type);
/* A new map or a loaded game: nothing is held. */
void G_ResetScriptMouse(uint32_t player);
/* A client's `mouse <x> <y> <over> <world x> <world y> <entity>` and `mousebutton <button> <1|0>`. */
void CMD_ScriptMouse(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_ScriptMouseButton(edict_t *ent, uint32_t argc, cstring_t argv[]);

#endif
