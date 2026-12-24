#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "g_local.h"
#include "hud/command_card_refresh.h"
#include "script/pawn_item_events.h"
#include "skills/s_skills.h"
#include "units/ability_off.h"
#include "units/income.h"
#include "units/item_stack.h"
#include "units/stock.h"

#define SHOP_DEFAULT_ACTIVATION_RADIUS 450.0f // world units; retail custom-data interaction fallback; used when Aneu/Aall DataA is absent

/* Warsmash and retail unit data treat Makeitems as merchandise alongside
 * Sellitems. In particular, the stock Ancient of Wonders authors its list as
 * Makeitems in NightElfUnitFunc.txt. */
static cstring_t G_GetShopItemList(edict_t const *shop) {
    static char items[2048];
    cstring_t sell = shop && shop->data.UnitProfile ? shop->data.UnitProfile->sellItems : NULL;
    cstring_t make = shop && shop->data.UnitProfile ? shop->data.UnitProfile->makeItems : NULL;
    size_t length;

    if (!sell || !*sell) return make && *make ? make : NULL;
    if (!make || !*make) return sell;
    length = (size_t)snprintf(items, sizeof(items), "%s,%s", sell, make);
    if (length >= sizeof(items)) {
        fprintf(stderr, "WC3 shop: Sellitems and Makeitems list exceeds limit on unit %.4s\n",
                shop ? (cstring_t)&shop->class_id : "????");
        items[sizeof(items) - 1] = '\0';
    }
    return items;
}

/* Whether the player owns every building an item's Requires names. `lines` gets "|n - <name>" for each one lacking, the
 * command tooltip's list (G_ListRequirements). */
bool G_ShopItemRequirementsSatisfied(gameClient_t *client, uint32_t item_id, string_t lines, uint32_t lines_size) {
    cstring_t requirements = FindConfigValue(GetClassName(item_id), "Requires");
    char requirement[64];
    bool met = true;

    if (lines && lines_size) lines[0] = '\0';
    if (!requirements || !*requirements || !strcmp(requirements, "_")) return true;
    for (uint32_t i = 0; G_CsvToken(requirements, i, requirement, sizeof(requirement)); i++) {
        uint32_t requirement_id;
        cstring_t alternatives;
        bool satisfied;

        if (strlen(requirement) != 4) {
            fprintf(stderr, "WC3 shop: invalid item Requires entry '%s' for item %.4s\n",
                    requirement, (cstring_t)&item_id);
            if (lines && lines_size) snprintf(lines, lines_size, "|n - Invalid item requirement data.");
            return false;
        }
        memcpy(&requirement_id, requirement, sizeof(requirement_id));
        satisfied = G_PlayerRequirementCount(client, requirement_id) > 0;
        alternatives = FindConfigValue(GetClassName(requirement_id), "DependencyOr");
        if (!satisfied && alternatives && *alternatives) {
            char alternative[64];
            for (uint32_t j = 0; G_CsvToken(alternatives, j, alternative, sizeof(alternative)); j++) {
                uint32_t alternative_id;
                if (strlen(alternative) != 4) {
                    fprintf(stderr, "WC3 shop: invalid DependencyOr entry '%s' for requirement %.4s\n",
                            alternative, (cstring_t)&requirement_id);
                    if (lines && lines_size) snprintf(lines, lines_size, "|n - Invalid item requirement data.");
                    return false;
                }
                memcpy(&alternative_id, alternative, sizeof(alternative_id));
                if (G_PlayerRequirementCount(client, alternative_id) > 0) {
                    satisfied = true;
                    break;
                }
            }
        }
        if (satisfied) continue;
        met = false;
        if (!lines || !lines_size) return false;
        size_t const used = strlen(lines);
        snprintf(lines + used, lines_size - used, "|n - %s", G_RequirementDisplayName(requirement_id));
    }
    return met;
}

static bool shop_warned_activation_fallback, shop_warned_interaction_missing;
static bool shop_warned_pawn_rate;

static void G_ResetItemStock(edict_t *unit) {
    stock_t *wares = G_GetStock(unit);
    if (!unit) return;
    wares->items_initialized = false;
    wares->item_count = 0;
    memset(wares->items, 0, sizeof(wares->items));
}

static void G_ResetUnitStock(edict_t *unit) {
    stock_t *wares = G_GetStock(unit);
    if (!unit) return;
    wares->units_initialized = false;
    wares->unit_count = 0;
    memset(wares->units, 0, sizeof(wares->units));
}

/* Units created after a global slot change inherit the current capacities. */
void G_InitStockSlots(edict_t *unit) {
    stock_t *wares = G_GetStock(unit);
    if (!unit || (!wares && !G_IsItemShop(unit) && !G_IsUnitShop(unit) &&
        !G_ActorHasSkill(unit, "Asid") && !G_ActorHasSkill(unit, "Asud"))) return;
    wares = G_AddStock(unit);

    wares->item_slots = level.stock.item_slots;
    wares->unit_slots = level.stock.unit_slots;
    G_ResetItemStock(unit);
    G_ResetUnitStock(unit);
}

/* Global slot changes affect current shops and become the default for units created later. */
void G_SetAllStockSlots(bool items, int32_t slots) {
    uint32_t value = (uint32_t)MAX(0, slots);
    if (items) level.stock.item_slots = value;
    else level.stock.unit_slots = value;
    FILTER_EDICTS(unit, unit->inuse) {
        stock_t *wares = G_GetStock(unit);
        if (!wares) continue;
        if (items) {
            if (wares->item_slots == value) continue;
            wares->item_slots = value;
            G_ResetItemStock(unit);
        } else {
            if (wares->unit_slots == value) continue;
            wares->unit_slots = value;
            G_ResetUnitStock(unit);
        }
    }
}

/* Unit-specific stock limits override the current global capacity without changing later spawns. */
void G_SetStockSlots(edict_t *unit, bool items, int32_t slots) {
    stock_t *wares = G_GetStock(unit);
    uint32_t value = (uint32_t)MAX(0, slots);
    if (!unit) return;
    if (!wares) {
        wares = G_AddStock(unit);
        wares->item_slots = level.stock.item_slots;
        wares->unit_slots = level.stock.unit_slots;
    }
    if (items) {
        if (wares->item_slots == value) return;
        wares->item_slots = value;
        G_ResetItemStock(unit);
    } else {
        if (wares->unit_slots == value) return;
        wares->unit_slots = value;
        G_ResetUnitStock(unit);
    }
}

/* Identifies live units whose authored merchandise makes them shops. */
bool G_IsItemShop(edict_t const *shop) {
    stock_t *wares = G_GetStock(shop);
    if (!shop || !shop->inuse || !shop->class_id || M_IsDead((edict_t *)shop)) return false;
    cstring_t items = G_GetShopItemList(shop);
    return (items && *items) || (wares && wares->items_initialized && wares->item_count);
}

bool G_IsUnitShop(edict_t const *shop) {
    stock_t *wares = G_GetStock(shop);
    cstring_t units;

    if (!shop || !shop->inuse || !shop->class_id || M_IsDead((edict_t *)shop)) return false;
    units = shop->data.UnitProfile ? shop->data.UnitProfile->sellUnits : NULL;
    return (units && *units) || (wares && wares->units_initialized && wares->unit_count);
}

static bool G_AbilityIsNeutralBuilding(uint32_t code) {
    return code == MAKEFOURCC('A','n','e','u') || code == MAKEFOURCC('A','n','e','2') || code == MAKEFOURCC('A','a','l','l');
}

/* Aneu/Ane2/Aall make a building serve nearby customers. Without one it works like a production
 * building: whoever controls it buys from anywhere, and the shop itself is the buyer. */
static bool G_ShopServesCustomers(edict_t const *shop) {
    cstring_t abilities = shop && shop->data.UnitAbilities ? shop->data.UnitAbilities->abilList : NULL;
    if (!abilities) return false;
    PARSE_LIST(abilities, ability, parse_segment) {
        if (strlen(ability) == 4 && G_AbilityIsNeutralBuilding(G_AbilityCodeName(ability))) return true;
    }
    return false;
}

static bool G_ShopShowsPatronIndicator(edict_t const *shop) {
    cstring_t abilities = shop && shop->data.UnitAbilities ? shop->data.UnitAbilities->abilList : NULL;
    if (!abilities) return true;
    PARSE_LIST(abilities, ability, parse_segment) {
        uint32_t code;
        if (strlen(ability) != 4) continue;
        code = G_AbilityCodeName(ability);
        if (code != MAKEFOURCC('A','n','e','u') && code != MAKEFOURCC('A','a','l','l')) continue;
        /* Retail Aneu/Aall DataD1 is Show Unit Indicator (1 on Aneu/Aall, 0 on Ane2). */
        return S_SpellData(FS_SLKKey(ability), 1, 4) != 0.0f;
    }
    return true;
}

static bool G_ShopHasSelectUser(edict_t const *shop) {
    cstring_t abilities = shop && shop->data.UnitAbilities ? shop->data.UnitAbilities->abilList : NULL;
    if (!abilities) return false;
    PARSE_LIST(abilities, ability, parse_segment) {
        if (strlen(ability) == 4 && G_AbilityIsNeutralBuilding(G_AbilityCodeName(ability)) &&
            S_SpellData(FS_SLKKey(ability), 1, 3) != 0.0f) return true;
    }
    return false;
}

/* Whether the shop sells the item for its owner's buildings. A Neutral Passive shop asks for none: at 1.29.2's Goblin
 * Merchant a player without a hall buys the Scroll of Town Portal (Requires=TWN2) and of Healing (Requires=unp2, the
 * Black Citadel no Human can build; #2941). Both were locked there. `lines` as in G_ShopItemRequirementsSatisfied. */
bool G_ShopItemUnlocked(gameClient_t *buyer, edict_t const *shop, uint32_t item_id, string_t lines, uint32_t lines_size) {
    gameClient_t *owner;
    if (shop->s.player == PLAYER_NEUTRAL_PASSIVE) return true;
    owner = G_GetPlayerClientByNumber(shop->s.player);
    return G_ShopItemRequirementsSatisfied(owner ? owner : buyer, item_id, lines, lines_size);
}

/* Fix (#1875): 1.29.2 lists an open shop's merchandise to whoever selects it, an enemy's and an empty slot's
 * (Player(15)) Goblin Merchant as a Neutral Passive one (tools/parity/probes/shop-card-owner.j); the card was empty
 * for every player G_CanUseShop does not serve. */
