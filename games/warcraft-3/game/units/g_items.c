#include "g_local.h"
#include "script/handle_ids.h"
#include "skills/s_skills.h"
#include "skills/s_immolation.h"
#include "jass/jass.h"
#include "units/equipment.h"
#include "units/item_ground.h"
#include "units/item_stack.h"
#include "units/script_order.h"
#include "units/stock.h"
#include "common/w3_models.h"
#include "core/g_footprint.h"

/* Keep the native itemtype mapping in one table shared by GetItemType and the
 * random-item selectors. */
uint32_t G_ItemTypeFromClass(cstring_t cls) {
    static struct { cstring_t name; uint32_t type; } const types[] = {
        { "Permanent", 0 }, { "Charged", 1 }, { "PowerUp", 2 }, { "Artifact", 3 },
        { "Purchasable", 4 }, { "Campaign", 5 }, { "Miscellaneous", 6 }, { "Equipment", 7 },
    };
    if (cls) FOR_LOOP(i, sizeof(types) / sizeof(*types)) if (!strcasecmp(cls, types[i].name)) return types[i].type;
    return 8; /* ITEM_TYPE_UNKNOWN of 3.0; 1.29.2's is 7, but its items all have a class of their own */
}

/* Misc key and stock 1.29.2 value of each itemReach_t; `warned` logs a missing key once, not every frame. */
static struct { cstring_t key; float stock; bool warned; } item_reaches[ITEM_REACH_COUNT] = {
    [ITEM_REACH_DROP] = { "DropItemRange", ITEM_DROP_RANGE },
    [ITEM_REACH_GIVE] = { "GiveItemRange", ITEM_GIVE_RANGE },
    [ITEM_REACH_PICKUP] = { "PickupItemRange", ITEM_PICKUP_RANGE },
    [ITEM_REACH_PAWN] = { "PawnItemRange", ITEM_PAWN_RANGE },
};

/* One reader for the four item reaches, so each use names its own key and a map's war3mapMisc.txt can move it.
 * Drop and pawn used to borrow a hardcoded 150 and GiveItemRange. */
float G_ItemReach(itemReach_t which) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", item_reaches[which].key);
    if (value) return MAX(0.0f, atof(value));
    if (!item_reaches[which].warned)
        fprintf(stderr, "WC3 items: missing Misc.%s; using %.0f\n", item_reaches[which].key, item_reaches[which].stock);
    item_reaches[which].warned = true;
    return item_reaches[which].stock;
}

static float G_MiscVectorValue(cstring_t name, uint32_t index) {
    cstring_t value = Stb_IniCacheFind(&game.config.misc, "Misc", name);
    if (!value) {
        return 0;
    }

    for (uint32_t i = 0; i < index; i++) {
        value = strchr(value, ',');
        if (!value) {
            return 0;
        }
        value++;
    }

    return atof(value);
}

void G_RefreshInventoryUI(edict_t *unit) {
    bool refresh_status = false;
    if (!unit) {
        return;
    }

    /* A merchant viewer has the shop selected, so the carrier selection check misses their panel. */
    G_InvalidateShopInventory(unit);
    /* Player/client edicts occupy the reserved [0, max_clients) range and are
     * intentionally not normal in-use gameplay entities.  Refresh inventory by
     * connection state instead of edict->inuse, otherwise a successful pickup
     * never re-sends LAYER_INVENTORY to the selecting client. */
    FOR_LOOP(i, game.max_clients) {
        edict_t *player = globals.edicts + i;
        if (player->client && player->client->connected &&
            G_IsEntitySelected(player->client, unit)) {
            G_RefreshInventoryLayer(player);
            refresh_status = true;
        }
    }
    if (refresh_status) G_InvalidateUnitInfoPanel(unit);
}

void G_ShowInventoryFull(edict_t *unit) {
    edict_t *player;

    if (!unit || unit->s.player >= MAX_PLAYERS || !level.mapinfo) {
        return;
    }
    player = G_GetPlayerEntityByNumber(unit->s.player);
    if (player && player->client) {
        G_ShowCommandErrorKey(player, "Inventoryfull", NULL);
    }
}

/* Shops ask by item type before the item exists; a spawned item passes its class and bound row. */
cstring_t G_ItemTypeAbilityList(uint32_t class_id, ItemData_t const *data) {
    cstring_t abilities;

    if (!class_id) return NULL;

    /* abilList is authored on ItemData.slk. Prefer the normalized typed row:
     * FindConfigValue() searches the TXT/INI configuration tables and cannot
     * be relied on to find this SLK field. Keep the config lookup only as a
     * compatibility fallback for hand-authored/custom data that did not make
     * it into the typed item row. */
    if (data && data->abilList && *data->abilList) return data->abilList;

    abilities = FindConfigValue(GetClassName(class_id), "abilList");
    return abilities && *abilities ? abilities : NULL;
}

cstring_t G_ItemAbilityList(edict_t const *item) {
    return item ? G_ItemTypeAbilityList(item->class_id, item->data.ItemData) : NULL;
}

/* The key of an item's cooldown group, for the S_SpellCooldown functions alone. Fix (#3345): it was the bare rawcode of
 * cooldownID, and some name a Hero's spell, so a Paladin's Divine Shield and his Potion of Divinity (AHds) held each
 * other back. 1.29.2 takes either while the other cools down (own-buff-recast.j). The top bit of the first letter, which
 * no rawcode has, keeps the group apart. */
uint32_t G_ItemCooldownCode(edict_t const *item, uint32_t ability_code) {
    if (!item) return ability_code;
    ItemData_t const *data = item->data.ItemData ? item->data.ItemData : G_ItemData(item->class_id);
    if (!data || data->ignoreCD) return 0;
    return 0x80u | (data->cooldownID && strlen(data->cooldownID) == 4 ? FS_SLKKey(data->cooldownID) : ability_code);
}

void G_StartItemCooldown(edict_t *unit, edict_t const *item, uint32_t ability_code, uint32_t level) {
    uint32_t const cooldown_code = G_ItemCooldownCode(item, ability_code);
    float const duration = S_SpellNumber(ability_code, ABILITY_NUMBER_COOLDOWN, level);
    if (unit && cooldown_code && duration > 0.0f)
        S_SpellStartCooldownDuration(unit, cooldown_code, duration);
}

static bool G_ItemSendAbilityMessage(edict_t *unit, edict_t const *item, abilityMsg_t msg) {
    abilityCall_t call = MAKE(abilityCall_t, .source_item = (edict_t *)item,
                              .source_item_spawn_time = item ? item->spawn_time : 0);
    return G_IsItem((edict_t *)item) && S_UnitAbilityMessage(unit, msg, &call);
}

bool G_ItemAbilitiesPreventDrop(edict_t *unit, edict_t const *item) {
    return G_ItemSendAbilityMessage(unit, item, A_ITEM_PREVENT_DROP);
}

bool G_ItemAbilityScriptedRemove(edict_t *unit, edict_t const *item) {
    return G_ItemSendAbilityMessage(unit, item, A_ITEM_SCRIPT_REMOVE);
}

bool G_ItemAbilityScriptedReattach(edict_t *unit, edict_t const *item) {
    return G_ItemSendAbilityMessage(unit, item, A_ITEM_SCRIPT_REATTACH);
}

/* ItemData stores passive effects as an ability list; the item rawcode itself
 * is not an ability code. */
static void G_ApplyItemStats(edict_t *unit, edict_t const *item, bool apply) {
    cstring_t abilities;

    if (apply) G_ItemState(item)->idle = !G_ItemWorksAt(unit, item, (uint32_t)G_ItemState(item)->inventory_slot);
    if (G_ItemState(item)->idle) return;
    /* Item-use permission gates gaining passive item effects, but removal must
     * always reverse effects that were already applied. The permission can
     * change while an item is carried (custom abilities/tech/scripted data),
     * and blocking A_ITEM_REMOVE would leak the old stat bonus after a drop. */
    if (apply && !G_InventoryCanUseItems(unit)) return;
    abilities = G_ItemAbilityList(item);
    if (!abilities || !*abilities) return;
    PARSE_LIST(abilities, ability, parse_segment) {
        abilityitem_t entry = S_AbilityItem(FS_SLKKey(ability));
        abilityCall_t call = MAKE(abilityCall_t, .item = &entry,
                                  .source_item = (edict_t *)item,
                                  .source_item_spawn_time = item->spawn_time);
        S_AbilityMessage(unit, apply ? A_ITEM_ADD : A_ITEM_REMOVE, &call);
    }
    S_AuraProviderOwnershipChanged(unit);
    /* Fix (#2789): setting selection_dirty ran G_SyncClientSelection -> Get_Commands_f and
     * closed open Build/Hero Skills submenus and placement mode; invalidate panel and card instead. */
    G_InvalidateUnitInfoPanel(unit);
    G_InvalidateUnitCommands(unit);
}

