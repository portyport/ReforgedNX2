/* units/shop_group.c - multi-selected shop command dispatch, stock aggregation, and restock refresh.
 * Retail 1.29.2 dispatches Sellunits/Sellitems/Makeitems clicks to every eligible shop in the focused
 * subgroup (same class_id as the main selected shop), keeps the card button enabled with max(stock)
 * when any peer has a patron and stock, and suppresses partial-failure errors once any shop succeeds. */
#include "units/stock.h"
#include "hud/command_card_refresh.h"

uint32_t G_ShopSelectedSubgroup(gameClient_t *client, edict_t *main, edict_t **out, uint32_t max_out) {
    edict_t *ordered[WC3_SELECTION_MAX];
    uint32_t count, out_count = 0;

    if (!main || !out || !max_out) return 0;
    if (!client || !G_IsEntitySelected(client, main)) {
        out[0] = main;
        return 1;
    }
    count = G_GetOrderedSelectedUnits(client, ordered, WC3_SELECTION_MAX);
    FOR_LOOP(i, count) {
        if (ordered[i]->class_id != main->class_id) continue;
        if (out_count < max_out) out[out_count++] = ordered[i];
    }
    if (!out_count) out[out_count++] = main;
    return out_count;
}

static void G_ShopTrackSoonestCooldown(shopStockItem_t const *entry, uint32_t *delay_start, uint32_t *delay_end) {
    if (!entry || entry->delay_end <= entry->delay_start) return;
    if (!*delay_end || entry->delay_end < *delay_end) {
        *delay_start = entry->delay_start;
        *delay_end = entry->delay_end;
    }
}

/* Aggregate patron presence, maximum stock, and soonest cooldown across the focused shop subgroup.
 * Retail 1.29.2 keeps the button enabled with max(stock) even if the main shop has 0 stock or no patron. */
shopSubgroupStock_t G_ShopSubgroupStock(gameClient_t *client, edict_t *shop, uint32_t id, bool item) {
    edict_t *shops[WC3_SELECTION_MAX];
    uint32_t const count = G_ShopSelectedSubgroup(client, shop, shops, WC3_SELECTION_MAX);
    shopSubgroupStock_t result = { 0 };
    int32_t max_any = 0, max_patron = 0;
    uint32_t any_start = 0, any_end = 0, patron_start = 0, patron_end = 0;

    FOR_LOOP(i, count) {
        edict_t *peer = shops[i];
        shopStockItem_t entry;
        edict_t *patron;

        if (!G_ShopShowsMerchandise(client, peer) || !G_ShopStockEntry(peer, id, item, &entry)) continue;
        if (entry.current > max_any) max_any = entry.current;
        G_ShopTrackSoonestCooldown(&entry, &any_start, &any_end);
        patron = item ? G_FindShopPatron(client, peer) : G_FindUnitShopPatron(client, peer);
        if (!patron) continue;
        result.has_patron = true;
        if (entry.current > max_patron) max_patron = entry.current;
        G_ShopTrackSoonestCooldown(&entry, &patron_start, &patron_end);
    }
    result.max_stock = result.has_patron ? max_patron : max_any;
    result.delay_start = result.has_patron ? patron_start : any_start;
    result.delay_end = result.has_patron ? patron_end : any_end;
    return result;
}

static bool G_ShopReadyForResourceCheck(gameClient_t *client, edict_t *shop, uint32_t id, bool item) {
    shopStockItem_t entry;
    edict_t *patron = item ? G_FindShopPatron(client, shop) : G_FindUnitShopPatron(client, shop);

    if (!patron || !G_ShopStockEntry(shop, id, item, &entry)) return false;
    return entry.current > 0;
}

/* Handle a shop merchandise command-card click across all eligible shops in the focused subgroup.
 * Old behavior dispatched only to G_GetMainSelectedUnit(client), so multi-selected Summoning Shrines
 * spawned only one creep per click (#2758). Retail 1.29.2 sells from every eligible shop in the
 * focused subgroup and suppresses partial-failure errors once at least one shop succeeds. */
bool G_ShopButtonCommand(edict_t *clent, edict_t *producer, cstring_t classname) {
    gameClient_t *client = clent ? clent->client : NULL;
    edict_t *shops[WC3_SELECTION_MAX], *eligible[WC3_SELECTION_MAX];
    uint32_t merchandise_id = 0, count, eligible_count = 0, bought = 0;
    edict_t *best_fail = NULL;
    bool is_item;

    if (!client || !producer || !classname || strlen(classname) != 4) return false;
    if (!G_CanUseItemShop(client, producer) && !G_CanUseUnitShop(client, producer)) return false;
    memcpy(&merchandise_id, classname, sizeof(merchandise_id));
    is_item = G_ShopSellsItem(producer, merchandise_id);
    if (!is_item && !G_ShopSellsUnit(producer, merchandise_id)) return false;

    count = G_ShopSelectedSubgroup(client, producer, shops, WC3_SELECTION_MAX);
    FOR_LOOP(i, count) {
        edict_t *s = shops[i];
        bool const ok = is_item ? (G_CanUseItemShop(client, s) && G_ShopSellsItem(s, merchandise_id))
                                : (G_CanUseUnitShop(client, s) && G_ShopSellsUnit(s, merchandise_id));
        if (ok) eligible[eligible_count++] = s;
    }
    if (!eligible_count) return true;
    /* Retail 1.29.2 plays one 2D InterfaceClick per shop command-card click/hotkey, even across
     * multi-selected shops, and plays at most one Ready line per multi-shop hire click (#2792). */
    G_PlayUISoundForPlayer(clent, "InterfaceClick");
    if (eligible_count == 1) {
        if (is_item) {
            if (G_ShopPurchaseItem(clent, eligible[0], merchandise_id)) Get_Portrait_f(clent);
        } else {
            G_ShopPurchaseUnit(clent, eligible[0], merchandise_id);
        }
        G_RefreshCommandCardPreservingMode(clent);
        return true;
    }

    FOR_LOOP(i, eligible_count) {
        edict_t *s = eligible[i];
        bool const had_stock = G_ShopReadyForResourceCheck(client, s, merchandise_id, is_item);
        bool const ok = is_item ? G_ShopPurchaseItemEx(clent, s, merchandise_id, false)
                                : G_ShopPurchaseUnitEx(clent, s, merchandise_id, bought == 0 ? SHOP_BUY_READY_SOUND : 0u);
        if (ok) bought++;
        else if (!best_fail && had_stock) best_fail = s;
    }
    if (!bought) {
        edict_t *report = best_fail ? best_fail : eligible[0];
        if (is_item) G_ShopPurchaseItemEx(clent, report, merchandise_id, true);
        else G_ShopPurchaseUnitEx(clent, report, merchandise_id, SHOP_BUY_REPORT_ERRORS);
    }
    if (is_item && bought) Get_Portrait_f(clent);
    G_RefreshCommandCardPreservingMode(clent);
    return true;
}