bool G_ShopShowsMerchandise(gameClient_t *client, edict_t const *shop) {
    if (!client || !shop || (!G_IsItemShop(shop) && !G_IsUnitShop(shop))) return false;
    /* Retail disables shops while under construction or while an Ancient of Wonders is uprooted. */
    if (G_GetConstruction(shop)) return false;
    return !S_AncientHasRootAbility(shop) || S_AncientIsRooted(shop);
}

static bool G_CanUseShop(gameClient_t *client, edict_t const *shop) {
    if (!G_ShopShowsMerchandise(client, shop)) return false;
    if (shop->s.player == PLAYER_NEUTRAL_PASSIVE || G_UnitCanControl(client, (edict_t *)shop))
        return true;
    /* A shop that serves customers (Aneu, Ane2, Aall) serves its owner's allies too: Aall on racial shops, and
     * Aneu on the shops custom maps give to a computer player of each team (Battle Tanks: players 10 and 11).
     * Only Aall did before, so an ally selecting such a shop saw an empty command card. Enemies stay unserved. */
    if (G_ShopServesCustomers(shop)) {
        player_t const *owner = G_GetPlayerByNumber(shop->s.player);
        player_t const *buyer = G_GetPlayerByNumber(client->ps.number);
        return owner && buyer &&
               G_GetPlayerAlliance(owner, buyer, ALLIANCE_PASSIVE) &&
               G_GetPlayerAlliance(buyer, owner, ALLIANCE_PASSIVE);
    }
    return false;
}

/* Applies the neutral/public versus owned/control-authority policy for shop access. */
bool G_CanUseItemShop(gameClient_t *client, edict_t const *shop) {
    return G_IsItemShop(shop) && G_CanUseShop(client, shop);
}

bool G_CanUseUnitShop(gameClient_t *client, edict_t const *shop) {
    return G_IsUnitShop(shop) && G_CanUseShop(client, shop);
}

/* Aneu/Aall DataA is the neutral-building activation radius in Warcraft and
 * Warsmash.  Keep a retail-compatible 450 fallback for custom/minimal data
 * that declares Sellitems without carrying the neutral-building ability. */
float G_ShopActivationRadius(edict_t const *shop) {
    cstring_t abilities;

    if (!shop || !shop->data.UnitAbilities) {
        if (!shop_warned_activation_fallback) {
            fprintf(stderr, "WC3 shop: missing Aneu/Aall DataA; using %.0f activation radius\n",
                    SHOP_DEFAULT_ACTIVATION_RADIUS);
            shop_warned_activation_fallback = true;
        }
        return SHOP_DEFAULT_ACTIVATION_RADIUS;
    }
    abilities = shop->data.UnitAbilities->abilList;
    if (abilities) {
        PARSE_LIST(abilities, ability, parse_segment) {
            float radius;

            if (strlen(ability) != 4 || !G_AbilityIsNeutralBuilding(G_AbilityCodeName(ability))) continue;
            radius = S_SpellData(FS_SLKKey(ability), 1, 1);
            if (radius > 0.0f) return radius;
        }
    }
    if (!shop_warned_activation_fallback) {
        fprintf(stderr, "WC3 shop: invalid or missing Aneu/Aall DataA; using %.0f activation radius\n",
                SHOP_DEFAULT_ACTIVATION_RADIUS);
        shop_warned_activation_fallback = true;
    }
    return SHOP_DEFAULT_ACTIVATION_RADIUS;
}

static bool G_ShopPatronInRangeRadius(edict_t const *shop, edict_t const *unit, float activation_radius) {
    float const reach = activation_radius + MAX(0.0f, shop->collision) + MAX(0.0f, unit->collision);
    float const dx = shop->s.origin2.x - unit->s.origin2.x;
    float const dy = shop->s.origin2.y - unit->s.origin2.y;
    return dx * dx + dy * dy <= reach * reach;
}

static bool G_ShopPatronInRange(edict_t const *shop, edict_t const *unit) {
    return shop && unit && G_ShopPatronInRangeRadius(shop, unit, G_ShopActivationRadius(shop));
}

/* Aneu/Ane2/Aall DataB, Interaction Type: a set of flags (UnitEditorData.txt [interactionFlags] lists bits 0 to 2;
 * Ane2's 16 is retail data's own any-unit bit), read by G_ShopPatronMatchesInteraction. */
enum {
    SHOP_INTERACT_INVENTORY = 1,
    SHOP_INTERACT_NON_BUILDING = 2,
    SHOP_INTERACT_ANY = 4,
    SHOP_INTERACT_ANY_ANE2 = 16,
    SHOP_INTERACT_KNOWN = SHOP_INTERACT_INVENTORY | SHOP_INTERACT_NON_BUILDING | SHOP_INTERACT_ANY | SHOP_INTERACT_ANY_ANE2,
};

static int32_t G_ShopInteractionType(edict_t const *shop) {
    cstring_t abilities;

    if (!shop || !shop->data.UnitAbilities) return 0;
    abilities = shop->data.UnitAbilities->abilList;
    if (!abilities) return 0;
    PARSE_LIST(abilities, ability, parse_segment) {
        int32_t type;

        if (strlen(ability) != 4 || !G_AbilityIsNeutralBuilding(G_AbilityCodeName(ability))) continue;
        /* S_SpellData takes (level, Data-slot); neutral interaction is DataB1. */
        type = (int32_t)S_SpellData(FS_SLKKey(ability), 1, 2);
        if (type > 0) return type;
    }
    return 0;
}

static bool G_ShopPatronMatchesInteraction(int32_t interaction, edict_t const *unit, bool require_inventory) {
    bool const is_unit = unit && ((unit->svflags & SVF_MONSTER) || G_UnitIsStructure(unit));

    if (!unit || M_IsDead((edict_t *)unit)) return false;
    /* Hidden and Locust units cannot be customers: maps keep invisible helper units with an inventory,
     * and being nearest they silently received every purchase instead of the hero. */
    if ((unit->s.flags & EF_NOT_SELECTABLE) || (unit->s.renderfx & RF_HIDDEN)) return false;
    /* Item shops retain the existing inventory-carrier contract, which also
     * admits heroes whose edict is not marked as a monster. Mercenary shops
     * use the authored neutral-building interaction to select real units. */
    if (!require_inventory && !is_unit) return false;
    if (!(interaction & SHOP_INTERACT_KNOWN)) {
        /* Item shops predate Aneu decoding and keep their inventory-carrier
         * fallback. Sellunits has no safe authored fallback, so reject it. */
        if (!shop_warned_interaction_missing) {
            fprintf(stderr, "WC3 shop: missing Aneu/Aall DataB; item fallback only\n");
            shop_warned_interaction_missing = true;
        }
        return require_inventory && G_UnitHasInventory((edict_t *)unit);
    }
    /* A unit qualifies through any flag set. This was a switch over single values, so a map's 3 (inventory and
     * non-building, Battle Tanks' tank factory) fell to the fallback above and its Sellunits found no buyer. */
    if (!(interaction & (SHOP_INTERACT_ANY | SHOP_INTERACT_ANY_ANE2)) &&
        !((interaction & SHOP_INTERACT_INVENTORY) && G_UnitHasInventory((edict_t *)unit)) &&
        !((interaction & SHOP_INTERACT_NON_BUILDING) && !G_UnitIsStructure(unit)))
        return false;
    return !require_inventory || G_UnitHasInventory((edict_t *)unit);
}

static bool G_ShopPatronEligible(edict_t const *shop, edict_t const *unit, bool require_inventory) {
    if (!shop || !unit || !G_ShopPatronInRange(shop, unit)) return false;
    return G_ShopPatronMatchesInteraction(G_ShopInteractionType(shop), unit, require_inventory);
}

static bool G_ShopPatronControllable(gameClient_t *client, edict_t *shop, edict_t *patron, bool require_inventory) {
    return patron && patron->inuse && patron != shop && G_UnitCanControl(client, patron) &&
        G_ShopPatronMatchesInteraction(G_ShopInteractionType(shop), patron, require_inventory);
}

/* Find one patron for the current machine's card, indicator and transactions. */
static edict_t *G_FindShopPatronInternal(gameClient_t *client, edict_t *shop, bool require_inventory) {
    edict_t *best = NULL;
    float best_distance = FLT_MAX;

    if (!G_CanUseShop(client, shop)) return NULL;
    shopView_t *view = G_ViewShop(client);
    if (view && view->shop == shop && view->shop_spawn == shop->spawn_time && view->patron &&
        G_GetMainSelectedUnit(client) == shop) {
        edict_t *patron = view->patron;
        if (patron->spawn_time == view->patron_spawn && G_ShopPatronControllable(client, shop, patron, require_inventory)) {
            /* A moving explicit patron can temporarily leave the card without a buyer, even with other units
             * nearby. On its return the measured shop chose the automatic patron again (#2053). */
            if (!G_ShopPatronInRange(shop, patron)) {
                view->patron_left = true;
                return NULL;
            }
            if (!view->patron_left) return patron;
        }
        view->patron = NULL;
    }
    FILTER_EDICTS(unit,
        unit->inuse && unit != shop && G_UnitCanControl(client, unit) &&
        G_ShopPatronEligible(shop, unit, require_inventory)) {
        float distance = Vector2_distance(&shop->s.origin2, &unit->s.origin2);
        /* A hero in range is the customer even when another inventory carrier stands
         * closer, such as an item-storing building placed next to the shop. */
        bool const hero = G_UnitIsHero(unit);
        bool const best_hero = best && G_UnitIsHero(best);

        if (!best || (hero && !best_hero) ||
            (hero == best_hero && (distance < best_distance ||
             (distance == best_distance && unit->s.number < best->s.number)))) {
            best = unit;
            best_distance = distance;
        }
    }
    return best;
}

static bool G_ShopIsOpening(edict_t const *shop) {
    return G_Time() - shop->spawn_time <= SHOP_OPEN_DELAY;
}

edict_t *G_FindShopPatron(gameClient_t *client, edict_t *shop) {
    if (!G_CanUseItemShop(client, shop)) return NULL;
    if (shop->s.player == PLAYER_NEUTRAL_PASSIVE && G_ShopIsOpening(shop)) return NULL;
    return G_FindShopPatronInternal(client, shop, true);
}

