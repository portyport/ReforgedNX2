/* units/stock.h - shop merchandise declarations of units/g_stock.c that one domain needs (the rest are in
 * g_local.h until they move). */
#ifndef UNITS_STOCK_H
#define UNITS_STOCK_H

#include "g_local.h"

/* Whether `client`'s command card lists `shop`'s merchandise: any open shop does, whoever owns it (#1875). Buying is
 * G_CanUseItemShop/G_CanUseUnitShop. */
bool G_ShopShowsMerchandise(gameClient_t *client, edict_t const *shop);

/* Resource amounts quoted for a carried item and paid by the pawn order. */
typedef struct {
    uint32_t gold, lumber;
} shopPawnValue_t;

shopPawnValue_t G_ShopPawnValue(edict_t const *item);
bool G_ShopItemBeingPawned(edict_t const *item);
bool G_DropItemOrderActive(edict_t const *carrier);
bool G_PawnItemOrderActive(edict_t const *carrier);

/* One machine's shop presentation. The displayed buyer can be automatic or an explicit Select User patron. */
typedef struct {
    edict_t *shop, *patron, *arrow, *buyer;
    uint32_t shop_spawn, patron_spawn, arrow_spawn;
    uint32_t buyer_spawn;
    uint32_t item_patron_mask, unit_patron_mask; /* focused subgroup bits with an eligible item/unit patron */
    bool patron_left, can_select_user, inventory_dirty;
} shopView_t;

#define SHOP_SELECT_USER_COMMAND "shopselectuser"
shopView_t *G_ViewShop(gameClient_t const *client);
void G_InvalidateShopInventory(edict_t const *unit);
bool G_ViewOwnsShopArrow(edict_t const *arrow);
void G_ClearShopView(shopView_t *view);
bool G_ShopArrowInView(uint32_t player, edict_t const *arrow);
bool G_BeginShopSelectUser(edict_t *player, edict_t *shop);
void G_ShopPatronRequirement(gameCommandButton_t *button);
bool G_PickupItemEx(edict_t *unit, edict_t *item, bool play_pickup_sound);
void G_PlayNeutralBuildingSelectSound(edict_t *clent, edict_t *voice);

/* Aggregated availability across multi-selected shops in the focused subgroup. */
typedef struct {
    bool has_patron;
    int32_t max_stock;
    uint32_t delay_start, delay_end;
} shopSubgroupStock_t;

/* Flags controlling optional side effects of G_ShopPurchaseUnitEx. */
enum {
    SHOP_BUY_REPORT_ERRORS = 1u << 0,
    SHOP_BUY_READY_SOUND = 1u << 1,
};

bool G_ShopItemUnlocked(gameClient_t *buyer, edict_t const *shop, uint32_t item_id, string_t lines, uint32_t lines_size);
bool G_ShopStockEntry(edict_t *shop, uint32_t id, bool item, shopStockItem_t *out);
bool G_ShopPurchaseItemEx(edict_t *clent, edict_t *shop, uint32_t item_id, bool report_errors);
bool G_ShopPurchaseUnitEx(edict_t *clent, edict_t *shop, uint32_t unit_id, uint32_t flags);
uint32_t G_ShopSelectedSubgroup(gameClient_t *client, edict_t *main, edict_t **out, uint32_t max_out);
shopSubgroupStock_t G_ShopSubgroupStock(gameClient_t *client, edict_t *shop, uint32_t id, bool item);
bool G_ShopButtonCommand(edict_t *clent, edict_t *producer, cstring_t classname);

#define SHOP_OPEN_DELAY 2000 // ms; 1.29.2's Goblin Merchant sold nothing until after 2 s from its creation, on Lost Temple and when made at 10 s (shop-restock.j, #1767); G_ShopPurchaseItem

#endif
