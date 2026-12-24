/* hud/hud_command_error.c - what the command error line (hud_write.c's UI_WriteCommandError) holds and for how long:
 * an error or a notice for a fixed time, or "Select Target" while a command waits for its target
 * (docs/games/warcraft-3/select-target-hint.md). */
#include "g_local.h"
#include "skills/s_skills.h"

#define WC3_COMMAND_ERROR_LIFETIME_MS 10000u // ms; 1.29.2 still showed an error 8.4 s after the click, and none at 11 s

/* One player's line. Game-owned and rebuilt on a map change or a load: a loaded game has no waiting command. */
typedef struct {
    uint32_t end_time; /* when the error goes; 0: no error on the line */
    bool fresh;        /* an error came since the last frame */
    bool waiting;      /* the last frame had a command waiting for its target, named by the next three */
    bool (*on_entity)(edict_t *, edict_t *);
    bool (*on_location)(edict_t *, vec2_t const *);
    uint32_t ability;
} commandLine_t;

static commandLine_t command_lines[MAX_CLIENTS];

void G_CommandErrorReset(void) { memset(command_lines, 0, sizeof(command_lines)); }

static commandLine_t *command_line(edict_t const *clent) {
    if (!clent || !clent->client || clent->client->ps.number >= MAX_CLIENTS) return NULL;
    return &command_lines[clent->client->ps.number];
}

void G_ShowCommandNotificationText(edict_t *clent, cstring_t text) {
    commandLine_t *line = command_line(clent);

    if (!line || !text || !text[0]) return;
    if (!clent->client->connected) {
        line->end_time = 0;
        return;
    }
    UI_WriteCommandError(clent, text);
    line->end_time = G_Time() + WC3_COMMAND_ERROR_LIFETIME_MS;
    line->fresh = true;
}

/* 1.29.2 wrote SELECTTARGET on the error line when a command began to wait for its target and left it there until the
 * wait ended: orders, spells, items, Rally and an item in the hand, but not a building to place. An error in between
 * replaced it for good, and the end of the wait took either off the line at once. Nothing was written here.
 * Runs once a server frame and compares, since every command sets up its target mode itself. */
static void command_line_hint(edict_t *clent, commandLine_t *line) {
    menu_t const *menu = &clent->client->menu;
    bool const waiting = (menu->on_entity_selected || menu->on_location_selected) && !clent->client->cursor_signal &&
                         !S_TargetModePlacesBuilding(clent->client);
    bool const same = line->on_entity == menu->on_entity_selected && line->on_location == menu->on_location_selected &&
                      line->ability == menu->ability_code;

    if (waiting == line->waiting && (!waiting || same)) return;
    line->waiting = waiting;
    line->on_entity = menu->on_entity_selected, line->on_location = menu->on_location_selected;
    line->ability = menu->ability_code;
    if (line->fresh) return; /* the click that ended the wait was refused: its error is new */
    line->end_time = 0;
    UI_WriteCommandError(clent, waiting ? UI_GetString("SELECTTARGET") : NULL);
}

void G_UpdateCommandError(edict_t *clent) {
    commandLine_t *line = command_line(clent);

    if (!line) return;
    if (clent->client->connected) command_line_hint(clent, line);
    line->fresh = false;
    if (!line->end_time || G_Time() < line->end_time) return;
    line->end_time = 0;
    if (clent->client->connected) UI_WriteCommandError(clent, NULL);
}