/* Neutral Passive buildings with CAbilityNeutral (Aneu/Ane2/Aall) share their
 * own sight radius with any player who has an eligible patron within DataA.
 * Hero-selection pens with blind selector wisps rely on this to see taverns. */
uint32_t G_ShopVisionViewers(edict_t const *shop, uint32_t viewers, uint32_t const shared_viewers[MAX_PLAYERS]) {
    float radius;
    int32_t interaction;
    uint32_t result = 0;

    if (!shop || shop->s.player != PLAYER_NEUTRAL_PASSIVE || !viewers || !G_ShopServesCustomers(shop)) return 0;
    interaction = G_ShopInteractionType(shop);
    if (interaction <= 0) return 0;
    radius = G_ShopActivationRadius(shop);
    FOR_LOOP(i, globals.num_edicts) {
        edict_t const *unit = &g_edicts[i];
        uint32_t unit_viewers, remaining;
        if (!unit->inuse || unit == shop || unit->s.player >= MAX_PLAYERS ||
            unit->s.player == PLAYER_NEUTRAL_PASSIVE ||
            !G_ShopPatronInRangeRadius(shop, unit, radius) ||
            !G_ShopPatronMatchesInteraction(interaction, unit, false)) continue;
        unit_viewers = shared_viewers[unit->s.player] & viewers;
        remaining = viewers & ~result & ~unit_viewers;
        while (remaining) {
            uint32_t const v = (uint32_t)__builtin_ctz(remaining);
            gameClient_t *client = G_GetPlayerClientByNumber(v);
            remaining &= remaining - 1;
            if (client && G_UnitCanControl(client, unit)) unit_viewers |= 1u << v;
        }
        result |= unit_viewers;
        if (result == viewers) break;
    }
    return result;
}

edict_t *G_FindUnitShopPatron(gameClient_t *client, edict_t *shop) {
    if (!G_CanUseUnitShop(client, shop)) return NULL;
    if (shop->s.player != PLAYER_NEUTRAL_PASSIVE && !G_ShopServesCustomers(shop)) return shop;
    return G_FindShopPatronInternal(client, shop, false);
}

static bool G_ShopSelectTarget(edict_t *player, edict_t *target) {
    gameClient_t *client = player->client;
    edict_t *shop = G_GetMainSelectedUnit(client);
    shopView_t *view = G_ViewShop(client);
    if (!view || !G_ShopHasSelectUser(shop) || !G_CanUseShop(client, shop)) return false;
    if (!G_ShopPatronControllable(client, shop, target, G_IsItemShop(shop))) {
        G_ShowCommandErrorKey(player, "Targetally", NULL);
        return false;
    }
    if (!G_ShopPatronInRange(shop, target)) {
        G_ShowCommandErrorKey(player, "Notinrange", NULL);
        return false;
    }
    view->shop = shop;
    view->shop_spawn = shop->spawn_time;
    view->patron = target;
    view->patron_spawn = target->spawn_time;
    view->patron_left = false;
    Get_Portrait_f(player);
    return true;
}

static bool G_ShopSelectGround(edict_t *player, vec2_t const *point) {
    (void)point;
    G_ShowCommandErrorKey(player, "Targetally", NULL);
    return false;
}

static edict_t *G_ShopUser(gameClient_t *client, edict_t *shop) {
    return G_IsItemShop(shop) ? G_FindShopPatron(client, shop) : G_FindUnitShopPatron(client, shop);
}

/* Retail 1.29.2 (#2792): selecting a Neutral Passive shop (Aneu/Ane2/Sellitems/Sellunits) speaks its
 * UnitAckSounds What greeting to the selecting player only while that player has an eligible patron in
 * range, and plays InterfaceClick otherwise; non-customer Neutral Passive buildings (e.g. Gold Mine)
 * speak their What line directly when authored, else InterfaceClick. */
static bool G_ShopHasGreetingPatron(gameClient_t *client, edict_t *shop) {
    if (G_IsItemShop(shop)) return G_FindShopPatron(client, shop) != NULL;
    if (G_IsUnitShop(shop)) return G_FindUnitShopPatron(client, shop) != NULL;
    if (!G_ShopServesCustomers(shop) || (shop->s.player == PLAYER_NEUTRAL_PASSIVE && G_ShopIsOpening(shop)))
        return false;
    FILTER_EDICTS(unit, unit->inuse && unit != shop && G_UnitCanControl(client, unit) &&
                  G_ShopPatronEligible(shop, unit, false))
        return true;
    return false;
}

void G_PlayNeutralBuildingSelectSound(edict_t *clent, edict_t *voice) {
    gameClient_t *client = clent ? clent->client : NULL;
    bool const needs_patron = voice && (G_IsItemShop(voice) || G_IsUnitShop(voice) || G_ShopServesCustomers(voice));
    int sound = 0;

    if (!client || !client->connected || !voice || (!needs_patron && !G_UnitIsStructure(voice))) return;
    if (needs_patron && !G_ShopHasGreetingPatron(client, voice)) {
        G_PlayUISoundForPlayer(clent, "InterfaceClick");
        return;
    }
    if (voice->sound && voice->sound->num_select) {
        uint32_t const player = client->ps.number, count = voice->sound->num_select;
        for (int tries = 0; tries < 11; tries++) {
            sound = voice->sound->select[G_Rand() % count];
            if (count == 1 || !G_SoundVariantIsLast(sound, player)) break;
        }
        if (sound) {
            G_AcceptSoundVariant(sound, player);
            G_PlaySound(NULL, clent, CHAN_VOICE | CHAN_OWNER | CHAN_RELIABLE, sound, G_SoundIndexVolume(sound), 0.0f, 0.0f);
            return;
        }
    }
    G_PlayUISoundForPlayer(clent, "InterfaceClick");
}

bool G_BeginShopSelectUser(edict_t *player, edict_t *shop) {
    gameClient_t *client = player->client;
    if (!G_ShopHasSelectUser(shop) || !G_ShopUser(client, shop)) return false;
    UI_AddCancelButton(player);
    client->menu.on_entity_selected = G_ShopSelectTarget;
    client->menu.on_location_selected = G_ShopSelectGround;
    client->menu.supports_order_queue = false;
    return true;
}

static edict_t *G_ViewShopArrow(shopView_t const *view) {
    edict_t *arrow = view ? view->arrow : NULL;
    if (!arrow || !arrow->inuse || arrow->spawn_time != view->arrow_spawn ||
        arrow->status_effect_code != WC3_EFFECT_SHOP_PATRON_ARROW) return NULL;
    return arrow;
}

void G_ClearShopView(shopView_t *view) {
    edict_t *arrow = G_ViewShopArrow(view);
    if (arrow) G_FreeEdict(arrow);
    *view = (shopView_t){ 0 };
}

bool G_ShopArrowInView(uint32_t player, edict_t const *arrow) {
    gameClient_t *client = player < MAX_PLAYERS ? G_GetPlayerClientByNumber(player) : NULL;
    return client && G_ViewShopArrow(G_ViewShop(client)) == arrow;
}

/* Keep the Aneu customer arrow attached to the patron for the player's
 * currently focused shop. The effect is presentation-only; patron choice and
 * purchase validation remain derived from the authoritative shop rules. */
void G_UpdateShopPatronEffect(gameClient_t *client) {
    static float const patron_arrow_yaw = -0.78539816339f; // radians; southeast-facing authored arrow orientation
    edict_t *client_entity, *shop, *patron, *existing;
    shopView_t *view;
    cstring_t art;

    if (!client || client->ps.number >= MAX_PLAYERS) return;
    client_entity = G_GetPlayerEntityByNumber(client->ps.number);
    if (!client_entity || client_entity->client != client) return;
    view = G_ViewShop(client);
    if (!view) return;
    shop = G_GetMainSelectedUnit(client);
    if (view->shop != shop || (shop && view->shop_spawn != shop->spawn_time)) {
        G_ClearShopView(view);
        view->shop = shop;
        view->shop_spawn = shop ? shop->spawn_time : 0;
    }
    patron = G_ShopUser(client, shop);
    /* A new buyer can leave Select User lit. Refresh the separate inventory layer even in that case. */
    if (G_IsItemShop(shop) && (view->inventory_dirty || view->buyer != patron ||
        (patron && view->buyer_spawn != patron->spawn_time))) {
        view->buyer = patron;
        view->buyer_spawn = patron ? patron->spawn_time : 0;
        view->inventory_dirty = false;
        G_RefreshInventoryLayer(client_entity);
    }
    uint32_t item_patron_mask = 0, unit_patron_mask = 0;
    if (G_ShopShowsMerchandise(client, shop)) {
        edict_t *shops[WC3_SELECTION_MAX];
        uint32_t const count = G_ShopSelectedSubgroup(client, shop, shops, WC3_SELECTION_MAX);
        FOR_LOOP(i, count) {
            if (!G_ShopShowsMerchandise(client, shops[i])) continue;
            if (G_FindShopPatron(client, shops[i])) item_patron_mask |= 1u << i;
            if (G_FindUnitShopPatron(client, shops[i])) unit_patron_mask |= 1u << i;
        }
    }
    /* Fix (#2807): previously only toggling can_select_user invalidated the command card, so shops
     * without Select Hero/Select Unit (Ane2, DataC1=0) and multi-selected subgroup peers stayed stale
     * when a patron entered/left range, died/revived, or changed ownership. Track per-subgroup item
     * and unit patron masks so every selected shop refreshes live without reselection. */
    bool const can_select_user = patron && G_ShopHasSelectUser(shop);
    if (can_select_user != view->can_select_user ||
        item_patron_mask != view->item_patron_mask ||
        unit_patron_mask != view->unit_patron_mask) {
        view->can_select_user = can_select_user;
        view->item_patron_mask = item_patron_mask;
        view->unit_patron_mask = unit_patron_mask;
        G_InvalidateCommands(client);
    }
    if (patron == shop || !G_ShopShowsPatronIndicator(shop)) patron = NULL;
    existing = G_ViewShopArrow(view);
    /* Arrows saved before the live view is initialized are unclaimed. */
    if (!existing) FILTER_EDICTS(effect, effect->inuse && effect->status_effect_code == WC3_EFFECT_SHOP_PATRON_ARROW &&
                                effect->owner == client_entity && !G_ViewOwnsShopArrow(effect)) {
        G_FreeEdict(effect);
    }
    if (existing && existing->goalentity == patron && patron &&
        existing->damage == patron->spawn_time) return;
    if (existing) G_FreeEdict(existing);
    view->arrow = NULL;
    if (!patron) return;

    /* AbilityFunc TargetArt permits map-authored overrides; the stock asset
     * is the fallback because minimal archives may omit AbilityFunc rows. */
    art = G_AbilityEffectArt(MAKEFOURCC('A','n','e','u'), WC3_EFFECT_TARGET, 0);
    if (!art || !*art)
        art = "Abilities\\Spells\\Other\\Aneu\\AneuTarget.mdx";
    existing = G_SpawnModelEffect(art, NULL, patron, "overhead", false);
    if (existing) {
        existing->status_effect_code = WC3_EFFECT_SHOP_PATRON_ARROW;
        /* A world effect with a personal meaning must never enter another
         * player's snapshot. The server filters SVF_OWNER_ONLY before encoding. */
        existing->s.player = client->ps.number;
        existing->svflags |= SVF_OWNER_ONLY;
        existing->owner = client_entity;
        existing->facing = patron_arrow_yaw;
        view->arrow = existing;
        view->arrow_spawn = existing->spawn_time;
    }
}

