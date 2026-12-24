/*
 * g_income.c -- gold and lumber that come in, and what upkeep takes of them (#2139).
 *
 * 1.29.2, measured on Lost Temple with upkeep-gains.j and insane-income.j (docs/games/warcraft-3/food-and-upkeep.md):
 * upkeep taxes what workers gather and also a bounty, Transmute, Pillage and an item sold to a shop. Coins, a refund and
 * what a script or an ally gives come in full (G_AddResource). Ours let a bounty and a sale through untaxed, counted
 * Transmute's and Pillage's gold as mined and gave an Insane computer no more than anybody else.
 */
#include "units/income.h"
#include "core/map_control.h"
#include "games/warcraft-3/common/difficulty.h"

/* Adds `gross` less upkeep. 1.29.2 keeps gold and lumber in tenths, so what upkeep leaves of one gain adds up with the
 * next: five of 58.8 gold came in as 58, 59, 59, 59 and 59. The return is what came in before the cap. */
static int32_t income_add(gameClient_t *client, uint32_t resource_state, int32_t gross) {
    bool const lumber = resource_state == PLAYERSTATE_RESOURCE_LUMBER;
    int32_t const kept = MAX(0, client->ps.stats[lumber ? PLAYERSTATE_LUMBER_UPKEEP_RATE : PLAYERSTATE_GOLD_UPKEEP_RATE]);
    uint8_t *tenths = &client->jass.tenths[lumber];
    int64_t const net = *tenths + (int64_t)gross * kept / 10;
    int64_t const total = MIN(client->ps.stats[resource_state] * 10ll + net, RESOURCE_MAX * 10ll);
    client->ps.stats[resource_state] = (uint32_t)(total / 10);
    *tenths = (uint8_t)(total % 10);
    G_MarkMultiboardPlayerDirty(client->ps.number);
    return (int32_t)(net / 10);
}

/* A bounty, Transmute's or Pillage's gold, an item's price. It moves none of the counters of gathered gold and lumber.
 * The "+N" is the caller's: in 1.29.2 a bounty's, Transmute's and a sale's is all of it, as if upkeep took nothing, and
 * Pillage shows none (input-gain-text.j). */
int32_t G_CreditTaxedGain(player_t *player, uint32_t resource_state, int32_t gross) {
    gameClient_t *client = player && gross > 0 ? PLAYER_CLIENT(player) : NULL;
    return client ? income_add(client, resource_state, gross) : 0;
}

/* What workers bring in. An Insane computer gets twice that in 1.29.2, before upkeep and in every counter, while its mine
 * loses only the ordinary amount; its other gains are ordinary (insane-income.j). The text shows what upkeep leaves. */
int32_t G_CreditResourceIncome(player_t *player, edict_t *source, uint32_t resource_state, int32_t gross) {
    gameClient_t const *client = player && gross > 0 ? PLAYER_CLIENT(player) : NULL;
    if (!client) return 0;
    if (client->jass.controller == MAP_CONTROL_COMPUTER && client->jass.ai_difficulty == WC3_AI_DIFFICULTY_INSANE) gross *= 2;
    int32_t const credited = G_CreditTaxedGain(player, resource_state, gross);
    G_PlayerScoreResourceIncome(player, resource_state, gross, credited);
    G_ResourceGainEvent(source, player->number, resource_state, credited);
    return credited;
}
