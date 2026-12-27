#ifndef OPTIONS_PAGES_H
#define OPTIONS_PAGES_H

/* The Options pages, once for both screens: the main menu's (menu/screens/options_pages.c) and the in-game Esc dialog's
 * (game/hud/hud_menu_options.c). Each is a wide panel with a tab for each page along its top. options_pages[] lists what
 * stands on each page, column by column from the top; OptionsPage_BuildWide makes a page of it from copies of that
 * screen's retail frames (common/options_wide.h). So a setting looks, reads and lines up the same on every page. The
 * rules are docs/design/patterns/options-pages.md. */

#include <stdio.h>
#include <string.h>

#include "common/options_controls.h"
#include "common/stb_fdf.h"

typedef enum {
    OPTL_HEADING, /* words over a group of settings, ending in a colon */
    OPTL_NOTE,    /* a remark, in white */
    OPTL_CONTROL, /* a setting: its words and its checkbox, slider or pop-up */
    OPTL_COLUMN,  /* the lines after it stand in the page's second column */
    OPTL_SHEET,   /* a dialog of one column alone (the cheats): they stand on its next sheet, behind the button below */
} optionsLineKind_t;

#define OPTF_MENU (1u << 0) // the main menu's alone: the server that writes the in-game dialog cannot know the choices
#define OPTF_DESKTOP (1u << 1) // does nothing on a console: it has one screen, one output and no other programs
#define OPTF_CLASSIC (1u << 2) // does something under the Classic graphics alone
#define OPTF_REFORGED (1u << 3) // under Reforged and Definitive alone
#define OPTF_CONSOLE (1u << 4) // only a console has the device, or a renderer that can
#define OPTF_QUENCHING (1u << 5) // once the Quenching Mod's folder is there
#define OPTF_NO_QUENCHING (1u << 6) // until then
#define OPTF_GAME (1u << 7) // the in-game dialog's alone
/* The lines a screen leaves out: on a console or not, showing the graphics fs_graphics names (0 Classic). */
static inline uint32_t Options_Skip(bool console, int graphics) {
    return (console ? OPTF_DESKTOP : OPTF_CONSOLE) | (graphics ? OPTF_CLASSIC : OPTF_REFORGED);
}
#ifdef __SWITCH__
#define OPTIONS_CONSOLE true
#else
#define OPTIONS_CONSOLE false
#endif

typedef struct {
    optionsLineKind_t kind;
    cstring_t text; /* a heading's or note's: a GlobalStrings key or plain text */
    optionsControl_t const *control;
    uint32_t flags; /* OPTF_* */
} optionsLine_t;

/* One page. Its panel is <name>Panel, as the FDFs name retail's three, and its tab <name>Tab. */
typedef struct {
    cstring_t name;
    cstring_t command;    /* the end of the commands that open it: menu_options_<command>, wc3_menu_options_<command> */
    cstring_t title, tab; /* the title of a page without tabs, and a tab's words */
    optionsLine_t const *lines;
    uint32_t count;
} optionsPage_t;

#define OPT_LINE(ID, FLAGS) { OPTL_CONTROL, NULL, &options_controls[ID], FLAGS }

/* Gameplay: how the view moves, how orders are given and what a game leaves behind. The in-game dialog adds what holds for
 * the game that runs, from retail's own rows (game/hud/hud_menu_gameplay.c). */
static optionsLine_t const gameplay_lines[] = {
    { OPTL_HEADING, "Scrolling" },
    OPT_LINE(OPTC_MOUSE_SCROLL, 0),
    OPT_LINE(OPTC_KEY_SCROLL, 0),
    OPT_LINE(OPTC_EDGE_SCROLL, 0),
    { OPTL_HEADING, "Camera" },
    OPT_LINE(OPTC_IMPROVED_ZOOM, 0),
    OPT_LINE(OPTC_CAMERA_DISTANCE, 0),
    OPT_LINE(OPTC_CAMERA_MAX, 0),
    OPT_LINE(OPTC_SNAP_WORKER, 0),
    OPT_LINE(OPTC_FADE, OPTF_CLASSIC),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Orders" },
    OPT_LINE(OPTC_QUICK_CAST, 0),
    OPT_LINE(OPTC_AUTO_AIM, 0),
    OPT_LINE(OPTC_SUBGROUP_ORDER, 0),
    OPT_LINE(OPTC_FORMATION_TOGGLE, 0),
    OPT_LINE(OPTC_CUSTOM_KEYS, OPTF_MENU),
    { OPTL_HEADING, "Replays" },
    OPT_LINE(OPTC_AUTOSAVE_REPLAYS, 0),
    OPT_LINE(OPTC_OBSERVER, 0),
    { OPTL_HEADING, "This game", NULL, OPTF_GAME },
};
/* Interface: what this client shows over the battlefield, and how the HUD and the menu look. The languages stand at the
 * top: their lists are the longest and open downwards. */
