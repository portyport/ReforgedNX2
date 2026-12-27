#ifndef OPTIONS_CONTROLS_H
#define OPTIONS_CONTROLS_H

/* Every setting of the Options pages, once for both screens: the main menu's (menu/screens/options_controls.c) and the
 * in-game Esc dialog's (game/hud/hud_menu_options.c, hud_menu_gameplay.c). One table, so the two offer the same
 * settings, call them the same and set the same cvars the same way. common/options_pages.h says which page a setting
 * stands on; docs/design/patterns/options-pages.md has the rules and what a new one needs. */

#include "common/shared.h"

#define OPTIONS_SCROLL_SLOW 200.0f // world units per second at a scroll slider's Slow end
#define OPTIONS_SCROLL_FAST 2600.0f // at its Fast end; config.cfg's 1400 sits in the middle
#define OPTIONS_GAMMA_DARK 0.5f // r_gamma at the slider's Dark end; the renderer's lowest (R_POST_GAMMA_MIN)
#define OPTIONS_GAMMA_MIDDLE 0.5f // the slider's place for r_gamma 1, which changes nothing
#define OPTIONS_GAMMA_BRIGHT 2.2f // r_gamma at the Bright end; lifts night maps' shadows without washing out the sky

/* The control a setting has, which follows from how many states it has, and how that control maps to its cvar. */
typedef enum {
    OPT_CHECK,   /* two states, a checkbox: ticked is 1, and its words say what a tick gets */
    OPT_UNCHECK, /* a checkbox whose tick is 0: retail's "Disable Mouse Scroll" over cl_camera_edge_scroll */
    OPT_SPEED,   /* a slider from OPTIONS_SCROLL_SLOW to OPTIONS_SCROLL_FAST */
    OPT_GAMMA,   /* a slider from OPTIONS_GAMMA_DARK to OPTIONS_GAMMA_BRIGHT, 1 in the middle */
    OPT_VOLUME,  /* a slider from 0 to 1 */
    OPT_RANGE,   /* a slider from the row's lo to its hi */
    OPT_CHOICE,  /* three or more named choices, a pop-up */
} optionsControlKind_t;

/* One entry of a pop-up: its words (a GlobalStrings key or plain text) and the value its cvar takes. */
typedef struct {
    cstring_t text;
    int32_t value;
} optionsMenuItem_t;

/* One setting. Each cvar applies at once: the client, the mixer and the renderer read it every frame. */
typedef struct optionsControl_s {
    cstring_t cvar;
    optionsControlKind_t kind;
    float fallback;                 /* what a new player has: share/config.cfg's value, else what the cvar is registered with */
    cstring_t label;                /* a GlobalStrings key or plain text; what it does is in common/options_help.h */
    optionsMenuItem_t const *items; /* a pop-up's, from the top; NULL where the screen lists them itself */
    uint32_t count;
    float lo, hi;                   /* an OPT_RANGE slider's ends */
} optionsControl_t;

