#ifndef G_HUD_QUERY_H
#define G_HUD_QUERY_H

/* g_hud_query.h — what the HUD writers ask of a unit's command card, inventory and build queue (hud_commands.c,
 * hud_unit.c, the SC2API observation). Game-only: the engine never reads them, so they left server/game.h. */

#include <stdint.h>

/* Unit UI query result (Phase 8) */
typedef struct {
    char art[256];
    char tooltip[256];
    char ubertip[512];
    char command[256];
    char hotkey;
    uint8_t x;
    uint8_t y;
    uint8_t research;
    uint8_t building_upgrade; /* unit-type morph command; uses target unit data/costs */
    uint32_t level; /* authored research level used for owner-specific tooltip costs */
    uint8_t active;
    uint8_t engaged; /* what the unit does now (#3310); drives the command button's green frame */
    uint8_t toggled; /* a switch that is on: the click turns it off and needs no mana, unlike a form's way back */
    uint8_t disabled;
    uint8_t mana_dimmed; /* tint the icon while retaining the spell's input bindings */
    uint8_t unmet; /* the ubertip lists unmet requirements; the tooltip leaves out the cost line */
    uint8_t indicator; /* passive ability art; render as a plain texture, never a disabled button */
    uint8_t indicator_dimmed; /* indicator is unavailable until its research is completed */
    uint8_t stock_count; /* finite shop stock uses a framed count, including zero */
    uint32_t number; /* optional command-button numeric overlay */
    float cooldown; /* fraction of the ability's cooldown still remaining (0=ready, 1=just used) */
    float manacost; /* mana cost to cast this ability at its current level (0 if not a spell) */
    char alternate[256]; /* optional secondary command, normally activated by right click */
    uint8_t alternate_active; /* presentation state for the secondary command */
    uint8_t queueable; /* Shift queues this command when the game supports it */
    uint32_t cooldown_start_time; /* authoritative server milliseconds; zero when ready */
    uint32_t cooldown_end_time;   /* authoritative server milliseconds; zero when ready */
} gameCommandButton_t;

typedef struct {
    char art[256];
    char tooltip[256];
    char ubertip[512];
    uint8_t slot;
    uint32_t charges;
    float cooldown; /* remaining fraction, matching gameCommandButton_t */
    uint32_t cooldown_start_time; /* authoritative server milliseconds; zero when ready */
    uint32_t cooldown_end_time;
} gameInventoryItem_t;

typedef struct {
    char art[256];
    uint32_t starttime;
    uint32_t endtime;
    uint16_t flags;
    float progress;
} gameQueueItem_t;

#endif
