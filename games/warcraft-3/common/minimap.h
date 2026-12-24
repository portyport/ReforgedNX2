#ifndef WC3_MINIMAP_H
#define WC3_MINIMAP_H

#include "common/shared.h"

/* entityState_t.effect_flags bits 13-15 are deliberately generic. WC3 owns
 * their minimap-contact interpretation on both sides of the game/renderer
 * boundary; shared client code transports the value without decoding it. */
typedef enum {
    WC3_MINIMAP_CONTACT_NONE = 0,
    /* An ordinary unit or building: the snapshot's EF_BUILDING (RF_BUILDING) picks the building's size. */
    WC3_MINIMAP_CONTACT_UNIT,
    /* A creep camp: the entity's model is the camp marker (its texture is drawn), its scale and its tint are the
     * game's results for the camp's difficulty. */
    WC3_MINIMAP_CONTACT_CREEP_CAMP,
    WC3_MINIMAP_CONTACT_HERO,
    WC3_MINIMAP_CONTACT_GOLD_MINE,
    WC3_MINIMAP_CONTACT_GOLD_ENTANGLED,
    WC3_MINIMAP_CONTACT_GOLD_HAUNTED,
    WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING,
} wc3MinimapContact_t;

_Static_assert(WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING <= 7,
               "WC3 automatic minimap contacts must fit the generic three-bit presentation variant");

static inline wc3MinimapContact_t wc3_minimap_contact_get(uint16_t flags) {
    return (wc3MinimapContact_t)EFX_GAME_VARIANT_GET(flags);
}

#define WC3_MINIMAP_BUILDING_SIZE 0.005f // UI canvas units; an ordinary contact that is a building
/* A mine's or neutral building's 16-texel icon at 1:1 on the 256-texel map picture, across the 0.139375-wide frame
 * (hud_console.c, retail's 223 of 1280 px); 1.29.2 drew both about 8.4 of its 134 px on maps of 64 to 192 tiles
 * (#1096), the same 16 on 256 as the map preview's icons. Not their models' 0.006 and 0.012 quads, which camps use. */
#define WC3_MINIMAP_SPECIAL_SIZE (0.139375f / 16.0f) // UI canvas units; was 0.0105, about 1.2x retail's

/* Capture-calibrated UI-canvas footprint shared by minimap contacts and their alerts. A creep camp's is its model's
 * quad times the entity's scale (r_game.c R_MinimapModelSize). The Hero's follows the map's size:
 * wc3_minimap_hero_size. */
static inline float wc3_minimap_contact_size(wc3MinimapContact_t contact) {
    switch (contact) {
    case WC3_MINIMAP_CONTACT_UNIT: return 0.002f;
    case WC3_MINIMAP_CONTACT_GOLD_MINE:
    case WC3_MINIMAP_CONTACT_GOLD_ENTANGLED:
    case WC3_MINIMAP_CONTACT_GOLD_HAUNTED:
    case WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING: return WC3_MINIMAP_SPECIAL_SIZE;
    default: return 0.0f;
    }
}

/* The Hero marker's side in UI units on a map `map_tiles` across (the terrain's larger side, margins included): 1.29.2
 * drew it 24, 12 and 6 px wide at 800x600 on maps of 32, 64 and 128 tiles (#825); it was 0.014 on every map. */
#define WC3_MINIMAP_HERO_SPAN 1.13f // UI units x tiles; retail's lit 0.768 over our texture's lit 0.68 of its quad
static inline float wc3_minimap_hero_size(float map_tiles) {
    return map_tiles > 0.0f ? WC3_MINIMAP_HERO_SPAN / map_tiles : 0.0f;
}

/* Which pass draws a contact: a creep camp's disc last, over the mine or neutral building beside it. On (2)BootyBay
 * 1.29.2's mines beside camps went from (255,255,0) to between (209,209,0) and (72,70,0) as the disc pulsed, the
 * mines away from camps stayed (255,255,0) (#1353, tools/parity/probes/booty-minimap.j). Camps were drawn first
 * while their disc was opaque and hid both Goblin Laboratories (#513); since it pulses (#1096) the icons show through. */
static inline int wc3_minimap_contact_layer(wc3MinimapContact_t contact) { return contact == WC3_MINIMAP_CONTACT_CREEP_CAMP; }

static inline uint16_t wc3_minimap_contact_set(uint16_t flags, wc3MinimapContact_t contact) {
    return EFX_GAME_VARIANT_SET(flags, contact);
}

/* WC3 assigns the generic game-owned local presentation variant to the
 * minimap ally-colour filter. Shared/client code copies the opaque value only. */
enum { WC3_PLAYERSTAT_MINIMAP_ALLY_COLOR = UI_PLAYERSTAT_GAME_VARIANT };

typedef enum {
    WC3_MINIMAP_ALLY_COLOR_PLAYERS = 0,
    WC3_MINIMAP_ALLY_COLOR_MINIMAP = 1,
    WC3_MINIMAP_ALLY_COLOR_WORLD = 2,
} wc3MinimapAllyColorMode_t;

#endif