/* What a carried item gives its carrier, off before a script changes it and on again afterwards. */
void G_ApplyCarriedItem(edict_t *item, bool on) {
    item_t const *const rec = G_ItemState(item);
    if (rec && rec->carrier) G_ApplyItemStats(rec->carrier, item, on);
}

void SP_SpawnItem(edict_t *self) {
    item_t *rec;
    PATHSTR model_filename;
    cstring_t model;
    float scale;

    if (!self || !(model = self->data.ItemData->file)) {
        return;
    }
    model = G_ItemLook(self)->file;
    strlcpy(model_filename, model, sizeof(model_filename));
    self->s.model = G_RegisterModel(model_filename);
    /* World items do not run the unit animation state machine. Start them on
     * their authored idle frame instead of frame 0, which can fall outside
     * every sequence and leave sequence-keyed geoset alpha at its static
     * default (visible). Some item models use those hidden geosets for wakes
     * or other presentation meshes. */
    animation_t const *stand = G_GetAnimation(self->s.model, "Stand");
    if (stand && stand->interval[1] > stand->interval[0]) {
        self->s.frame = stand->interval[0];
    }
    scale = self->data.ItemData->scale;
    if (scale > 0) {
        self->s.scale = scale;
    }
    self->s.radius = W3_SelectionRadius(W3_MODEL_ITEMS, self->data.ItemData->selectionSize, 0.0f);
    self->s.shadow = G_LoadShadowTexture(Stb_IniCacheFind(&game.config.misc, "Misc", "ItemShadowFile"), false);
    self->s.shadow_rect = ShadowPackRect(
        G_MiscVectorValue("ItemShadowOffset", 0),
        G_MiscVectorValue("ItemShadowOffset", 1),
        G_MiscVectorValue("ItemShadowSize", 0),
        G_MiscVectorValue("ItemShadowSize", 1));
    self->movetype = MOVETYPE_NONE;
    self->targtype = TARG_ITEM;
    self->s.flags |= EF_GROUND_CONFORM;
    if (!self->script_id) self->script_id = G_AllocJassObjectId(NULL);
    rec = G_AddItem(self);
    rec->carrier = NULL;
    rec->inventory_slot = -1;
    rec->in_world = true;
    rec->drop_id = 0;
    rec->charges = (uint32_t)MAX(0, (int32_t)(G_ItemData(self->class_id) ? G_ItemData(self->class_id)->uses : 0));
    G_InitItemLife(self);
}

/* Reject other entity kinds before traversing optional state; callers can reuse the validated record. */
item_t *G_ItemState(edict_t const *item) {
    if (!item || !item->inuse || !item->class_id || item->targtype != TARG_ITEM) return NULL;
    item_t *rec = G_GetItem(item);
    return rec && (rec->in_world || rec->carrier || rec->pending_use_removal ||
        (item->data.ItemData && item->data.ItemData->file)) ? rec : NULL;
}

/* An item's effective pawnable flag: SetItemPawnable's per-item override, else ItemData's "pawnable" column. The
 * shop's sale check and the IsItemPawnable native ask the same question, so they share it. */
bool G_ItemIsPawnable(edict_t const *item) {
    item_t *rec = G_ItemState(item);
    ItemData_t const *data = !rec ? NULL : item->data.ItemData ? item->data.ItemData : G_ItemData(item->class_id);
    return data && (rec->pawnable_set ? rec->pawnable : data->pawnable);
}

bool G_IsItem(edict_t const *item) { return G_ItemState(item) != NULL; }

/* The item currently being visited by EnumItemsInRect, read back by the
 * GetEnumItem native inside the enum action (mirrors currentdestructable). */
edict_t *currentenumitem = NULL;

static uint32_t G_InventoryRequiredUpgrade(uint32_t ability_id) {
    /* Stock unit-inventory abilities are present on the unit before the race
     * Backpack upgrade is researched. UpgradeData effects are not normalized
     * yet, so keep this small stock dependency table explicit until that data
     * becomes authoritative here. Hero/custom AInv-derived abilities remain
     * immediately available. */
    switch (ability_id) {
        case MAKEFOURCC('A','i','h','n'): return MAKEFOURCC('R','h','p','m');
        case MAKEFOURCC('A','i','o','n'):
        case MAKEFOURCC('A','p','a','k'): return MAKEFOURCC('R','o','p','m');
        case MAKEFOURCC('A','i','e','n'): return MAKEFOURCC('R','e','p','m');
        case MAKEFOURCC('A','i','u','n'): return MAKEFOURCC('R','u','p','m');
        default: return 0;
    }
}

/* Changing a player's Backpack research changes the *effective* inventory
 * capacity and permissions of owned carriers. Command-card invalidation alone
 * does not rebuild LAYER_INVENTORY for an already selected carrier. Refresh
 * its focused presentation for every viewer, including shared-control allies.
 * This remains generic: object data chooses the inventory ability and the
 * player-tech table chooses whether that ability is unlocked. */
void G_RefreshInventoryAfterTechChange(gameClient_t const *owner, uint32_t techid) {
    if (!owner || !techid || !globals.edicts) return;
    S_RelightFires(owner->ps.number); /* any research does (#3216, fire-return.j) */
    if (techid != MAKEFOURCC('R','h','p','m') &&
        techid != MAKEFOURCC('R','o','p','m') &&
        techid != MAKEFOURCC('R','e','p','m') &&
        techid != MAKEFOURCC('R','u','p','m')) return;

    FOR_LOOP(i, game.max_clients) {
        edict_t *player = globals.edicts + i;
        edict_t *focused;
        cstring_t abilities;
        bool affected = false;
        if (!player->client || !player->client->connected) continue;
        focused = G_GetMainSelectedUnit(player->client);
        if (!focused || focused->s.player != owner->ps.number ||
            !focused->data.UnitAbilities) continue;
        abilities = focused->data.UnitAbilities->abilList;
        if (!abilities) continue;
        PARSE_LIST(abilities, abil, parse_segment) {
            if (strlen(abil) == 4 && G_InventoryRequiredUpgrade(FS_SLKKey(abil)) == techid) {
                affected = true;
                break;
            }
        }
        if (affected) G_RefreshInventoryLayer(player);
    }
}

static bool G_InventoryAbilityAvailable(edict_t const *unit, cstring_t ability) {
    uint32_t ability_id;
    uint32_t required_upgrade;
    gameClient_t *owner;

    if (!unit || !ability || strlen(ability) != 4) return false;
    memcpy(&ability_id, ability, sizeof(ability_id));
    required_upgrade = G_InventoryRequiredUpgrade(ability_id);
    if (!required_upgrade) return true;

    owner = G_GetPlayerClientByNumber(unit->s.player);
    if (!owner || owner->ps.number != unit->s.player) return false;
    return G_GetPlayerTechResearchedLevel(owner, required_upgrade) > 0;
}

/* Classic ROC has a built-in six-slot hero inventory and no AInv data row.
 * AIab/AIa6 are attribute bonuses, never inventory aliases. An authored AInv
 * row (including zero capacity) remains authoritative when present. */
static bool G_UsesClassicHeroInventory(edict_t const *unit, cstring_t ability) {
    return !strcmp(ability, "AInv") && G_IsReignOfChaosMap(level.mapinfo) &&
        G_UnitIsHero(unit) && !G_AbilityDataName(ability)->id;
}

/* Capacity and permissions must come from the same inventory. Even a locked Backpack owns the inventory
 * on a Footman. A Peasant has no authored pack, so UnitAddAbility can supply AInv (#2530). */
static bool G_InventoryAbility(edict_t const *unit, char id[5]) {
    cstring_t abilities = NULL;
    bool has_inventory_ability = false;

    if (!unit || !unit->inuse) return false;
    if (unit->data.UnitAbilities) abilities = unit->data.UnitAbilities->abilList;
    if (abilities) {
        PARSE_LIST(abilities, abil, parse_segment) {
            uint32_t const code = G_AbilityCodeName(abil);

            if (code != MAKEFOURCC('A','I','n','v')) continue;
            has_inventory_ability = true;
            if (!G_InventoryAbilityAvailable(unit, abil)) continue;
            memcpy(id, abil, 5);
            return true;
        }
    }

    if (has_inventory_ability) return false;
    if (!G_ActorHasSkill(unit, "AInv") && !(G_IsReignOfChaosMap(level.mapinfo) && G_UnitIsHero(unit))) return false;
    memcpy(id, "AInv", 5);
    return true;
}

static bool G_InventoryAbilityFlag(edict_t const *unit, uint32_t data_index, bool roc_hero_default) {
    char id[5];
    if (!G_InventoryAbility(unit, id)) return false;
    if (G_UsesClassicHeroInventory(unit, id)) return roc_hero_default;
    abilityLevel_t const *ability_level = G_AbilityLevel(FS_SLKKey(id), 1);
    return ability_level &&
           data_index < sizeof(ability_level->data) / sizeof(ability_level->data[0]) &&
           ability_level->data[data_index].number != 0.0f;
}

