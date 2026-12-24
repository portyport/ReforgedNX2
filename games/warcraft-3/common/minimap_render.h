#ifndef WC3_MINIMAP_RENDER_H
#define WC3_MINIMAP_RENDER_H

#include "games/warcraft-3/common/minimap.h"
#include "common/mapinfo.h"
#include "common/mpq.h"
#include "common/stb_slk.h"
#include <stdio.h>

/* World overlays use the centered, aspect-preserving area of WC3's square
 * minimap texture. */
static inline rect_t WC3_MinimapContentRect(rect_t const *frame, vec2_t const *map_size) {
    rect_t content = frame ? *frame : (rect_t){ 0 };
    float world_size;
    if (!frame || !map_size || map_size->x <= 0.0f || map_size->y <= 0.0f) return content;
    world_size = MAX(map_size->x, map_size->y);
    content.w = frame->w * (map_size->x / world_size);
    content.h = frame->h * (map_size->y / world_size);
    content.x = frame->x + (frame->w - content.w) * 0.5f;
    content.y = frame->y + (frame->h - content.h) * 0.5f;
    return content;
}

/* Capture-calibrated sizes are UI-canvas units, not pixels. */
static inline vec2_t wc3_minimap_marker_size(wc3MinimapContact_t contact) {
    float const size = wc3_minimap_contact_size(contact);
    return MAKE(vec2_t, size, size);
}

static inline rect_t wc3_minimap_marker_rect_sized(vec2_t const *point, float size) {
    return point ? MAKE(rect_t, point->x - size * 0.5f, point->y - size * 0.5f, size, size) : (rect_t){ 0 };
}

static inline rect_t wc3_minimap_marker_rect(vec2_t const *point, wc3MinimapContact_t contact) {
    return wc3_minimap_marker_rect_sized(point, wc3_minimap_contact_size(contact));
}

typedef enum {
    WC3_MINIMAP_COLOR_SELF_WHITE,
    WC3_MINIMAP_COLOR_TEAM,
    WC3_MINIMAP_COLOR_ALLY_TEAL,
    WC3_MINIMAP_COLOR_ENEMY_RED,
    WC3_MINIMAP_COLOR_NEUTRAL,
} wc3MinimapColorKind_t;

typedef struct {
    uint32_t owner, viewer, filter;
    bool hostile;
} wc3MinimapColorParams_t;

/* Selection's EF_NEUTRAL includes passive allies. Minimap relationship colors classify only neutral player slots as
 * neutral (UI\MiscData.txt FogColorCreepNormal, dark blue), enemies as red, and other owners as teal. With player colours Neutral Hostile
 * keeps that dark blue while Neutral Passive is its colour, black, as 1.29.2 drew them (#824); the neutrals were black
 * in every state before. */
static inline wc3MinimapColorKind_t wc3_minimap_ordinary_color_kind(wc3MinimapColorParams_t const *p) {
    if (!p) return WC3_MINIMAP_COLOR_TEAM;
    if (p->owner == p->viewer) return WC3_MINIMAP_COLOR_SELF_WHITE;
    if (p->filter < WC3_MINIMAP_ALLY_COLOR_MINIMAP)
        return p->owner == PLAYER_NEUTRAL_AGGRESSIVE ? WC3_MINIMAP_COLOR_NEUTRAL : WC3_MINIMAP_COLOR_TEAM;
    if (p->owner >= PLAYER_NEUTRAL_AGGRESSIVE && p->owner < MAX_PLAYERS)
        return WC3_MINIMAP_COLOR_NEUTRAL;
    if (p->hostile) return WC3_MINIMAP_COLOR_ENEMY_RED;
    return WC3_MINIMAP_COLOR_ALLY_TEAL;
}

/* The sequences of the MinimapIndicator model (Minimap-Ping.mdl) a ping plays: `birth` once from its start (NULL for
 * none), then `stand` in a loop until its duration is over, then `death` once. Measured in 1.29.2 (#749,
 * docs/games/warcraft-3/alerts-and-minimap-pings.md): a plain ping loops Stand from its first frame; an attack alert
 * opens with Birth, red wedges converging from the minimap's corners; extra effects (PingMinimapEx(..., true), the
 * signal) open with AllyPing Birth, a "!" a large circle expands from, then loop AllyPing Stand; PingMinimapEx(...,
 * false) is a plain ping. Each fades out past its duration (Death, AllyPing Death). Read by R_DrawMinimapPing. */
typedef struct { cstring_t birth, stand, death; } wc3MinimapPingAnims_t;

