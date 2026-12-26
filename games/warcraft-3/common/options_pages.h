#ifndef OPTIONS_PAGES_H
#define OPTIONS_PAGES_H

/* The Options pages, once for both screens: the main menu's (menu/screens/options_pages.c) and the in-game Esc dialog's
 * (game/hud/hud_menu_options.c). options_pages[] lists what stands on each page, from the top; OptionsPage_Build makes a
 * page of it from copies of that screen's retail frames, every place and gap read from the FDF. So a setting looks,
 * reads and lines up the same on every page. The rules are docs/design/patterns/options-pages.md. */

#include <stdio.h>
#include <string.h>

#include "common/options_controls.h"
#include "common/stb_fdf.h"

typedef enum {
    OPTL_HEADING, /* words over a group of settings, ending in a colon */
    OPTL_NOTE,    /* a remark, in white */
    OPTL_CONTROL, /* a setting: its words and its checkbox, slider or pop-up */
    OPTL_SHEET,   /* the lines after it stand on the page's next sheet, behind the button at the bottom */
} optionsLineKind_t;

#define OPTF_MENU (1u << 0) // the main menu's alone: the server that writes the in-game dialog cannot know the choices
#define OPTF_DESKTOP (1u << 1) // does nothing on a console: it has one screen, one output and no other programs
#define OPTF_CLASSIC (1u << 2) // does something under the Classic graphics alone
#define OPTF_REFORGED (1u << 3) // under Reforged and Definitive alone
#define OPTF_CONSOLE (1u << 4) // only a console has the device, or a renderer that can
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

/* One page. Its panel is <name>Panel and its button <name>Button, as the FDFs name retail's three. */
typedef struct {
    cstring_t name;
    cstring_t command;    /* the end of the commands that open it: menu_options_<command>, wc3_menu_options_<command> */
    cstring_t title, tab; /* its title and its button's words, the hotkey in white; NULL keeps retail's */
    optionsLine_t const *lines;
    uint32_t count;
} optionsPage_t;

#define OPT_LINE(ID, FLAGS) { OPTL_CONTROL, NULL, &options_controls[ID], FLAGS }