bool G_InventoryCanUseItems(edict_t const *unit) {
    /* inv3 / DataC: heroes may use/equip item abilities; Backpack carriers
     * such as Aihn have this disabled and therefore only transport items. */
    return G_InventoryAbilityFlag(unit, 2, true);
}

bool G_InventoryCanGetItems(edict_t const *unit) {
    /* inv4 / DataD gates player-issued pickup orders. Scripted/native item
     * insertion deliberately uses G_PickupItem/G_AddItemToSlot directly,
     * matching Warsmash's giveItem path which bypasses canGetItems. */
    return G_InventoryAbilityFlag(unit, 3, true);
}

bool G_InventoryCanDropItems(edict_t const *unit) {
    /* inv5 / DataE gates player-issued drop/handoff orders. ItemData.droppable
     * (plus SetItemDroppable overrides) is a separate per-item gate.
     * Fix (#3342): a Blademaster hidden by Mirror Image keeps its items; it walked off to put one down once landed. */
    return G_InventoryAbilityFlag(unit, 4, true) && !S_MirrorImageHides(unit);
}

bool G_ItemDroppable(edict_t const *item) {
    item_t *rec = G_ItemState(item);
    ItemData_t const *data;

    if (!rec) return false;
    if (rec->droppable_set) return rec->droppable;
    data = item->data.ItemData ? item->data.ItemData : G_ItemData(item->class_id);
    if (!data || !data->id) {
        fprintf(stderr, "WC3 ItemData: row unresolved for item %.4s; drop rejected\n",
                (cstring_t)&item->class_id);
        return false;
    }
    return data->droppable;
}

static bool G_InventoryDropsItemsOnDeath(edict_t const *unit) {
    /* inv2 / DataB: ordinary Backpack carriers drop their contents, while the
     * stock hero inventory retains items across death/revival. */
    return G_InventoryAbilityFlag(unit, 1, false);
}

static uint32_t G_InventoryAbilityCapacity(edict_t const *unit, cstring_t ability) {
    int32_t capacity;

    if (!unit || !ability || strlen(ability) != 4) return 0;
    capacity = (int32_t)AB_Data(ability, 1, 1); /* inv1 / Item Capacity */
    if (G_UsesClassicHeroInventory(unit, ability)) return CLASSIC_INVENTORY;
    if (capacity < 0 || !G_AbilityDataName(ability)->id) {
        fprintf(stderr, "G_InventoryCapacity: %.4s inventory ability %.4s has invalid inv1=%ld\n",
                (char *)&unit->class_id, ability, (long)capacity);
        return 0;
    }
    /* Retail's six, whatever inv1 says: only OwwSetUnitInventorySize opens the slots past it (#2141). */
    return (uint32_t)MIN(capacity, CLASSIC_INVENTORY);
}

/* The slots the unit's inventory ability gives it; G_InventoryCapacity puts a script's size over it. */
uint32_t G_InventoryAbilitySlots(edict_t const *unit) {
    char id[5];
    return G_InventoryAbility(unit, id) ? G_InventoryAbilityCapacity(unit, id) : 0;
}

bool G_UnitHasInventory(edict_t *unit) {
    return G_InventoryCapacity(unit) > 0;
}

uint32_t G_ItemCharges(edict_t const *item) {
    item_t const *rec = G_ItemState(item);
    return rec ? rec->charges : 0;
}

void G_SetItemCharges(edict_t *item, uint32_t charges) {
    item_t *rec = G_ItemState(item);
    if (!rec || rec->charges == charges) return;
    rec->charges = charges;
    if (rec->carrier) G_RefreshInventoryUI(rec->carrier);
}

static void G_RetainConsumedItemForUseEvent(edict_t *item);

/* A perishable item without charges ends. */
static void item_end_spent(edict_t *item) {
    G_SpendJassNumber(item->script_id);
    G_EndItemLife(item, G_ItemState(item)->carrier);
    G_RetainConsumedItemForUseEvent(item);
}

void G_ConsumeItemCharge(edict_t *item) {
    item_t *rec = G_ItemState(item);
    if (!rec || !item->data.ItemData || rec->charges == 0) return;

    /* All charged item uses decrement charges. Perishable only controls the
     * zero-charge lifetime: Warsmash removes perishables, while reusable
     * zero-charge items remain held. Avoid publishing a transient zero-charge
     * copy immediately before final perishable removal. */
    if (rec->charges == 1 && item->data.ItemData->perishable) {
        rec->charges = 0;
        item_end_spent(item);
        return;
    }
    G_SetItemCharges(item, rec->charges - 1);
}

/* The end of a use without a target: the charge goes first and the item last, so its use events read no charge and
 * find it in its slot, as in 1.29.2 (#3291, item-spell-events.j). A trigger that gives it charges keeps it. The item
 * used to be gone from the slot before they ran. */
void G_SpendItemUse(edict_t *unit, edict_t *item) {
    item_t *rec = G_ItemState(item);
    uint32_t const serial = item->serial;
    bool const last = rec->charges == 1 && item->data.ItemData && item->data.ItemData->perishable;
    if (last) rec->charges = 0; /* no HUD update: the item is about to go */
    else if (rec->charges) G_SetItemCharges(item, rec->charges - 1);
    G_InvalidateUnitInfoPanel(unit);
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_USE_ITEM, item);
    G_PublishEventWithSource(unit, EVENT_UNIT_USE_ITEM, item);
    G_RunEventsNow();
    if (!last || !item->inuse || item->serial != serial || G_IsDeferredFree(item)) return;
    rec = G_ItemState(item);
    if (rec && !rec->charges && !rec->pending_use_removal) item_end_spent(item);
}

static void G_RetainConsumedItemForUseEvent(edict_t *item) {
    item_t *rec = G_ItemState(item);
    edict_t *carrier;
    int32_t slot;

    if (!rec || rec->pending_use_removal) return;
    carrier = rec->carrier;
    slot = rec->inventory_slot;
    rec->pending_use_carrier = carrier;
    rec->pending_use_carrier_spawn_time = carrier ? carrier->spawn_time : 0;
    rec->pending_use_slot = slot;
    if (carrier && carrier->inuse) {
        if (slot < 0 || slot >= ITEM_PLACES || G_InventoryItem(carrier, slot) != item) {
            slot = -1;
            FOR_LOOP(i, ITEM_PLACES) {
                if (G_InventoryItem(carrier, i) == item) { slot = (int32_t)i; break; }
            }
        }
        if (slot >= 0) {
            G_ApplyItemStats(carrier, item, false);
            carrier->inventory->slots[slot] = NULL;
        }
        G_RefreshInventoryUI(carrier);
    }

    gi.UnlinkEntity(item);
    rec->carrier = NULL;
    rec->inventory_slot = -1;
    rec->in_world = false;
    rec->pending_use_removal = true; /* out of a bag it is hidden already; off the ground its Death still shows */
    level.pending_consumed_item_cleanup = true;
}

void G_AbsorbItem(edict_t *item) {
    item->s.renderfx |= RF_HIDDEN;
    item->svflags |= SVF_NOCLIENT;
    G_RetainConsumedItemForUseEvent(item);
}

void G_CompleteItemUse(edict_t *unit, edict_t *item) {
    item_t *rec = G_ItemState(item);
    if (!unit || !unit->inuse || !rec || rec->pending_use_removal) return;

    /* Some successful uses, especially permanent tomes, do not alter the
     * item's charges or inventory slot. Still refresh attributes/statuses. */
    G_InvalidateUnitInfoPanel(unit);
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_USE_ITEM, item);
    G_PublishEventWithSource(unit, EVENT_UNIT_USE_ITEM, item);

    G_ConsumeItemCharge(item);
}

static bool G_ConsumedItemHasQueuedEvent(edict_t const *item) {
    if (!item) return false;
    for (uint32_t i = level.events.read; i < level.events.write; i++) {
        gameEvent_t const *evt = G_QueuedEvent(i);
        if (evt->edict == item || (evt->source == item &&
            (!evt->source_spawn_tracked || evt->source_spawn_time == item->spawn_time)))
            return true;
    }
    return false;
}