static uint32_t G_StockDelayMs(int32_t seconds) {
    if (seconds <= 0) return 0;
    if ((uint32_t)seconds > UINT_MAX / 1000u) return UINT_MAX;
    return (uint32_t)seconds * 1000u;
}

static void G_AddShopItemList(edict_t const *shop, stock_t *wares, cstring_t items,
                              uint32_t limit, bool apply_start_delay) {
    if (!items || !*items) return;
    PARSE_LIST(items, item_name, parse_segment) {
        uint32_t item_id, index, start_delay;
        ItemData_t const *item;

        if (wares->item_count >= limit) break;
        if (strlen(item_name) != 4) {
            fprintf(stderr, "WC3 shop: invalid Sellitems entry '%s' on unit %.4s\n", item_name, (cstring_t)&shop->class_id);
            continue;
        }
        memcpy(&item_id, item_name, sizeof(item_id));
        item = G_ItemData(item_id);
        if (!item) {
            fprintf(stderr, "WC3 shop: unresolved Sellitems item %.4s on unit %.4s\n", item_name, (cstring_t)&shop->class_id);
            continue;
        }
        if (!item->file) {
            fprintf(stderr, "WC3 shop: item %.4s on unit %.4s has no model\n", item_name, (cstring_t)&shop->class_id);
            continue;
        }

        index = wares->item_count++;
        wares->items[index].id = item_id;
        wares->items[index].maximum = MAX(0, item->stockMax);
        if (wares->items[index].maximum <= 0) continue;
        /* Retail Makeitems (racial shops) start at stockMax on completion; only
         * Sellitems (neutral shops) wait for ItemData.stockStart (e.g. 440s). */
        start_delay = apply_start_delay ? G_StockDelayMs(item->stockStart) : 0;
        if (!start_delay) {
            wares->items[index].current = wares->items[index].maximum;
        } else {
            wares->items[index].current = 0;
            wares->items[index].delay_start = shop->spawn_time;
            wares->items[index].delay_end = shop->spawn_time + start_delay;
        }
    }
}

static void G_InitItemStock(edict_t *shop) {
    stock_t *wares = G_GetStock(shop);
    uint32_t limit;

    if (!shop) return;
    if (!wares) { G_SetStockSlots(shop, true, level.stock.item_slots); wares = G_GetStock(shop); }
    assert(wares);
    if (wares->items_initialized) return;
    wares->items_initialized = true;
    wares->item_count = 0;
    memset(wares->items, 0, sizeof(wares->items));
    if (!G_IsItemShop(shop)) return;

    /* The slots bound only stock added at run time (G_AddItemStock): 1.29.2 showed a Goblin Merchant's 12 Sellitems
     * under InitBlizzard's 11 slots and after SetAllItemTypeSlots(4); the engine cut the list at the slots. */
    limit = MAX_SHOP_STOCK;
    if (shop->data.UnitProfile) {
        G_AddShopItemList(shop, wares, shop->data.UnitProfile->sellItems, limit, true);
        G_AddShopItemList(shop, wares, shop->data.UnitProfile->makeItems, limit, false);
    }
}

static void G_UpdateStockEntry(shopStockItem_t *entry, int32_t regen_seconds) {
    uint32_t now, regen, increments, elapsed;
    int32_t max_stock;

    if (!entry) return;
    max_stock = MAX(0, entry->maximum);
    if (entry->current >= max_stock) {
        entry->current = max_stock;
        entry->delay_start = entry->delay_end = 0;
        return;
    }
    /* Fix (#1767): a stock timer matures after its moment, not at it: 1.29.2 sold a Dust of Appearance again 60.1 s
     * after a sale to a buyer polling every 0.1 s, and a Mercenary Camp's nfsp (stockStart 120) at 120.1 s; this
     * sold them at 60 s and 120 s. */
    if (!entry->delay_end || (now = G_Time()) <= entry->delay_end) return;
    regen = G_StockDelayMs(regen_seconds);
    if (!regen) {
        /* A zero interval cannot advance a recurring timer. After an authored
         * start delay expires, expose the configured maximum immediately. */
        entry->current = max_stock;
        entry->delay_start = entry->delay_end = 0;
        return;
    }
    elapsed = now - entry->delay_end;
    increments = 1u + elapsed / regen;
    entry->current = MIN(max_stock, entry->current + (int32_t)increments);
    if (entry->current >= max_stock) entry->delay_start = entry->delay_end = 0;
    else {
        entry->delay_start = entry->delay_end + (increments - 1u) * regen;
        entry->delay_end += increments * regen;
    }
}

static void G_StartStockRestock(shopStockItem_t *entry, int32_t regen_seconds) {
    uint32_t regen, now;

    if (!entry || entry->current >= MAX(0, entry->maximum) || entry->delay_end) return;
    regen = G_StockDelayMs(regen_seconds);
    if (!regen) return;
    now = G_Time();
    entry->delay_start = now;
    entry->delay_end = now + regen;
}

static void G_UpdateItemStockEntry(edict_t *shop, uint32_t index) {
    stock_t *wares = G_GetStock(shop);
    ItemData_t const *item;

    if (!shop || index >= wares->item_count) return;
    item = G_ItemData(wares->items[index].id);
    if (item) G_UpdateStockEntry(&wares->items[index], item->stockRegen);
}

static int32_t G_FindShopItemStock(edict_t *shop, uint32_t item_id) {
    stock_t *wares;
    G_InitItemStock(shop);
    wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    FOR_LOOP(i, shop ? wares->item_count : 0) {
        if (wares->items[i].id != item_id) continue;
        G_UpdateItemStockEntry(shop, i);
        return (int32_t)i;
    }
    return -1;
}

/* Initializes and restocks the live merchandise; returns its entry count. */
uint32_t G_UpdateShopItemStock(edict_t *shop) {
    stock_t *wares;
    G_InitItemStock(shop);
    wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    FOR_LOOP(i, wares->item_count) G_UpdateItemStockEntry(shop, i);
    return wares->item_count;
}

static void G_StartItemRestock(edict_t *shop, uint32_t index) {
    stock_t *wares = G_GetStock(shop);
    ItemData_t const *item;

    if (!shop || index >= wares->item_count) return;
    item = G_ItemData(wares->items[index].id);
    /* A map that explicitly sets a zero replenish interval means no cooldown: the slot refills at once. */
    if (G_MapItemHasInstantRestock(wares->items[index].id)) {
        wares->items[index].current = MAX(0, wares->items[index].maximum);
        return;
    }
    if (item) G_StartStockRestock(&wares->items[index], item->stockRegen);
}

static int32_t G_FindItemStockEntry(edict_t *shop, uint32_t item_id) {
    stock_t *wares = G_GetStock(shop);
    if (!shop) return -1;
    FOR_LOOP(i, wares->item_count)
        if (wares->items[i].id == item_id) return (int32_t)i;
    return -1;
}

/* Dynamic item stock mirrors Warcraft's neutral-shop natives: supplied
 * current/max values take effect immediately and authored stockRegen owns
 * later replenishment. */
bool G_AddItemStock(edict_t *shop, uint32_t item_id, int32_t current, int32_t maximum) {
    ItemData_t const *item;
    int32_t index;
    uint32_t limit;

    if (!shop || !shop->inuse || !G_ActorHasSkill(shop, "Asid")) return false;
    item = G_ItemData(item_id);
    if (!item || item->id != item_id) return false;

    G_InitItemStock(shop);
    stock_t *wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    index = G_FindItemStockEntry(shop, item_id);
    if (index < 0) {
        limit = MIN(wares->item_slots, (uint32_t)MAX_SHOP_STOCK);
        if (wares->item_count >= limit) return false;
        index = (int32_t)wares->item_count++;
    }

    wares->items[index] = (shopStockItem_t){
        .id = item_id,
        .current = MIN(MAX(0, current), MAX(0, maximum)),
        .maximum = MAX(0, maximum),
    };
    G_StartItemRestock(shop, (uint32_t)index);
    return true;
}

void G_RemoveItemStock(edict_t *shop, uint32_t item_id) {
    int32_t index;

    if (!shop || !shop->inuse || !G_ActorHasSkill(shop, "Asid")) return;
    G_InitItemStock(shop);
    stock_t *wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    index = G_FindItemStockEntry(shop, item_id);
    if (index < 0) return;
    if ((uint32_t)index + 1u < wares->item_count)
        memmove(&wares->items[index], &wares->items[index + 1],
                (wares->item_count - (uint32_t)index - 1u) * sizeof(wares->items[0]));
    wares->item_count--;
    memset(&wares->items[wares->item_count], 0, sizeof(wares->items[0]));
    G_InvalidateUnitCommands(shop);
}

void G_AddItemStockAll(uint32_t item_id, int32_t current, int32_t maximum) {
    FILTER_EDICTS(shop, shop->inuse && G_ActorHasSkill(shop, "Asid"))
        G_AddItemStock(shop, item_id, current, maximum);
}

void G_RemoveItemStockAll(uint32_t item_id) {
    FILTER_EDICTS(shop, shop->inuse && G_ActorHasSkill(shop, "Asid"))
        G_RemoveItemStock(shop, item_id);
}

