/*
 * g_bot_assault.c -- who a computer's captains lead: InitAssault, AddAssault, AddDefenders and what lets a unit go
 * again (#2139).
 *
 * 1.29.2, measured on Plunder Isle (docs/games/warcraft-3/player-ai-captain-walk.md): InitAssault forgets what the
 * script asked for and nothing else. The attack captain keeps its units, its walk and its retreat, and AddAssault
 * counts the units it leads before it takes free ones. Ours emptied the group and put the captain back in formation,
 * so every pass of a script's FormGroup lost the wave that was under way.
 */
#include "ai/bot_captain.h"
#include "ai/bot_hit.h"
#include "ai/bot_release.h"

#define BOT_INJURED_HEALTH_FRACTION 0.5f // retail AI Editor: units below 50% life are treated as injured

/* Let one member go. The first `claimed` stay those AddAssault counted. */
void G_BotCaptainDrop(botCaptain_t *captain, uint32_t index) {
    uint32_t const left = --ARRAY_COUNT(captain->units);
    if (index < captain->claimed) captain->claimed--;
    memmove(captain->units + index, captain->units + index + 1, (left - index) * sizeof(*captain->units));
}

/* Every frame, before anybody asks: the removed and the ones another player has now. The group outlives InitAssault,
 * and a freed edict comes back as somebody else's unit. The dead stay until then, as a Hero can rise in its place. */
void G_BotCaptainPrune(bot_t *bot) {
    FOR_LOOP(i, BOT_CAPTAIN_COUNT) {
        botCaptain_t *captain = &bot->captains[i];
        for (uint32_t n = ARRAY_COUNT(captain->units); n-- > 0;)
            if (!captain->units[n]->inuse || captain->units[n]->s.player != PLAYER_NUM(bot->player))
                G_BotCaptainDrop(captain, n);
    }
}

static void captain_add(botCaptain_t *captain, edict_t *unit) {
    uint32_t const count = ARRAY_COUNT(captain->units);
    edict_t **units = gi.MemAlloc((count + 1) * sizeof(*units));
    if (count) memcpy(units, captain->units, count * sizeof(*units));
    if (captain->units) gi.MemFree(captain->units);
    captain->units = units;
    captain->units[ARRAY_COUNT(captain->units)++] = unit;
}

/* A finished unit of the type that no captain leads and no script has taken. */
static bool captain_may_take(player_t const *player, edict_t *unit, uint32_t class_id) {
    return G_BotUnitAlive(unit) && unit->s.player == PLAYER_NUM(player) && unit->class_id == class_id &&
        !G_GetConstruction(unit) && !G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) &&
        G_BotUnitFree(&level.bots[PLAYER_NUM(player)], unit);
}

/* Persistent defender requests are totals by type: repeated AddDefenders calls reconcile
 * the same desired count instead of consuming additional units. */
bool G_BotAddDefenders(player_t *player, int32_t qty, uint32_t class_id) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain = bot ? &bot->captains[BOT_CAPTAIN_DEFENSE] : NULL;
    int32_t have = 0;
    if (!bot || qty <= 0 || !class_id) return qty <= 0;
    FOR_EACH_ARRAY(edict_t *, unit, captain->units)
        if (G_BotUnitAlive(*unit) && (*unit)->class_id == class_id) have++;
    FILTER_EDICTS(unit, have < qty && captain_may_take(player, unit, class_id)) captain_add(captain, unit), have++;
    return have >= qty;
}

/* What the script asked for so far no longer counts. Everything else stays: 1.29.2's captain walked on to its goal, or
 * ran on home with CaptainRetreating true, and its size was the same after it. */
void G_BotInitAssault(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain = bot ? &bot->captains[BOT_CAPTAIN_ATTACK] : NULL;
    if (!captain) return;
    captain->claimed = captain->desired = 0;
    captain->full = true;
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI assault init player=%u\n", PLAYER_NUM(player));
#endif
}

/* The member at `index` counts for the script's request. */
static void captain_claim(botCaptain_t *captain, uint32_t index) {
    edict_t *unit = captain->units[index];
    captain->units[index] = captain->units[captain->claimed];
    captain->units[captain->claimed++] = unit;
}

/* The next unit AddAssault takes: 1.29.2 took the newest three of six Ghouls, from the trees too. */
static edict_t *captain_newest(player_t const *player, uint32_t class_id) {
    edict_t *best = NULL;
    FILTER_EDICTS(unit, captain_may_take(player, unit, class_id)) if (!best || unit->serial > best->serial) best = unit;
    return best;
}