void G_RunConsumedItemFrees(void) {
    if (!level.pending_consumed_item_cleanup) return;
    level.pending_consumed_item_cleanup = false;

    FOR_LOOP(i, globals.num_edicts) {
        edict_t *item = globals.edicts + i;
        item_t *rec = item->inuse && item->targtype == TARG_ITEM ? G_GetItem(item) : NULL;
        if (!rec) continue;
        if (G_RunItemDeath(item)) {
            level.pending_consumed_item_cleanup = true;
            continue;
        }
        if (!rec->pending_use_removal) continue;
        /* Auto-use leaves the authored charges readable through retained JASS values.
         * Final-charge inventory uses still finalize as soon as the event contexts drain. */
        if (G_ConsumedItemHasQueuedEvent(item) ||
            (level.vm && (jass_context_references_entity(level.vm, item) ||
                          (rec->charges && jass_holds_item(level.vm, item))))) {
            level.pending_consumed_item_cleanup = true;
            continue;
        }
        if (rec->pending_use_carrier && rec->pending_use_carrier->inuse &&
            rec->pending_use_carrier->spawn_time == rec->pending_use_carrier_spawn_time &&
            !G_IsDeferredFree(rec->pending_use_carrier)) {
            abilityCall_t call = MAKE(abilityCall_t, .source_item = item,
                                      .source_item_spawn_time = item->spawn_time);
            S_UnitAbilityMessage(rec->pending_use_carrier, A_ITEM_FINALIZE, &call);
        }
        G_FreeEdict(item);
    }
}

int32_t G_FindFreeInventorySlot(edict_t const *unit) {
    uint32_t capacity = G_InventoryCapacity(unit);

    FOR_LOOP(i, capacity) if (!G_InventoryItem(unit, i)) return (int32_t)i;
    if (capacity) FOR_LOOP(i, G_BagSize(unit)) if (!G_InventoryItem(unit, FIRST_BAG + i)) return (int32_t)(FIRST_BAG + i);
    return -1;
}

/* Ability-less powerups such as campaign Shimmerweed are quest pickups,
 * not inventory items. Keep ability-bearing powerups on the existing ability
 * dispatch path; an unsupported ability must not silently lose its effect. */
static bool G_IsAbilitylessPowerupType(uint32_t class_id, ItemData_t const *data) {
    cstring_t abilities;
    if (!data || !data->powerup) return false;
    abilities = G_ItemTypeAbilityList(class_id, data);
    return !abilities || !*abilities || !strcmp(abilities, "_");
}

/* A zero-slot or full inventory may still use a rune, tome or ability-less quest powerup: it is used up when
 * acquired. Ordinary items still require an available inventory slot. Shops ask by type before the item exists. */
bool G_ItemTypeUsedOnAcquire(edict_t const *unit, uint32_t class_id, ItemData_t const *data) {
    return G_InventoryCanUseItems(unit) &&
           (S_ItemTypePowerup(unit, class_id, data).ability || G_IsAbilitylessPowerupType(class_id, data));
}

static bool G_CanConsumePickupPowerup(edict_t *unit, edict_t *item) {
    return G_IsItem(item) && G_ItemTypeUsedOnAcquire(unit, item->class_id, item->data.ItemData);
}

static bool G_ItemCanBeHeld(edict_t *unit, edict_t *item) {
    item_t *rec = G_ItemState(item);
    if (!G_UnitIsWorldActive(unit) || G_IsDeferredFree(unit) || M_IsDead(unit) ||
        !rec || G_IsDeferredFree(item) ||
        (!G_UnitHasInventory(unit) && !G_CanConsumePickupPowerup(unit, item))) {
        return false;
    }
    return rec->in_world && !rec->carrier && rec->inventory_slot == -1 &&
           !(item->s.renderfx & RF_HIDDEN) && !(item->svflags & SVF_NOCLIENT);
}

/* Only a script puts a dead item into a bag: 1.29.2 refuses the order (item-use-death.j) and takes UnitAddItem
 * (item-life.j). */
bool G_CanPickupItem(edict_t *unit, edict_t *item) { return !G_ItemIsDead(item) && G_ItemCanBeHeld(unit, item); }

/* Genuine pickup and transfer make a slot newest. An empty slot may still have its old place in the order. */
static void G_RecordInventoryPickup(inventory_t *inventory, uint32_t slot) {
    uint8_t *order = inventory->pickup_order;
    uint8_t const entry = (uint8_t)(slot + 1);
    uint32_t prior = 0;
    if (slot >= MAX_INVENTORY) return;
    while (prior + 1 < MAX_INVENTORY && order[prior] && order[prior] != entry) ++prior;
    memmove(order + 1, order, prior * sizeof(*order));
    order[0] = entry;
}

bool G_AddItemToSlotInternal(edict_t *unit, edict_t *item, uint32_t slot, bool publish_event) {
    item_t *rec = G_GetItem(item);
    if (!G_HoldsPlace(unit, slot) || !G_ItemCanBeHeld(unit, item) || G_InventoryItem(unit, slot)) {
        return false;
    }

    gi.UnlinkEntity(item);
    item->s.renderfx |= RF_HIDDEN;
    item->svflags |= SVF_NOCLIENT;
    rec->in_world = false;
    rec->carrier = unit;
    rec->inventory_slot = (int32_t)slot;
    G_InitInventory(unit);
    unit->inventory->slots[slot] = item;
    G_RecordInventoryPickup(unit->inventory, slot);
    G_ApplyItemStats(unit, item, true);
    G_RefreshInventoryUI(unit);
    if (publish_event) {
        G_PlayerScoreItemGained(unit);
        G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_PICKUP_ITEM, item);
        G_PublishEventWithSource(unit, EVENT_UNIT_PICKUP_ITEM, item);
    }
    return true;
}

bool G_AddItemToSlot(edict_t *unit, edict_t *item, uint32_t slot) {
    return G_AddItemToSlotInternal(unit, item, slot, true);
}

/* After the item changed places: its effect is on where it works, off where it does not. */
static void G_ItemMoved(edict_t *unit, edict_t *item) {
    item_t const *rec = G_ItemState(item);
    if (rec->idle != G_ItemWorksAt(unit, item, (uint32_t)rec->inventory_slot)) return;
    if (rec->idle) G_ApplyItemStats(unit, item, true);
    else {
        G_ApplyItemStats(unit, item, false);
        G_ItemState(item)->idle = true;
    }
}

/* UnitDropItemSlot edits two slots of the same inventory without an item order or a drop event (#2020). An item that
 * goes on or off the body, or into the bag, gains or loses its effect on the way. */
bool G_MoveItemInInventory(edict_t *unit, edict_t *item, uint32_t slot) {
    item_t *record = G_ItemState(item);
    if (!record || record->carrier != unit || record->in_world || !G_ItemFitsPlace(unit, item, slot)) return false;
    uint32_t const source = (uint32_t)record->inventory_slot;
    if (!G_HoldsPlace(unit, source) || G_InventoryItem(unit, source) != item) return false;
    if (source == slot) return true;

    edict_t *other = G_InventoryItem(unit, slot);
    if (other) {
        item_t *other_record = G_ItemState(other);
        if (!other_record || other_record->carrier != unit || other_record->in_world ||
            other_record->inventory_slot != (int32_t)slot || !G_ItemFitsPlace(unit, other, source)) return false;
        other_record->inventory_slot = (int32_t)source;
    }
    unit->inventory->slots[source] = other;
    unit->inventory->slots[slot] = item;
    record->inventory_slot = (int32_t)slot;
    /* A rearrangement moves an item's acquisition place with it, including into an empty slot. */
    FOR_LOOP(i, MAX_INVENTORY) {
        uint8_t *entry = unit->inventory->pickup_order + i;
        if (*entry == source + 1) *entry = (uint8_t)(slot + 1);
        else if (*entry == slot + 1) *entry = (uint8_t)(source + 1);
        if (*entry > MAX_INVENTORY) *entry = 0;
    }
    if (source >= FIRST_WORN && slot < FIRST_WORN) G_RecordInventoryPickup(unit->inventory, slot);
    if (other && slot >= FIRST_WORN && source < FIRST_WORN) G_RecordInventoryPickup(unit->inventory, source);
    G_ItemMoved(unit, item);
    if (other) G_ItemMoved(unit, other);
    G_RefreshInventoryUI(unit);
    return true;
}

/* Transfer a carried item without manufacturing a world item. Native callers
 * may move an item regardless of player-issued drop permissions; order callers
 * validate those permissions before beginning an approach. The source and
 * recipient inventories change together only after every check succeeds. */