static optionsMenuItem_t const opt_fps[] = {
    { "30", 30 },
    { "40", 40 },
    { "60", 60 },
    { "64", 64 },
    { "90", 90 },
    { "120", 120 },
    { "144", 144 },
    { "165", 165 },
    { "240", 240 },
    { "Unlimited", 0 },
};
static optionsMenuItem_t const opt_fps_display[] = {
    { "OFF", 0 },
    { "Simple", 1 },
    { "MEDIUM", 2 },
    { "Full", 3 },
};
static optionsMenuItem_t const opt_quality[] = {
    { "LOW", 0 },
    { "MEDIUM", 1 },
    { "HIGH", 2 },
};
static optionsMenuItem_t const opt_water[] = { /* r_water_quality; the storage has no word for the fourth */
    { "LOW", 0 },
    { "MEDIUM", 1 },
    { "HIGH", 2 },
    { "Ultra", 3 },
};
static optionsMenuItem_t const opt_point_shadows[] = { /* r_point_shadows: no light, one, two, four */
    { "Min", 0 },
    { "LOW", 1 },
    { "MEDIUM", 2 },
    { "HIGH", 3 },
};
static optionsMenuItem_t const opt_shadows[] = { /* r_unit_shadows: the renderer's shadowMode_t */
    { "OFF", 0 },
    { "Classic", 1 },
    { "LOW", 3 }, /* the real-time map's three sizes; 2 is the middle one */
    { "MEDIUM", 2 },
    { "HIGH", 4 },
};
static optionsMenuItem_t const opt_aniso[] = {
    { "OFF", 1 },
    { "2x", 2 },
    { "4x", 4 },
    { "8x", 8 },
    { "16x", 16 },
};
static optionsMenuItem_t const opt_sharpen[] = {
    { "OFF", 0 },
    { "LOW", 25 },
    { "MEDIUM", 50 },
    { "HIGH", 100 },
};
static optionsMenuItem_t const opt_preset[] = { /* r_preset: client/cl_preset.c has what each sets */
#ifdef __SWITCH__
    { "Speed (120 FPS)", 1 },
    { "Performance (60)", 2 },
    { "Balanced (60)", 3 },
    { "Quality (60)", 4 },
    { "Maximum (30)", 5 },
#else
    { "Speed", 1 },
    { "Performance", 2 },
    { "Balanced", 3 },
    { "Quality", 4 },
    { "Maximum", 5 },
#endif
    { "Custom", 0 },
};
static optionsMenuItem_t const opt_scale[] = { /* above 100 supersamples */
    { "200%", 200 },
    { "150%", 150 },
    { "100%", 100 },
    { "90%", 90 },
    { "80%", 80 },
    { "75%", 75 },
    { "67%", 67 },
    { "50%", 50 },
};
static optionsMenuItem_t const opt_tv_lines[] = { /* vid_tv_lines: the lines of the picture a console sends to a TV */
    { "1080p", 1080 },
    { "1440p", 1440 },
    { "4K", 2160 },
};
static optionsMenuItem_t const opt_pad_profile[] = { /* cl_gamepad_profile: two named layouts, not on and off */
    { "Standard", 0 },
    { "Handheld", 1 },
    { "Classic", 2 },
};
static optionsMenuItem_t const opt_pad_card[] = { /* cl_gamepad_card */
    { "After L", 0 },
    { "Menus", 1 },
    { "Always", 2 },
};
static optionsMenuItem_t const opt_dynamics[] = { /* s_dynamics: soundRange_t */
    { "Wide", 0 },
    { "Normal", 1 },
    { "Night", 2 },
};

static optionsMenuItem_t const opt_life_bars[] = { /* cl_entity_overlay_default: 1 was "Always" before Damaged came */
    { "Normal", 0 },
    { "Damaged", 2 },
    { "Always", 1 },
};
static optionsMenuItem_t const opt_air_marks[] = { /* r_air_indicators */
    { "Never", 0 },
    { "Alliance Colors", 1 },
    { "Team Colors", 2 },
};
static optionsMenuItem_t const opt_graphics[] = { /* r_graphics: the three layers of the storage */
    { "Classic", 0 },
    { "Reforged", 1 },
    { "Definitive", 2 },
};
static optionsMenuItem_t const opt_quenching[] = { /* r_quenching_look: quenchingLook_t */
    { "Versus", 1 },
    { "Standard", 2 },
    { "RPG", 3 },
};
static optionsMenuItem_t const opt_foliage[] = {
    { "OFF", 0 },
    { "LOW", 1 },
    { "MEDIUM", 2 },
    { "HIGH", 3 },
};
static optionsMenuItem_t const opt_music[] = { /* cl_music_choice: the game's wc3MusicChoice_t */
    { "Warcraft III", 0 },
    { "Warcraft II", 1 },
    { "WC II Orc", 2 },
    { "WC II Human", 3 },
    { "Warcraft I", 4 },
    { "All", 5 },
};

