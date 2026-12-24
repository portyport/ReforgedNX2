/*
 * s_awaken.c — Awaken (Aawa), the Tavern's "Revive Hero Instantly".
 *
 * A neutral building that carries Aawa offers each dead Hero of the player whose unit stands at it. Buying one
 * charges the Awaken price (Misc's Awaken* factors and HeroMaxAwakenCost* caps, through Train's revival helper)
 * and brings that same Hero back at once beside the building, with the life and mana of the HeroAwaken* keys.
 * Nothing is queued, so there is nothing to cancel or refund.
 */

#include "s_skills.h"
#include "units/stock.h"

#define AWAKEN_CODE MAKEFOURCC('A','a','w','a') // AbilityData.slk code; UnitAbilities.slk gives it to the Tavern (ntav)

/* Aawa follows the unit's live ability list, so a script that adds or removes it changes what the building offers. */
bool G_UnitCanAwakenHeroes(edict_t const *shop) {
    return shop && shop->inuse && !M_IsDead((edict_t *)shop) && G_ActorHasSkill(shop, "Aawa");
}

/* The Heroes a player is offered: their own, dead and dissipated, and not already in an Altar's queue. Queueing at
 * an Altar takes a Hero off every other building's card; the Tavern follows that rule instead of cancelling it. */
bool G_HeroCanBeAwakenedAt(gameClient_t const *client, edict_t const *shop, edict_t const *hero) {
    return client && hero && hero->inuse && G_UnitCanAwakenHeroes(shop) && hero->s.player == client->ps.number &&
        hero->data.UnitBalance && G_UnitIsHero(hero) && (hero->svflags & SVF_DEADMONSTER) &&
        G_HeroAwaitsRevival(hero) && !G_HeroIsReviving(hero);
}

/* The Tavern's part of the shop card: one button per Hero it can awaken, disabled only without a nearby
 * customer; affordability and food refusals stay clickable and belong to G_AwakenHero (1.29.2, #2812).
 * Each names the cell of the Hero's slot (units/revive_slots.c), as on an Altar; G_GetShopButtons places them after
 * the merchandise. */
uint8_t G_GetAwakenButtons(shopItemButtonsParams_t *params) {
    gameClient_t *client = params->client;
    edict_t *patron, *heroes[REVIVE_SLOTS];
    uint32_t slots;
    uint8_t count = 0;

    if (!client || !G_UnitCanAwakenHeroes(params->shop)) return 0;
    patron = G_FindUnitShopPatron(client, params->shop);
    slots = G_GetReviveSlots(client->ps.number, heroes);
    FOR_LOOP(i, slots) {
        edict_t const *hero = heroes[i];
        gameCommandButton_t *button = &params->buttons[count];
        uint32_t gold, lumber;

        if (count >= params->max_buttons) break;
        if (!G_HeroCanBeAwakenedAt(client, params->shop, hero) || !G_HeroAwakenCost(hero, &gold, &lumber)) continue;
        if (!G_BuildHeroReturnButton(hero, HERO_RETURN_AWAKEN, (uint8_t)i, button)) continue;
        if (!patron) {
            G_ShopPatronRequirement(button);
            button->number = 0; /* 1.29.2 prints the Hero's level only once a customer stands by */
        }
        count++;
    }
    return count;
}

/* The purchase behind an "awaken:<entity>" button. Everything is checked again here, since the click may be stale
 * or forged; gold and lumber are taken only once the Hero has a place to stand. A hero token is not looked at: it
 * pays for a new Hero, never for a revival. */
bool G_AwakenHero(edict_t *clent, edict_t *shop, edict_t *hero) {
    gameClient_t *client = clent ? clent->client : NULL;
    uint32_t gold, lumber;
    cstring_t art;
    vec2_t origin;
    float angle;

    if (!G_HeroCanBeAwakenedAt(client, shop, hero) || !G_HeroAwakenCost(hero, &gold, &lumber)) return false;
    if (!G_FindUnitShopPatron(client, shop)) {
        G_ShowCommandErrorText(clent, "No eligible purchaser is nearby.");
        return false;
    }
    if (client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] < gold) {
        G_ShowCommandErrorKey(clent, "Nogold", NULL);
        return false;
    }
    if (client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] < lumber) {
        G_ShowCommandErrorKey(clent, "Nolumber", NULL);
        return false;
    }
    /* 1.29.2 refuses the awakening without food for the Hero (tools/parity/probes/revive-food.j); it used to bring
     * the Hero back over the cap. */
    if (!G_PlayerHasFoodFor(client, hero->data.UnitBalance->foodUsed)) {
        G_ShowCommandErrorKey(clent, G_FoodCommandErrorKey(client, hero->data.UnitBalance->foodUsed), NULL);
        return false;
    }
    if (!SP_FindUnitExitPosition(shop, hero, &origin, &angle)) return false;

    if (!G_ReviveHeroAs(hero, origin.x, origin.y, HERO_RETURN_AWAKEN)) return false; /* a Soul Trap holds it */
    hero->s.angle = hero->facing = angle;
    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;
    /* Retail 1.29.2 plays the awakened Hero's Ready voice line (owner-only) alongside Awaken.mdx's SNDXAHRV (#2792). */
    G_QueueReadySound(hero);
    art = G_AbilityEffectArt(AWAKEN_CODE, WC3_EFFECT_TARGET, 0);
    if (art && *art) G_SpawnModelEffect(art, &hero->s.origin2, NULL, NULL, true);
    /* A script that counts revivals in progress sees one begin and end; both run with the Hero already alive. */
    G_PublishEventWithSource(hero, EVENT_PLAYER_HERO_REVIVE_START, shop);
    G_PublishEventWithSource(hero, EVENT_UNIT_HERO_REVIVE_START, shop);
    G_PublishEventWithSource(hero, EVENT_PLAYER_HERO_REVIVE_FINISH, shop);
    G_PublishEventWithSource(hero, EVENT_UNIT_HERO_REVIVE_FINISH, shop);
    G_InvalidateCommands(client);
    G_RefreshResourceBar(clent);
    return true;
}
