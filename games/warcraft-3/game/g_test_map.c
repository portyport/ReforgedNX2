/*
 * g_test_map.c - the switches the editor's Test Map starts the game with (games/warcraft-3/common/w3_testmap.h,
 * docs/editor/test-map-options.md), as World Editor's AI Editor Test Configuration sets a test game: each slot's
 * Control and Race, Disable Fog of War and Disable Victory/Defeat. A game without them plays as before.
 */
#include "g_local.h"
#include "jass/jass.h"
#include "games/warcraft-3/common/w3_testmap.h"

/* One word of W3_TEST_PLAYERS: its control and its race, and a long word's team, colour, handicap (percent) and AI
 * difficulty; handicap 0 for a short word, which leaves those to the game as a test without a slot of its own. */
typedef struct {
    w3TestControl_t control;
    playerRace_t race;
    uint32_t team, color, handicap, difficulty;
} testSlot_t;

static bool G_TestMapOn(cstring_t name) { return atoi(gi.CvarString(name, "0")) != 0; }

/* The word that starts text into out; the characters it takes with its comma, 0 when it is no short or long word in
 * range (w3_testmap.h). */
static uint32_t G_TestMapWord(cstring_t text, testSlot_t *out) {
    char word[32], letter = 0;
    unsigned race = 0, team = 0, color = 0, cap = 0, diff = 0;
    int len = 0, end = 0, full = 0;
    if (sscanf(text, "%31[^,]%n", word, &len) != 1 || (text[len] && text[len] != ',')) return 0;
    int const n = sscanf(word, "%c%1u%n:%u:%u:%u:%u%n", &letter, &race, &end, &team, &color, &cap, &diff, &full);
    cstring_t const control = strchr(W3_TEST_CONTROLS, letter);
    bool const shrt = n == 2 && !word[end], lng = n == 6 && !word[full];
    if (n < 2 || !control || race > kPlayerRaceNightElf || (!shrt && !lng)) return 0;
    if (lng && (team >= W3_TEST_SLOTS || color >= W3_TEST_SLOTS || !cap || cap > 100 || diff >= WC3_AI_DIFFICULTY_COUNT))
        return 0;
    *out = (testSlot_t){ (w3TestControl_t)(control - W3_TEST_CONTROLS), (playerRace_t)race, team, color, cap, diff };
    return (uint32_t)len + (text[len] == ',');
}

/* The words of text into out, by map player; how many, 0 when a word is not one or the slots hold not exactly one
 * user (logged). */
static uint32_t G_TestMapParse(cstring_t text, testSlot_t out[MAX_PLAYERS]) {
    uint32_t count = 0, users = 0;
    for (cstring_t p = text; *p && count < MAX_PLAYERS; count++) {
        uint32_t const len = G_TestMapWord(p, out + count);
        if (!len) {
            fprintf(stderr, "WC3: %s \"%s\": word %u is no control (%s) and race (0..4), a long one with team and colour "
                    "(0..%u), handicap (1..100) and AI difficulty (0..%u); Test Map's own seating plays\n", W3_TEST_PLAYERS,
                    text, (unsigned)count + 1, W3_TEST_CONTROLS, W3_TEST_SLOTS - 1, WC3_AI_DIFFICULTY_COUNT - 1);
            return 0;
        }
        users += out[count].control == W3_TEST_USER;
        p += len;
    }
    if (users != 1) {
        fprintf(stderr, "WC3: %s \"%s\" names %u users, not one; Test Map's own seating plays\n", W3_TEST_PLAYERS, text,
                (unsigned)users);
        return 0;
    }
    return count;
}

bool G_TestMapPlayers(mapInfo_t *info) {
    testSlot_t slots[MAX_PLAYERS];
    cstring_t const text = gi.CvarString(W3_TEST_PLAYERS, "");
    uint32_t const count = *text ? G_TestMapParse(text, slots) : 0;
    if (!count) return false;
    FOR_LOOP(i, MAX_PLAYERS) {
        mapPlayer_t *player = info->players + i;
        bool const seat = player->playerType == kPlayerTypeHuman || player->playerType == kPlayerTypeComputer;
        if (!player->used || !seat) continue;
        /* a slot past the words is left out, so no User slot of the map's stays to take the user's place */
        testSlot_t const s = i < count ? slots[i] : (testSlot_t){ .control = W3_TEST_NONE, .race = kPlayerRaceNone };
        static playerType_t const types[W3_TEST_CONTROL_COUNT] = { kPlayerTypeNone, kPlayerTypeComputer, kPlayerTypeHuman };
        player->playerType = types[s.control], player->playerRace = s.race;
        player->directOpponent = s.control == W3_TEST_COMPUTER; /* its JASS control and name are a computer's */
        if (!s.handicap) continue; /* a short word: the game's own team and colour, 100% and Normal */
        /* a long word seats the slot as a lobby slot does (SV_ApplyLobbySettings): G_InitMapPlayerSlot reads the
         * handicap and difficulty, G_ApplyLobbyTeams the team, which its nonzero handicap makes the slot's own */
        player->color = s.color, player->handicap = s.handicap, player->difficulty = s.difficulty;
        gi.MovePlayerToTeam(info, i, s.team);
    }
    return true;
}

void G_TestMapStart(void) {
    bool const reveal = G_TestMapOn(W3_TEST_REVEAL), novicdef = G_TestMapOn(W3_TEST_NOVICDEF);
    FOR_LOOP(i, MAX_PLAYERS) {
        gameClient_t *client = game.clients + i;
        if (!client->mapplayer || client->mapplayer->playerType != kPlayerTypeHuman) continue;
        if (reveal) G_SeeAll(client, true);
        if (novicdef) client->chat_cheats |= CHAT_CHEAT_NO_VICTORY | CHAT_CHEAT_NO_DEFEAT;
    }
}

bool G_TestMapTextLine(char *out, size_t size, cstring_t text, cstring_t func) {
    if (!G_TestMapOn(W3_TEST_LOG)) return false;
    cstring_t const shown = G_LevelString(text) ? G_LevelString(text) : text;
    int const n = func ? snprintf(out, size, W3_TEST_TEXT "%s (in %s)", shown, func) : snprintf(out, size, W3_TEST_TEXT "%s", shown);
    for (char *c = out; *c; c++)
        if (*c == '\n' || *c == '\r') *c = ' '; /* one text, one line: the editor reads the log by lines */
    return n >= 0;
}

void G_TestMapText(jass_t *j, cstring_t text) {
    char line[512];
    if (text && G_TestMapTextLine(line, sizeof(line), text, jass_currentfunctionname(j))) fprintf(stderr, "%s\n", line);
}
