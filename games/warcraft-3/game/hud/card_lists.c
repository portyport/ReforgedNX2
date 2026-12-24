/*
 * card_lists.c — the buttons of a producer's lists on its command card: what it researches, trains and upgrades to, and
 * the Heroes it can revive. G_CollectCommandButtons (hud_unit.c) calls them in the order 1.29.2 registers them.
 */

#include "hud/card_order.h"

/* The client that plays the producer, NULL for a neutral or empty slot's, whose lists give no buttons. */
static gameClient_t *card_owner(edict_t const *ent) {
    gameClient_t *client = G_GetPlayerClientByNumber(ent->s.player);
    return client && client->ps.number == ent->s.player ? client : NULL;
}

/* The button just added, if it was, with the reason its command is not to be had yet. */
static void card_mark(cardButtons_t const *card, uint8_t before, buildCommandState_t state, cstring_t reason) {
    if (state == BUILD_COMMAND_DISABLED && *card->count > before)
        G_DisableCommandButton(&card->buttons[before], card_owner(card->ent), reason);
}

void G_AddResearchButtons(cardButtons_t const *card) {
    gameClient_t *client = card_owner(card->ent);
    if (!client || !G_UnitProfile(card->ent->class_id)->researches) return;
    PARSE_LIST(G_UnitProfile(card->ent->class_id)->researches, upgrade, parse_segment) {
        char code[5] = { 0 }, reason[128];
        int32_t next_level = 0;
        uint8_t const before = *card->count;
        if (strlen(upgrade) != 4) continue;
        memcpy(code, upgrade, 4);
        buildCommandState_t const state = G_GetResearchCommandState(client, card->ent, FS_SLKKey(code), &next_level, reason, sizeof(reason));
        if (state == BUILD_COMMAND_ABSENT || state == BUILD_COMMAND_HIDDEN) continue;
        G_AddCommandButton(card->ent, card->buttons, card->max_buttons, card->count, code, true, (uint32_t)next_level);
        card_mark(card, before, state, reason);
    }
}

void G_AddTrainButtons(cardButtons_t const *card) {
    gameClient_t *client = card_owner(card->ent);
    if (!client || !G_UnitProfile(card->ent->class_id)->trains) return;
    PARSE_LIST(G_UnitProfile(card->ent->class_id)->trains, unit, parse_segment) {
        char code[5] = { 0 }, reason[128];
        uint8_t const before = *card->count;
        if (strlen(unit) != 4) continue;
        memcpy(code, unit, 4);
        buildCommandState_t const state = G_GetTrainCommandState(client, card->ent, FS_SLKKey(code), reason, sizeof(reason));
        if (state == BUILD_COMMAND_ABSENT || state == BUILD_COMMAND_HIDDEN) continue;
        G_AddCommandButton(card->ent, card->buttons, card->max_buttons, card->count, code, false, 0);
        card_mark(card, before, state, reason);
    }
}

/* In 1.29.2 a dead Hero's button names the cell of its slot (units/revive_slots.c) and moves from there as any other. */
void G_AddReviveButtons(cardButtons_t const *card) {
    edict_t *heroes[REVIVE_SLOTS];
    uint32_t const slots = G_UnitCanReviveHeroes(card->ent) ? G_GetReviveSlots(card->ent->s.player, heroes) : 0;
    FOR_LOOP(i, slots) {
        if (*card->count >= card->max_buttons) return;
        if (heroes[i] && G_HeroCanBeRevivedAt(card->ent, heroes[i]) &&
            G_BuildHeroReturnButton(heroes[i], HERO_RETURN_REVIVE, (uint8_t)i, &card->buttons[*card->count])) (*card->count)++;
    }
}

void G_AddUpgradeButtons(cardButtons_t const *card) {
    gameClient_t *client = card_owner(card->ent);
    if (!client || !G_UnitProfile(card->ent->class_id)->upgrade) return;
    PARSE_LIST(G_UnitProfile(card->ent->class_id)->upgrade, target, parse_segment) {
        char code[5] = { 0 }, reason[128];
        uint8_t const before = *card->count;
        if (strlen(target) != 4) continue;
        memcpy(code, target, 4);
        buildingUpgradeCommandParams_t params = { .client = client, .producer = card->ent, .unit_id = FS_SLKKey(code),
                                                  .reason = reason, .reason_size = sizeof(reason) };
        buildCommandState_t const state = G_GetBuildingUpgradeCommandState(&params);
        if (state == BUILD_COMMAND_ABSENT || state == BUILD_COMMAND_HIDDEN) continue;
        G_AddCommandButton(card->ent, card->buttons, card->max_buttons, card->count, code, false, 0);
        if (*card->count > before) card->buttons[before].building_upgrade = 1;
        card_mark(card, before, state, reason);
    }
}