/* Interface: what this client shows over the battlefield, how the HUD looks and how it casts. */
static optionsLine_t const interface_lines[] = {
    { OPTL_HEADING, "Show during a game:" },
    OPT_LINE(OPTC_GAME_TIMER, 0),
    OPT_LINE(OPTC_MINE_WORKERS, 0),
    OPT_LINE(OPTC_DENY_INDICATOR, 0),
    OPT_LINE(OPTC_APM, 0),
    { OPTL_HEADING, "On the command buttons:" },
    OPT_LINE(OPTC_COOLDOWN_NUMBERS, 0),
    OPT_LINE(OPTC_HOTKEY_LETTERS, 0),
    { OPTL_HEADING, "In replays:" },
    OPT_LINE(OPTC_OBSERVER, 0),
    { OPTL_SHEET },
    { OPTL_HEADING, "Over your units:" },
    OPT_LINE(OPTC_LIFE_BARS, 0),
    OPT_LINE(OPTC_TEAM_BARS, 0),
    OPT_LINE(OPTC_HERO_LEVEL, 0),
    OPT_LINE(OPTC_AIR_MARKS, 0),
    { OPTL_HEADING, "At the left edge:" },
    OPT_LINE(OPTC_HERO_BARS, 0),
    { OPTL_SHEET },
    { OPTL_HEADING, "Camera:" },
    OPT_LINE(OPTC_IMPROVED_ZOOM, 0),
    OPT_LINE(OPTC_CAMERA_DISTANCE, 0),
    OPT_LINE(OPTC_CAMERA_MAX, 0),
    OPT_LINE(OPTC_SNAP_WORKER, 0),
    OPT_LINE(OPTC_FADE, OPTF_CLASSIC),
    { OPTL_HEADING, "Quick Cast:" },
    OPT_LINE(OPTC_QUICK_CAST, 0),
    OPT_LINE(OPTC_AUTO_AIM, 0),
    { OPTL_SHEET },
    { OPTL_HEADING, "Appearance:" },
    OPT_LINE(OPTC_HUD_SCALE, 0),
    OPT_LINE(OPTC_MODERN_HUD, 0),
    OPT_LINE(OPTC_REFORGED_COLORS, 0),
    OPT_LINE(OPTC_CLASSIC_CURSOR, OPTF_REFORGED),
    OPT_LINE(OPTC_REDUCED_VIOLENCE, 0),
    OPT_LINE(OPTC_SIDEPANELS, OPTF_CLASSIC),
    OPT_LINE(OPTC_CINEMATIC_PORTRAITS, 0),
    { OPTL_SHEET },
    { OPTL_HEADING, "Main menu:" },
    OPT_LINE(OPTC_THEME, 0),
    OPT_LINE(OPTC_MENU_MOVIE, OPTF_REFORGED),
    OPT_LINE(OPTC_CLASSIC_CAMPAIGN, OPTF_REFORGED),
    { OPTL_HEADING, "Language, from the next map:" },
    OPT_LINE(OPTC_TEXT_LANGUAGE, 0),
    OPT_LINE(OPTC_SPEECH_LANGUAGE, 0),
    { OPTL_SHEET },
    { OPTL_HEADING, "Controller:" },
    OPT_LINE(OPTC_PAD_SPEED, 0),
    OPT_LINE(OPTC_JOYCON_SPEED, OPTF_CONSOLE),
    OPT_LINE(OPTC_PAD_PROFILE, 0),
    OPT_LINE(OPTC_PAD_CARD, 0),
    OPT_LINE(OPTC_PAD_CAMERA, 0),
    OPT_LINE(OPTC_PAD_HINTS, 0),
    OPT_LINE(OPTC_JOYCON_MOUSE, OPTF_CONSOLE),
};
/* Multiplayer: what allies see of each other's plans (docs/games/warcraft-3/ally-plans.md). */
static optionsLine_t const multiplayer_lines[] = {
    { OPTL_HEADING, "Show me what my allies are planning:" },
    OPT_LINE(OPTC_ALLY_CURSORS, 0),
    OPT_LINE(OPTC_ALLY_ORDERS, 0),
    OPT_LINE(OPTC_ALLY_SELECTIONS, 0),
    { OPTL_HEADING, "Show my allies what I am planning:" },
    OPT_LINE(OPTC_SHARE_PLANS, 0),
    { OPTL_NOTE, "Enemies and observers see none of it." },
};
/* Video: the art and the display, below retail's Gamma row (and the main menu's Display row). */
static optionsLine_t const video_lines[] = {
    OPT_LINE(OPTC_PRESET, 0),
    OPT_LINE(OPTC_GRAPHICS, 0),
    { OPTL_NOTE, "Used from the next map on." }, /* a label with that in it ran to two lines, over the next row */
    OPT_LINE(OPTC_FPS_LIMIT, 0),
    OPT_LINE(OPTC_FPS_DISPLAY, 0),
    OPT_LINE(OPTC_VSYNC, 0),
    OPT_LINE(OPTC_HDR, OPTF_DESKTOP),
};
/* Image Quality: what the picture costs, a sheet for each kind: what stands in the world, how its surfaces look, and how
 * much of it is drawn. Upscaling stands below the render scale it works on. No heading over a sheet: a console has a row
 * more on the last. */
