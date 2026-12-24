#ifndef W3_REGIONS_H
#define W3_REGIONS_H

#include "games/warcraft-3/common/w3_mapfiles.h"
#include "games/warcraft-3/common/ui_constants.h"

/* A region (war3map.w3r) and a camera (war3map.w3c) as World Editor 1.29.2 makes them: where a drawn region's edges
 * go, the name, index and colour a new one takes, and what a new camera keeps of the view it is made from
 * (w3_regions.c, docs/editor/regions-and-cameras.md). The editor makes them with these; maptool -regions and -cameras
 * compare a map's with them. */

#define W3_REGION_GRID 32.0f    // world units; the grid every edge of the 13,712 regions of the 284 1.29.2 maps lies
                                // on, from world zero, and the narrowest of them: a drawn region's edges snap to it
#define W3_REGION_END 255       // war3map.w3r colour's fourth byte in every region of the 1.29.2 maps
#define W3_CAMERA_NEAR 100.0f   // world units; war3map.w3c near clipping of all 2,360 cameras of the 1.29.2 maps
#define W3_NAME_DIGITS 3        // digits of the number in a new region's or camera's name ("Region 000")
#define W3_FIRST_CAMERA 1u      // the number of a map's first new camera: its cameras' names count from "Camera 001",
                                // its regions' from their index, 0
#define W3_REGION_EPSILON 0.01f // world units; how far a stored edge may lie from the grid and still keep the rule

/* 1.29.2 scales the authored angle itself. Treating it as a horizontal angle and dividing its tangent by
 * 1.66 showed too much ground at every zoom (fog-exp.j, #1058). Widescreen retains the same vertical angle. */
static inline float W3_CameraVerticalFov(float authored) { return authored * WC3_CAMERA_VERTICAL_SHARE; }
static inline float W3_CameraAuthoredFov(float vertical) { return vertical / WC3_CAMERA_VERTICAL_SHARE; }

/* A new region's colour as war3map.w3r stores it (blue, green, red, end byte): red 128, green 128, blue 255, which
 * 92 of the 108 regions of the 1.29.2 maps still named "Region NNN" have (the others, all of one map, white). */
extern uint8_t const w3_region_color[4];

/* What World Editor gives a new region that a map's regions keep, or not (W3_RegionCheck): edges on the grid, at
 * least one grid step wide and high, the colour's end byte, an index no other region has, a weather effect
 * TerrainArt\Weather.slk lists (or none) and an ambient sound the map's war3map.w3s holds (or none). */
typedef enum {
    W3_RR_GRID, W3_RR_SIZE, W3_RR_END, W3_RR_INDEX, W3_RR_WEATHER, W3_RR_SOUND, W3_RR_COUNT
} w3RegionRule_t;

/* What World Editor gives a new camera that is not the view's (W3_CameraCheck): near clipping 100, no roll, no z
 * offset. */
typedef enum { W3_CR_NEAR, W3_CR_ROLL, W3_CR_ZOFFSET, W3_CR_COUNT } w3CameraRule_t;

/* What a map's regions may name: TerrainArt\Weather.slk's effect ids and the sounds of its war3map.w3s (NULL: none). */
typedef struct {
    uint32_t const *weather;
    uint32_t num_weather;
    w3sFile_t const *w3s;
} w3RegionSite_t;

float W3_RegionSnap(float v);
void W3_RegionRect(float const a[2], float const b[2], float rect[4]);
bool W3_NameNumber(cstring_t name, cstring_t word, uint32_t *number);
bool W3_NewRegion(w3rFile_t const *w3r, cstring_t word, float const rect[4], w3rRegion_t *out);
bool W3_NewCamera(w3cFile_t const *w3c, cstring_t word, w3cCamera_t const *view, w3cCamera_t *out);
bool W3_CopyRegion(w3rRegion_t const *from, w3rRegion_t *out);
bool W3_CopyCamera(w3cCamera_t const *from, w3cCamera_t *out);
char *W3_StrDup(cstring_t s);
uint32_t W3_RegionCheck(w3rFile_t const *w3r, uint32_t i, w3RegionSite_t const *site);
uint32_t W3_CameraCheck(w3cCamera_t const *c);
cstring_t W3_RegionRuleName(w3RegionRule_t rule);
cstring_t W3_CameraRuleName(w3CameraRule_t rule);

#endif