static inline wc3MinimapPingAnims_t wc3_minimap_ping_anims(uint32_t flags) {
    if (flags & MINIMAP_PING_EXTRA_EFFECTS)
        return (wc3MinimapPingAnims_t){ "AllyPing Birth", "AllyPing Stand", "AllyPing Death" };
    return (wc3MinimapPingAnims_t){ flags & MINIMAP_PING_ALERT ? "Birth" : NULL, "Stand", "Death" };
}

static inline cstring_t wc3_minimap_skin_key(wc3MinimapContact_t contact) {
    switch (contact) {
    case WC3_MINIMAP_CONTACT_HERO: return "MinimapHeroTexture";
    case WC3_MINIMAP_CONTACT_GOLD_MINE: return "MinimapResourceTexture";
    case WC3_MINIMAP_CONTACT_GOLD_ENTANGLED: return "MinimapEntangledResourceTexture";
    case WC3_MINIMAP_CONTACT_GOLD_HAUNTED: return "MinimapHauntedResourceTexture";
    case WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING: return "MinimapNeutralTexture";
    default: return NULL;
    }
}

static inline cstring_t wc3_minimap_skin_texture_path(
    stbIniCache_t const *theme, stbIniCache_t const *map_skin, cstring_t key)
{
    cstring_t value;
    if (!key || !*key) return NULL;
    value = map_skin ? Stb_IniCacheFind(map_skin, "CustomSkin", key) : NULL;
    if (value) return value;
    return theme ? Stb_IniCacheFind(theme, "Default", key) : NULL;
}

typedef struct {
    wc3MinimapContact_t contact;
    char const *key, *path;
    bool map_override;
} wc3MinimapSpecialAsset_t;

typedef void *(*wc3MinimapTextureLoadFn)(void *context, cstring_t path);

static inline void *wc3_minimap_register_special_asset(
    wc3MinimapSpecialAsset_t const *asset, void *placeholder, void *context,
    wc3MinimapTextureLoadFn load_pinned, wc3MinimapTextureLoadFn load_map_scoped)
{
    wc3MinimapTextureLoadFn const loader = asset && asset->map_override ? load_map_scoped : load_pinned;
    if (!asset || !asset->path || !*asset->path) return placeholder;
    return loader ? loader(context, asset->path) : placeholder;
}

static inline uint32_t wc3_minimap_special_assets(
    stbIniCache_t const *theme, stbIniCache_t const *map_skin,
    wc3MinimapSpecialAsset_t *assets, uint32_t capacity)
{
    uint32_t count = 0;
    for (wc3MinimapContact_t contact = WC3_MINIMAP_CONTACT_HERO;
         contact <= WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING; contact++) {
        cstring_t const key = wc3_minimap_skin_key(contact);
        cstring_t const override = key && map_skin ? Stb_IniCacheFind(map_skin, "CustomSkin", key) : NULL;
        if (assets && count < capacity) assets[count] = (wc3MinimapSpecialAsset_t){
            contact, key, wc3_minimap_skin_texture_path(theme, map_skin, key), override && *override
        };
        count++;
    }
    return count;
}

/* A map's own pictures, in the order the map-info screens (Custom Game, LAN, map browser) take one: World Editor's
 * custom preview, then the minimap image it generates, or the TGA some tools write in its place. The loading screen's
 * melee preview and the game's minimap draw the minimap image only: WC3_MAP_MINIMAP_IMAGES. */
static cstring_t const wc3_map_pictures[] = { "war3mapPreview.tga", "war3mapMap.blp", "war3mapMap.tga", NULL };
#define WC3_MAP_MINIMAP_IMAGES (wc3_map_pictures + 1) // wc3_map_pictures without the custom preview

/* The first of `names` that the map archive holds with any bytes, or NULL. A member that opens but is empty is no
 * picture (Uther Party ships a zero-byte war3mapMap.blp): it is logged and the next name is tried. Taking it made the
 * texture registration fail and the minimap draw the placeholder. */
static inline cstring_t wc3_map_picture(handle_t archive, cstring_t const *names, cstring_t map) {
    for (; *names; names++) {
        handle_t file;
        if (!SFileOpenFileEx(archive, *names, SFILE_OPEN_FROM_MPQ, &file)) continue;
        uint32_t const size = SFileGetFileSize(file, NULL);
        SFileCloseFile(file);
        if (size) return *names;
        fprintf(stderr, "%s: %s is empty, so it is no picture\n", map, *names);
    }
    return NULL;
}

#endif