/* `qty` more units of the type for the attack captain; false when it is short of them. common.ai's FormGroup asks once
 * for each entry of its group, and two entries can name one type, so every call counts units no call since InitAssault
 * has counted: first those the captain leads already, then free ones, which it calls to it. */
bool G_BotAddAssault(player_t *player, int32_t qty, uint32_t class_id) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain = bot ? &bot->captains[BOT_CAPTAIN_ATTACK] : NULL;
    int32_t got = 0;
    if (!bot || qty <= 0 || !class_id) return qty <= 0;
    captain->desired += qty;
    for (uint32_t i = captain->claimed; i < ARRAY_COUNT(captain->units) && got < qty; i++)
        if (G_BotUnitAlive(captain->units[i]) && captain->units[i]->class_id == class_id) captain_claim(captain, i), got++;
    for (edict_t *unit; got < qty && (unit = captain_newest(player, class_id)); got++) {
        captain_add(captain, unit);
        captain_claim(captain, ARRAY_COUNT(captain->units) - 1);
        G_BotHomeTaken(unit);
        G_BotCaptainCall(captain, unit);
    }
    captain->full &= got >= qty;
#ifdef WC3_DEBUG_AI
    fprintf(stderr, "WC3_DEBUG_AI assault add player=%u qty=%d id=%.4s ready=%d size=%u desired=%d\n",
        PLAYER_NUM(player), qty, (cstring_t)&class_id, got >= qty, G_BotCaptainGroupSize(player), captain->desired);
#endif
    return got >= qty;
}

uint32_t G_BotCaptainGroupSize(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    uint32_t count = 0;
    if (!bot) return 0;
    FOR_EACH_ARRAY(edict_t *, unit, bot->captains[BOT_CAPTAIN_ATTACK].units) count += G_BotUnitAlive(*unit);
    return count;
}

/* Whether every AddAssault since InitAssault got its units. Later losses change nothing about it: 1.29.2 answered true
 * for a group of three with one left, and false before the first InitAssault. */
bool G_BotCaptainIsFull(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot && bot->captains[BOT_CAPTAIN_ATTACK].full;
}

static bool captain_unit_injured(edict_t const *unit) {
    return unit->health.max_value > 0.0f && unit->health.value < unit->health.max_value * BOT_INJURED_HEALTH_FRACTION;
}

/* RemoveInjuries operates on the assault captain before a new melee wave is formed.
 * Retail AI Editor documentation defines injured as below 50% life and describes
 * these units as being sent home (or to a healing fountain). Open Work Work does not yet
 * have a recovered healing-site chooser, so use the player's primary town hall
 * as the deterministic retreat point and keep that destination policy isolated here. */
void G_BotRemoveInjuries(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain = bot ? &bot->captains[BOT_CAPTAIN_ATTACK] : NULL;
    if (!captain) return;
    edict_t const *town = G_BotMainHall(player);
    for (uint32_t i = ARRAY_COUNT(captain->units); i-- > 0;) {
        edict_t *unit = captain->units[i];
        if (G_BotUnitAlive(unit) && !captain_unit_injured(unit)) continue;
        G_BotCaptainDrop(captain, i);
        /* BZ_COMPAT_GUESS: retail may prefer a nearby Fountain of Health or a
         * captain-home point. Until that selector exists, return to the main
         * town, falling back to the captain home when no town exists. */
        if (G_BotUnitAlive(unit) && (town || captain->home_valid))
            order_move(unit, Waypoint_addShared(town ? &town->s.origin2 : &captain->home));
    }
}

/* BZ_COMPAT_GUESS: common.ai exposes RemoveSiege but Blizzard does not document
 * the native's internal classifier. Stock WC3 siege engines author their combat
 * profile with the siege attack type, so use either active attack slot's authored
 * ATK_SIEGE value rather than a hard-coded unit rawcode list. */
static bool captain_unit_siege(edict_t const *unit) {
    return unit->unit_state->attack1.type == ATK_SIEGE || unit->unit_state->attack2.type == ATK_SIEGE;
}

/* InitMeleeGroup calls RemoveSiege before building the next assault specification.
 * Keep this native limited to attack-captain roster cleanup: siege units remain live,
 * owned world entities and may be managed separately by the AI's artillery policy. */
void G_BotRemoveSiege(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    botCaptain_t *captain = bot ? &bot->captains[BOT_CAPTAIN_ATTACK] : NULL;
    if (!captain) return;
    for (uint32_t i = ARRAY_COUNT(captain->units); i-- > 0;)
        if (!G_BotUnitAlive(captain->units[i]) || captain_unit_siege(captain->units[i])) G_BotCaptainDrop(captain, i);
}
