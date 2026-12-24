/*
 * g_bot_enemy.c -- what a computer's script is told of its enemies: the base, the expansion and the mega target that
 * common.ai sends its army at, whether towers stand there, and who is in the way of an expansion (#2139).
 *
 * Measured in 1.29.2 with tools/parity/probes/ai-enemy-targets.j and read in its code;
 * docs/games/warcraft-3/player-ai-enemy-targets.md has the rows, the addresses and what they leave open. Ours knew of
 * halls alone: with an enemy's last one gone GetEnemyBase was null, common.ai's AnyPlayerAttack only slept, and the
 * winner's army stayed at home for the rest of the game while the enemy's other buildings stood.
 */
#include "ai/bot_enemy.h"
#include "ai/bot_route.h"
#include "skills/s_skills.h"

#define BENEMY_FARTHEST 999999 // half path cells, 1.29.2's longest way before any enemy is found (0xac3f31)
#define BENEMY_MINE_REACH 1000.0f // world units from a gold mine to a building of the base at it (0x112d7e8): a Town Hall
                                  // 640 away was of it, one 1100 away was not
#define BENEMY_TOWER_REACH 1200.0f // world units from IsTowered's unit to a tower (0x112d7fc): 1100 counted, 1300 did not
#define BENEMY_TOWERS 2 // buildings that shoot within that reach for IsTowered to say yes; one is not enough
#define BENEMY_FOE_REACH 1500.0f // world units from the next expansion's mine to who is in its way (0x11b4ab8)
#define BENEMY_MEGA_LOOK 10000 // ms from CreateCaptains between two looks for a mega target (0x112d7e4)
#define BENEMY_MEGA_STRENGTH 20 // the computer's own strength, ten Footmen, under which it never has a mega target
#define BENEMY_HERO_STRENGTH 4 // what a Hero weighs beside half his level, rounded down

/* What a building of an enemy weighs, by its type alone. None but these weighs anything, and the computer's own and
 * its allies' weigh nothing at all. */
typedef struct {
    uint32_t id;
    int32_t strength;
} benemyTower_t;

static benemyTower_t const benemy_towers[] = {
    { MAKEFOURCC('h','g','t','w'), 3 }, /* Guard Tower */
    { MAKEFOURCC('h','c','t','w'), 3 }, /* Cannon Tower */
    { MAKEFOURCC('o','w','t','w'), 3 }, /* Watch Tower */
    { MAKEFOURCC('u','z','g','1'), 3 }, /* Spirit Tower */
    { MAKEFOURCC('e','t','r','p'), 3 }, /* Ancient Protector */
    { MAKEFOURCC('o','t','r','b'), 1 }, /* Orc Burrow */
    { MAKEFOURCC('u','n','p','1'), 4 }, /* Halls of the Dead */
    { MAKEFOURCC('u','n','p','2'), 4 }, /* Black Citadel */
};

/* Scratch lists. The game runs on one thread at a time and no script runs while one is in use. */
static edict_t *benemy_units[MAX_ENTITIES], *benemy_mines[MAX_ENTITIES];

bool G_BotIsHostile(player_t *player, edict_t *ent) {
    player_t *owner;
    if (!player || !ent) return false;
    if (ent->s.player == PLAYER_NUM(player)) return false;
    owner = G_GetPlayerByNumber(ent->s.player);
    return !G_GetPlayerAlliance(player, owner, ALLIANCE_PASSIVE);
}

/* A unit or building in the world, not one still in training or a lighter thing that merely has an owner. */
static bool benemy_stands(edict_t *unit) {
    return G_BotUnitAlive(unit) && ((unit->svflags & SVF_MONSTER) || G_UnitIsStructure(unit)) &&
        !G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) && !G_IsDeferredFree(unit);
}

static bool benemy_is_building(edict_t *unit) { return G_UnitIsBuilding(unit->class_id) && !G_GetConstruction(unit); }

/* What a player's base is known by. */
static bool benemy_is_seat(edict_t *unit) {
    return unit->class_id == MAKEFOURCC('u','g','o','l') || G_UnitHasClassification(unit, WC3_UNIT_TYPE_TOWNHALL);
}

static int benemy_newer(void const *a, void const *b) {
    uint32_t const x = (*(edict_t *const *)a)->serial, y = (*(edict_t *const *)b)->serial;
    return (x < y) - (x > y);
}

/* 1.29.2 goes through its units from the newest to the oldest, which decides between equals. */
static void benemy_sort(edict_t **list, uint32_t count) { qsort(list, count, sizeof(*list), benemy_newer); }

static botUnit_t benemy_keep(edict_t *unit) { return MAKE(botUnit_t, unit, unit ? unit->serial : 0); }

static edict_t *benemy_kept(botUnit_t it) {
    return it.unit && it.unit->serial == it.serial && benemy_stands(it.unit) ? it.unit : NULL;
}

/* StartGetEnemyBase: every unit of an enemy that can be hit, whatever it is and whether it is finished. Creeps have no
 * base (0x6969c0). */
