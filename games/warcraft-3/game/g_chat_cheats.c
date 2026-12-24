/*
 * g_chat_cheats.c - the cheat codes 1.29.2 takes typed into a single-player game's chat (issue #623, measured in
 * docs/games/warcraft-3/chat-cheats.md). A code is the line's first word, in any case. Its line reaches no one and no
 * EVENT_PLAYER_CHAT trigger; most codes show "name: Cheat enabled!" (GlobalStrings CHEATENABLED), or "Cheat
 * disabled!" (CHEATDISABLED) when a toggle went off, as a chat line of its own. A multiplayer game's line is chat.
 */

#include "g_local.h"

#define CHEAT_AMOUNT 500 // gold or lumber; what greedisgood, keysersoze and leafittome give without a number (measured)
#define CHEAT_NO_EFFECT MAKEFOURCC('_', 0, 0, 0) // code; UpgradeData's "_" effect1, an upgrade sharpandshiny skips
#define CHEAT_DIGITS 9 // digits; the most of a number read, below INT32_MAX; 1.29.2 gave 1000000, more not measured

/* A code's effect, given the number typed after it and whether one was. Returns whether its message is "enabled". */
typedef bool (*chatCheatRun_t)(edict_t *ent, uint32_t number, bool typed);

/* One code: the word typed and its effect. */
typedef struct {
    cstring_t word;
    chatCheatRun_t run;
} chatCheat_t;

/* Turns a code that stays on until typed again on or off; returns whether it is on now. */
static bool cheat_toggle(edict_t *ent, chatCheatFlag_t flag) { return (ent->client->chat_cheats ^= flag) & flag; }

static void cheat_give(edict_t *ent, uint32_t state, uint32_t number, bool typed) {
    G_AddResource(&ent->client->ps, state, typed ? number : CHEAT_AMOUNT);
    G_InvalidateCommands(ent->client);
}

static bool cheat_greed(edict_t *ent, uint32_t number, bool typed) {
    cheat_give(ent, PLAYERSTATE_RESOURCE_GOLD, number, typed);
    cheat_give(ent, PLAYERSTATE_RESOURCE_LUMBER, number, typed);
    return true;
}
static bool cheat_gold(edict_t *ent, uint32_t number, bool typed) {
    cheat_give(ent, PLAYERSTATE_RESOURCE_GOLD, number, typed);
    return true;
}
static bool cheat_lumber(edict_t *ent, uint32_t number, bool typed) {
    cheat_give(ent, PLAYERSTATE_RESOURCE_LUMBER, number, typed);
    return true;
}

/* riseandshine and lightsout set the clock to the authored dawn and dusk, 6:00 and 18:00 as measured. */
static bool cheat_dawn(edict_t *ent, uint32_t number, bool typed) {
    (void)ent; (void)number; (void)typed;
    G_SetTimeOfDay(game.constants.dawnTimeGameHours);
    return true;
}
static bool cheat_dusk(edict_t *ent, uint32_t number, bool typed) {
    (void)ent; (void)number; (void)typed;
    G_SetTimeOfDay(game.constants.duskTimeGameHours);
    return true;
}

/* daylightsavings N sets the hour N, 0:00 for a number past the day's last hour (25, 30, and 12.5 read as 125);
 * alone it stops the clock, enabled, or starts it again, disabled. */
static bool cheat_daylight(edict_t *ent, uint32_t number, bool typed) {
    (void)ent;
    if (!typed) {
        G_SuspendTimeOfDay(!level.timeofday.suspended);
        return level.timeofday.suspended;
    }
    G_SetTimeOfDay(number < game.constants.gameDayHours ? (float)number : 0.0f);
    return true;
}

/* iseedeadpeople on turns fog and the black mask off, as FogEnable(false) and FogMaskEnable(false) do, explores the
 * whole map and shows every unit, though a script turns fog back on (g_fow.c). Off turns fog and mask on, whatever
 * the script had set, and leaves the map explored. */
