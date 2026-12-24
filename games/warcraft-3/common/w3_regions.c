/*
 * w3_regions.c - regions and cameras as World Editor 1.29.2 makes them (docs/editor/regions-and-cameras.md). The rules
 * were read off the 13,712 regions of war3map.w3r and the 2,360 cameras of war3map.w3c in the 284 maps the 1.29.2
 * install ships (its Maps folder and the campaigns in its archives); maptool -regions and -cameras count how many keep
 * each:
 *   - a region's edges lie on the 32-unit grid from world zero, and it is at least 32 units wide and high;
 *   - a new region's index is one past the highest the file holds, its name "Region NNN" with NNN its index (all 108
 *     regions still so named), its colour red 128, green 128, blue 255 with end byte 255, no weather, no sound;
 *   - a new camera is the view: target, rotation, angle of attack, distance, field of view and far clipping; its near
 *     clipping 100 (every camera), roll and z offset 0, its name "Camera NNN" counting from 001.
 */
#include "games/warcraft-3/common/w3_regions.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

uint8_t const w3_region_color[4] = { 255, 128, 128, W3_REGION_END };

static cstring_t const w3_region_rule_names[W3_RR_COUNT] = {
    [W3_RR_GRID] = "grid",
    [W3_RR_SIZE] = "size",
    [W3_RR_END] = "end byte",
    [W3_RR_INDEX] = "index",
    [W3_RR_WEATHER] = "weather",
    [W3_RR_SOUND] = "sound",
};

static cstring_t const w3_camera_rule_names[W3_CR_COUNT] = {
    [W3_CR_NEAR] = "near z",
    [W3_CR_ROLL] = "roll",
    [W3_CR_ZOFFSET] = "z offset",
};

cstring_t W3_RegionRuleName(w3RegionRule_t rule) { return rule < W3_RR_COUNT ? w3_region_rule_names[rule] : "?"; }
cstring_t W3_CameraRuleName(w3CameraRule_t rule) { return rule < W3_CR_COUNT ? w3_camera_rule_names[rule] : "?"; }

/* A coordinate on the region grid, the nearest line: where a moved or resized edge goes. */
float W3_RegionSnap(float v) { return roundf(v / W3_REGION_GRID) * W3_REGION_GRID; }

/* The region a drag from a to b draws: the grid cells it touched, at least one each way (left, bottom, right, top).
 * TODO: whether World Editor 1.29.2 takes the cells a drag touched or the nearest lines is not settled by the maps,
 * whose edges are all on the grid; a click without a drag makes one cell, as 20 of the 108 "Region NNN" regions are. */
void W3_RegionRect(float const a[2], float const b[2], float rect[4]) {
    FOR_LOOP(k, 2) {
        float const lo = floorf(MIN(a[k], b[k]) / W3_REGION_GRID) * W3_REGION_GRID;
        float const hi = ceilf(MAX(a[k], b[k]) / W3_REGION_GRID) * W3_REGION_GRID;
        rect[k] = lo, rect[k + 2] = MAX(hi, lo + W3_REGION_GRID);
    }
}

/* Whether a name is World Editor's for a new one, "<word> NNN" with at least three digits, and its number; any word
 * when word is NULL (maptool, which has no strings). */
bool W3_NameNumber(cstring_t name, cstring_t word, uint32_t *number) {
    cstring_t const space = name ? strrchr(name, ' ') : NULL;
    size_t const digits = space ? strspn(space + 1, "0123456789") : 0;
    if (!space || space == name || digits < W3_NAME_DIGITS || space[1 + digits]) return false;
    if (word && (strlen(word) != (size_t)(space - name) || strncmp(name, word, (size_t)(space - name)))) return false;
    *number = (uint32_t)strtoul(space + 1, NULL, 10);
    return true;
}

char *W3_StrDup(cstring_t s) {
    size_t const len = s ? strlen(s) : 0;
    char *out = malloc(len + 1);
    if (out) memcpy(out, s ? s : "", len), out[len] = '\0';
    return out;
}

static char *W3_Numbered(cstring_t word, uint32_t number) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s %0*u", word, W3_NAME_DIGITS, number);
    return W3_StrDup(buf);
}

/* A new region of rect: the index one past the highest the file holds, "<word> NNN" of it, World Editor's colour, no
 * weather and no sound. False when its name does not fit in memory. TODO: whether World Editor counts on from the
 * highest index or keeps a counter of its own the maps cannot tell; 51 of the 126 maps with regions leave indices
 * unused. And the maps were all saved by an English World Editor: that a German one names "Gebiet 000" after
 * WESTRING_REGION is not compared. */
