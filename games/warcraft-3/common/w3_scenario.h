#ifndef W3_SCENARIO_H
#define W3_SCENARIO_H

#include "games/warcraft-3/common/w3_units.h"

/* What the Scenario dialog's pages change in war3map.w3i beyond a field (docs/editor/scenario.md): a player added or
 * removed with its start location, a force added or removed, the player and force names World Editor gives new ones.
 * GL-free, shared by the editor's Scenario dialog (ed_scen.c) and maptool -scenario, which makes the launch fixture
 * with it. */

/* A new player as the 1.29.2 maps hold one: its controller and race, no flags and no ally priorities, its start where
 * the map's start location for it stands, or where W3_PlaceStart puts a new one, or else the playable area's centre, its name "<WESTRING_PLAYER> n" in
 * war3map.wts (the 1.29.2 maps' "Spieler 1", "Player 1"), a member of the first force when no force holds it. */
typedef struct {
    uint32_t number, type, race;
    cstring_t word;                /* UI\WorldEditStrings.txt's WESTRING_PLAYER, the name's first word */
    w3UnitSite_t const *start;     /* a start location to place where none stands for the player; NULL places none */
} w3NewPlayer_t;

/* Adds the player in war3map.w3i's number order; false, logged, when it is there already, past the map's player
 * slots, or memory ran out. units may be NULL. */
bool W3_AddPlayer(w3iFile_t *w3i, wtsFile_t *wts, unitsFile_t *units, w3NewPlayer_t const *p);
/* A start location for one of the map's players, on the free spot nearest the camera bounds' centre (a start
 * location's side from every other player's start), and the player's start in war3map.w3i with it; false, logged,
 * when the map has no such player or memory ran out. The Scenario dialog's new players and New Map's player 1. */
bool W3_PlaceStart(w3iFile_t *w3i, unitsFile_t *units, uint32_t number, w3UnitSite_t const *start);
/* Takes the player out of war3map.w3i, the forces' and the other players' ally masks, and its start locations out of
 * war3mapUnits.doo (units may be NULL); false when the map has no such player. */
bool W3_RemovePlayer(w3iFile_t *w3i, unitsFile_t *units, uint32_t number);
/* A new force after the others, no flags, no players, named "<word> n" (WESTRING_ICON_FORCE: the 1.29.2 maps'
 * "Streitmacht 2", "Force 2") in war3map.wts; false, logged, when memory ran out. */
bool W3_AddForce(w3iFile_t *w3i, wtsFile_t *wts, cstring_t word);
/* Removes an empty force (World Editor's WESTRING_ERROR_CANTREMOVEFORCE otherwise); false when it holds a player. */
bool W3_RemoveForce(w3iFile_t *w3i, uint32_t index);
/* The forces holding one of the map's players: a force of none is not written to war3map.j (w3_jassgen.c). */
uint32_t W3_ForceMembers(w3iFile_t const *w3i, w3iForce_t const *f);
/* Puts a player in one force and out of the others. */
void W3_SetForce(w3iFile_t *w3i, uint32_t number, uint32_t index);

#endif