static optionsLine_t const interface_lines[] = {
    { OPTL_HEADING, "Show during a game" },
    OPT_LINE(OPTC_GAME_TIMER, 0),
    OPT_LINE(OPTC_MINE_WORKERS, 0),
    OPT_LINE(OPTC_DENY_INDICATOR, 0),
    OPT_LINE(OPTC_APM, 0),
    OPT_LINE(OPTC_HERO_BARS, 0),
    OPT_LINE(OPTC_TOOLTIPS, 0),
    OPT_LINE(OPTC_COOLDOWN_NUMBERS, 0),
    OPT_LINE(OPTC_HOTKEY_LETTERS, 0),
    { OPTL_HEADING, "Over your units" },
    OPT_LINE(OPTC_LIFE_BARS, 0),
    OPT_LINE(OPTC_AIR_MARKS, 0),
    OPT_LINE(OPTC_TEAM_BARS, 0),
    OPT_LINE(OPTC_HERO_LEVEL, 0),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Language" },
    OPT_LINE(OPTC_TEXT_LANGUAGE, 0),
    OPT_LINE(OPTC_SPEECH_LANGUAGE, 0),
    { OPTL_HEADING, "Main menu" },
    OPT_LINE(OPTC_THEME, 0),
    OPT_LINE(OPTC_MENU_MOVIE, OPTF_REFORGED),
    OPT_LINE(OPTC_CLASSIC_CAMPAIGN, OPTF_REFORGED),
    { OPTL_HEADING, "Appearance" },
    OPT_LINE(OPTC_HUD_SCALE, 0),
    OPT_LINE(OPTC_MODERN_HUD, 0),
    OPT_LINE(OPTC_SIDEPANELS, OPTF_CLASSIC),
    OPT_LINE(OPTC_REFORGED_COLORS, 0),
    OPT_LINE(OPTC_CLASSIC_CURSOR, OPTF_REFORGED),
    OPT_LINE(OPTC_REDUCED_VIOLENCE, 0),
    OPT_LINE(OPTC_CINEMATIC_PORTRAITS, 0),
};
/* Controller (docs/games/warcraft-3/gamepad-controls.md). */
static optionsLine_t const controller_lines[] = {
    { OPTL_HEADING, "Sticks" },
    OPT_LINE(OPTC_PAD_SPEED, 0),
    OPT_LINE(OPTC_PAD_CAMERA, 0),
    { OPTL_HEADING, "Joy-Con 2 as a mouse", NULL, OPTF_CONSOLE },
    OPT_LINE(OPTC_JOYCON_MOUSE, OPTF_CONSOLE),
    OPT_LINE(OPTC_JOYCON_SPEED, OPTF_CONSOLE),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Buttons" },
    OPT_LINE(OPTC_PAD_PROFILE, 0),
    OPT_LINE(OPTC_PAD_CARD, 0),
    OPT_LINE(OPTC_PAD_HINTS, 0),
};
/* Multiplayer: what allies see of each other's plans (docs/games/warcraft-3/ally-plans.md). The main menu's Game Port
 * stands under the second heading. */
static optionsLine_t const multiplayer_lines[] = {
    { OPTL_HEADING, "Show me what my allies plan" },
    OPT_LINE(OPTC_ALLY_CURSORS, 0),
    OPT_LINE(OPTC_ALLY_ORDERS, 0),
    OPT_LINE(OPTC_ALLY_SELECTIONS, 0),
    { OPTL_HEADING, "Show my allies" },
    OPT_LINE(OPTC_SHARE_PLANS, 0),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Connection", NULL, OPTF_MENU },
};
/* Video: what the picture is and where it goes, and how sharp it is drawn. The main menu's Display row stands at the end
 * of the first column, on a desktop. */
