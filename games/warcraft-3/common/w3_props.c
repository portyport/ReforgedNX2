/*
 * w3_props.c - war3map.w3i's map properties as World Editor 1.29.2 writes them (docs/editor/map-properties.md), read
 * off the 187 maps the 1.29.2 install ships (maptool -props):
 *   - the playable area is the terrain's tiles less the four camera margins (left, right, bottom, top), and the camera
 *     bounds lie W3_CAMERA_SIDE inside its left and right edges and W3_CAMERA_END inside its bottom and top, their
 *     eight numbers the lower left, upper right, upper left and lower right corners; all 187 maps hold exactly that;
 *   - every text of every map (name, author, description, suggested players, the loading and prologue screens' texts)
 *     is a TRIGSTR_ reference into war3map.wts or empty: 830 references, none literal, every one resolving.
 */
#include "games/warcraft-3/common/w3_props.h"
#include "common/mapinfo.h"
#include <stdlib.h>

#define W3_WTS_LEAD 48 // bytes; a new war3map.wts entry's lead: two newlines, "STRING n", a newline, "{", a newline

w3PropField_t const w3_prop_texts[W3P_COUNT] = {
    [W3P_NAME] = { "name", offsetof(w3iFile_t, name) },
    [W3P_SUGGESTED] = { "players", offsetof(w3iFile_t, players) },
    [W3P_DESC] = { "desc", offsetof(w3iFile_t, desc) },
    [W3P_AUTHOR] = { "author", offsetof(w3iFile_t, author) },
    [W3P_LOAD_TITLE] = { "loadTitle", offsetof(w3iFile_t, loadTitle) },
    [W3P_LOAD_SUB] = { "loadSub", offsetof(w3iFile_t, loadSub) },
    [W3P_LOAD_TEXT] = { "loadText", offsetof(w3iFile_t, loadText) },
    [W3P_PROL_TITLE] = { "prolTitle", offsetof(w3iFile_t, prolTitle) },
    [W3P_PROL_SUB] = { "prolSub", offsetof(w3iFile_t, prolSub) },
    [W3P_PROL_TEXT] = { "prolText", offsetof(w3iFile_t, prolText) },
};

/* Eight numbers for the playable area's edges moved in by side and end: lower left, upper right, upper left, lower
 * right. The camera bounds lie W3_CAMERA_SIDE and W3_CAMERA_END in; main's SetCameraBounds takes the edges. */
static void W3_Inset(w3iFile_t const *w3i, w3eFile_t const *w3e, float side, float end, float out[8]) {
    float const l = w3e->center[0] + TILE_SIZE * (float)w3i->margins[0] + side;
    float const r = w3e->center[0] + TILE_SIZE * (float)((int32_t)w3e->width - 1 - w3i->margins[1]) - side;
    float const b = w3e->center[1] + TILE_SIZE * (float)w3i->margins[2] + end;
    float const t = w3e->center[1] + TILE_SIZE * (float)((int32_t)w3e->height - 1 - w3i->margins[3]) - end;
    float const bounds[8] = { l, b, r, t, l, t, r, b };
    memcpy(out, bounds, sizeof(bounds));
}

static void W3_Bounds(w3iFile_t const *w3i, w3eFile_t const *w3e, float out[8]) {
    W3_Inset(w3i, w3e, W3_CAMERA_SIDE, W3_CAMERA_END, out);
}

void W3_PlayableEdges(w3iFile_t const *w3i, w3eFile_t const *w3e, float out[8]) { W3_Inset(w3i, w3e, 0, 0, out); }

/* Tiles between two margins of a side of vertices. */
static uint32_t W3_Playable(uint32_t verts, int32_t lo, int32_t hi) { return (uint32_t)((int32_t)verts - 1 - lo - hi); }

void W3_CameraBounds(w3iFile_t *w3i, w3eFile_t const *w3e) {
    w3i->width = W3_Playable(w3e->width, w3i->margins[0], w3i->margins[1]);
    w3i->height = W3_Playable(w3e->height, w3i->margins[2], w3i->margins[3]);
    W3_Bounds(w3i, w3e, w3i->camera);
}

bool W3_CameraFits(w3iFile_t const *w3i, w3eFile_t const *w3e) {
    float bounds[8];
    W3_Bounds(w3i, w3e, bounds);
    return w3i->width == W3_Playable(w3e->width, w3i->margins[0], w3i->margins[1]) &&
           w3i->height == W3_Playable(w3e->height, w3i->margins[2], w3i->margins[3]) &&
           !memcmp(bounds, w3i->camera, sizeof(bounds));
}

int32_t W3_TrigStr(wtsFile_t const *wts, cstring_t value) {
    uint32_t id;
    int n = 0;
    if (!wts || !value || sscanf(value, "TRIGSTR_%u%n", &id, &n) != 1 || value[n]) return -1;
    FOR_LOOP(i, ARRAY_COUNT(wts->strings)) if (wts->strings[i].id == id) return (int32_t)i;
    return -1;
}

cstring_t W3_TextOf(wtsFile_t const *wts, cstring_t value) {
    int32_t const at = W3_TrigStr(wts, value);
    cstring_t const text = at >= 0 ? wts->strings[at].text : value;
    return text ? text : "";
}

static bool W3_Replace(char **at, cstring_t text) {
    char *copy = strdup(text);
    if (!copy) return false;
    free(*at), *at = copy;
    return true;
}

/* A new last entry of war3map.wts holding text, numbered one past the highest, in the file's newlines (CRLF unless
 * its last entry closes with LF alone); the field becomes its reference. An empty file's first entry is 1, as 117 of
 * the 142 Frozen Throne maps number their first entry (21 begin at 0, as most Reign of Chaos maps do; maptool -newmap
 * -v). */
static bool W3_NewString(char **field, wtsFile_t *wts, cstring_t text) {
    uint32_t const n = ARRAY_COUNT(wts->strings);
    uint32_t id = 1;
    FOR_EACH_ARRAY(wtsString_t, s, wts->strings) id = MAX(id, s->id + 1);
    cstring_t const nl = n && wts->strings[n - 1].close && wts->strings[n - 1].close[0] == '\n' ? "\n" : "\r\n";
    char lead[W3_WTS_LEAD], ref[W3_WTS_LEAD];
    snprintf(lead, sizeof(lead), "%s%sSTRING %u%s{%s", n ? nl : "", n ? nl : "", id, nl, nl);
    snprintf(ref, sizeof(ref), "TRIGSTR_%0*u", W3_TRIGSTR_DIGITS, id);
    wtsString_t entry = { strdup(lead), strdup(text), NULL, id };
    size_t const close = strlen(nl) + 2;
    wtsString_t *grown = realloc(wts->strings, (n + 1) * sizeof(*grown));
    if ((entry.close = malloc(close))) snprintf(entry.close, close, "%s}", nl);
    if (grown) wts->strings = grown;
    if (!grown || !entry.lead || !entry.text || !entry.close || !W3_Replace(field, ref))
        return free(entry.lead), free(entry.text), free(entry.close), false;
    wts->strings[n] = entry, ARRAY_COUNT(wts->strings) = n + 1;
    return true;
}

bool W3_SetText(char **field, wtsFile_t *wts, cstring_t text) {
    int32_t const at = W3_TrigStr(wts, *field);
    if (at >= 0) return W3_Replace(&wts->strings[at].text, text);
    if (wts && (!*field || !**field) && *text) return W3_NewString(field, wts, text);
    return W3_Replace(field, text);
}