static void G_InitUnitStock(edict_t *shop) {
    stock_t *wares = G_GetStock(shop);
    cstring_t units;
    uint32_t limit;

    if (!shop) return;
    if (!wares) { G_SetStockSlots(shop, false, level.stock.unit_slots); wares = G_GetStock(shop); }
    assert(wares);
    if (wares->units_initialized) return;
    wares->units_initialized = true;
    wares->unit_count = 0;
    memset(wares->units, 0, sizeof(wares->units));
    if (!G_IsUnitShop(shop)) return;

    units = shop->data.UnitProfile->sellUnits;
    limit = MAX_SHOP_STOCK; /* as G_InitItemStock: a Tavern's 12 Heroes all showed under 11 and 4 unit slots */
    PARSE_LIST(units, unit_name, parse_segment) {
        uint32_t unit_id;
        UnitBalance_t const *unit;
        UnitUI_t const *ui;
        uint32_t index;
        uint32_t start_delay;

        if (wares->unit_count >= limit) break;
        if (strlen(unit_name) != 4) {
            fprintf(stderr, "WC3 shop: bad Sellunits '%s' on %.4s\n", unit_name, (cstring_t)&shop->class_id);
            continue;
        }
        memcpy(&unit_id, unit_name, sizeof(unit_id));
        unit = G_UnitBalance(unit_id);
        if (!unit || unit->id != unit_id) {
            fprintf(stderr, "WC3 shop: unresolved Sellunits %.4s on %.4s\n", unit_name, (cstring_t)&shop->class_id);
            continue;
        }
        ui = G_UnitUI(unit_id);
        if (!ui || !ui->modelFile || !*ui->modelFile) {
            fprintf(stderr, "WC3 shop: unit %.4s on unit %.4s has no model\n", unit_name, (cstring_t)&shop->class_id);
            continue;
        }
        index = wares->unit_count++;
        wares->units[index].id = unit_id;
        wares->units[index].maximum = MAX(0, unit->stockMax);
        if (wares->units[index].maximum <= 0) continue;
        start_delay = G_StockDelayMs(unit->stockStart);
        if (!start_delay) {
            wares->units[index].current = wares->units[index].maximum;
        } else {
            wares->units[index].current = 0;
            wares->units[index].delay_start = shop->spawn_time;
            wares->units[index].delay_end = shop->spawn_time + start_delay;
        }
    }
}

static void G_UpdateUnitStockEntry(edict_t *shop, uint32_t index) {
    stock_t *wares = G_GetStock(shop);
    UnitBalance_t const *unit;

    if (!shop || index >= wares->unit_count) return;
    unit = G_UnitBalance(wares->units[index].id);
    if (unit && unit->id == wares->units[index].id)
        G_UpdateStockEntry(&wares->units[index], unit->stockRegen);
}

static int32_t G_FindShopUnitStock(edict_t *shop, uint32_t unit_id) {
    stock_t *wares;
    G_InitUnitStock(shop);
    wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    FOR_LOOP(i, shop ? wares->unit_count : 0) {
        if (wares->units[i].id != unit_id) continue;
        G_UpdateUnitStockEntry(shop, i);
        return (int32_t)i;
    }
    return -1;
}

static void G_StartUnitRestock(edict_t *shop, uint32_t index) {
    stock_t *wares = G_GetStock(shop);
    UnitBalance_t const *unit;

    if (!shop || index >= wares->unit_count) return;
    unit = G_UnitBalance(wares->units[index].id);
    if (unit && unit->id == wares->units[index].id)
        G_StartStockRestock(&wares->units[index], unit->stockRegen);
}

static bool G_ShopStockDeadlineReached(shopStockItem_t const *entries, uint32_t count,
                                       uint32_t now) {
    FOR_LOOP(i, count) {
        if (entries[i].delay_end && now > entries[i].delay_end) return true; /* as G_UpdateStockEntry */
    }
    return false;
}

static bool G_ShopAdvanceRestock(edict_t *shop, uint32_t now) {
    stock_t *wares;
    bool changed = false;

    if (G_IsItemShop(shop)) {
        G_InitItemStock(shop);
        wares = G_GetStock(shop);
        if (wares && G_ShopStockDeadlineReached(wares->items, wares->item_count, now)) {
            G_UpdateShopItemStock(shop);
            changed = true;
        }
    }
    if (G_IsUnitShop(shop)) {
        G_InitUnitStock(shop);
        wares = G_GetStock(shop);
        if (wares && G_ShopStockDeadlineReached(wares->units, wares->unit_count, now)) {
            FOR_LOOP(i, wares->unit_count) G_UpdateUnitStockEntry(shop, i);
            changed = true;
        }
    }
    return changed;
}

/* Stock is lazily advanced when a shop card is queried. While a shop is
 * selected, also advance matured timers from the simulation loop across the
 * focused subgroup and dirty that player's command card so the renewed count
 * is sent without requiring a reselection or another click. */
void G_UpdateSelectedShopStock(gameClient_t *client) {
    edict_t *shop, *shops[WC3_SELECTION_MAX];
    uint32_t const now = G_Time();
    uint32_t count;
    bool changed = false;

    if (!client) return;
    shop = G_GetMainSelectedUnit(client);
    count = G_ShopSelectedSubgroup(client, shop, shops, WC3_SELECTION_MAX);
    FOR_LOOP(i, count)
        if (G_ShopShowsMerchandise(client, shops[i]) && G_ShopAdvanceRestock(shops[i], now)) changed = true;
    if (changed) G_InvalidateCommands(client);
    /* Unit movement does not inherently dirty the shop command card. Keep
     * the selected patron arrow and subgroup patron masks current without a full per-frame search. */
    if (now >= client->shop_patron_refresh_ms) {
        uint32_t refresh_in = 150u;
        /* Refresh any selected neutral merchant on its first open frame, between patron polls. */
        FOR_LOOP(i, count) {
            if (G_IsItemShop(shops[i]) && G_ShopShowsMerchandise(client, shops[i]) &&
                shops[i]->s.player == PLAYER_NEUTRAL_PASSIVE && G_ShopIsOpening(shops[i]))
                refresh_in = MIN(refresh_in, SHOP_OPEN_DELAY + 1u - (now - shops[i]->spawn_time));
        }
        client->shop_patron_refresh_ms = now + refresh_in;
        G_UpdateShopPatronEffect(client);
    }
}

static int32_t G_FindUnitStockEntry(edict_t *shop, uint32_t unit_id) {
    stock_t *wares = G_GetStock(shop);
    if (!shop) return -1;
    FOR_LOOP(i, wares->unit_count)
        if (wares->units[i].id == unit_id) return (int32_t)i;
    return -1;
}

/* Warcraft's stock natives override the current/max stock immediately; the
 * unit type's authored stockRegen continues to own later replenishment. */
bool G_AddUnitStock(edict_t *shop, uint32_t unit_id, int32_t current, int32_t maximum) {
    UnitBalance_t const *unit;
    int32_t index;
    uint32_t limit;

    if (!shop || !shop->inuse || !G_ActorHasSkill(shop, "Asud")) return false;
    unit = G_UnitBalance(unit_id);
    if (!unit || unit->id != unit_id) return false;

    G_InitUnitStock(shop);
    stock_t *wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    index = G_FindUnitStockEntry(shop, unit_id);
    if (index < 0) {
        limit = MIN(wares->unit_slots, (uint32_t)MAX_SHOP_STOCK);
        if (wares->unit_count >= limit) return false;
        index = (int32_t)wares->unit_count++;
    }

    wares->units[index] = (shopStockItem_t){
        .id = unit_id,
        .current = MIN(MAX(0, current), MAX(0, maximum)),
        .maximum = MAX(0, maximum),
    };
    G_StartUnitRestock(shop, (uint32_t)index);
    return true;
}

void G_RemoveUnitStock(edict_t *shop, uint32_t unit_id) {
    int32_t index;

    if (!shop || !shop->inuse || !G_ActorHasSkill(shop, "Asud")) return;
    G_InitUnitStock(shop);
    stock_t *wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    index = G_FindUnitStockEntry(shop, unit_id);
    if (index < 0) return;
    if ((uint32_t)index + 1u < wares->unit_count)
        memmove(&wares->units[index], &wares->units[index + 1],
                (wares->unit_count - (uint32_t)index - 1u) * sizeof(wares->units[0]));
    wares->unit_count--;
    memset(&wares->units[wares->unit_count], 0, sizeof(wares->units[0]));
    G_InvalidateUnitCommands(shop);
}

void G_AddUnitStockAll(uint32_t unit_id, int32_t current, int32_t maximum) {
    FILTER_EDICTS(shop, shop->inuse && G_ActorHasSkill(shop, "Asud"))
        G_AddUnitStock(shop, unit_id, current, maximum);
}

void G_RemoveUnitStockAll(uint32_t unit_id) {
    FILTER_EDICTS(shop, shop->inuse && G_ActorHasSkill(shop, "Asud"))
        G_RemoveUnitStock(shop, unit_id);
}

bool G_ShopSellsItem(edict_t *shop, uint32_t item_id) {
    return G_IsItemShop(shop) && G_FindShopItemStock(shop, item_id) >= 0;
}

bool G_ShopSellsUnit(edict_t *shop, uint32_t unit_id) {
    return G_IsUnitShop(shop) && G_FindShopUnitStock(shop, unit_id) >= 0;
}

bool G_ShopStockEntry(edict_t *shop, uint32_t id, bool item, shopStockItem_t *out) {
    int32_t const index = item ? (G_IsItemShop(shop) ? G_FindShopItemStock(shop, id) : -1)
                               : (G_IsUnitShop(shop) ? G_FindShopUnitStock(shop, id) : -1);
    stock_t const *wares;

    if (index < 0) return false;
    wares = G_GetStock(shop);
    if (out) *out = item ? wares->items[index] : wares->units[index];
    return true;
}

/* A script's sale order, IssueImmediateOrderById on a shop or IssueNeutralImmediateOrderById: the command button's
 * purchase for the buying player's client edict, so stock, customer range, cost and food are checked alike. */
