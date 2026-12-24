/*
 * g_bot_captain_home.c -- where a computer's captains are at home (#1008, #2139).
 *
 * Measured in 1.29.2 (docs/games/warcraft-3/player-ai-captain-walk.md, player-ai-unit-homing.md): no melee script calls
 * SetCaptainHome, and CreateCaptains gives each captain a home of its own. The defence captain's, where new units walk,
 * is the middle of the main hall and its Gold Mine; the attack captain's lies behind the hall as the mine sees it. Ours
 * gathered both in the way of the gold.
 */
#include "ai/bot_captain.h"
#include "ai/bot_hit.h"
#include "skills/s_skills.h"

#define BOT_CAPTAIN_BEHIND 300.0f // world units from the hall: (-199,-224) with the mine at (512,576), (-141,-264) with
                                  // it at (512,960), (245,172) for (-640,-448), a Tree of Life and a Great Hall alike
#define BOT_CAPTAIN_MINE_REACH 2000.0f // world units; BZ_COMPAT_GUESS: a mine 1088 from the hall was its own, one 3685
                                       // away was not

/* common.ai captain selectors are script constants: ATTACK_CAPTAIN=1, DEFENSE_CAPTAIN=2, BOTH_CAPTAINS=3. A new home
 * does not move the captain (1.29.2). */
void G_BotSetCaptainHome(player_t *player, int32_t which, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    vec2_t const home = { x, y };
    vec2_t widget;
    if (!bot) return;
    /* A captain takes one ground cell. Keep the requested point for AImove (#1165). */
    edict_t marker = MAKE(edict_t, .svflags = SVF_MONSTER);
    G_FindUnitUnstuckPosition(&marker, &home, &widget);
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) {
        botCaptain_t *captain = &bot->captains[i];
        if (which != 3 && which != (int32_t)i + 1) continue;
        captain->home = home;
        captain->home_widget = widget;
        captain->home_valid = true;
    }
}

/* Without a hall that has a mine the attack captain is at the Gold Mine nearest its player's start (1.29.2).
 * BZ_COMPAT_GUESS: and at the start itself on a map without one. */
static bool captain_start(bot_t const *bot, vec2_t *home) {
    static edict_t *mines[MAX_ENTITIES]; /* one thread runs the game */
    int32_t const start = bot->player->start_location;
    edict_t const *best = NULL;
    if (!level.mapinfo || start < 0 || start >= MAX_PLAYERS) return false;
    vec2_t const at = level.mapinfo->players[start].startingPosition;
    FOR_LOOP(i, S_GoldMinesFor(PLAYER_NUM(bot->player), mines))
        if (!best || Vector2_distance(&mines[i]->s.origin2, &at) < Vector2_distance(&best->s.origin2, &at)) best = mines[i];
    *home = best ? best->s.origin2 : at;
    return true;
}

/* The homes the captains have until a script sets others, as its AI starts and again with CreateCaptains and
 * ResetCaptainLocs. The attack captain stands at its own from then on. */
void G_BotTownHome(bot_t *bot) {
    botCaptain_t *captain = &bot->captains[BOT_CAPTAIN_ATTACK];
    edict_t const *hall = G_BotMainHall(bot->player), *mine = NULL;
    vec2_t home;
    FOR_LOOP(i, ARRAY_COUNT(bot->towns)) if (hall && bot->towns[i].hall == hall) mine = G_BotTownMine(bot->player, i);
    if (mine) {
        home = Vector2_lerp(&hall->s.origin2, &mine->s.origin2, 0.5f);
        G_BotSetCaptainHome(bot->player, 2, home.x, home.y);
    }
    float const far = mine ? Vector2_distance(&hall->s.origin2, &mine->s.origin2) : 0.0f;
    if (far > 0.0f && far < BOT_CAPTAIN_MINE_REACH)
        home = Vector2_lerp(&hall->s.origin2, &mine->s.origin2, -BOT_CAPTAIN_BEHIND / far);
    else if (!captain_start(bot, &home)) return;
    G_BotSetCaptainHome(bot->player, 1, home.x, home.y);
    captain->at = captain->home_widget;
}

/* The attack captain stands at the point from now on, on the free cell beside it. One at rest stays there, one on its
 * way walks on from it, and no unit moves (1.29.2). */
void G_BotTeleportCaptain(player_t *player, float x, float y) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    edict_t marker = MAKE(edict_t, .svflags = SVF_MONSTER);
    if (!bot || !isfinite(x) || !isfinite(y)) return;
    G_FindUnitUnstuckPosition(&marker, &MAKE(vec2_t, x, y), &bot->captains[BOT_CAPTAIN_ATTACK].at);
}

/* 1.29.2's ResetCaptainLocs forgets the script's SetCaptainHome: the captain stands at its town's home again. */
void G_BotResetCaptainLocs(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    if (bot) G_BotTownHome(bot);
}
