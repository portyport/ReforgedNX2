#ifndef CORE_MAP_CONTROL_H
#define CORE_MAP_CONTROL_H

/* Who plays a slot: common.j's mapcontrol values, as gameClient_t.jass.controller holds them. war3map.w3i's player
 * types (kPlayerType*) are numbered otherwise; G_MapControl translates. */
typedef enum {
    MAP_CONTROL_USER,
    MAP_CONTROL_COMPUTER,
    MAP_CONTROL_RESCUABLE,
    MAP_CONTROL_NEUTRAL,
    MAP_CONTROL_CREEP,
    MAP_CONTROL_NONE
} mapControl_t;

void G_ConfiguredSlotAlliances(void);

#endif
