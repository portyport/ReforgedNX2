#ifndef WC3_FRAME_EVENTS_H
#define WC3_FRAME_EVENTS_H

#include "../g_jass_frame.h"

/* common.j's frameeventtype; the others have no input that raises them. */
enum {
    FRAME_EVENT_CLICK = 1,
    FRAME_EVENT_ENTER = 2,
    FRAME_EVENT_LEAVE = 3,
    FRAME_EVENT_UP = 4,
    FRAME_EVENT_DOWN = 5,
    FRAME_EVENT_WHEEL = 6,
    FRAME_EVENT_CHECKED = 7,
    FRAME_EVENT_UNCHECKED = 8,
    FRAME_EVENT_TEXT = 9,
    FRAME_EVENT_ITEM = 10,
    FRAME_EVENT_DOUBLE_CLICK = 11,
    FRAME_EVENT_VALUE = 13,
    FRAME_EVENT_EDIT_ENTER = 16,
};

/* BlzTriggerRegisterFrameEvent's registration; the caller gives it its trigger. */
event_t *G_JassFrameListen(jassFrame_t *frame, uint32_t kind);
/* BlzFrameClick: as if `player` had clicked it, or everybody who plays when NULL. */
void G_JassFrameScriptClick(jassFrame_t *frame, player_t const *player);
/* The script's frames go when a save has been read: its variables do not know those that main() made just now. */
void G_DropLoadedFrames(void);
/* A client's `frame_click <key>`, `frame_hover <id>`, `frame_value <key> <0..1>`, `frame_text <key> <hexadecimal>...`,
 * `frame_enter <key>`, `frame_focus <key> <0|1>` and `frame_mouse <id> down|double|wheel [ticks]`. */
void CMD_FrameClick(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameHover(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameValue(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameText(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameEnter(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameFocus(edict_t *ent, uint32_t argc, cstring_t argv[]);
void CMD_FrameMouse(edict_t *ent, uint32_t argc, cstring_t argv[]);

#endif