bool W3_NewRegion(w3rFile_t const *w3r, cstring_t word, float const rect[4], w3rRegion_t *out) {
    uint32_t index = 0;
    if (w3r) FOR_EACH_ARRAY(w3rRegion_t, r, w3r->regions) index = MAX(index, r->index + 1);
    *out = (w3rRegion_t){ .rect = { rect[0], rect[1], rect[2], rect[3] }, .index = index };
    memcpy(out->color, w3_region_color, sizeof(out->color));
    return (out->name = W3_Numbered(word, index)) != NULL;
}

/* A new camera of the view: its name "<word> NNN" one past the highest such number the file holds, from 001; near
 * clipping 100, no roll, and no local rotations (they are written only in a 1.31+ layout). TODO: the 62 cameras of the
 * maps still named "Camera NNN" do not tell whether World Editor counts on from the highest, from the count or fills
 * the lowest free number. */
bool W3_NewCamera(w3cFile_t const *w3c, cstring_t word, w3cCamera_t const *view, w3cCamera_t *out) {
    uint32_t next = W3_FIRST_CAMERA, n;
    if (w3c) FOR_EACH_ARRAY(w3cCamera_t, c, w3c->cameras) if (W3_NameNumber(c->name, word, &n)) next = MAX(next, n + 1);
    *out = *view;
    out->nearz = W3_CAMERA_NEAR, out->roll = 0, memset(out->local, 0, sizeof(out->local));
    return (out->name = W3_Numbered(word, next)) != NULL;
}

/* A record with its own strings, which a modify edit keeps while the other is in the file. False, its strings NULL
 * and nothing to free, when they do not fit in memory. */
bool W3_CopyRegion(w3rRegion_t const *from, w3rRegion_t *out) {
    *out = *from;
    out->name = W3_StrDup(from->name), out->sound = from->sound ? W3_StrDup(from->sound) : NULL;
    if (out->name && (out->sound || !from->sound)) return true;
    free(out->name), free(out->sound), out->name = out->sound = NULL;
    return false;
}

bool W3_CopyCamera(w3cCamera_t const *from, w3cCamera_t *out) {
    *out = *from;
    return (out->name = W3_StrDup(from->name)) != NULL;
}

static bool W3_OnRegionGrid(float v) { return fabsf(v - W3_RegionSnap(v)) <= W3_REGION_EPSILON; }

/* The rules region i of the file breaks, a bit per w3RegionRule_t. */
uint32_t W3_RegionCheck(w3rFile_t const *w3r, uint32_t i, w3RegionSite_t const *site) {
    w3rRegion_t const *r = &w3r->regions[i];
    uint32_t mask = 0;
    bool known = !r->weather, named = !r->sound || !r->sound[0];
    FOR_LOOP(k, 4) if (!W3_OnRegionGrid(r->rect[k])) mask |= 1u << W3_RR_GRID;
    FOR_LOOP(k, 2) if (r->rect[k + 2] - r->rect[k] < W3_REGION_GRID - W3_REGION_EPSILON) mask |= 1u << W3_RR_SIZE;
    if (r->color[3] != W3_REGION_END) mask |= 1u << W3_RR_END;
    FOR_EACH_ARRAY(w3rRegion_t, o, w3r->regions) if (o != r && o->index == r->index) mask |= 1u << W3_RR_INDEX;
    FOR_LOOP(w, site->num_weather) known |= site->weather[w] == r->weather;
    FOR_LOOP(s, !named && site->w3s ? ARRAY_COUNT(site->w3s->sounds) : 0)
        named |= site->w3s->sounds[s].name && !strcmp(site->w3s->sounds[s].name, r->sound);
    return mask | (known ? 0 : 1u << W3_RR_WEATHER) | (named ? 0 : 1u << W3_RR_SOUND);
}

/* The rules a camera breaks, a bit per w3CameraRule_t. */
uint32_t W3_CameraCheck(w3cCamera_t const *c) {
    return (c->nearz != W3_CAMERA_NEAR ? 1u << W3_CR_NEAR : 0) | (c->roll ? 1u << W3_CR_ROLL : 0) |
           (c->zoffset ? 1u << W3_CR_ZOFFSET : 0);
}