bool G_ShopSell(edict_t *clent, edict_t *shop, uint32_t id) {
    bool sold;
    if (!clent) return false;
    if (G_ShopSellsItem(shop, id)) return G_ShopPurchaseItem(clent, shop, id);
    /* Fix (#1774): a unit sale's SELL triggers run before the order native returns. 1.29.2's SELL trigger row came
     * before the row logging IssueNeutralImmediateOrderById's result in all four Tavern and camp sales (probe
     * tavern-hire-view.j); the engine queued them, so a script read the sold unit before its trigger moved it.
     * TODO: an item sale's SELL_ITEM triggers keep the frame's pass; their order is not measured. */
    sold = G_ShopSellsUnit(shop, id) && G_ShopPurchaseUnit(clent, shop, id);
    if (sold) G_RunEventsNow();
    return sold;
}

void G_DisableShopButton(gameCommandButton_t *button, cstring_t reason) {
    size_t used;

    if (!button) return;
    button->disabled = 1;
    if (!reason || !*reason) return;
    used = strlen(button->ubertip);
    snprintf(button->ubertip + used, sizeof(button->ubertip) - used,
             "%s|cffffcc00%s|r", used ? "|n" : "", reason);
}

void G_ShopPatronRequirement(gameCommandButton_t *button) {
    char text[128];
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    cstring_t heading = UI_GetString("REQUIRESTOOLTIP");
    cstring_t patron = UI_GetString("REQUIRESNEARPATRON");
    snprintf(text, sizeof(text), "%s|n - %s|r",
             strcmp(heading, "REQUIRESTOOLTIP") ? heading : "|cffffff00Requires:",
             strcmp(patron, "REQUIRESNEARPATRON") ? patron : "Nearby Patron");
    button->disabled = button->unmet = 1;
    UI_AppendTooltipRequirement(button, text, true);
}

/* A ware at stock 0 shows the sweep of its restock. One whose stock is finite still takes the click, which answers
 * "Out of stock."; the rest are disabled with that reason. */
static void G_ShopRestockSweep(gameCommandButton_t *button, shopSubgroupStock_t const *group) {
    uint32_t const now = G_Time();
    if (!button->stock_count) G_DisableShopButton(button, "Out of stock.");
    if (group->delay_end <= group->delay_start) return;
    button->cooldown_start_time = group->delay_start;
    button->cooldown_end_time = group->delay_end;
    if (now < group->delay_end)
        button->cooldown = (float)(group->delay_end - now) / (float)(group->delay_end - group->delay_start);
}

/* A ware the shop may sell. 1.29.2 tells "Coming soon" under the price of a sold-out one, with a Hero near or not, and
 * asks for a nearby patron only when there is something to buy (#2941). The line shows with Enhanced Tooltips off too,
 * as a requirement does (not measured). */
static void G_ShopWareButton(gameCommandButton_t *button, shopSubgroupStock_t const *group, bool has_patron) {
    char line[96];
    if (group->max_stock > 0) {
        if (!has_patron) G_ShopPatronRequirement(button);
        return;
    }
    UI_EnsureFDF("UI\\FrameDef\\GlobalStrings.fdf");
    snprintf(line, sizeof(line), "|cff808080%s|r", UI_GetString("COOLDOWNSTOCKTOOLTIP"));
    if (button->stock_count) UI_AppendTooltipRequirement(button, line, true);
    G_ShopRestockSweep(button, group);
    if (!has_patron) button->disabled = 1;
}

/* Builds merchandise for each view. The order handler owns affordability and inventory refusals. */
uint8_t G_GetShopItemButtons(shopItemButtonsParams_t *params) {
    gameClient_t *client = params ? params->client : NULL;
    edict_t *shop = params ? params->shop : NULL;
    stock_t *wares;
    gameCommandButton_t *buttons = params ? params->buttons : NULL;
    uint8_t max_buttons = params ? params->max_buttons : 0;
    edict_t *patron;
    uint8_t count = 0;
    uint32_t stock_count;

    if (!client || !buttons || !max_buttons || !G_IsItemShop(shop) || !G_ShopShowsMerchandise(client, shop)) return 0;
    memset(buttons, 0, sizeof(*buttons) * max_buttons);
    patron = G_FindShopPatron(client, shop);
    stock_count = G_UpdateShopItemStock(shop);
    wares = G_GetStock(shop); /* The restock pass attaches the record for a shop without stock. */

    FOR_LOOP(i, stock_count) {
        char code[5] = {0};
        char lacks[256];
        gameCommandButton_t *button;
        shopSubgroupStock_t group;

        if (count >= max_buttons) break;
        memcpy(code, &wares->items[i].id, 4);
        button = &buttons[count];
        if (!G_BuildCommandButton(shop, code, false, 0, button)) continue; /* at its Buttonpos: G_GetShopButtons */
        group = G_ShopSubgroupStock(client, shop, wares->items[i].id, true);
        count++;
        /* 1.29.2 gives a locked item its requirements in place of the price, and neither a count nor a sweep (#2941). */
        if (!G_ShopItemUnlocked(client, shop, wares->items[i].id, lacks, sizeof(lacks))) {
            button->disabled = 1;
            G_ListRequirements(button, lacks);
            continue;
        }
        if (wares->items[i].maximum > 0) {
            button->stock_count = 1;
            button->number = (uint32_t)MAX(0, group.max_stock);
        }
        G_ShopWareButton(button, &group, group.has_patron || patron);
    }
    return count;
}


uint8_t G_GetShopUnitButtons(shopItemButtonsParams_t *params) {
    gameClient_t *client = params ? params->client : NULL;
    edict_t *shop = params ? params->shop : NULL;
    stock_t *wares;
    gameCommandButton_t *buttons = params ? params->buttons : NULL;
    uint8_t max_buttons = params ? params->max_buttons : 0;
    edict_t *patron;
    uint8_t count = 0;

    if (!client || !buttons || !max_buttons || !G_IsUnitShop(shop) || !G_ShopShowsMerchandise(client, shop)) return 0;
    memset(buttons, 0, sizeof(*buttons) * max_buttons);
    G_InitUnitStock(shop);
    wares = G_GetStock(shop); /* Initialization attaches the record for a shop without stock. */
    patron = G_FindUnitShopPatron(client, shop);

    FOR_LOOP(i, wares->unit_count) {
        char code[5] = {0};
        char requirement_reason[128] = {0};
        gameCommandButton_t *button;
        UnitBalance_t const *unit;
        shopSubgroupStock_t group;
        bool has_patron;

        if (count >= max_buttons) break;
        G_UpdateUnitStockEntry(shop, i);
        memcpy(code, &wares->units[i].id, 4);
        button = &buttons[count];
        if (!G_BuildCommandButton(shop, code, false, 0, button)) continue; /* at its Buttonpos: G_GetShopButtons */
        unit = G_UnitBalance(wares->units[i].id);
        group = G_ShopSubgroupStock(client, shop, wares->units[i].id, false);
        if (wares->units[i].maximum > 0) {
            button->stock_count = 1;
            button->number = (uint32_t)MAX(0, group.max_stock);
        }

        /* Fix (#2812): sold unit buttons previously called G_DisableShopButton for low gold/lumber/food
         * and finite 0-stock, clearing onclick/hotkey and hiding retail refusal messages. Retail 1.29.2
         * disables only missing patrons (localized Nearby Patron) and unmet Hero requirements; finite
         * 0-stock renders grayed via stock_count && !number while staying clickable, and the purchase
         * handler owns resource/food/stock refusals (matching G_GetShopItemButtons). A locked Tavern Hero lists its
         * requirements in place of the price and, unlike a locked item, keeps its count and sweep (#2941). */
        count++;
        has_patron = group.has_patron || patron;
        if (has_patron && G_UnitBalanceIsHero(wares->units[i].id, unit) &&
            !G_HeroRecruitmentAllowed(client, wares->units[i].id, requirement_reason, sizeof(requirement_reason))) {
            if (group.max_stock <= 0) G_ShopRestockSweep(button, &group);
            G_DisableCommandButton(button, client, requirement_reason);
            continue;
        }
        G_ShopWareButton(button, &group, has_patron);
    }
    return count;
}

static bool G_BuildShopSelectUser(shopItemButtonsParams_t const *params, uint8_t count) {
    gameCommandButton_t *button = &params->buttons[count];
    edict_t *shop = params->shop;
    if (!G_ShopShowsMerchandise(params->client, shop) || !G_ShopHasSelectUser(shop) ||
        !G_BuildCommandButton(shop, "Anei", false, 0, button)) return false;
    if (!G_CommandButtonCellBit(button)) return false;
    strlcpy(button->command, SHOP_SELECT_USER_COMMAND, sizeof(button->command));
    if (!G_ShopUser(params->client, shop)) G_ShopPatronRequirement(button);
    return true;
}

/* The shop's card as 1.29.2 lays it out (command-card-layout.md#a-shops-card): both sold items
 * (Sellitems/Makeitems) and sold units (Sellunits) are placed in one pass in list order with omitted
 * Buttonpos treated as 0,0, followed by Select Hero/Unit (Anei) and a Tavern's dead Heroes (Awaken)
 * in the first free cells.
 * Fix (#2815): Sellunits previously ran a two-pass reorder that gave later units with non-0,0 Buttonpos
 * (such as Harpy Scout nhar at 1,0) priority over earlier colliding/omitted creeps, and Anei was dropped
 * instead of shifting via CommandCard_Place when merchandise took (3,2). */
uint8_t G_GetShopButtons(shopItemButtonsParams_t *params) {
    gameCommandButton_t temp[12];
    shopItemButtonsParams_t sub;
    uint8_t count = 0, added;

    if (!params || !params->buttons || !params->max_buttons) return 0;
    memset(params->buttons, 0, sizeof(*params->buttons) * params->max_buttons);
    sub = *params;
    sub.buttons = temp;

    if (G_IsItemShop(params->shop) && G_ShopShowsMerchandise(params->client, params->shop) && count < params->max_buttons) {
        sub.max_buttons = (uint8_t)MIN((uint32_t)(sizeof(temp) / sizeof(temp[0])), (uint32_t)(params->max_buttons - count));
        added = G_GetShopItemButtons(&sub);
        FOR_LOOP(i, added) {
            params->buttons[count] = temp[i];
            if (!G_CommandButtonCellBit(&temp[i])) params->buttons[count].x = params->buttons[count].y = 0; /* pinv's */
            count++;
        }
    }
    if (G_IsUnitShop(params->shop) && G_ShopShowsMerchandise(params->client, params->shop) && count < params->max_buttons) {
        sub.max_buttons = (uint8_t)MIN((uint32_t)(sizeof(temp) / sizeof(temp[0])), (uint32_t)(params->max_buttons - count));
        added = G_GetShopUnitButtons(&sub);
        FOR_LOOP(i, added) {
            params->buttons[count] = temp[i];
            if (!G_CommandButtonCellBit(&temp[i])) params->buttons[count].x = params->buttons[count].y = 0;
            count++;
        }
    }
    /* A Tavern's dead Heroes follow its merchandise (Awaken, s_awaken.c); they were not on the card at all. Each goes
     * to its slot's cell, the top row of the stock Tavern; they closed up to the first free cells before (#3239). */
    sub.buttons = params->buttons + count;
    sub.max_buttons = (uint8_t)(params->max_buttons - count);
    count = (uint8_t)(count + G_GetAwakenButtons(&sub));
    if (count < params->max_buttons && G_BuildShopSelectUser(params, count)) ++count;
    return G_ResolveCommandButtonCollisions(params->buttons, count, 0);
}

