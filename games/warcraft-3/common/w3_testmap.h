/*
 * w3_testmap.h - the switches the editor's Test Map starts the game with (docs/editor/test-map-options.md): the
 * editor writes them as +set arguments (ed_testmap.c), the game reads them at map start (g_test_map.c). None of them
 * is archived, so a test run never changes the player's own settings.
 */
#ifndef W3_TESTMAP_H
#define W3_TESTMAP_H

/* The players, one word per map player in its order, comma-separated: a control letter of W3_TEST_CONTROLS, then the
 * race as playerRace_t's digit (0 Random to 4 Night Elf), as World Editor's AI Editor Test Configuration sets each
 * slot's Control and Race. "u0,c2,n0": player 1 a Random user, player 2 an Orc computer, player 3 left out. A long
 * word adds the slot's Team, Color, Handicap and AI Difficulty after colons, as a lobby slot gives them: the team and
 * the colour from 0 (below W3_TEST_SLOTS), the handicap in percent (1 to 100), the difficulty as aidifficulty's
 * number (0 Newbie to 2 Insane). "u0:1:2:80:1": a Random user on Team 2 in Teal at 80%. */
#define W3_TEST_PLAYERS "wc3_test_players"
#define W3_TEST_REVEAL "wc3_test_reveal"     /* "1": the user's fog of war off, as iseedeadpeople (Disable Fog of War) */
#define W3_TEST_NOVICDEF "wc3_test_novicdef" /* "1": no victory and no defeat, as itvexesme and strengthandhonor */
#define W3_TEST_LOG "wc3_test_log"           /* "1": the map script's DisplayText lines go to stderr as well */
#define W3_TEST_SPEED "sv_game_speed"        /* the game's speed, 0 Slow to 2 Fast (g_game_speed.c) */
#define W3_TEST_TEXT "DisplayText: "         /* a DisplayText line's start on stderr: the text, then " (in <function>)" */
/* Preferences > Test Map (docs/editor/preferences.md): the difficulty as gamedifficulty's number (0 Easy to 2 Hard),
 * "0" for a seed of its own instead of the direct launch's fixed one, and the name the user plays under. */
#define W3_TEST_DIFFICULTY "wc3_test_difficulty"
#define W3_TEST_FIXEDSEED "wc3_test_fixedseed"
#define W3_TEST_PROFILE "wc3_test_profile"

/* A word's control letter, by index: the slot left out, a computer opponent, the one user. */
typedef enum { W3_TEST_NONE, W3_TEST_COMPUTER, W3_TEST_USER, W3_TEST_CONTROL_COUNT } w3TestControl_t;
#define W3_TEST_CONTROLS "ncu" /* by w3TestControl_t */
#define W3_TEST_SLOTS 24       // teams and colours a long word names; a map's playable slots (MAP_WIDE_PLAYER_SLOTS)

#endif