static bool G_TransferCarriedItemInternal(edict_t *recipient, edict_t *item, bool publish_drop) {
    item_t *rec = G_ItemState(item);
    edict_t *source;
    int32_t source_slot, target_slot;

    if (!rec || rec->in_world || rec->pending_use_removal ||
        !recipient || !recipient->inuse || recipient->targtype == TARG_ITEM ||
        G_GetDestructable(recipient) || recipient->client || M_IsDead(recipient) ||
        !G_UnitHasInventory(recipient))
        return false;
    source = rec->carrier;
    source_slot = rec->inventory_slot;
    if (!source || !source->inuse || source_slot < 0 || source_slot >= ITEM_PLACES ||
        G_InventoryItem(source, source_slot) != item) return false;
    if (source == recipient) return true;
    /* Ability-bound items (notably the filled Soul Gem) are never transferable
     * to a different carrier, even through a scripted UnitAddItem. Plain
     * ItemData.droppable=false remains bypassable by scripted natives. */
    if (G_ItemAbilitiesPreventDrop(source, item)) return false;
    edict_t *const absorbing = G_StackItem(recipient, item);
    if (absorbing) {
        if (publish_drop) {
            G_PublishEventWithSource(source, EVENT_PLAYER_UNIT_DROP_ITEM, item);
            G_PublishEventWithSource(source, EVENT_UNIT_DROP_ITEM, item);
        }
        G_PublishAbsorbed(recipient, item, absorbing);
        return true;
    }
    target_slot = G_FindFreeInventorySlot(recipient);
    if (target_slot < 0) return false;

    G_ApplyItemStats(source, item, false);
    source->inventory->slots[source_slot] = NULL;
    G_InitInventory(recipient);
    recipient->inventory->slots[target_slot] = item;
    G_RecordInventoryPickup(recipient->inventory, (uint32_t)target_slot);
    rec->carrier = recipient;
    rec->inventory_slot = target_slot;
    G_ApplyItemStats(recipient, item, true);
    G_RefreshInventoryUI(source);
    G_RefreshInventoryUI(recipient);
    if (publish_drop) {
        G_PublishEventWithSource(source, EVENT_PLAYER_UNIT_DROP_ITEM, item);
        G_PublishEventWithSource(source, EVENT_UNIT_DROP_ITEM, item);
    }
    G_PublishEventWithSource(recipient, EVENT_PLAYER_UNIT_PICKUP_ITEM, item);
    G_PublishEventWithSource(recipient, EVENT_UNIT_PICKUP_ITEM, item);
    return true;
}

bool G_TransferCarriedItem(edict_t *recipient, edict_t *item) {
    return G_TransferCarriedItemInternal(recipient, item, false);
}

static bool G_IsAbilitylessPowerup(edict_t const *item) {
    return G_IsItem(item) && G_IsAbilitylessPowerupType(item->class_id, item->data.ItemData);
}

/* Fix (#2988): 1.29.2 reports a power-up's pickup, its death and its drop, and no use (item-death.j), and one off the
 * ground plays its model's Death where it lay. Ours reported a use instead and took the item away at once. One bought
 * never lies there: `seen` is false. */
static void G_EndPowerup(edict_t *unit, edict_t *item, bool seen) {
    if (!seen) {
        item->s.renderfx |= RF_HIDDEN;
        item->svflags |= SVF_NOCLIENT;
    }
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_PICKUP_ITEM, item);
    G_PublishEventWithSource(unit, EVENT_UNIT_PICKUP_ITEM, item);
    G_EndItemLife(item, unit);
    G_RetainConsumedItemForUseEvent(item);
}

static void G_CompletePowerupUse(edict_t *unit, edict_t *item, bool seen) {
    /* Power-up effects can change Hero attributes without changing an
     * inventory slot or a charge count. Dirty the status panel after a rune
     * or tome pickup independently of the inventory refresh. */
    G_InvalidateUnitInfoPanel(unit);
    /* The used-up power-up keeps its authored charge: 1.29.2 reads GetItemCharges 1 for every tome after the pickup.
     * Ours set it to 0 here, so pickup triggers read 0 (#1759). */
    G_EndPowerup(unit, item, seen);
}

/* Shop purchases reuse item pickup/powerup handling without queuing world ItemGet (PickUpItem.wav):
 * retail 1.29.2 plays PickUpItem.wav on ground pickups only, while shop purchases play InterfaceClick
 * on the UI click plus any powerup Effectsound (#2792). */
bool G_PickupItemEx(edict_t *unit, edict_t *item, bool play_pickup_sound) {
    abilityitem_t powerup = S_ItemPowerup(unit, item);
    int32_t slot;
    bool added;

    if (powerup.ability && G_CanPickupItem(unit, item)) {
        abilityCall_t call = MAKE(abilityCall_t, .item = &powerup, .source_item = item, .source_item_spawn_time = item->spawn_time);
        bool const used = S_AbilityMessage(unit, A_ITEM_USE, &call);
        /* Resurrection is a validated use: with no legal corpse, WC3 reports
         * failure and leaves the powerup in the world. Other supported runes
         * keep their consume-on-touch behavior even when no target qualifies. */
        if (!used && (powerup.ability->proc == CAbilityItemResurrection ||
                      powerup.ability->proc == CAbilityItemRebirth)) return false;
        /* 1.29.2 plays the powerup ability's Effectsound (ReceiveGold, PowerupSound) at the pickup; it went
         * through the cast path only, which a powerup never takes, so pickups were silent (#756). */
        if (used) G_CastEffectSound(unit, powerup.code, &MAKE(spellTarget_t, .type = SPELL_TARGET_NONE));
        if (play_pickup_sound) G_QueueOwnerSoundAlias(unit, "ItemGet");
        G_CompletePowerupUse(unit, item, play_pickup_sound);
        return true;
    }
    if (G_CanConsumePickupPowerup(unit, item) &&
        G_IsAbilitylessPowerup(item) && G_CanPickupItem(unit, item)) {
        G_InvalidateUnitInfoPanel(unit);
        if (play_pickup_sound) G_QueueOwnerSoundAlias(unit, "ItemGet");
        /* A quest powerup is consumed just once even without an ability.
         * Retain its live handle for pickup-trigger callbacks. */
        G_GetItem(item)->charges = 0;
        G_EndPowerup(unit, item, play_pickup_sound);
        return true;
    }
    edict_t *const absorbing = G_CanPickupItem(unit, item) || G_ItemIsDead(item) ? G_StackItem(unit, item) : NULL;
    if (absorbing) {
        if (play_pickup_sound) G_QueueOwnerSoundAlias(unit, "ItemGet");
        G_PlayerScoreItemGained(unit);
        G_PublishAbsorbed(unit, item, absorbing);
        return true;
    }
    slot = G_FindFreeInventorySlot(unit);
    if (slot < 0) return false;
    added = G_AddItemToSlot(unit, item, (uint32_t)slot);
    if (added && play_pickup_sound) G_QueueOwnerSoundAlias(unit, "ItemGet");
    return added;
}

bool G_PickupItem(edict_t *unit, edict_t *item) { return G_PickupItemEx(unit, item, true); }

static void G_StopPickupOrder(edict_t *unit) {
    unit->goalentity = NULL;
    unit->orders->item_pickup_scripted = false;
    if (unit->stand) {
        unit->stand(unit);
    } else {
        unit_stand(unit);
    }
}

static void G_PickupItemThink(edict_t *unit) {
    edict_t *item = unit->goalentity;
    float distance;
    float move_distance;

    /* Tech or an ability override may revoke player pickup permission while
     * the carrier is walking. Recheck at execution, not just at order issue. */
    if (!G_InventoryCanGetItems(unit) || !G_CanPickupItem(unit, item)) {
        G_StopPickupOrder(unit);
        return;
    }
    if (G_FindFreeInventorySlot(unit) < 0 && !G_ItemStackFor(unit, item) && !G_CanConsumePickupPowerup(unit, item)) {
        if (!unit->orders->item_pickup_scripted) G_ShowInventoryFull(unit);
        G_StopPickupOrder(unit);
        return;
    }

    distance = M_DistanceToGoal(unit);
    if (distance <= G_ItemReach(ITEM_REACH_PICKUP)) {
        if (!G_PickupItem(unit, item) && G_FindFreeInventorySlot(unit) < 0 &&
            !G_CanConsumePickupPowerup(unit, item)) {
            if (!unit->orders->item_pickup_scripted) G_ShowInventoryFull(unit);
        }
        G_StopPickupOrder(unit);
        return;
    }

    move_distance = unit_movedistance(unit);
    if (move_is_blocked(unit, distance, move_distance)) {
        G_StopPickupOrder(unit);
        return;
    }
    unit_changeangle(unit);
    unit_moveindirection(unit);
}

static umove_t item_move_pickup = { "walk", G_PickupItemThink, NULL, CAbilityInventory, .travel = true };

bool G_OrderPickupItem(edict_t *unit, edict_t *item) {
    if (!G_InventoryCanGetItems(unit) || !G_CanPickupItem(unit, item) ||
        (unit->aiflags & AI_IMMOBILE)) {
        return false;
    }
    if (G_FindFreeInventorySlot(unit) < 0 && !G_ItemStackFor(unit, item) && !G_CanConsumePickupPowerup(unit, item)) {
        G_ShowInventoryFull(unit);
        return false;
    }
    if (!G_CutChannelForOrder(unit)) return false; /* #3278 */

    unit->goalentity = item;
    move_reset_progress(unit);
    unit_setmove(unit, &item_move_pickup);
    unit->orders->item_pickup_scripted = G_ScriptOrderActive();
    return true;
}

