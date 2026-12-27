#ifndef WC3_STARTUP_CVARS_H
#define WC3_STARTUP_CVARS_H

#include "common/common.h"

/* The console needs these defaults before reading configs and +set commands, before the game library loads. */
static inline void Game_InitCvars(void) {
    Cvar_GetD("fs_expansion", "0", 0, "0=RoC data/skin, 1=TFT data/skin (expose expansion archives)");
    Cvar_GetD("fs_expansion_archive_prefix", "", 0, "optional archive basename prefix hidden while fs_expansion is 0");
    Cvar_GetD("map", "", 0, "map file to load at startup (e.g. Maps/HumanCampaign1.w3m)");
    Cvar_GetD("ui_game_setup_map", "", 0, "map pre-selected in game setup UI");
    Cvar_GetD("wc3_load_units_from_map_data", "0", 0,
              "load preplaced units/items from war3mapUnits.doo instead of generated map-script creation");
    Cvar_GetD("wc3_cheat_starting_resources", "0", 0,
              "cheat: add 5000 gold and 5000 lumber to each human player's map-authored starting resources");
    Cvar_GetD("sv_hostname", "OpenWarcraft3", CVAR_ARCHIVE, "server name shown in lobby browser");
    Cvar_GetD("r_graphics", "0", CVAR_ARCHIVE | CVAR_UI, "3.0's art: 0=Classic, 1=Reforged, 2=Definitive Edition");
    Cvar_GetD("r_quenching", "0", CVAR_ARCHIVE | CVAR_UI, "1 plays with the Quenching Mod, if its folder is there (next map)");
    Cvar_GetD("r_quenching_look", "2", CVAR_ARCHIVE | CVAR_UI, "the Quenching Mod's look: 1=Versus, 2=Standard, 3=RPG (next map)");
    Cvar_GetD("r_quenching_light", "0", CVAR_ARCHIVE | CVAR_UI, "1 takes the Quenching Mod's trees of 2018, of about a third of the triangles (next map)");
    Cvar_GetD("fs_quenching_path", "", 0, "folder tools/quenching/setup.py made; empty: quenching in fs_homepath");
    Cvar_GetD("r_foliage", "2", CVAR_ARCHIVE | CVAR_UI, "plants on the ground in the Reforged graphics: 0=off, 1=low, 2=medium, 3=high");
    Cvar_GetD("r_texture_quality", "2", CVAR_ARCHIVE | CVAR_UI, "3.0's textures (next map): 0=low, 1=medium, 2=high");
    Cvar_GetD("wc3_camera_default_distance", "1650", CVAR_ARCHIVE | CVAR_UI, "how far the game camera stands off");
    Cvar_GetD("wc3_camera_improved_zoom", "1", CVAR_ARCHIVE | CVAR_UI, "1=the two camera distances below, 0=retail's");
    Cvar_GetD("wc3_camera_max_distance", "3000", CVAR_ARCHIVE | CVAR_UI, "how far the player can zoom the camera out");
    Cvar_GetD("r_texture_budget", "1536", CVAR_ARCHIVE, "MB of textures kept from map to map; over it the longest unused go");
    Cvar_GetD("r_reduced_violence", "0", CVAR_ARCHIVE | CVAR_UI, "1 shows 3.0's less bloody art");
    Cvar_GetD("com_maxfps", "64", CVAR_ARCHIVE | CVAR_UI, "maximum client frame rate; 0=unlimited");
}

#endif