/* The settings, page by page as the player meets them. */
typedef enum {
    /* Gameplay */
    OPTC_MOUSE_SCROLL,
    OPTC_KEY_SCROLL,
    OPTC_EDGE_SCROLL,
    OPTC_IMPROVED_ZOOM,
    OPTC_CAMERA_DISTANCE,
    OPTC_CAMERA_MAX,
    OPTC_SNAP_WORKER,
    OPTC_FADE,
    OPTC_QUICK_CAST,
    OPTC_AUTO_AIM,
    OPTC_SUBGROUP_ORDER,
    OPTC_FORMATION_TOGGLE,
    OPTC_CUSTOM_KEYS,
    OPTC_AUTOSAVE_REPLAYS,
    OPTC_OBSERVER,
    /* Interface */
    OPTC_GAME_TIMER,
    OPTC_MINE_WORKERS,
    OPTC_DENY_INDICATOR,
    OPTC_APM,
    OPTC_HERO_BARS,
    OPTC_TOOLTIPS,
    OPTC_COOLDOWN_NUMBERS,
    OPTC_HOTKEY_LETTERS,
    OPTC_LIFE_BARS,
    OPTC_AIR_MARKS,
    OPTC_TEAM_BARS,
    OPTC_HERO_LEVEL,
    OPTC_TEXT_LANGUAGE,
    OPTC_SPEECH_LANGUAGE,
    OPTC_THEME,
    OPTC_MENU_MOVIE,
    OPTC_CLASSIC_CAMPAIGN,
    OPTC_HUD_SCALE,
    OPTC_MODERN_HUD,
    OPTC_SIDEPANELS,
    OPTC_REFORGED_COLORS,
    OPTC_CLASSIC_CURSOR,
    OPTC_REDUCED_VIOLENCE,
    OPTC_CINEMATIC_PORTRAITS,
    /* Controller */
    OPTC_PAD_SPEED,
    OPTC_PAD_CAMERA,
    OPTC_JOYCON_MOUSE,
    OPTC_JOYCON_SPEED,
    OPTC_PAD_PROFILE,
    OPTC_PAD_CARD,
    OPTC_PAD_HINTS,
    /* Multiplayer (docs/games/warcraft-3/ally-plans.md) */
    OPTC_ALLY_CURSORS,
    OPTC_ALLY_ORDERS,
    OPTC_ALLY_SELECTIONS,
    OPTC_SHARE_PLANS,
    /* Video */
    OPTC_PRESET,
    OPTC_GRAPHICS,
    OPTC_GAMMA,
    OPTC_TV_LINES,
    OPTC_FPS_LIMIT,
    OPTC_FPS_DISPLAY,
    OPTC_VSYNC,
    OPTC_HDR,
    OPTC_RENDER_SCALE,
    OPTC_SHARPENING,
    OPTC_UPSCALING,
    OPTC_AUTO_SCALE,
    OPTC_ANTI_ALIASING,
    /* Image Quality */
    OPTC_PARTICLES,
    OPTC_FOLIAGE,
    OPTC_WATER_QUALITY,
    OPTC_WATER,
    OPTC_UNIT_SHADOWS,
    OPTC_POINT_SHADOWS,
    OPTC_TEXTURES,
    OPTC_TEXTURE_FILTER,
    OPTC_LIGHTING,
    OPTC_OCCLUSION,
    /* Sound */
    OPTC_MASTER_VOLUME,
    OPTC_MUSIC_VOLUME,
    OPTC_EFFECTS_VOLUME,
    OPTC_VOICE_VOLUME,
    OPTC_AMBIENT_VOLUME,
    OPTC_INTERFACE_VOLUME,
    OPTC_OUTPUT_DEVICE,
    OPTC_AUDIO_MODE,
    OPTC_MUSIC_CHOICE,
    OPTC_RESPONSES,
    OPTC_MOVEMENT_SOUNDS,
    OPTC_SUBTITLES,
    OPTC_CLASSIC_SOUND,
    OPTC_POSITIONAL,
    OPTC_MONO,
    OPTC_ENVIRONMENT,
    OPTC_BACKGROUND,
    /* Quenching Mod, a page of the main menu alone (docs/nx/quenching.md) */
    OPTC_QUENCHING,
    OPTC_QUENCHING_LOOK,
    OPTC_QUENCHING_LIGHT,
    OPTC_COUNT
} optionsControlId_t;

#define OPT_POPUP(CVAR, FALLBACK, LABEL, ITEMS) { CVAR, OPT_CHOICE, FALLBACK, LABEL, ITEMS, sizeof(ITEMS) / sizeof(*ITEMS) }
#define OPT_SLIDE(CVAR, FALLBACK, LABEL, LO, HI) { CVAR, OPT_RANGE, FALLBACK, LABEL, NULL, 0, LO, HI }

#include "common/options_choices.h" /* the pop-ups whose list depends on the graphics or the install */