static bool G_DropItemAtInternal(edict_t *unit, uint32_t slot, vec2_t const *position, bool play_sound) {
    edict_t *item;
    item_t *rec;

    if (!unit || !position || !G_HoldsPlace(unit, slot)) {
        return false;
    }
    item = G_InventoryItem(unit, slot);
    rec = G_GetItem(item);
    if (!G_IsItem(item) || rec->carrier != unit || rec->inventory_slot != (int32_t)slot ||
        rec->in_world) {
        return false;
    }
    G_ApplyItemStats(unit, item, false);
    unit->inventory->slots[slot] = NULL;
    rec->carrier = NULL;
    rec->inventory_slot = -1;
    rec->in_world = true;
    item->s.renderfx &= ~RF_HIDDEN;
    item->svflags &= ~SVF_NOCLIENT;
    /* Fix (#3251): the unit search ran for the item, which left closed ground as well; 1.29.2's drops stay there. */
    G_LayItem(item, position);
    G_RefreshInventoryUI(unit);
    if (play_sound) G_QueueOwnerSoundAlias(unit, "ItemDrop");
    return true;
}

bool G_DropItemAt(edict_t *unit, uint32_t slot, vec2_t const *position) {
    edict_t *item;

    if (!unit || !G_HoldsPlace(unit, slot)) return false;
    item = G_InventoryItem(unit, slot);
    if (!G_ItemDroppable(item) || G_ItemAbilitiesPreventDrop(unit, item)) return false;
    return G_DropItemAtInternal(unit, slot, position, true);
}

bool G_DropItemAtScripted(edict_t *unit, uint32_t slot, vec2_t const *position) {
    if (unit && G_HoldsPlace(unit, slot) &&
        G_ItemAbilitiesPreventDrop(unit, G_InventoryItem(unit, slot))) return false;
    return G_DropItemAtInternal(unit, slot, position, true);
}

bool G_DropItem(edict_t *unit, uint32_t slot) {
    if (!unit) {
        return false;
    }
    return G_DropItemAt(unit, slot, &unit->s.origin2);
}

/* What the dying drop lies where they themselves would find room: 1.29.2 put the item of a Paladin killed on closed
 * ground or a tower at the first spot three cells wide, not at the first open cell as his drop (item-ground2.j). */
void G_DropInventoryOnDeath(edict_t *unit) {
    bool default_drop;
    vec2_t at;

    if (!unit) return;
    G_FindUnitUnstuckPosition(unit, &unit->s.origin2, &at);
    default_drop = G_InventoryDropsItemsOnDeath(unit);
    FOR_LOOP(slot, ITEM_PLACES) {
        edict_t *item = G_InventoryItem(unit, slot);
        item_t *rec = G_ItemState(item);
        if (!rec || G_ItemAbilitiesPreventDrop(unit, item)) continue;
        if (rec->drop_on_death_set ? rec->drop_on_death : default_drop)
            G_DropItemAtInternal(unit, slot, &at, false);
    }
}

bool G_DetachItemAtScripted(edict_t *unit, uint32_t slot) {
    edict_t *item;
    item_t *rec;

    if (!unit || !G_HoldsPlace(unit, slot)) return false;
    item = G_InventoryItem(unit, slot);
    rec = G_ItemState(item);
    if (!rec || rec->carrier != unit || rec->inventory_slot != (int32_t)slot ||
        rec->in_world) return false;
    G_ApplyItemStats(unit, item, false);
    unit->inventory->slots[slot] = NULL;
    rec->inventory_slot = -1;
    G_RefreshInventoryUI(unit);
    return true;
}

bool G_ReattachItemAtScripted(edict_t *unit, edict_t *item, uint32_t slot) {
    item_t *rec = G_ItemState(item);
    if (!unit || !G_HoldsPlace(unit, slot) || G_InventoryItem(unit, slot) ||
        !rec || rec->carrier != unit || rec->inventory_slot != -1 ||
        rec->in_world || rec->pending_use_removal) return false;
    rec->inventory_slot = (int32_t)slot;
    G_InitInventory(unit);
    unit->inventory->slots[slot] = item;
    G_ApplyItemStats(unit, item, true);
    G_RefreshInventoryUI(unit);
    G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_PICKUP_ITEM, item);
    G_PublishEventWithSource(unit, EVENT_UNIT_PICKUP_ITEM, item);
    return true;
}

static void G_StopDropItemOrder(edict_t *unit) {
    if (!unit) return;
    unit->goalentity = NULL;
    if (unit->orders) unit->orders->item_drop = NULL;
    if (unit->stand) unit->stand(unit);
    else unit_stand(unit);
}

static void G_DropItemThink(edict_t *unit) {
    edict_t *item = unit && unit->orders ? unit->orders->item_drop : NULL;
    edict_t *destination = unit ? unit->goalentity : NULL;
    item_t *rec = G_ItemState(item);
    float distance;
    float move_distance;
    int32_t slot;

    if (!unit || !destination || !rec || rec->carrier != unit || rec->in_world) {
        G_StopDropItemOrder(unit);
        return;
    }
    slot = rec->inventory_slot;
    if (slot < 0 || slot >= ITEM_PLACES || G_InventoryItem(unit, slot) != item) {
        G_StopDropItemOrder(unit);
        return;
    }

    distance = M_DistanceToGoal(unit);
    /* Retail releases the item from DropItemRange (100), not from the 150 of a pickup or a handoff. */
    if (distance <= G_ItemReach(ITEM_REACH_DROP)) {
        vec2_t const position = destination->s.origin2;
        /* #2020: the ground drop silently skipped both callbacks. Retail still reports dropitem in each. */
        uint32_t const serial = unit->serial;
        if (G_DropItemAt(unit, (uint32_t)slot, &position)) {
            G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_DROP_ITEM, item);
            G_PublishEventWithSource(unit, EVENT_UNIT_DROP_ITEM, item);
            G_RunEventsNow();
            /* A trigger may have replaced this order. Leave its new destination alone. */
            if (!unit->inuse || unit->serial != serial || unit->goalentity != destination ||
                !unit->orders || unit->orders->item_drop != item) return;
        }
        G_StopDropItemOrder(unit);
        return;
    }

    move_distance = unit_movedistance(unit);
    if (move_is_blocked(unit, distance, move_distance)) {
        G_StopDropItemOrder(unit);
        return;
    }
    unit_changeangle(unit);
    unit_moveindirection(unit);
}

static umove_t item_move_drop = {
    .animation = "walk", .think = G_DropItemThink, .endfunc = NULL, .proc = CAbilityInventory, .travel = true
};

/* Use the authored GiveItemRange for unit-target handoff (separate from
 * DropItemRange). The two collision radii are included in unit reach. */
static float G_GiveItemReach(edict_t const *source, edict_t const *recipient) {
    return G_ItemReach(ITEM_REACH_GIVE) + MAX(0.0f, source->collision) + MAX(0.0f, recipient->collision);
}

/* A sale's walk ends at a handoff's reach, measured to the shop's authored collision (ucol): 1.29.2 sold at 226 to 231
 * from a Goblin Merchant's centre, GiveItemRange 150 plus a Paladin's 32 and the merchant's 50 (drop-item-pawn.j,
 * #1715). A building's edict collision is its pathing core (g_monster.c), which put the reach at about 300. */
static float G_PawnWalkReach(edict_t const *source, edict_t const *shop) {
    float const ucol = G_UnitRowsCollision(shop->data.UnitBalance, shop->data.UnitData);
    return G_ItemReach(ITEM_REACH_GIVE) + MAX(0.0f, source->collision) + MAX(0.0f, ucol);
}

static bool G_CanGiveItemTarget(edict_t *source, edict_t *item, edict_t *recipient) {
    item_t *rec = G_ItemState(item);
    int32_t slot;
    if (!source || !G_UnitIsWorldActive(source) || M_IsDead(source) ||
        !G_UnitIsWorldActive(recipient) || M_IsDead(recipient) ||
        recipient == source || (recipient->s.renderfx & RF_HIDDEN) ||
        G_IsDeferredFree(recipient) || recipient->targtype == TARG_ITEM ||
        G_GetDestructable(recipient) || recipient->client || !G_UnitHasInventory(recipient) ||
        !G_PlayerTreatsPlayerAsAlly(source->s.player, recipient->s.player) ||
        !G_InventoryCanDropItems(source) || !rec || rec->in_world ||
        rec->carrier != source || !G_ItemDroppable(item) ||
        G_ItemAbilitiesPreventDrop(source, item)) return false;
    slot = rec->inventory_slot;
    return slot >= 0 && slot < ITEM_PLACES && G_InventoryItem(source, slot) == item;
}

