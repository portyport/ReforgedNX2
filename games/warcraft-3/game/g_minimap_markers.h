#ifndef G_MINIMAP_MARKERS_H
#define G_MINIMAP_MARKERS_H

/* What every player knows of the map from the start: its gold mines, neutral buildings and creep camps, drawn on the
 * minimap wherever they are. docs/games/warcraft-3/minimap-markers.md, "Strategic markers". */

#include "g_local.h"
#include "games/warcraft-3/common/minimap.h"

#define WC3_MINIMAP_MARKERS_MAX 512 // markers; one map's mines, neutral buildings and creep camps

/* A camp disc remembered after its creeps went, as g_save.c stores it (#1197): the one marker the units cannot
 * rebuild. Explicit 4-byte fields, no padding. */
typedef struct {
    vec2_t spot;       /* the camp's centre, world units */
    float scale;       /* MinimapMiddleCampScale for a middle camp, else 1 */
    color32_t tint;    /* the camp's difficulty colour */
    uint32_t remember; /* bit p: player p has not seen the spot since the creeps went */
    uint32_t tough;    /* nonzero: drawn with MinimapCreepCampTough's model, else MinimapCreepCamp's */
    uint32_t player;   /* the creeps' owner */
} campMemory_t;

void G_MinimapMarkersReset(void);
uint32_t G_MinimapCampMemory(campMemory_t *out); /* fills at most WC3_MINIMAP_MARKERS_MAX */
void G_RestoreMinimapCampMemory(campMemory_t const *in, uint32_t count); /* after G_MinimapMarkersReset */
void G_RunMinimapMarkers(void);
void G_StampInitialCreepCamps(void); /* G_StartScripts, as main() returns */
void G_MinimapMarkersUnitRemoved(edict_t const *ent); /* G_FreeEdict, before the unit goes */
wc3MinimapContact_t G_MinimapMarkerContact(edict_t const *ent);
bool G_MinimapMarkerTint(edict_t const *ent, color32_t *out);
bool G_SnapshotCanSeeEntity(uint32_t player, edict_t const *ent);
void G_SetCreepCampMarkersShown(int32_t player, bool shown); /* player < 0: every player */
bool G_CreepCampMarkersShown(uint32_t player);
void G_SetMinimapTerrainShown(int32_t player, bool shown); /* player < 0: every player */
bool G_MinimapTerrainShown(uint32_t player);

/* CS_MINIMAP, the ping indicator model, published once at map load (world/g_minimap.c, #2207). */
void G_PublishMinimapIndicator(void);

#endif