void G_SeeAll(gameClient_t *client, bool on) {
    SET_FLAG(client->chat_cheats, CHAT_CHEAT_SEE_ALL, on);
    SET_FLAG(client->ps.rdflags, RDF_NOFOG | RDF_NOFOGMASK, on);
    if (on) G_FowSetStateRect(&(fogWrite_t){ client->ps.number, WC3_FOG_STATE_VISIBLE, false }, &level.fow.bounds);
}

static bool cheat_seeall(edict_t *ent, uint32_t number, bool typed) {
    bool const on = !(ent->client->chat_cheats & CHAT_CHEAT_SEE_ALL);
    (void)number; (void)typed;
    G_SeeAll(ent->client, on);
    return on;
}

/* whosyourdaddy: the player's attacks kill in one hit and attacks on its units do nothing (s_attack.c); measured
 * with attacks only, so spell damage is untouched. */
static bool cheat_god(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_GOD);
}

/* thereisnospoon: the player's spells cost no mana (s_spell.c); the mana is not filled. */
static bool cheat_mana(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_NO_MANA);
}

/* thedudeabides on ends every running cooldown of the player's units; 1.29.2 cooled a later Holy Light down for its
 * 5 s as before, on or off, so the flag changes nothing else. */
static bool cheat_cooldowns(edict_t *ent, uint32_t number, bool typed) {
    bool const on = cheat_toggle(ent, CHAT_CHEAT_COOLDOWNS);
    (void)number; (void)typed;
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *unit = g_edicts + i;
        if (on && unit->inuse && unit->s.player == ent->client->ps.number) S_SpellResetCooldowns(unit);
    }
    return on;
}

/* warpten, pointbreak and synergy: production 16 times faster, training past the food cap, requirements lifted
 * (g_building.c, s_train.c, s_repair.c, g_food.c). */
static bool cheat_fast(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_FAST);
}
static bool cheat_food(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_FOOD);
}
static bool cheat_tech(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_TECH);
}

/* sharpandshiny: every upgrade with an effect1, every race's, one level up to its maxlevel each typing (1.29.2: four
 * typings took Rhme to 3, Rhlh to 2, Rhan to 1 and Rome to 3; Rhde and Rhpm, whose effect1 is "_", stayed 0).
 * TODO: a map's own new upgrade types are not walked; retail was not measured with one (issue #623). */
static bool cheat_upgrades(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    FOR_LOOP(i, g_UpgradeDataCount) {
        UpgradeData_t const *up = G_UpgradeData(g_UpgradeData[i].id);
        if (up->effect[0] && up->effect[0] != CHEAT_NO_EFFECT &&
            G_GetPlayerTechResearchedLevel(ent->client, up->id) < up->maxLevel)
            G_AddPlayerTechResearched(ent->client, up->id, 1);
    }
    return true;
}

/* allyourbasearebelongtous and somebodysetupusthebomb fire the player's EVENT_PLAYER_VICTORY and EVENT_PLAYER_DEFEAT
 * and nothing else (1.29.2: no dialog, the player not removed, the game going on), so a map's own triggers decide:
 * melee's MeleeTriggerActionPlayerDefeated, a campaign's victory trigger. itvexesme and strengthandhonor are toggles
 * the natives IsNoVictoryCheat and IsNoDefeatCheat report (api_misc.h): with them on, Blizzard.j's
 * CustomVictoryBJ and CustomDefeatBJ showed no dialog, while the two codes' events still fired. */
static bool cheat_victory(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    G_PublishEvent(ent, EVENT_PLAYER_VICTORY);
    return true;
}
static bool cheat_defeat(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    G_PublishEvent(ent, EVENT_PLAYER_DEFEAT);
    return true;
}
static bool cheat_no_victory(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_NO_VICTORY);
}
static bool cheat_no_defeat(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_NO_DEFEAT);
}

/* iocainepowder: corpses that begin to decay while it is on decay 16 times faster (m_unit.c); 1.29.2's footman went
 * 5.6 s after its 3 s death animation in place of 90 s, a farm 1.9 s in place of 30 s. */
static bool cheat_decay(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_DECAY);
}