static void G_GiveItemThink(edict_t *source) {
    edict_t *item = source && source->orders ? source->orders->item_drop : NULL;
    edict_t *recipient = source ? source->goalentity : NULL;
    float distance, move_distance;

    if (!G_CanGiveItemTarget(source, item, recipient)) {
        G_StopDropItemOrder(source);
        return;
    }
    distance = M_DistanceToGoal(source);
    if (distance <= G_GiveItemReach(source, recipient)) {
        if (!G_TransferCarriedItemInternal(recipient, item, true)) {
            /* Warcraft drops an unaccepted item at the recipient's feet. A
             * full inventory is not grounds for deleting the carried item. */
            vec2_t const position = recipient->s.origin2;
            if (G_DropItemAt(source, (uint32_t)G_GetItem(item)->inventory_slot, &position)) {
                G_PublishEventWithSource(source, EVENT_PLAYER_UNIT_DROP_ITEM, item);
                G_PublishEventWithSource(source, EVENT_UNIT_DROP_ITEM, item);
            }
        } else {
            G_QueueOwnerSoundAlias(source, "ItemDrop");
        }
        G_StopDropItemOrder(source);
        return;
    }
    move_distance = unit_movedistance(source);
    if (move_is_blocked(source, distance, move_distance)) {
        G_StopDropItemOrder(source);
        return;
    }
    unit_changeangle(source);
    unit_moveindirection(source);
}

static umove_t item_move_give = {
    .animation = "walk", .think = G_GiveItemThink, .endfunc = NULL, .proc = CAbilityInventory, .travel = true
};

bool G_OrderGiveItemTarget(edict_t *source, edict_t *item, edict_t *recipient) {
    if (!G_CanGiveItemTarget(source, item, recipient))
        return false;
    /* #3278: before the new goal, which an ENDCAST trigger's own order would change. A building cuts nothing. */
    if (!(source->aiflags & AI_IMMOBILE) && !G_CutChannelForOrder(source)) return false;
    source->goalentity = recipient;
    if (source->aiflags & AI_IMMOBILE) {
        /* Buildings such as Rexxar's Stash cannot approach a Hero. Permit a
         * direct handoff when the recipient is already within GiveItemRange. */
        if (M_DistanceToGoal(source) > G_GiveItemReach(source, recipient)) {
            source->goalentity = NULL;
            return false;
        }
        source->orders->item_drop = item;
        G_GiveItemThink(source);
        return true;
    }
    move_reset_progress(source);
    unit_setmove(source, &item_move_give);
    /* unit_setmove clears a pending item_drop when replacing an old order. */
    source->orders->item_drop = item;
    unit_setanimation(source, "stand");
    return true;
}

/* Whether `source` may still sell `item` to `shop`, wherever it stands; fills the sale for its owner's client. */
static bool G_PawnOrderValid(edict_t *source, edict_t *item, edict_t *shop, shopPawnItemParams_t *sale) {
    if (!source || !shop || !G_UnitIsWorldActive(source) || M_IsDead(source) || !G_UnitIsWorldActive(shop) ||
        M_IsDead(shop) || !G_InventoryCanDropItems(source)) return false;
    *sale = MAKE(shopPawnItemParams_t, .clent = G_GetPlayerEntityByNumber(source->s.player), .shop = shop, .carrier = source, .item = item);
    return G_ShopCanPawnItem(sale);
}

static umove_t item_move_pawn;

#define PAWN_FACE_ANGLE 0.2f // radians; the merchant sold at 11.37 degrees and waited at 11.49 (#2248)

/* An in-range carrier turns in place. A fixed inventory building cannot turn. */
static float G_PawnTurnOffset(edict_t const *source) {
    if (!unit_canface(source) || source->unitinfo.TurnSpeed <= 0) return 0;
    vec2_t const dir = Vector2_sub(&source->goalentity->s.origin2, &source->s.origin2);
    return Vector2_len(&dir) <= 0.001f ? 0 : acosf(cosf(atan2f(dir.y, dir.x) - source->facing));
}

bool G_PawnItemOrderActive(edict_t const *carrier) {
    return carrier && carrier->currentmove == &item_move_pawn && carrier->orders && carrier->orders->item_drop;
}

/* Ground drops, sales and gives all read as dropitem. Fix (#3000): a give read 0 on its way, where 1.29.2's Paladin
 * walking to another one reads 852001 (drop-item-point.j, hit-on-errand.j). */
bool G_DropItemOrderActive(edict_t const *carrier) {
    return G_PawnItemOrderActive(carrier) || (carrier && carrier->orders && carrier->orders->item_drop &&
        (carrier->currentmove == &item_move_drop || carrier->currentmove == &item_move_give ||
         (carrier->aiflags & AI_IMMOBILE)));
}

static bool G_FinishPawnItemOrder(shopPawnItemParams_t *sale) {
    edict_t *carrier = sale->carrier;
    uint32_t const carrier_serial = carrier->serial, item_serial = sale->item->serial;
    bool const sold = G_ShopPawnItem(sale);
    /* A callback may start another sale or issue a different order. Only retire this sale's move. */
    if (carrier->serial == carrier_serial && G_PawnItemOrderActive(carrier) &&
        carrier->orders->item_drop == sale->item && sale->item->serial == item_serial &&
        carrier->goalentity == sale->shop)
        G_StopDropItemOrder(carrier);
    return sold;
}

/* The approach of a sale: walk to the shop as a give walks to its recipient, and sell on entering its reach.
 * The sale is decided here, on arrival, so an item or a shop that changed on the way is refused. Fix (#1715): the
 * reach is the handoff's (G_PawnWalkReach): 1.29.2 walked a Paladin in from 306, inside PawnItemRange, and sold at 226
 * to 231 from a Goblin Merchant's centre on the ordinary approaches (drop-item-pawn.j). */
static void G_PawnItemThink(edict_t *source) {
    edict_t *item = source->orders ? source->orders->item_drop : NULL;
    shopPawnItemParams_t sale;

    if (!G_PawnOrderValid(source, item, source->goalentity, &sale)) {
        G_StopDropItemOrder(source);
        return;
    }
    float const distance = M_DistanceToGoal(source);
    float const reach = G_PawnWalkReach(source, sale.shop);
    /* A carrier already pressed against the shop waits for movement to report contact. */
    bool const contact = distance > reach && G_FootprintTouches(sale.shop, &source->s.origin2, source->collision);
    if (contact && !move_turn_count(source->movement->leg_started)) return;
    if (distance > reach && !contact) {
        if (move_is_blocked(source, distance, unit_movedistance(source))) {
            G_StopDropItemOrder(source);
            return;
        }
        S_MoveToPawnRange(source, reach);
        /* In the south approach the carrier entered reach a tick before it sold (#2259). */
        if (M_DistanceToGoal(source) > reach && !G_FootprintTouches(sale.shop, &source->s.origin2, source->collision))
            return;
    } else {
        /* #2248: the first update after turning into the window pays. A 90 degree turn at 1.00
         * finishes on the third update and pays on the fourth (1.11), outside the first tick. */
        float const off = G_PawnTurnOffset(source);
        if (off > PAWN_FACE_ANGLE) {
            uint32_t const from = source->movement->leg_started;
            unit_facefrom(source, from);
            if (unit_turn_lag(source, off, PAWN_FACE_ANGLE, from) < 0) return;
        }
    }
    G_FinishPawnItemOrder(&sale);
}

static umove_t item_move_pawn = {
    .animation = "walk", .think = G_PawnItemThink, .endfunc = NULL, .proc = CAbilityInventory, .travel = true
};

/* Sells a carried item to a shop: at once when aligned within handoff reach and otherwise by turning or walking
 * (G_PawnItemThink). The order used to fail from outside the range, which retail answers by sending the Hero over. */
bool G_OrderPawnItem(edict_t *source, edict_t *item, edict_t *shop) {
    shopPawnItemParams_t sale;

    if (!G_PawnOrderValid(source, item, shop, &sale)) return false;
    bool const in_reach = Vector2_distance(&source->s.origin2, &shop->s.origin2) <= G_PawnWalkReach(source, shop);
    if (!in_reach && (source->aiflags & AI_IMMOBILE)) return false;
    if (!G_CutChannelForOrder(source)) return false; /* #3278 */
    source->goalentity = shop;
    move_reset_progress(source);
    unit_setmove(source, &item_move_pawn);
    /* unit_setmove clears a pending item_drop when replacing an old order. */
    source->orders->item_drop = item;
    if (in_reach && G_PawnTurnOffset(source) <= PAWN_FACE_ANGLE) return G_FinishPawnItemOrder(&sale);
    unit_setanimation(source, "stand");
    return true;
}