void G_BotStartGetEnemyBase(player_t *player) {
    bot_t *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    uint32_t count = 0;
    if (!bot) return;
    botEnemies_t *enemies = &bot->enemies;
    FILTER_EDICTS(unit, unit->s.player != PLAYER_NEUTRAL_AGGRESSIVE && G_BotIsHostile(player, unit) &&
                  benemy_stands(unit) && !S_UnitInvulnerable(unit)) benemy_units[count++] = unit;
    benemy_sort(benemy_units, count);
    if (enemies->left) gi.MemFree(enemies->left);
    enemies->left = count ? gi.MemAlloc(count * sizeof(*enemies->left)) : NULL;
    ARRAY_COUNT(enemies->left) = count;
    FOR_LOOP(i, count) enemies->left[i] = benemy_keep(benemy_units[i]);
    enemies->next = 0;
    enemies->search = true;
    enemies->walk = BENEMY_FARTHEST;
    enemies->base = benemy_keep(NULL);
}

bool G_BotWaitGetEnemyBase(player_t *player) {
    bot_t const *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot && bot->enemies.search;
}

/* The nearest found so far, also before the search is done. */
edict_t *G_BotGetEnemyBase(player_t *player) {
    bot_t const *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot ? benemy_kept(bot->enemies.base) : NULL;
}

/* One enemy of the list a frame, a tenth of a second as in 1.29.2: how far he is on foot from each hall of the
 * computer. Those who died, hid or turned invisible since the question take no time. The last of equals wins. */
static void benemy_search(bot_t *bot) {
    botEnemies_t *enemies = &bot->enemies;
    edict_t *unit = NULL;
    while (!unit && enemies->next < ARRAY_COUNT(enemies->left)) {
        unit = benemy_kept(enemies->left[enemies->next++]);
        if (unit && ((unit->s.renderfx & RF_HIDDEN) || S_UnitHasInvisibilityState(unit))) unit = NULL;
    }
    if (unit) {
        botWalk_t walk = { .to = unit, .limit = BOT_WALK_POPS };
        FILTER_EDICTS(hall, G_BotIsHall(bot->player, hall)) {
            walk.hall = hall;
            int32_t const length = G_BotWalk(&walk);
            if (length < 0 || length > enemies->walk) continue;
            enemies->walk = length;
            enemies->base = benemy_keep(unit);
        }
    }
    if (enemies->next < ARRAY_COUNT(enemies->left)) return;
    if (enemies->left) gi.MemFree(enemies->left);
    enemies->left = NULL;
    ARRAY_COUNT(enemies->left) = enemies->next = 0;
    enemies->search = false;
}

/* Of a player who holds more than one gold mine, the hall at the richest: of equal ones the oldest, and any other
 * building where no hall stands. NULL for a player with one mine or none. */
static edict_t *benemy_richest(uint32_t owner) {
    uint32_t const mines = S_GoldMinesFor(owner, benemy_mines);
    uint32_t count = 0, held = 0, best = 0;
    edict_t *seat = NULL;
    FILTER_EDICTS(unit, unit->s.player == owner && benemy_stands(unit) && benemy_is_building(unit) &&
                  !S_UnitInvulnerable(unit)) benemy_units[count++] = unit;
    benemy_sort(benemy_units, count);
    benemy_sort(benemy_mines, mines);
    FOR_LOOP(i, mines) {
        uint32_t gold = 0; /* of a listed mine never none; asked only of his, because every answer goes through all units */
        FOR_LOOP(j, count) {
            edict_t *unit = benemy_units[j];
            if (Vector2_distance(&unit->s.origin2, &benemy_mines[i]->s.origin2) > BENEMY_MINE_REACH) continue;
            if (!gold) gold = S_GoldMineGoldFor(owner, benemy_mines[i]), held++;
            if (gold > best || (gold == best && benemy_is_seat(unit))) best = gold, seat = unit;
        }
    }
    return held > 1 ? seat : NULL;
}

/* GetEnemyExpansion: of the enemies with an expansion, the one with the shortest way to the attack captain.
 * 1.29.2 counts only gold mines that can be hit, and the game makes every Gold Mine invulnerable, so there it finds the
 * expansions of Undead and Night Elf players alone and never one of a Human or an Orc. Its scripts ask to deny any
 * enemy his expansion; ours counts Gold Mines too, so they get their answer. */
edict_t *G_BotGetEnemyExpansion(player_t *player) {
    bot_t const *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    edict_t *best = NULL;
    int32_t nearest = 0;
    if (!bot || !bot->threat.captains) return NULL;
    botWalk_t walk = { .from = bot->captains[BOT_CAPTAIN_ATTACK].at, .limit = BOT_WALK_POPS };
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) {
        edict_t *seat = i == PLAYER_NUM(player) || G_GetPlayerAlliance(player, G_GetPlayerByNumber(i), ALLIANCE_PASSIVE)
            ? NULL : benemy_richest(i);
        if (!(walk.to = seat)) continue;
        int32_t const length = G_BotWalk(&walk);
        if (length < 0 || (best && length >= nearest)) continue;
        best = seat;
        nearest = length;
    }
    return best;
}