static optionsLine_t const video_lines[] = {
    { OPTL_HEADING, "Picture" },
    OPT_LINE(OPTC_PRESET, 0),
    OPT_LINE(OPTC_GRAPHICS, 0),
    OPT_LINE(OPTC_GAMMA, 0),
    OPT_LINE(OPTC_TV_LINES, OPTF_CONSOLE),
    { OPTL_HEADING, "Frames" },
    OPT_LINE(OPTC_FPS_LIMIT, 0),
    OPT_LINE(OPTC_FPS_DISPLAY, 0),
    OPT_LINE(OPTC_VSYNC, 0),
    OPT_LINE(OPTC_HDR, OPTF_DESKTOP),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Sharpness" },
    OPT_LINE(OPTC_RENDER_SCALE, 0),
    OPT_LINE(OPTC_SHARPENING, 0),
    OPT_LINE(OPTC_UPSCALING, 0),
    OPT_LINE(OPTC_AUTO_SCALE, OPTF_CONSOLE),
    OPT_LINE(OPTC_ANTI_ALIASING, 0),
};
/* Image Quality: what stands in the world, then how its surfaces look. */
static optionsLine_t const quality_lines[] = {
    { OPTL_HEADING, "The world" },
    OPT_LINE(OPTC_PARTICLES, 0),
    OPT_LINE(OPTC_FOLIAGE, OPTF_REFORGED),
    OPT_LINE(OPTC_WATER_QUALITY, OPTF_REFORGED),
    OPT_LINE(OPTC_WATER, OPTF_CLASSIC),
    { OPTL_HEADING, "Shadows" },
    OPT_LINE(OPTC_UNIT_SHADOWS, 0),
    OPT_LINE(OPTC_POINT_SHADOWS, OPTF_REFORGED),
    { OPTL_COLUMN },
    { OPTL_HEADING, "Surfaces" },
    OPT_LINE(OPTC_TEXTURES, 0),
    OPT_LINE(OPTC_TEXTURE_FILTER, 0),
    { OPTL_HEADING, "Light" },
    OPT_LINE(OPTC_LIGHTING, 0),
    OPT_LINE(OPTC_OCCLUSION, OPTF_REFORGED),
};
/* Sound: how loud, then what plays. */
static optionsLine_t const sound_lines[] = {
    { OPTL_HEADING, "Volume" },
    OPT_LINE(OPTC_MASTER_VOLUME, 0),
    OPT_LINE(OPTC_MUSIC_VOLUME, 0),
    OPT_LINE(OPTC_EFFECTS_VOLUME, 0),
    OPT_LINE(OPTC_VOICE_VOLUME, 0),
    OPT_LINE(OPTC_AMBIENT_VOLUME, 0),
    OPT_LINE(OPTC_INTERFACE_VOLUME, 0),
    { OPTL_HEADING, "Output" },
    OPT_LINE(OPTC_OUTPUT_DEVICE, OPTF_MENU | OPTF_DESKTOP),
    OPT_LINE(OPTC_AUDIO_MODE, 0),
    { OPTL_COLUMN },
    { OPTL_HEADING, "What plays" },
    OPT_LINE(OPTC_MUSIC_CHOICE, 0),
    OPT_LINE(OPTC_RESPONSES, 0),
    OPT_LINE(OPTC_MOVEMENT_SOUNDS, 0),
    OPT_LINE(OPTC_SUBTITLES, 0),
    OPT_LINE(OPTC_CLASSIC_SOUND, OPTF_REFORGED),
    { OPTL_HEADING, "How it sounds" },
    OPT_LINE(OPTC_POSITIONAL, 0),
    OPT_LINE(OPTC_MONO, 0),
    OPT_LINE(OPTC_ENVIRONMENT, 0),
    OPT_LINE(OPTC_BACKGROUND, OPTF_DESKTOP),
};

