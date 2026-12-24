#pragma once

#include <stdint.h>

/* The player-colour palettes a player picks between with r_player_colors (Options, Interface, Reforged Player Colors; see
 * docs/games/warcraft-3/team-colors.md#player-color-setting). Colour IDs are the same in both; only the RGB of an
 * element tinted by its colour ID differs. Replaceable MDX TeamColorXX/TeamGlowXX textures still come from the game
 * data. Read by the game's renderer (R_TeamColor), which the client and the editor ask through re.TeamColor. */
typedef enum {
    WC3_PLAYER_COLORS_CLASSIC,  /* 1.29.2's: the colour of its solid ReplaceableTextures\TeamColor\TeamColorNN.blp */
    WC3_PLAYER_COLORS_REFORGED, /* Reforged's brighter 24 */
    WC3_PLAYER_COLORS_COUNT,
} wc3PlayerColors_t;

/* 1.29.2's own colours by default, the owner's choice of 2026-12-13; it was Reforged. */
#define WC3_PLAYER_COLORS_DEFAULT WC3_PLAYER_COLORS_CLASSIC // palette; r_player_colors' default and any unknown value
#define WC3_PLAYER_COLOR_COUNT 28u // colour IDs; 1.29's 24 players (red to peanut), then the 4 neutral players' black

/* A colour ID's 0xRRGGBB in a palette; an ID past the table draws as the first, as the renderer's TEAM_INDEX does. */
static inline uint32_t WC3_PlayerColorRGB(wc3PlayerColors_t palette, uint32_t index) {
    static uint32_t const rgb[WC3_PLAYER_COLORS_COUNT][WC3_PLAYER_COLOR_COUNT] = {
        /* Read from 1.29.2's TeamColor00-27.blp (8 x 8, one colour each); retail drew leaderboard rows of Players 1,
         * 2 and 5 at FF0303, 0042FF and FFFC00 and the neutral players' rows black. The 12-entry table before this had
         * yellow FFFC01, orange FEBA0E and showed colours 12-23 as 0-11. */
        [WC3_PLAYER_COLORS_CLASSIC] = {
            0xFF0303u, 0x0042FFu, 0x1CE6B9u, 0x540081u, 0xFFFC00u, 0xFE8A0Eu, 0x20C000u, 0xE55BB0u,
            0x959697u, 0x7EBFF1u, 0x106246u, 0x4E2A04u, 0x9B0000u, 0x0000C3u, 0x00EAFFu, 0xBE00FEu,
            0xEBCD87u, 0xF8A48Bu, 0xBFFF80u, 0xDCB9EBu, 0x282828u, 0xEBF0FFu, 0x00781Eu, 0xA46F33u,
            0x000000u, 0x000000u, 0x000000u, 0x000000u,
        },
        [WC3_PLAYER_COLORS_REFORGED] = {
            0xF80402u, 0x0041F8u, 0x1AE4B5u, 0x52007Du, 0xF8F900u, 0xF8880Du, 0x20BD00u, 0xDD5AAAu,
            0x909492u, 0x7ABDEAu, 0x106145u, 0x4D2A05u, 0x980000u, 0x0000BDu, 0x00E8F8u, 0xB800F8u,
            0xE5CA82u, 0xF0A288u, 0xBAFC7Du, 0xD5B6E5u, 0x4D4E52u, 0xE5EDF8u, 0x00761Du, 0xA06E32u,
            0x000000u, 0x000000u, 0x000000u, 0x000000u, /* the neutral players keep 1.29.2's black */
        },
    };
    return rgb[(uint32_t)palette < WC3_PLAYER_COLORS_COUNT ? palette : WC3_PLAYER_COLORS_DEFAULT]
              [index < WC3_PLAYER_COLOR_COUNT ? index : 0];
}