static optionsControl_t const options_controls[OPTC_COUNT] = {
    [OPTC_MOUSE_SCROLL] = { "cl_camera_mouse_scroll_speed", OPT_SPEED, 1400, "COLON_MOUSE_SCROLL" },
    [OPTC_EDGE_SCROLL] = { "cl_camera_edge_scroll", OPT_UNCHECK, 1, "GAMEPLAY_MOUSE_SCROLL_DISABLE" },
    [OPTC_KEY_SCROLL] = { "cl_camera_scroll_speed", OPT_SPEED, 1400, "COLON_KEYBOARD_SCROLL" },
    [OPTC_TOOLTIPS] = { "cl_enhanced_tooltips", OPT_CHECK, 1, "ENHANCED_TOOLTIPS" }, /* off: tooltips without their detail */
    [OPTC_SUBGROUP_ORDER] = { "cl_subgroup_order", OPT_CHECK, 0, "SUBGROUP_MODIFIER" }, /* Ctrl orders only the Tab subgroup */
    [OPTC_FORMATION_TOGGLE] = { "cl_formation_toggle", OPT_CHECK, 1, "FORMATION_TOGGLE" }, /* Alt flips formation for an order */
    [OPTC_CUSTOM_KEYS] = { "cl_custom_keys", OPT_CHECK, 0, "CUSTOM_KEYS" }, /* read at map load: read-only in a game */
    [OPTC_AUTOSAVE_REPLAYS] = { "sv_replay_autosave", OPT_CHECK, 0, "AUTOSAVE_REPLAY" }, /* retail has it in the menu alone */

    [OPTC_GAME_TIMER] = { "cl_game_timer", OPT_CHECK, 1, "Elapsed game time" }, /* under the clock (issue #564) */
    [OPTC_MINE_WORKERS] = { "cl_mine_workers", OPT_CHECK, 1, "Workers over gold mines" }, /* issue #565 */
    [OPTC_DENY_INDICATOR] = { "cl_deny_indicator", OPT_CHECK, 1, "\"Denied\" over denied units" }, /* issue #566 */
    [OPTC_APM] = { "cl_show_apm", OPT_CHECK, 0, "Actions per minute" },
    [OPTC_COOLDOWN_NUMBERS] = { "cl_cooldown_numbers", OPT_CHECK, 0, "Cooldown in seconds" },
    [OPTC_HOTKEY_LETTERS] = { "cl_hotkey_letters", OPT_CHECK, 0, "Hotkey letters" },
    [OPTC_LIFE_BARS] = OPT_POPUP("cl_entity_overlay_default", 0, "Unit Life Bars:", opt_life_bars),
    [OPTC_TEAM_BARS] = { "cl_team_color_bars", OPT_CHECK, 0, "Team Color Life Bars" },
    [OPTC_HERO_LEVEL] = { "cl_hero_level", OPT_CHECK, 0, "Hero level by the life bar" },
    [OPTC_AIR_MARKS] = OPT_POPUP("r_air_indicators", 0, "Air Markers:", opt_air_marks),
    [OPTC_HERO_BARS] = { "cl_hero_bars", OPT_CHECK, 1, "Hero Status Bar" },
    [OPTC_CAMERA_DISTANCE] = OPT_SLIDE("wc3_camera_default_distance", 1650, "Camera Distance:", 1250, 3000),
    [OPTC_CAMERA_MAX] = OPT_SLIDE("wc3_camera_max_distance", 3000, "Farthest Zoom:", 1250, 3000),
    [OPTC_MODERN_HUD] = { "ui_hud_mode", OPT_CHECK, 0, "Modern HUD" },
    [OPTC_REFORGED_COLORS] = { "r_player_colors", OPT_CHECK, 0, "Reforged Player Colors" }, /* wc3PlayerColors_t (issue #490) */
    [OPTC_CLASSIC_CURSOR] = { "cl_classic_cursor", OPT_CHECK, 0, "Classic Cursor" },
    [OPTC_OBSERVER] = { "cl_observer_advanced", OPT_CHECK, 0, "OBSERVER_OPTION_BTN" },
    [OPTC_THEME] = OPT_POPUP("cl_menu_theme", 0, "Menu Theme:", opt_theme),
    [OPTC_MENU_MOVIE] = { "cl_menu_movie", OPT_CHECK, 1, "Menu background movie" },
    [OPTC_CLASSIC_CAMPAIGN] = { "cl_classic_campaign", OPT_CHECK, 0, "OPTIONS_SD_CAMPAIGN_SCREENS" },
    [OPTC_TEXT_LANGUAGE] = OPT_POPUP("cl_text_language", 0, "Text Language:", opt_language),
    [OPTC_SPEECH_LANGUAGE] = OPT_POPUP("cl_speech_language", 0, "Speech Language:", opt_language),
    [OPTC_PAD_PROFILE] = OPT_POPUP("cl_gamepad_profile", 0, "Profile:", opt_pad_profile),
    [OPTC_PAD_CARD] = OPT_POPUP("cl_gamepad_card", 1, "D-pad Card:", opt_pad_card),
    [OPTC_PAD_CAMERA] = { "cl_gamepad_camera", OPT_CHECK, 0, "Camera stick like arrow keys" },
    [OPTC_PAD_SPEED] = OPT_SLIDE("cl_gamepad_cursor_speed", 900, "Pointer Speed:", 300, 2000),
    [OPTC_PAD_HINTS] = { "cl_gamepad_hints", OPT_CHECK, 1, "Show what triggers do" },
    [OPTC_JOYCON_MOUSE] = { "cl_joycon_mouse", OPT_CHECK, 1, "Joy-Con 2 as a mouse" },
    [OPTC_JOYCON_SPEED] = OPT_SLIDE("cl_joycon_mouse_speed", 100, "Joy-Con Mouse Speed:", 25, 400),
    [OPTC_HUD_SCALE] = OPT_SLIDE("cl_hud_scale", 100, "HUD Scale:", 70, 125),
    [OPTC_SIDEPANELS] = { "cl_hud_sidepanels", OPT_CHECK, 1, "HUD Sidepanels" }, /* Classic graphics' wall art */
    [OPTC_IMPROVED_ZOOM] = { "wc3_camera_improved_zoom", OPT_CHECK, 1, "Improved Zoom" }, /* off: retail's distances */
    [OPTC_SNAP_WORKER] = { "cl_snap_worker", OPT_CHECK, 0, "Center a worker on 2nd press" },
    [OPTC_FADE] = { "cl_fade_occluders", OPT_CHECK, 0, "OCCLUSION" },
    [OPTC_CINEMATIC_PORTRAITS] = { "cl_cinematic_portraits", OPT_CHECK, 1, "Portraits in cinematics" },
    [OPTC_QUICK_CAST] = { "cl_quick_cast", OPT_CHECK, 0, "Quick Cast" }, /* issue #569 */
    [OPTC_AUTO_AIM] = { "cl_auto_aim", OPT_CHECK, 0, "Auto Aim hero spells" },

    [OPTC_ALLY_CURSORS] = { "cl_ally_cursors", OPT_CHECK, 1, "Their cursors" },
    [OPTC_ALLY_ORDERS] = { "cl_ally_orders", OPT_CHECK, 1, "Their next orders" },
    [OPTC_ALLY_SELECTIONS] = { "cl_ally_selections", OPT_CHECK, 1, "What they have selected" },
    [OPTC_SHARE_PLANS] = { "cl_share_plans", OPT_CHECK, 1, "Share my plans" },

    [OPTC_GAMMA] = { "r_gamma", OPT_GAMMA, 1, "COLON_GAMMA" },
    [OPTC_PRESET] = OPT_POPUP("r_preset", 0, "Preset:", opt_preset),
    [OPTC_GRAPHICS] = OPT_POPUP("r_graphics", 0, "Graphics:", opt_graphics),
    [OPTC_TV_LINES] = OPT_POPUP("vid_tv_lines", 1080, "TV Picture:", opt_tv_lines),
    [OPTC_FPS_LIMIT] = OPT_POPUP("com_maxfps", 64, "FPS Limit:", opt_fps),
    [OPTC_FPS_DISPLAY] = OPT_POPUP("scr_showfps", 0, "FPS Display:", opt_fps_display),
    [OPTC_VSYNC] = { "r_vsync", OPT_CHECK, 0, "Vertical Sync" },
    [OPTC_HDR] = { "r_hdr", OPT_CHECK, 0, "HDR" },
    [OPTC_REDUCED_VIOLENCE] = { "r_reduced_violence", OPT_CHECK, 0, "Reduced Violence" },

    [OPTC_PARTICLES] = OPT_POPUP("r_particles", 2, "COLON_PARTICLES", opt_quality),
    [OPTC_UNIT_SHADOWS] = OPT_POPUP("r_unit_shadows", 1, "COLON_SHADOWS", opt_shadows),
    [OPTC_FOLIAGE] = OPT_POPUP("r_foliage", 2, "Foliage:", opt_foliage), /* the Classic graphics have none */
    [OPTC_TEXTURES] = OPT_POPUP("r_texture_quality", 2, "Textures:", opt_quality),
    [OPTC_TEXTURE_FILTER] = OPT_POPUP("r_anisotropy", 1, "Texture Filter:", opt_aniso),
    [OPTC_SHARPENING] = OPT_POPUP("r_sharpen", 0, "Sharpening:", opt_sharpen),
    [OPTC_RENDER_SCALE] = OPT_POPUP("r_render_scale", 100, "Render Scale:", opt_scale),
    [OPTC_AUTO_SCALE] = { "r_auto_scale", OPT_CHECK, 0, "Automatic Render Scale" },
    [OPTC_UPSCALING] = { "r_upscale", OPT_CHECK, 0, "FSR 1 Upscaling" }, /* of Render Scale, the row above */
    [OPTC_WATER_QUALITY] = OPT_POPUP("r_water_quality", 2, "Water:", opt_water),
    [OPTC_LIGHTING] = { "r_lighting", OPT_CHECK, 0, "Enhanced Lighting" }, /* the renderer's lightingMode_t */
    [OPTC_WATER] = { "r_water", OPT_CHECK, 0, "Enhanced Water" }, /* the renderer's waterMode_t */
    [OPTC_OCCLUSION] = { "r_ambient_occlusion", OPT_CHECK, 0, "Ambient Occlusion" },
    [OPTC_POINT_SHADOWS] = OPT_POPUP("r_point_shadows", 1, "Light Shadows:", opt_point_shadows),
    [OPTC_ANTI_ALIASING] = { "r_fxaa", OPT_CHECK, 0, "Anti-aliasing (FXAA)" },

    [OPTC_MASTER_VOLUME] = { "s_mastervolume", OPT_VOLUME, 1, "Master:" },
    [OPTC_MUSIC_VOLUME] = { "s_musicvolume", OPT_VOLUME, 0.18f, "Music:" }, /* client/cl_music.c registers this one */
    [OPTC_EFFECTS_VOLUME] = { "s_volume", OPT_VOLUME, 1, "Sound Effects:" },
    [OPTC_VOICE_VOLUME] = { "s_voicevolume", OPT_VOLUME, 1, "Voice:" },
    [OPTC_AMBIENT_VOLUME] = { "s_ambientvolume", OPT_VOLUME, 1, "Ambience:" },
    [OPTC_INTERFACE_VOLUME] = { "s_uivolume", OPT_VOLUME, 1, "Interface:" },
    [OPTC_OUTPUT_DEVICE] = { "s_device", OPT_CHOICE, 0, "Output Device:" }, /* a name, "" the system's default */
    [OPTC_AUDIO_MODE] = OPT_POPUP("s_dynamics", 0, "Audio Mode:", opt_dynamics),
    [OPTC_MUSIC_CHOICE] = OPT_POPUP("cl_music_choice", 0, "Music:", opt_music),
    [OPTC_ENVIRONMENT] = { "s_environment", OPT_CHECK, 1, "Environmental Effects" },
    [OPTC_CLASSIC_SOUND] = { "s_classic_sound", OPT_CHECK, 0, "Classic Sound" },
    [OPTC_MOVEMENT_SOUNDS] = { "cl_movement_sounds", OPT_CHECK, 1, "Movement Sounds" },
    [OPTC_POSITIONAL] = { "s_positional", OPT_CHECK, 1, "POSITIONAL_AUDIO" },
    [OPTC_MONO] = { "s_mono", OPT_CHECK, 0, "Mono Audio" },
    [OPTC_BACKGROUND] = { "s_background", OPT_CHECK, 1, "Sound in Background" },
    [OPTC_SUBTITLES] = { "cl_subtitles", OPT_CHECK, 1, "SUBTITLES" },
    [OPTC_RESPONSES] = { "s_responses", OPT_CHECK, 1, "UNIT_SOUNDS" },

    [OPTC_QUENCHING] = { "r_quenching", OPT_CHECK, 0, "Use the Quenching Mod" },
    [OPTC_QUENCHING_LOOK] = OPT_POPUP("r_quenching_look", 2, "Look:", opt_quenching),
    [OPTC_QUENCHING_LIGHT] = { "r_quenching_light", OPT_CHECK, 0, "Lighter Trees" },
};

#endif