/* What a unit weighs in the computer's judgement of who is winning. Workers weigh nothing. */
static int32_t benemy_strength(edict_t *unit, bool enemy) {
    if (G_UnitHasClassification(unit, WC3_UNIT_TYPE_PEON)) return 0;
    if (benemy_is_building(unit)) {
        FOR_LOOP(i, enemy ? sizeof(benemy_towers) / sizeof(*benemy_towers) : 0)
            if (benemy_towers[i].id == unit->class_id) return benemy_towers[i].strength;
        return 0;
    }
    if (G_UnitIsHero(unit)) return unit->unit_state->hero.level / 2 + BENEMY_HERO_STRENGTH;
    return unit->data.UnitBalance ? unit->data.UnitBalance->level : 0;
}

/* The oldest hall of the first enemy the computer is more than twice as strong as, while it and those who help it are
 * stronger than all of its enemies together. */
static edict_t *benemy_mega(bot_t *bot) {
    int32_t own = 0, side = 0, foes = 0, strength[PLAYER_NEUTRAL_AGGRESSIVE] = { 0 };
    edict_t *seats[PLAYER_NEUTRAL_AGGRESSIVE] = { NULL };
    FILTER_EDICTS(unit, unit->s.player < PLAYER_NEUTRAL_AGGRESSIVE && benemy_stands(unit) && !S_UnitInvulnerable(unit)) {
        uint32_t const owner = unit->s.player;
        bool const enemy = G_BotIsHostile(bot->player, unit);
        int32_t const weight = benemy_strength(unit, enemy);
        if (enemy && benemy_is_building(unit) && benemy_is_seat(unit) &&
            (!seats[owner] || unit->serial < seats[owner]->serial)) seats[owner] = unit;
        if (owner == PLAYER_NUM(bot->player)) own += weight, side += weight;
        else if (G_GetPlayerAlliance(G_GetPlayerByNumber(owner), bot->player, ALLIANCE_HELP_RESPONSE)) side += weight;
        else if (enemy) strength[owner] += weight, foes += weight;
    }
    if (side <= foes || own < BENEMY_MEGA_STRENGTH) return NULL;
    FOR_LOOP(i, PLAYER_NEUTRAL_AGGRESSIVE) if (seats[i] && own > 2 * strength[i]) return seats[i];
    return NULL;
}

edict_t *G_BotGetMegaTarget(player_t *player) {
    bot_t const *bot = player ? G_BotState(PLAYER_NUM(player)) : NULL;
    return bot ? benemy_kept(bot->enemies.mega) : NULL;
}

/* IsTowered: finished buildings that shoot, the unit itself among them, of its owner and of the players who help him. */
bool G_BotIsTowered(edict_t *target) {
    uint32_t towers = 0;
    if (!target || !target->inuse || target->s.player >= MAX_PLAYERS) return false;
    player_t *owner = G_GetPlayerByNumber(target->s.player);
    FILTER_EDICTS(unit, benemy_stands(unit) && benemy_is_building(unit) &&
        ((unit->unit_state->attack1.type != ATK_NONE && S_UnitAttackSlotEnabled(unit, 0)) ||
         (unit->unit_state->attack2.type != ATK_NONE && S_UnitAttackSlotEnabled(unit, 1))) &&
        (unit->s.player == target->s.player ||
         G_GetPlayerAlliance(G_GetPlayerByNumber(unit->s.player), owner, ALLIANCE_HELP_RESPONSE)) &&
        Vector2_distance(&unit->s.origin2, &target->s.origin2) <= BENEMY_TOWER_REACH) towers++;
    return towers >= BENEMY_TOWERS;
}

/* GetExpansionFoe: whoever stands nearest to the next expansion's mine, a creep as well. */
edict_t *G_BotExpansionFoe(player_t *player) {
    edict_t *mine = player ? G_BotExpansionMine(player) : NULL, *best = NULL;
    float nearest = BENEMY_FOE_REACH;
    if (!mine) return NULL;
    FILTER_EDICTS(unit, unit != mine && G_BotIsHostile(player, unit) && benemy_stands(unit) && !S_UnitInvulnerable(unit)) {
        float const dist = Vector2_distance(&mine->s.origin2, &unit->s.origin2);
        if (dist > nearest || (best && dist == nearest)) continue;
        best = unit;
        nearest = dist;
    }
    return best;
}

/* Once a frame, before the computer's script. */
void G_BotEnemyTick(bot_t *bot) {
    if (bot->enemies.search) benemy_search(bot);
    if (!bot->threat.captains || (level.time - bot->threat.beat) % BENEMY_MEGA_LOOK >= FRAMETIME) return;
    bot->enemies.mega = benemy_keep(bot->flags & BOT_WATCH_MEGA ? benemy_mega(bot) : NULL);
}