/* No change to research time, requirements or costs was observed with this toggle (#623). */
static bool cheat_galt(edict_t *ent, uint32_t number, bool typed) {
    (void)number; (void)typed;
    return cheat_toggle(ent, CHAT_CHEAT_JOHN_GALT);
}

static chatCheat_t const chat_cheats[] = {
    { "allyourbasearebelongtous", cheat_victory },
    { "daylightsavings", cheat_daylight },
    { "greedisgood", cheat_greed },
    { "iocainepowder", cheat_decay },
    { "iseedeadpeople", cheat_seeall },
    { "itvexesme", cheat_no_victory },
    { "keysersoze", cheat_gold },
    { "leafittome", cheat_lumber },
    { "lightsout", cheat_dusk },
    { "pointbreak", cheat_food },
    { "riseandshine", cheat_dawn },
    { "sharpandshiny", cheat_upgrades },
    { "somebodysetupusthebomb", cheat_defeat },
    { "strengthandhonor", cheat_no_defeat },
    { "synergy", cheat_tech },
    { "thedudeabides", cheat_cooldowns },
    { "thereisnospoon", cheat_mana },
    { "warpten", cheat_fast },
    { "whoisjohngalt", cheat_galt },
    { "whosyourdaddy", cheat_god },
};

/* The number after a code as 1.29.2 read it: the second word's digits, a minus sign and letters dropped ("-100" gave
 * 100, "12abc" 12); none when a third word follows ("greedisgood 1 2" gave nothing). */
static uint32_t cheat_number(cstring_t args, bool *typed) {
    char word[64] = "", more[2] = "";
    uint32_t number = 0, digits = 0;
    int const words = sscanf(args, "%63s %1s", word, more);
    *typed = words >= 1;
    if (words != 1) return 0;
    for (cstring_t c = word; *c && digits < CHEAT_DIGITS; c++)
        if (*c >= '0' && *c <= '9') number = number * 10 + (uint32_t)(*c - '0'), digits++;
    return number;
}

bool G_ChatCheat(edict_t *ent, cstring_t text) {
    char code[32];
    int skip = 0;
    if (!G_IsSinglePlayer() || sscanf(text, " %31s%n", code, &skip) != 1) return false;
    /* These two codes consume the line without a confirmation. The song matches PH1 in a 1.29.2 capture. */
    if (!strcasecmp(code, "motherland")) {
        G_CampaignJump(text + skip);
        return true;
    }
    if (!strcasecmp(code, "tenthleveltaurenchieftain")) {
        G_MusicPlay("Sound\\Music\\mp3Music\\PH1.mp3", 0, 0);
        return true;
    }
    FOR_LOOP(i, sizeof(chat_cheats) / sizeof(*chat_cheats)) {
        bool typed;
        uint32_t number;
        if (strcasecmp(code, chat_cheats[i].word)) continue;
        number = cheat_number(text + skip, &typed);
        UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
        cstring_t const key = chat_cheats[i].run(ent, number, typed) ? "CHEATENABLED" : "CHEATDISABLED";
        /* 1.29.2's "name: Cheat enabled!" to the player alone and with no [All] tag, which its chat lines have. */
        char name[G_COLOR_NAME_LEN], line[160];
        G_PlayerColorName(ent->client, ent->client, name);
        snprintf(line, sizeof(line), "%s: %s", name, UI_GetString(key));
        UI_ShowTransientText(ent, &MAKE(vec2_t, 0, 0), line, UI_MessageDuration(line));
        return true;
    }
    return false;
}

bool G_PlayerChatCheat(uint32_t player, chatCheatFlag_t flag) {
    gameClient_t *client = player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
    return client && (client->chat_cheats & flag);
}

/* Only a single-player game's one human can type a code, so any player's is the game's. */
bool G_ChatCheatOn(chatCheatFlag_t flag) {
    FOR_LOOP(i, MAX_PLAYERS) if (G_PlayerChatCheat(i, flag)) return true;
    return false;
}

float G_PlayerWorkRate(uint32_t player) { return G_PlayerChatCheat(player, CHAT_CHEAT_FAST) ? CHAT_CHEAT_RATE : 1.0f; }