/* The pages in the order of their tabs: how the game plays, then how it looks and sounds. */
typedef enum {
    OPTP_GAMEPLAY,
    OPTP_INTERFACE,
    OPTP_CONTROLLER,
    OPTP_MULTIPLAYER,
    OPTP_VIDEO,
    OPTP_QUALITY,
    OPTP_SOUND,
    OPTP_COUNT
} optionsPageId_t;

#define OPT_PAGE(NAME, COMMAND, TITLE, TAB, LINES) { NAME, COMMAND, TITLE, TAB, LINES, sizeof(LINES) / sizeof(*LINES) }

static optionsPage_t const options_pages[OPTP_COUNT] = {
    [OPTP_GAMEPLAY] = OPT_PAGE("Gameplay", "gameplay", NULL, "Gameplay", gameplay_lines),
    [OPTP_INTERFACE] = OPT_PAGE("Interface", "interface", NULL, "Interface", interface_lines),
    [OPTP_CONTROLLER] = OPT_PAGE("Controller", "controller", NULL, "Controller", controller_lines),
    [OPTP_MULTIPLAYER] = OPT_PAGE("Multiplayer", "multiplayer", NULL, "Multiplayer", multiplayer_lines),
    [OPTP_VIDEO] = OPT_PAGE("Video", "video", NULL, "Video", video_lines),
    [OPTP_QUALITY] = OPT_PAGE("Quality", "quality", NULL, "Image Quality", quality_lines),
    [OPTP_SOUND] = OPT_PAGE("Sound", "sound", NULL, "Sound", sound_lines),
};

/* The main menu's Quenching Mod page, its last tab and behind a button of the menu itself. The in-game dialog has none: the
 * mod takes the files of the next map, so a game that runs has no use for it. */
static optionsLine_t const quenching_lines[] = {
    { OPTL_HEADING, "Quenching Mod" },
    { OPTL_NOTE, "" }, /* what is installed: OptionsMenu_ShowQuenching */
    OPT_LINE(OPTC_QUENCHING, OPTF_QUENCHING),
    OPT_LINE(OPTC_QUENCHING_LOOK, OPTF_QUENCHING),
    OPT_LINE(OPTC_QUENCHING_LIGHT, OPTF_QUENCHING),
    { OPTL_NOTE, "It changes the light, the ground, the trees", NULL, OPTF_NO_QUENCHING },
    { OPTL_NOTE, "and the plants. Get the build that has it,", NULL, OPTF_NO_QUENCHING },
    { OPTL_NOTE, "or see the guide in the port's README.", NULL, OPTF_NO_QUENCHING },
    { OPTL_COLUMN },
    { OPTL_HEADING, "Versus" },
    { OPTL_NOTE, "Bright, with short shadows. Units stand out." },
    { OPTL_HEADING, "Standard" },
    { OPTL_NOTE, "For most games." },
    { OPTL_HEADING, "RPG" },
    { OPTL_NOTE, "Dark and rich, for campaigns." },
};
static optionsPage_t const quenching_page = OPT_PAGE("Quenching", "quenching", NULL, "Quenching Mod", quenching_lines);

/* ---- A page's sheets ---- */

#define OPTIONS_SHEETS 3 // sheets; the most one page has

/* The number of sheets; 1 without an OPTL_SHEET. */
static inline uint32_t OptionsPage_Sheets(optionsPage_t const *page) {
    uint32_t sheets = 1;
    FOR_LOOP(i, page->count) sheets += page->lines[i].kind == OPTL_SHEET;
    return sheets;
}

/* The sheet line `i` stands on, from 0. */
static inline uint32_t OptionsPage_SheetOf(optionsPage_t const *page, uint32_t i) {
    uint32_t sheet = 0;
    FOR_LOOP(k, MIN(i, page->count)) sheet += page->lines[k].kind == OPTL_SHEET;
    return sheet;
}

/* A sheet's panel is <page>Panel, the next ones <page>2Panel and <page>3Panel. */
static inline char const *OptionsPage_SheetName(char *out, size_t size, optionsPage_t const *page, uint32_t sheet) {
    if (sheet) snprintf(out, size, "%s%u", page->name, (unsigned)(sheet + 1));
    else snprintf(out, size, "%s", page->name);
    return out;
}

#include "common/options_build.h" /* and options_wide.h */

#endif