bool G_OrderDropItemAt(edict_t *unit, edict_t *item, vec2_t const *position) {
    item_t *rec = G_GetItem(item);
    if (!unit || !item || !position || !G_InventoryCanDropItems(unit) ||
        !G_ItemDroppable(item) || G_ItemAbilitiesPreventDrop(unit, item) ||
        !G_IsItem(item) || rec->carrier != unit || rec->in_world ||
        rec->inventory_slot < 0 || rec->inventory_slot >= ITEM_PLACES ||
        G_InventoryItem(unit, rec->inventory_slot) != item) {
        return false;
    }

    /* A carrier that cannot walk drops at once within reach (1.29.2's Guard Tower with an inventory, 90 away). */
    if ((unit->aiflags & AI_IMMOBILE) &&
        Vector2_distance(&unit->s.origin2, position) > G_ItemReach(ITEM_REACH_DROP)) return false;
    if (!G_CutChannelForOrder(unit)) return false; /* #3278 */
    unit->goalentity = Waypoint_add(position);
    if (!unit->goalentity) return false;
    if (unit->aiflags & AI_IMMOBILE) {
        unit->orders->item_drop = item;
        G_DropItemThink(unit);
        return true;
    }
    move_reset_progress(unit);
    unit_setmove(unit, &item_move_drop);
    unit->orders->item_drop = item;
    unit_setanimation(unit, "stand");
    return true;
}

void G_RemoveItem(edict_t *item) {
    item_t *rec = G_GetItem(item);
    edict_t *carrier;
    int32_t slot;

    if (!item || !item->inuse) {
        return;
    }
    carrier = rec->carrier;
    slot = rec->inventory_slot;
    if (carrier && carrier->inuse) {
        if (slot < 0 || slot >= ITEM_PLACES || G_InventoryItem(carrier, slot) != item) {
            slot = -1;
            FOR_LOOP(i, ITEM_PLACES) {
                if (G_InventoryItem(carrier, i) == item) {
                    slot = (int32_t)i;
                    break;
                }
            }
        }
        if (slot >= 0) {
            G_ApplyItemStats(carrier, item, false);
            carrier->inventory->slots[slot] = NULL;
        }
        G_RefreshInventoryUI(carrier);
    }
    rec->carrier = NULL;
    rec->inventory_slot = -1;
    rec->in_world = false;
    G_FreeEdict(item);
}

/* RemoveUnit's carrier reports the drop of every item it goes with, and none of their deaths, when it is taken at the
 * frame's end (1.29.2, item-death.j). False once the bag is empty. */
bool G_RemoveInventoryNow(edict_t *unit) {
    bool held = false;
    FOR_LOOP(slot, ITEM_PLACES) {
        edict_t *item = G_InventoryItem(unit, slot);
        item_t const *rec = G_ItemState(item);
        if (!rec || rec->carrier != unit) continue;
        G_PublishEventWithSource(unit, EVENT_PLAYER_UNIT_DROP_ITEM, item);
        G_PublishEventWithSource(unit, EVENT_UNIT_DROP_ITEM, item);
        held = true;
    }
    if (!held) return false;
    G_RunEventsNow();
    FOR_LOOP(slot, ITEM_PLACES) {
        edict_t *item = G_InventoryItem(unit, slot);
        item_t const *rec = G_ItemState(item);
        if (rec && rec->carrier == unit) G_RemoveItem(item);
    }
    return true;
}

/* RemoveUnit is not a death drop: inventory objects carried by the retired
 * unit are disposed of, not spawned into the world or orphaned. Run after
 * A_UNIT_REMOVE so ability-owned releases (e.g. Soul Trap) happen first.
 *
 * A script may temporarily detach an item from its slot while keeping the
 * carrier pointer (A_ITEM_SCRIPT_REMOVE). Also, consumed items can retain a
 * pending-use carrier pointer while an event action reads their JASS handle.
 * Scan only inventory-capable owners; ordinary unit and effect removal must
 * not turn into an O(num_edicts) operation on every frame. */
void G_ReleaseInventoryOnUnitRemoval(edict_t *unit) {
    bool inventory_owner;

    if (!unit || !unit->inuse || unit->targtype == TARG_ITEM) return;
    inventory_owner = G_InventoryCapacity(unit) > 0;
    FOR_LOOP(slot, ITEM_PLACES) {
        edict_t *item = G_InventoryItem(unit, slot);
        if (!item) continue;
        inventory_owner = true;
        item_t const *rec = G_ItemState(item);
        if (rec && rec->carrier == unit)
            G_RemoveItem(item);
        else
            unit->inventory->slots[slot] = NULL;
    }
    if (!inventory_owner) return;
    /* Detached items have carrier==unit but are not present in any slot.
     * Pending-use items keep their own handle until queued events complete;
     * clear only the obsolete carrier link in that case. */
    FOR_LOOP(i, globals.num_edicts) {
        edict_t *item = globals.edicts + i;
        item_t *rec = item->inuse && item->targtype == TARG_ITEM ? G_GetItem(item) : NULL;
        if (!rec) continue;
        if (rec->carrier == unit) G_RemoveItem(item);
        else if (rec->pending_use_carrier == unit) {
            rec->pending_use_carrier = NULL;
            rec->pending_use_carrier_spawn_time = 0;
        }
    }
}

/* The HUD caller may share-control a unit owned by another player.
 * Preserve that actual command client for item targeting and feedback while
 * retaining G_UseItem as the owner-context/script-compatible wrapper. */
bool G_UseItemWithController(edict_t *unit, uint32_t slot, edict_t *controller) {
    edict_t *item;
    edict_t *clent;
    cstring_t abilities;

    if (!unit || !G_InventoryCanUseItems(unit) || S_SpellOrdersLocked(unit) || /* UnitUseItem is refused (#3342) */
        slot >= G_InventoryCapacity(unit) || unit->s.player >= MAX_PLAYERS) {
        return false;
    }
    item = G_InventoryItem(unit, slot);
    if (!item) {
        return false;
    }

    clent = controller ? controller : G_GetPlayerEntityByNumber(unit->s.player);
    if (!clent || !clent->client || !G_UnitCanControl(clent->client, unit)) return false;
    abilities = G_ItemAbilityList(item);
    if (!abilities) return false;

    PARSE_LIST(abilities, ability_name, parse_segment) {
        ability_t const *ability = FindAbilityForCommand(ability_name);
        abilityitem_t ability_item = MAKE(abilityitem_t, .code = FS_SLKKey(ability_name), .ability = ability);
        abilityCall_t call = MAKE(abilityCall_t, .item = &ability_item, .entity = clent);

        if (!ability) continue;
        if (G_ItemUseIsInstant(ability, ability_item.code)) {
            uint32_t const cooldown_code = G_ItemCooldownCode(item, ability_item.code);
            if (cooldown_code && !S_SpellCooldownReady(unit, cooldown_code)) {
                G_ShowCommandErrorKey(clent, "Cooldown", NULL);
                return false;
            }
            /* A tome's procedure answers A_ITEM_USE alone. The order is accepted even when a listener replaces it
             * before anything is spent (#2535). */
            if ((ability->flags & AB_SPELL) && !S_AbilityMessage(unit, A_VALIDATE, &call)) return false;
            return G_UseItemNow(unit, slot, &call);
        } else if (S_AbilityHasCommand(ability)) {
            /* Fix (#3302): a potion drunk at once wrote its code too, and the spell that waited for its target went out
             * under it: the click after Storm Bolt and a potion threw no bolt. */
            clent->client->menu.ability_code = ability_item.code;
            clent->client->menu.ability_item = item;
            clent->client->menu.ability_item_spawn_time = item->spawn_time;
            S_AbilityCommand(clent, ability);
            if (!clent->client->menu.on_entity_selected && !clent->client->menu.on_location_selected) {
                clent->client->menu.ability_item = NULL;
                clent->client->menu.ability_item_spawn_time = 0;
            }
            return false;
        }
    }
    return false;
}

void G_UseItem(edict_t *unit, uint32_t slot) {
    G_UseItemWithController(unit, slot, NULL);
}

/* A held-item command refers to an inventory instance, never a recycled edict. */
edict_t *G_GetDraggedItem(gameClient_t *client) {
    edict_t *item = client ? client->menu.dragged_item : NULL;
    item_t *rec = G_ItemState(item);
    edict_t *carrier = rec ? rec->carrier : NULL;
    if (!item || !carrier || item->spawn_time != client->menu.dragged_item_spawn_time ||
        !G_UnitCanControl(client, carrier) || !G_InventoryCanDropItems(carrier) || rec->in_world ||
        rec->inventory_slot < 0 || !G_HoldsPlace(carrier, (uint32_t)rec->inventory_slot) ||
        G_InventoryItem(carrier, rec->inventory_slot) != item) return NULL;
    return item;
}

void G_UpdateItemDrag(gameClient_t *client) {
    if (client && client->menu.dragged_item && !G_GetDraggedItem(client))
        G_CancelTargetMode(G_GetPlayerEntityByNumber(client->ps.number));
}