bool G_ShopPurchaseItemEx(edict_t *clent, edict_t *shop, uint32_t item_id, bool report_errors) {
    stock_t *wares;
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *patron;
    edict_t *item_ent;
    ItemData_t const *item;
    int32_t stock_index;
    uint32_t gold;
    uint32_t lumber;

    if (!G_CanUseItemShop(client, shop)) return false;
    if (G_ShopIsOpening(shop)) {
        /* A fresh neutral merchant has stock but no active patron (#2329). */
        if (report_errors && shop->s.player != PLAYER_NEUTRAL_PASSIVE)
            G_ShowCommandErrorKey(clent, "Outofstock", "Out of stock.");
        return false;
    }
    stock_index = G_FindShopItemStock(shop, item_id);
    if (stock_index < 0) return false;
    wares = G_GetStock(shop); /* The lookup initializes and attaches the stock record. */
    patron = G_FindShopPatron(client, shop);
    if (!patron) {
        if (report_errors) G_ShowCommandErrorText(clent, "No eligible purchaser is nearby.");
        return false;
    }
    item = G_ItemData(item_id);
    if (!item || !item->file) return false;
    if (!G_ShopItemUnlocked(client, shop, item_id, NULL, 0)) return false; /* its button is disabled; 1.29.2 says nothing */
    if (wares->items[stock_index].current <= 0) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Outofstock", "Out of stock.");
        return false;
    }
    /* A full inventory used to refuse every purchase; powerups such as tomes need no slot (G_PickupItem uses them). */
    if (G_FindFreeInventorySlot(patron) < 0 && !G_ItemTypeStacks(patron, item_id, item) &&
        !G_ItemTypeUsedOnAcquire(patron, item_id, item)) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Inventoryfull", NULL);
        return false;
    }

    gold = (uint32_t)MAX(0, item->goldcost);
    lumber = (uint32_t)MAX(0, item->lumbercost);
    if (client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] < gold) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Nogold", NULL);
        return false;
    }
    if (client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] < lumber) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Nolumber", NULL);
        return false;
    }

    item_ent = SP_SpawnAtLocation(item_id, client->ps.number, &shop->s.origin2);
    if (!item_ent || !G_PickupItemEx(patron, item_ent, false)) {
        if (item_ent) G_RemoveItem(item_ent);
        return false;
    }

    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;
    G_RefreshResourceBar(clent);
    wares->items[stock_index].current--;
    G_StartItemRestock(shop, (uint32_t)stock_index);
    G_InvalidateCommands(client);
    /* Sell-item event context: unit=shop (selling), source=patron (buying).
     * eventsolditem stays set through queued trigger execution (same contract as
     * GetEventDamageSource — meaningful only while handling the sell event). */
    eventsolditem = item_ent;
    G_PublishEventWithSource(shop, EVENT_UNIT_SELL_ITEM, patron);
    G_PublishEventWithSource(shop, EVENT_PLAYER_UNIT_SELL_ITEM, patron);
    G_CreepGuardSale(shop, patron, CREEP_SALE_ITEM); /* silent with stock data: ItemSaleAggroRange is 0 */
    return true;
}

bool G_ShopPurchaseItem(edict_t *clent, edict_t *shop, uint32_t item_id) { return G_ShopPurchaseItemEx(clent, shop, item_id, true); }

bool G_ShopPurchaseUnitEx(edict_t *clent, edict_t *shop, uint32_t unit_id, uint32_t flags) {
    stock_t *wares;
    gameClient_t *client = clent ? clent->client : NULL;
    bool const report_errors = (flags & SHOP_BUY_REPORT_ERRORS) != 0;
    edict_t *patron;
    edict_t *unit_ent;
    UnitBalance_t const *unit;
    UnitUI_t const *ui;
    int32_t stock_index;
    uint32_t gold;
    uint32_t lumber;
    bool token;
    vec2_t exit_origin;
    float exit_angle;

    if (!G_CanUseUnitShop(client, shop)) return false;
    if (shop->s.player == PLAYER_NEUTRAL_PASSIVE && G_ShopIsOpening(shop)) return false;
    stock_index = G_FindShopUnitStock(shop, unit_id);
    if (stock_index < 0) return false;
    wares = G_GetStock(shop); /* The lookup initializes and attaches the stock record. */
    patron = G_FindUnitShopPatron(client, shop);
    if (!patron) {
        if (report_errors) G_ShowCommandErrorText(clent, "No eligible purchaser is nearby.");
        return false;
    }

    unit = G_UnitBalance(unit_id);
    ui = G_UnitUI(unit_id);
    if (!unit || unit->id != unit_id || !ui || !ui->modelFile || !*ui->modelFile) return false;
    if (G_UnitBalanceIsHero(unit_id, unit)) {
        char requirement_reason[128] = {0};
        if (!G_HeroRecruitmentAllowed(client, unit_id, requirement_reason, sizeof(requirement_reason))) {
            if (report_errors) G_ShowCommandErrorText(clent, requirement_reason);
            return false;
        }
    }
    if (wares->units[stock_index].current <= 0) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Outofstock", "Out of stock.");
        return false;
    }

    /* A hero token hires a Tavern hero as it trains one at an altar: no gold, no lumber, the token is spent. */
    token = G_HeroTokenPays(&client->ps, unit_id);
    gold = token ? 0 : (uint32_t)MAX(0, unit->goldCost);
    lumber = token ? 0 : (uint32_t)MAX(0, unit->lumberCost);
    if (client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] < gold) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Nogold", NULL);
        return false;
    }
    if (client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] < lumber) {
        if (report_errors) G_ShowCommandErrorKey(clent, "Nolumber", NULL);
        return false;
    }
    if (!G_PlayerHasFoodFor(client, MAX(0, unit->foodUsed))) {
        if (report_errors) G_ShowCommandErrorKey(clent, G_FoodCommandErrorKey(client, MAX(0, unit->foodUsed)), NULL);
        return false;
    }

    /* Neutral-unit sales are immediate rather than a training queue. Spawn
     * without Birth, find the same deterministic legal exit used by trained
     * units, then activate food only after placement succeeds. */
    unit_ent = SP_SpawnAtLocationNoBirth(unit_id, client->ps.number, &shop->s.origin2);
    if (!unit_ent) return false;
    if (!SP_FindUnitExitPosition(shop, unit_ent, &exit_origin, &exit_angle)) {
        G_FreeEdict(unit_ent);
        return false;
    }

    unit_ent->s.origin2 = exit_origin;
    unit_ent->s.origin.x = exit_origin.x;
    unit_ent->s.origin.y = exit_origin.y;
    unit_ent->s.origin.z = CM_GetHeightAtPoint(exit_origin.x, exit_origin.y);
    unit_ent->s.angle = unit_ent->facing = exit_angle;
    /* Freshly hired Tavern Heroes enter play with full mana (retail 1.29.2). */
    if (G_UnitIsHero(unit_ent) && unit_ent->mana.max_value > 0.0f) unit_ent->mana.value = unit_ent->mana.max_value;
    G_ActivateUnitFood(unit_ent);
    if (unit_ent->stand) unit_ent->stand(unit_ent);
    gi.LinkEntity(unit_ent);
    G_UnitEnteredWorld(unit_ent);
    /* Retail 1.29.2 plays the hired mercenary/Tavern Hero's Ready voice line (owner-only);
     * multi-selected shop clicks pass SHOP_BUY_READY_SOUND only for the first sale (#2792). */
    if (flags & SHOP_BUY_READY_SOUND) G_QueueReadySound(unit_ent);

    client->ps.stats[PLAYERSTATE_RESOURCE_GOLD] -= gold;
    client->ps.stats[PLAYERSTATE_RESOURCE_LUMBER] -= lumber;
    client->ps.stats[PLAYERSTATE_RESOURCE_HERO_TOKENS] -= token;
    G_RefreshResourceBar(clent);
    wares->units[stock_index].current--;
    G_StartUnitRestock(shop, (uint32_t)stock_index);
    if (!G_UnitBalanceIsHero(unit_id, unit))
        G_PlayerScoreMercenaryHired(client);
    G_InvalidateCommands(client);
    eventsolditem = NULL; /* Item-only callback context does not apply to unit sales. */
    /* GetSellingUnit/GetBuyingUnit resolve from the queued event context;
     * GetSoldUnit is the newly spawned unit, not the purchasing patron. */
    { gameEvent_t *evt = G_PublishEventWithSource(shop, EVENT_UNIT_SELL, patron);
      if (evt) { evt->sold_unit = unit_ent; evt->sold_unit_spawn_time = unit_ent->spawn_time; } }
    { gameEvent_t *evt = G_PublishEventWithSource(shop, EVENT_PLAYER_UNIT_SELL, patron);
      if (evt) { evt->sold_unit = unit_ent; evt->sold_unit_spawn_time = unit_ent->spawn_time; } }
    /* A hire used to go unnoticed beside a guarded camp: the guards within UnitSaleAggroRange now turn on the buyer. */
    G_CreepGuardSale(shop, patron, CREEP_SALE_UNIT);
    return true;
}

bool G_ShopPurchaseUnit(edict_t *clent, edict_t *shop, uint32_t unit_id) {
    return G_ShopPurchaseUnitEx(clent, shop, unit_id, SHOP_BUY_REPORT_ERRORS | SHOP_BUY_READY_SOUND);
}

