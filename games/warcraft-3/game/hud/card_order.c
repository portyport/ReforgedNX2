/*
 * card_order.c — which button of a command card takes its cell first (#3239).
 *
 * Measured in 1.29.2 (tools/parity/probes/input-revive-card.j): one order holds for every card of the game. The first
 * unit made of a type, anyone's, adds to its end what the type's card can show and the order lacks: its research, its
 * training, the revival of Heroes, its upgrades, then its abilities. The plain commands stand before all of it. The
 * card used to hold the rally point and the abilities first and the dead Heroes last, so a full producer dropped the
 * revive buttons; 1.29.2 drops an ability or the rally point of a type's own card instead.
 */

#include "hud/card_order.h"

#define CARD_ORDER_SLOTS 16384 // hash slots, a power of two; a large map's types, abilities and upgrades fill a third
#define CARD_ORDER_LIMIT (CARD_ORDER_SLOTS / 4 * 3) // slots in use before the table takes no more and says so
#define CARD_ORDER_HASH 2654435761u // Knuth's multiplier, 2^32 over the golden ratio; spreads rawcodes over the slots
#define CARD_CANDIDATES 64 // buttons one unit may offer for the card's 12 cells, its lists and dead Heroes together
#define CARD_UNRANKED UINT32_MAX // a button whose code no type listed, such as a learned Hero skill's

enum {
    CARD_REVIVE = MAKEFOURCC('A','r','e','v'), // every dead Hero's button, by their slots among themselves
    CARD_RALLY = MAKEFOURCC('A','R','a','l'),  // Set Rally Point, listed by the type or given to a producer
};

/* A rawcode of the order: its place as a button (1 up, 0 while no type lists it), and whether units of the type it
 * names were made. Process-owned; a loaded game makes it anew from its units (G_BuildCard). */
typedef struct {
    uint32_t code, rank;
    bool made;
} cardEntry_t;

static cardEntry_t card_order[CARD_ORDER_SLOTS];
static uint32_t card_entries, card_ranks;

void G_ResetCardOrder(void) {
    memset(card_order, 0, sizeof(card_order));
    card_entries = card_ranks = 0;
}

/* The code's entry, made when add is set; NULL when the order lacks it. */
static cardEntry_t *card_entry(uint32_t code, bool add) {
    uint32_t at = (code * CARD_ORDER_HASH) % CARD_ORDER_SLOTS;
    while (card_order[at].code && card_order[at].code != code) at = (at + 1) % CARD_ORDER_SLOTS;
    if (card_order[at].code) return &card_order[at];
    if (!add || !code) return NULL;
    if (card_entries >= CARD_ORDER_LIMIT) {
        if (card_entries++ == CARD_ORDER_LIMIT)
            fprintf(stderr, "G_RegisterCardCommands: over %d codes, %.4s and later ones keep their unit's own order\n", CARD_ORDER_LIMIT, (char const *)&code);
        return NULL;
    }
    card_entries++;
    card_order[at].code = code;
    return &card_order[at];
}

static void card_add(uint32_t code) {
    cardEntry_t *entry = card_entry(code, true);
    if (entry && !entry->rank) entry->rank = ++card_ranks;
}

static void card_add_list(cstring_t list) {
    if (!list) return;
    PARSE_LIST(list, item, parse_segment) if (strlen(item) == 4) card_add(FS_SLKKey(item));
}

void G_RegisterCardCommands(edict_t const *unit) {
    cardEntry_t *type = card_entry(unit->class_id, true);
    UnitProfile_t const *profile = G_UnitProfile(unit->class_id);
    if (!type || type->made) return;
    type->made = true;
    card_add_list(profile->researches);
    card_add_list(profile->trains);
    if (G_UnitCanReviveHeroes(unit)) card_add(CARD_REVIVE);
    card_add_list(profile->upgrade);
    card_add_list(unit->data.UnitAbilities ? unit->data.UnitAbilities->abilList : NULL);
    if (G_UnitHasRally(unit)) card_add(CARD_RALLY); /* after its abilities unless ARal is among them */
}

/* 0 for a plain command; a research, unit, upgrade or ability button holds its rawcode, an :off one after it. */
static uint32_t card_rank(cstring_t command) {
    cardEntry_t const *entry;
    if (!strcmp(command, STR_CmdRally))
        entry = card_entry(CARD_RALLY, false);
    else if (!strncmp(command, "Cmd", 3))
        return 0;
    else if (!strncmp(command, "revive:", 7))
        entry = card_entry(CARD_REVIVE, false);
    else
        entry = strlen(command) == 4 || (strlen(command) > 4 && command[4] == ':') ? card_entry(FS_SLKKey(command), false) : NULL;
    return entry && entry->rank ? entry->rank : CARD_UNRANKED;
}

/* A button no type lists (a learned skill, a passive's icon) stays behind the one it was collected after. */
void G_SortCardButtons(gameCommandButton_t *buttons, uint8_t count) {
    uint32_t ranks[UINT8_MAX + 1], last = 0;
    FOR_LOOP(i, count) {
        uint32_t const rank = card_rank(buttons[i].command);
        ranks[i] = last = rank == CARD_UNRANKED ? last : rank;
    }
    FOR_LOOP(i, count) {
        uint32_t const rank = ranks[i];
        uint32_t at = i;
        if (!i || ranks[i - 1] <= rank) continue;
        gameCommandButton_t const button = buttons[i];
        for (; at && ranks[at - 1] > rank; at--) ranks[at] = ranks[at - 1], buttons[at] = buttons[at - 1];
        ranks[at] = rank, buttons[at] = button;
    }
}

static bool card_has_cancel(gameCommandButton_t const *buttons, uint8_t count) {
    FOR_LOOP(i, count)
        if (!strcmp(buttons[i].command, STR_CmdCancelBuild) || !strcmp(buttons[i].command, STR_CmdCancel)) return true;
    return false;
}

/* Collects everything the unit offers before any button takes a cell: cut at the caller's twelve first, the buttons
 * after the twelfth never competed, and a full card lost Cancel with them. */
uint8_t G_BuildCard(cardRequest_t const *card) {
    static gameCommandButton_t all[CARD_CANDIDATES]; // too large for the stack of a card built inside an order
    gameCommandButton_t *buttons = all + 1;
    cardEntry_t const *type = card->ent && card->buttons ? card_entry(card->ent->class_id, false) : NULL;
    uint8_t count;
    if (!card->ent || !card->ent->class_id || !card->buttons) return 0;
    /* Only a loaded game's units were never made on this map's clock. Their own order is the closest one left. */
    if (!type || !type->made) {
        FILTER_EDICTS(unit, unit->inuse && unit->class_id && (unit->s.flags & EF_UNIT)) G_RegisterCardCommands(unit);
        G_RegisterCardCommands(card->ent);
    }
    count = G_CollectCommandButtons(card->ent, buttons, CARD_CANDIDATES - 1);
    if (card->cancel && !card_has_cancel(buttons, count) &&
        G_BuildCommandButton(card->cancel_owner, card->cancel, false, 0, all)) buttons = all, count++;
    G_SortCardButtons(buttons, count);
    count = MIN(G_ResolveCommandButtonCollisions(buttons, count, 0), card->max_buttons);
    memcpy(card->buttons, buttons, sizeof(*buttons) * count);
    return count;
}

uint8_t G_GetCommandButtons(edict_t *ent, gameCommandButton_t *buttons, uint8_t max_buttons) {
    return G_BuildCard(&(cardRequest_t){ .ent = ent, .buttons = buttons, .max_buttons = max_buttons });
}
