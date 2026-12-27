#ifndef OPTIONS_HELP_H
#define OPTIONS_HELP_H

/* What each setting of the Options pages does, in the line at the bottom of both screens: the setting the pointer or the
 * D-pad is on (docs/design/patterns/options-pages.md#the-line-at-the-bottom). A sentence or two, for a player who does
 * not know the word on the label. It says what a setting costs where that is not little, and when it takes effect where
 * that is not at once. */

#include <string.h>

#include "common/options_controls.h"

#define OPTIONS_HELP_MAX 190 // letters; three lines beside OK and Cancel

static cstring_t const options_help[OPTC_COUNT] = {
    [OPTC_MOUSE_SCROLL] = "How fast the view moves when the pointer is at the edge of the screen.",
    [OPTC_EDGE_SCROLL] = "Ticked, the view stays put when the pointer reaches the edge of the screen.",
    [OPTC_KEY_SCROLL] = "How fast the view moves with the arrow keys or the camera stick.",
    [OPTC_TOOLTIPS] = "Shows the full text about a button. Unticked, you see its name and cost only.",
    [OPTC_SUBGROUP_ORDER] = "Hold Ctrl while giving an order and only the highlighted type of unit in your group follows it.",
    [OPTC_FORMATION_TOGGLE] = "Hold Alt while ordering a move to turn moving in formation on or off for that one order.",
    [OPTC_CUSTOM_KEYS] = "Uses your own keys for the command buttons. Pick them with Hotkeys. Used from the next map on.",
    [OPTC_AUTOSAVE_REPLAYS] = "Keeps a replay of every game you finish. You find them under Single Player, View Replay.",

    [OPTC_GAME_TIMER] = "Shows how long the game has been going, under the day and night clock.",
    [OPTC_MINE_WORKERS] = "Shows over each of your gold mines how many workers it has. Five is full.",
    [OPTC_DENY_INDICATOR] = "Shows \"Denied\" when a player kills their own unit so that nobody gets the experience.",
    [OPTC_APM] = "Shows how many buttons you pressed in the last minute, under your gold and lumber.",
    [OPTC_COOLDOWN_NUMBERS] = "Shows on a spell or item button how many seconds are left until you can use it again.",
    [OPTC_HOTKEY_LETTERS] = "Shows each command button's keyboard key in its corner.",
    [OPTC_LIFE_BARS] = "When units show their life. Normal: while you point at them. Damaged: also when they are hurt. Always: all the time.",
    [OPTC_TEAM_BARS] = "Life bars have the player's color instead of going from green to red.",
    [OPTC_HERO_LEVEL] = "Shows a hero's level beside the life bar.",
    [OPTC_AIR_MARKS] = "Marks the ground under flying units, so you see where they really are.",
    [OPTC_HERO_BARS] = "Shows life and mana under your heroes' portraits at the left edge.",
    [OPTC_CAMERA_DISTANCE] = "How far away the camera is until you zoom.",
    [OPTC_CAMERA_MAX] = "How far you can zoom out. Seeing more of the map at once makes the game run slower.",
    [OPTC_OBSERVER] = "Adds statistics and more ways to look around while you watch a replay.",
    [OPTC_THEME] = "The picture and music of the main menu.",
    [OPTC_MENU_MOVIE] = "Plays a movie behind the main menu. Unticked, it shows the 3D scene instead.",
    [OPTC_CLASSIC_CAMPAIGN] = "Shows the campaign screens of the original game.",
    [OPTC_TEXT_LANGUAGE] = "The language of the texts, from the ones that are installed. Used from the next map on.",
    [OPTC_SPEECH_LANGUAGE] = "The language of the voices, from the ones that are installed. Used from the next map on.",
    [OPTC_PAD_PROFILE] = "Which button does what. Handheld is made for playing with the console in your hands.",
    [OPTC_PAD_CARD] = "When the D-pad moves over the skill buttons. After L: once you press L. Menus: also in menus like Build. Always: all the time.",
    [OPTC_PAD_CAMERA] = "The camera stick moves the view at one speed, as arrow keys do. Unticked, pushing it further moves faster.",
    [OPTC_PAD_SPEED] = "How fast the stick moves the pointer.",
    [OPTC_PAD_HINTS] = "Hold ZL, ZR or another trigger and the screen shows what the other buttons do now.",
    [OPTC_JOYCON_MOUSE] = "Put a Joy-Con 2 on its side on a table and it works as a mouse.",
    [OPTC_JOYCON_SPEED] = "How far the pointer moves when you use a Joy-Con 2 as a mouse.",
    [OPTC_HUD_SCALE] = "The size of the panels at the bottom, the skill buttons and the hero portraits.",
    [OPTC_SIDEPANELS] = "Fills the space beside the bottom panels on a wide screen.",
    [OPTC_IMPROVED_ZOOM] = "Lets the camera go further out than in the original game. Unticked, the two sliders here do nothing.",
    [OPTC_SNAP_WORKER] = "The idle worker button selects first and moves the view when you press it twice. Unticked, it does both at once.",
    [OPTC_FADE] = "Trees in front of a unit you selected turn see-through.",
    [OPTC_MODERN_HUD] = "A slimmer layout that covers less of the map.",
    [OPTC_REFORGED_COLORS] = "Uses Reforged's player colors instead of the original ones.",
    [OPTC_CLASSIC_CURSOR] = "Uses the original game's pointer. Used from the next map on.",
    [OPTC_REDUCED_VIOLENCE] = "Leaves out blood and gore. Used from the next map on.",
    [OPTC_CINEMATIC_PORTRAITS] = "Shows the face of whoever is talking in a cinematic. Unticked, you see the words only.",
    [OPTC_QUICK_CAST] = "A spell's key casts it right away where you point, with no second click.",
    [OPTC_AUTO_AIM] = "Hero spells pick a target by themselves: attacks take the strongest enemy nearby, healing the ally who needs it most.",

    [OPTC_ALLY_CURSORS] = "Shows where your allies are pointing.",
    [OPTC_ALLY_ORDERS] = "Shows what your allies are about to order or build, and where.",
    [OPTC_ALLY_SELECTIONS] = "Puts a broken ring around the units your allies have selected.",
    [OPTC_SHARE_PLANS] = "Lets your allies see the same about you. Enemies and observers never see any of it.",

    [OPTC_GAMMA] = "Makes dark parts of the picture brighter or darker. The middle is normal.",
    [OPTC_PRESET] = "Sets all the picture options at once. The number is the frame rate it goes for. Change one yourself and it says Custom.",
    [OPTC_GRAPHICS] = "Classic is the original look, Reforged the new models, Definitive the new models with newer lighting. Used from the next map on.",
    [OPTC_TV_LINES] = "The picture size sent to the TV. 1440p and 4K make text and edges sharper on a 4K TV, but cost some speed and memory. Handheld stays at 1080p.",
    [OPTC_FPS_LIMIT] = "The most frames the game draws in a second. Lower uses less power and can feel steadier.",
    [OPTC_FPS_DISPLAY] = "Shows the frame rate in a corner. Medium and Full add how long each part of a frame takes.",
    [OPTC_VSYNC] = "Waits for the screen before showing a new picture. This stops the picture from tearing, but adds a little delay.",
    [OPTC_HDR] = "Brighter highlights and more colors, on a screen that can show them. Needs a restart of the game.",

    [OPTC_PARTICLES] = "How much smoke, fire and magic you see. Lower helps in big battles.",
    [OPTC_UNIT_SHADOWS] = "Classic is a round spot under each unit. Low, Medium and High are real shadows, sharper each time. High costs a lot of speed.",
    [OPTC_FOLIAGE] = "How much grass and small plants grow on the ground. High costs a lot of speed.",
    [OPTC_TEXTURES] = "How sharp surfaces are up close. Lower uses less memory. Used from the next map on.",
    [OPTC_TEXTURE_FILTER] = "Keeps the ground sharp further away. Costs little speed.",
    [OPTC_SHARPENING] = "Makes edges and details crisper. Too much looks grainy. Costs almost no speed.",
    [OPTC_RENDER_SCALE] = "The size the 3D picture is drawn at. Under 100% is faster but softer. Over 100% is finer and much slower.",
    [OPTC_AUTO_SCALE] = "Draws the 3D picture a bit smaller while a scene is too heavy, so the frame rate holds.",
    [OPTC_UPSCALING] = "Brings a smaller 3D picture up to the full screen with FSR 1, which is sharper than plain stretching.",
    [OPTC_LIGHTING] = "Lights units and the ground more finely than the original game. Costs some speed.",
    [OPTC_WATER] = "Adds reflections and waves to the original water. Costs some speed.",
    [OPTC_WATER_QUALITY] = "How finely water is drawn: waves, reflections and foam. Matters on maps with a lot of water.",
    [OPTC_ANTI_ALIASING] = "Smooths jagged edges. Costs little speed, and softens the picture slightly.",
    [OPTC_OCCLUSION] = "Adds soft shade in corners and where things touch the ground. Costs some speed.",
    [OPTC_POINT_SHADOWS] = "How many torches and fires near the camera cast shadows. Each one costs speed.",

    [OPTC_MASTER_VOLUME] = "How loud everything is.",
    [OPTC_MUSIC_VOLUME] = "How loud the music is.",
    [OPTC_EFFECTS_VOLUME] = "How loud fights, spells and footsteps are.",
    [OPTC_VOICE_VOLUME] = "How loud units and characters speak.",
    [OPTC_AMBIENT_VOLUME] = "How loud birds, wind, waterfalls and the like are.",
    [OPTC_INTERFACE_VOLUME] = "How loud button clicks and warnings are.",
    [OPTC_OUTPUT_DEVICE] = "Which speakers or headphones the sound goes to.",
    [OPTC_AUDIO_MODE] = "Wide keeps loud and quiet sounds far apart. Night brings them together, so nothing booms and you still hear the quiet parts.",
    [OPTC_MUSIC_CHOICE] = "The music during a game. Maps with their own music keep it. Used from the next map on.",
    [OPTC_CLASSIC_SOUND] = "Uses the original game's sounds with the new graphics. Used from the next map on.",
    [OPTC_ENVIRONMENT] = "Adds echo where a map asks for it, such as in a dungeon.",
    [OPTC_MOVEMENT_SOUNDS] = "Plays footsteps, hooves and wheels while units move.",
    [OPTC_POSITIONAL] = "Sounds come from the side they happen on. Unticked, both ears hear the same.",
    [OPTC_MONO] = "Plays the same sound in both ears. Good if you use one earphone or hear better on one side.",
    [OPTC_BACKGROUND] = "Keeps playing sound while you are in another window.",
    [OPTC_SUBTITLES] = "Shows what characters say as text.",
    [OPTC_RESPONSES] = "Units answer when you select them or give an order.",

    [OPTC_QUENCHING] = "Uses the mod's light, ground, trees and plants instead of the game's. Used from the next map on.",
    [OPTC_QUENCHING_LOOK] = "Versus is bright, with short shadows, so units stand out. Standard is for most games. RPG is dark and rich, for campaigns.",
    [OPTC_QUENCHING_LIGHT] = "Uses the mod's trees from 2018, which have less detail. Turn it on if maps with many trees run slowly.",
};

/* By cvar: each source file that includes the tables has a copy of its own, so a pointer does not say which row it is. */
static inline cstring_t Options_Help(cstring_t cvar) {
    FOR_LOOP(i, OPTC_COUNT) if (options_controls[i].cvar && !strcmp(options_controls[i].cvar, cvar)) return options_help[i];
    return NULL;
}

#endif