edict_t *eventsolditem = NULL;

void G_SetPlayerAbilityAvailable(gameClient_t *client, uint32_t abilid, bool avail) {
    uint32_t i;
    if (!client || !abilid) return;
    if (avail) {
        for (i = 0; i < client->jass.disabled_ability_count; i++) {
            if (client->jass.disabled_abilities[i] != abilid) continue;
            client->jass.disabled_abilities[i] =
                client->jass.disabled_abilities[--client->jass.disabled_ability_count];
            G_InvalidateCommands(client);
            return;
        }
        return;
    }
    for (i = 0; i < client->jass.disabled_ability_count; i++)
        if (client->jass.disabled_abilities[i] == abilid) return;
    if (client->jass.disabled_ability_count == client->jass.disabled_ability_capacity) {
        size_t capacity = client->jass.disabled_ability_capacity ?
            client->jass.disabled_ability_capacity * 2 : 8;
        uint32_t *abilities;

        if (capacity < client->jass.disabled_ability_capacity ||
            capacity > SIZE_MAX / sizeof(*abilities)) {
            fprintf(stderr, "SetPlayerAbilityAvailable: disabled ability list capacity overflow\n");
            return;
        }
        abilities = realloc(client->jass.disabled_abilities, capacity * sizeof(*abilities));
        if (!abilities) {
            fprintf(stderr, "SetPlayerAbilityAvailable: unable to grow disabled ability list to %zu entries\n",
                    capacity);
            return;
        }
        client->jass.disabled_abilities = abilities;
        client->jass.disabled_ability_capacity = capacity;
    }
    client->jass.disabled_abilities[client->jass.disabled_ability_count++] = abilid;
    G_InvalidateCommands(client);
}

void G_ClearPlayerAbilityAvailability(gameClient_t *client) {
    if (!client) return;
    free(client->jass.disabled_abilities);
    client->jass.disabled_abilities = NULL;
    client->jass.disabled_ability_count = 0;
    client->jass.disabled_ability_capacity = 0;
}

bool G_IsPlayerAbilityAvailable(gameClient_t const *client, uint32_t abilid) {
    uint32_t i;
    if (!client || !abilid) return true;
    for (i = 0; i < client->jass.disabled_ability_count; i++)
        if (client->jass.disabled_abilities[i] == abilid) return false;
    return true;
}

/* Unmapped owners have no player-wide availability state to consult. Never
 * read the fallback client for neutral or invalid owner numbers. */
bool G_IsOwnerAbilityAvailable(edict_t const *unit, uint32_t abilid) {
    gameClient_t const *client;

    if (!unit || !abilid) return true;
    client = G_GetPlayerClientByNumber(unit->s.player);
    return !client || client->ps.number != unit->s.player ||
           G_IsPlayerAbilityAvailable(client, abilid);
}

bool G_IsUnitAbilityAvailable(edict_t const *unit, uint32_t abilid) {
    return !G_UnitAbilityIsOff(unit, abilid) && G_IsOwnerAbilityAvailable(unit, abilid);
}

static float G_ShopPawnRate(void) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", "PawnItemRate");
    float rate;

    if (!value) {
        if (!shop_warned_pawn_rate) {
            fprintf(stderr, "WC3 shop: missing Misc.PawnItemRate; using 0.5\n");
            shop_warned_pawn_rate = true;
        }
        rate = 0.5f;
    } else rate = atof(value);
    return MAX(0.0f, rate);
}

/* How far apart carrier and shop may stand for a sale: PawnItemRange (300 in 1.29.2) plus both collision radii, as
 * a handoff adds them to GiveItemRange. The sale used to borrow GiveItemRange (150) and refused half of the reach. */
float G_ShopPawnReach(edict_t const *carrier, edict_t const *shop) {
    return G_ItemReach(ITEM_REACH_PAWN) + MAX(0.0f, carrier->collision) + MAX(0.0f, shop->collision);
}

static struct { edict_t const *item; uint32_t serial; } pawn_items[16];
static uint32_t pawn_depth;

bool G_ShopItemBeingPawned(edict_t const *item) {
    if (!item || !item->inuse) return false;
    FOR_LOOP(i, pawn_depth) {
        if (pawn_items[i].item == item && pawn_items[i].serial == item->serial) return true;
    }
    return false;
}

/* Resolve the shop's active Apit (or custom Apit-based) ability ID so both pawn validation and
 * Apit's authored Effectsound (ReceiveGold) honor custom map overrides (#2792). */
static uint32_t G_ShopPawnAbility(edict_t const *shop) {
    uint32_t const apit = MAKEFOURCC('A','p','i','t');
    if (!shop) return 0;
    if (G_ActorHasSkill(shop, "Apit")) return apit;
    if (shop->data.UnitAbilities && shop->data.UnitAbilities->abilList) {
        PARSE_LIST(shop->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t alias = 0;
            if (strlen(token) != 4 || !G_ActorHasSkill(shop, token)) continue;
            memcpy(&alias, token, sizeof(alias));
            if (G_AbilityCode(alias) == apit) return alias;
        }
    }
    if (shop->unit_state) {
        FOR_LOOP(i, ARRAY_COUNT(shop->unit_state->overrides.added)) {
            uint32_t const alias = shop->unit_state->overrides.added[i];
            if (alias && G_AbilityCode(alias) == apit && !G_ActorSkillRemoved(shop, alias)) return alias;
        }
    }
    return 0;
}

/* Everything a sale needs but the distance: shop authority, the Apit marker, ownership and a pawnable carried
 * item. The walk to the shop asks this every frame and G_ShopPawnItem once more on arrival. */
bool G_ShopCanPawnItem(shopPawnItemParams_t const *params) {
    edict_t *shop = params->shop, *carrier = params->carrier, *item = params->item;
    item_t *rec = G_ItemState(item);
    gameClient_t *client = params->clent ? params->clent->client : NULL;

    if (!G_UnitIsWorldActive(shop) || M_IsDead(shop) || G_IsDeferredFree(shop) ||
        !G_CanUseItemShop(client, shop) || !G_ShopPawnAbility(shop) ||
        !G_UnitIsWorldActive(carrier) || M_IsDead(carrier) || G_IsDeferredFree(carrier) ||
        carrier->s.player != client->ps.number || !rec ||
        G_IsDeferredFree(item) || rec->carrier != carrier || rec->in_world ||
        rec->inventory_slot < 0 || rec->inventory_slot >= ITEM_PLACES ||
        G_InventoryItem(carrier, rec->inventory_slot) != item || G_ShopItemBeingPawned(item)) return false;
    return G_ItemIsPawnable(item);
}

/* The inventory quotes the same charge-scaled amount that a shop would pay. */
shopPawnValue_t G_ShopPawnValue(edict_t const *item) {
    ItemData_t const *data = item->data.ItemData ? item->data.ItemData : G_ItemData(item->class_id);
    float rate = G_ShopPawnRate();
    /* Retail scales pawn refund proportionally to remaining charges on charged items. */
    if (data->uses > 0) {
        item_t const *rec = G_ItemState(item);
        int32_t const charges = rec ? MAX(0, rec->charges) : 0;
        rate *= (float)charges / (float)data->uses;
    }
    /* Fix (#1715): rounded down. 1.29.2 paid 87 for a Circlet of Nobility (175) and 16 for a Healing Salve (100) with
     * 1 of 3 charges (drop-item-pawn.j); rounding up paid 88 and 17. */
    return (shopPawnValue_t){
        .gold = (uint32_t)floorf((float)MAX(0, data->goldcost) * rate),
        .lumber = (uint32_t)floorf((float)MAX(0, data->lumbercost) * rate),
    };
}

/* Sells a carried pawnable item only after validating shop authority and authored range. */
bool G_ShopPawnItem(shopPawnItemParams_t *params) {
    edict_t *clent = params ? params->clent : NULL;
    edict_t *shop = params ? params->shop : NULL;
    edict_t *carrier = params ? params->carrier : NULL;
    edict_t *item = params ? params->item : NULL;
    gameClient_t *client = clent ? clent->client : NULL;

    if (!params || !G_ShopCanPawnItem(params) ||
        Vector2_distance(&carrier->s.origin2, &shop->s.origin2) > G_ShopPawnReach(carrier, shop)) return false;
    if (pawn_depth == sizeof(pawn_items) / sizeof(*pawn_items)) {
        fprintf(stderr, "WC3 shop: too many nested pawn callbacks\n");
        return false;
    }
    uint32_t const carrier_serial = carrier->serial, item_serial = item->serial, shop_serial = shop->serial;
    pawn_items[pawn_depth].item = item;
    pawn_items[pawn_depth++].serial = item_serial;
    G_RunPawnItemEventsNow(carrier, item, shop);
    pawn_depth--;
    /* A callback may hand the item off, consume it or remove a participant. Never sell the replacement edict. */
    if (carrier->serial != carrier_serial || item->serial != item_serial || shop->serial != shop_serial ||
        !G_ShopCanPawnItem(params)) return false;
    uint32_t const apit = G_ShopPawnAbility(shop);
    shopPawnValue_t const pawn = G_ShopPawnValue(item);
    G_RemoveItem(item);
    /* Retail 1.29.2 plays Apit's Effectsound (ReceiveGold) as a 3D world sound at the selling carrier's
     * position even for 0-gold or lumber-only pawns, and never plays ItemDrop (#2792). */
    if (apit) G_PlayAbilityEffectSound(apit, &carrier->s.origin2);
    /* #2139: upkeep taxes the price. In 1.29.2 Boots of Speed gave 87 gold at Low Upkeep (upkeep-gains.j), here 125,
     * and "+125" rises from the seller, styled as a bounty's (input-gain-text.j), where ours showed nothing. */
    G_CreditTaxedGain(&client->ps, PLAYERSTATE_RESOURCE_GOLD, pawn.gold);
    G_CreditTaxedGain(&client->ps, PLAYERSTATE_RESOURCE_LUMBER, pawn.lumber);
    G_BountyGainEvent(carrier, client->ps.number, PLAYERSTATE_RESOURCE_GOLD, pawn.gold);
    G_BountyGainEvent(carrier, client->ps.number, PLAYERSTATE_RESOURCE_LUMBER, pawn.lumber);
    G_RefreshResourceBar(clent);
    G_InvalidateCommands(client);
    return true;
}