static optionsLine_t const quality_lines[] = {
    { OPTL_NOTE, "Lower these if the game runs slowly." },
    OPT_LINE(OPTC_PARTICLES, 0),
    OPT_LINE(OPTC_UNIT_SHADOWS, 0),
    OPT_LINE(OPTC_POINT_SHADOWS, OPTF_REFORGED),
    OPT_LINE(OPTC_FOLIAGE, OPTF_REFORGED),
    OPT_LINE(OPTC_WATER_QUALITY, OPTF_REFORGED),
    OPT_LINE(OPTC_WATER, OPTF_CLASSIC),
    { OPTL_SHEET },
    OPT_LINE(OPTC_TEXTURES, 0),
    { OPTL_NOTE, "Textures: from the next map on." },
    OPT_LINE(OPTC_TEXTURE_FILTER, 0),
    OPT_LINE(OPTC_LIGHTING, 0),
    OPT_LINE(OPTC_OCCLUSION, OPTF_REFORGED),
    { OPTL_SHEET },
    OPT_LINE(OPTC_RENDER_SCALE, 0),
    OPT_LINE(OPTC_AUTO_SCALE, OPTF_CONSOLE),
    OPT_LINE(OPTC_UPSCALING, 0),
    OPT_LINE(OPTC_SHARPENING, 0),
    OPT_LINE(OPTC_ANTI_ALIASING, 0),
};
/* Sound: how loud first, then what plays. */
static optionsLine_t const sound_lines[] = {
    OPT_LINE(OPTC_MASTER_VOLUME, 0),
    OPT_LINE(OPTC_MUSIC_VOLUME, 0),
    OPT_LINE(OPTC_EFFECTS_VOLUME, 0),
    OPT_LINE(OPTC_VOICE_VOLUME, 0),
    OPT_LINE(OPTC_AMBIENT_VOLUME, 0),
    OPT_LINE(OPTC_INTERFACE_VOLUME, 0),
    OPT_LINE(OPTC_OUTPUT_DEVICE, OPTF_MENU | OPTF_DESKTOP),
    OPT_LINE(OPTC_AUDIO_MODE, 0),
    { OPTL_SHEET },
    OPT_LINE(OPTC_MUSIC_CHOICE, 0),
    { OPTL_NOTE, "Used from the next map on." },
    { OPTL_HEADING, "Sounds:" },
    OPT_LINE(OPTC_RESPONSES, 0),
    OPT_LINE(OPTC_MOVEMENT_SOUNDS, 0),
    OPT_LINE(OPTC_SUBTITLES, 0),
    OPT_LINE(OPTC_POSITIONAL, 0),
    OPT_LINE(OPTC_MONO, 0),
    OPT_LINE(OPTC_BACKGROUND, OPTF_DESKTOP),
    OPT_LINE(OPTC_CLASSIC_SOUND, OPTF_REFORGED),
    OPT_LINE(OPTC_ENVIRONMENT, 0),
};

/* The pages in the order of their buttons: how the game plays, then how it looks and sounds. */
typedef enum {
    OPTP_GAMEPLAY,
    OPTP_INTERFACE,
    OPTP_MULTIPLAYER,
    OPTP_VIDEO,
    OPTP_QUALITY,
    OPTP_SOUND,
    OPTP_COUNT
} optionsPageId_t;

#define OPT_PAGE(NAME, COMMAND, TITLE, TAB, LINES) { NAME, COMMAND, TITLE, TAB, LINES, sizeof(LINES) / sizeof(*LINES) }

static optionsPage_t const options_pages[OPTP_COUNT] = {
    [OPTP_GAMEPLAY] = { "Gameplay", "gameplay" }, /* retail's own page, its frames bound by name */
    [OPTP_INTERFACE] = OPT_PAGE("Interface", "interface", "Interface Options", "|CffffffffI|Rnterface", interface_lines),
    [OPTP_MULTIPLAYER] = OPT_PAGE("Multiplayer", "multiplayer", "Multiplayer Options", "KEY_MULTIPLAYER", multiplayer_lines),
    [OPTP_VIDEO] = OPT_PAGE("Video", "video", NULL, NULL, video_lines),
    [OPTP_QUALITY] = OPT_PAGE("Quality", "quality", "Image Quality Options", "Image |CffffffffQ|Ruality", quality_lines),
    [OPTP_SOUND] = OPT_PAGE("Sound", "sound", NULL, NULL, sound_lines),
};

/* ---- A page's sheets ---- */

#define OPTIONS_SHEETS 6 // sheets; the most one page has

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

#include "common/options_build.h"

#endif
