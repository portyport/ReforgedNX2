/* neutral_order.c - whom the IssueNeutral*Order natives may order.
 *
 * 1.29.2 orders any unit with them, not shops alone, and the order is the unit's as from the plain natives: its events
 * name the unit's owner. The player named in the call decides only what is refused. His own units and those of a player
 * who shares control with him take everything. A stranger's unit, a creep or a shop keeps its plain commands, its rally
 * point and its production to its owner, and takes every order of an ability. The engine took a shop's sale and the
 * Tavern's awaken alone (#3097). Measured for every id of the order table on 23 unit types with
 * tools/parity/probes/neutral-table.j, beside order-table.j, and neutral-orders.j; docs/games/warcraft-3/neutral-orders.md. */
#include "g_local.h"
#include "skills/s_skills.h"
#include "units/neutral_order.h"

#define IMMEDIATE NEUTRAL_ORDER_IMMEDIATE
#define POINT NEUTRAL_ORDER_POINT
#define TARGET NEUTRAL_ORDER_TARGET

/* The orders only the owner gives, in these forms. */
static struct { uint32_t first, last, forms; } const owner_orders[] = {
    { 851970, 851970, POINT | TARGET }, /* the attack without a name */
    { 851971, 851971, POINT }, /* smart */
    { 851976, 851978, IMMEDIATE }, /* cancel, and what else a producer takes without a target */
    { 851980, 851980, IMMEDIATE | POINT | TARGET }, /* setrally */
    { 851983, 851986, IMMEDIATE }, /* attack, attackground, attackonce, move */
    { 851990, 851991, IMMEDIATE }, /* patrol */
    { 851993, 851998, IMMEDIATE }, /* holdposition, build and the races' build menus */
    { 852166, 852166, IMMEDIATE }, /* unroot */
    { 852467, 852467, IMMEDIATE }, /* nagabuild */
};

/* The owner's grant, whether or not the two are allied: neutral-orders.j's Player(1) shared control as an enemy. */
static bool neutral_player_controls(uint32_t player, uint32_t owner) {
    if (player == owner) return true;
    return player < MAX_PLAYERS && owner < MAX_PLAYERS && (level.alliances[owner][player] &
        ((1u << ALLIANCE_SHARED_CONTROL) | (1u << ALLIANCE_SHARED_ADVANCED_CONTROL)));
}

bool G_NeutralMayOrder(uint32_t player, edict_t *unit, uint32_t id, neutralOrderForm_t form) {
    if (!unit || neutral_player_controls(player, unit->s.player)) return unit != NULL;
    FOR_LOOP(i, sizeof(owner_orders) / sizeof(owner_orders[0]))
        if (id >= owner_orders[i].first && id <= owner_orders[i].last && (owner_orders[i].forms & form)) return false;
    /* 851975 is a Hero's too, who takes it from everybody; a worker's, like its build menus, is the owner's. */
    if (form == IMMEDIATE) return (id != 851975 || G_UnitIsHero(unit)) && !G_ProducerCanTrain(unit, id) &&
        !G_ProducerCanUpgrade(unit, id) && !G_ProducerCanResearch(unit, id);
    /* Smart at a target is a building's rally point. An attack by a unit without a weapon is a walk to the place. */
    if (id == 851971) return !G_UnitIsStructure(unit);
    return id != 851983 || S_UnitWeaponsOn(unit);
}
