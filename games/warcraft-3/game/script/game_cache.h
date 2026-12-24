#ifndef WC3_GAME_CACHE_H
#define WC3_GAME_CACHE_H

#include "g_local.h"

#define MAX_GAMECACHE_ENTRIES 4096 // mission/key slots of a cache; Forsaken Kingdom's party takes some 3,100
#define GAMECACHE_ABILITIES 5 // slots; a stored unit's ability levels in the sidecar file, a Hero's skills first

/* Campaign game-cache value tag distinguishing scalars, strings and stored unit snapshots. */
typedef enum {
    GAMECACHE_INTEGER = 1,
    GAMECACHE_REAL,
    GAMECACHE_BOOLEAN,
    GAMECACHE_UNIT,
    GAMECACHE_STRING,
} gameCacheValueType_t;

/* Inventory entry captured with a campaign-persistent Hero/unit snapshot. */
typedef struct {
    uint32_t item_id;
    uint32_t charges;
} gameCacheItem_t;

/* Serializable unit progression snapshot used by campaign StoreUnit/RestoreUnit. */
typedef struct {
    uint32_t class_id;
    doodadHero_t hero;
    heroability_t abilities[GAMECACHE_ABILITIES];
    edictStat_t health;
    edictStat_t mana;
    uint32_t unit_color;
    uint32_t inv_size; /* inventory_t.size: OwwSetUnitInventorySize's slots, 0 = the inventory ability's (#2214) */
    gameCacheItem_t inventory[ITEM_PLACES]; /* every slot, as inventory_t keeps them (#2214) */
    uint8_t talent_points, talents[MAX_TALENT_TIERS]; /* inventory_t's */
} gameCacheUnit_t;

/* Mission/key/value entry retained in the campaign game-cache registry. */
typedef struct {
    UINAME mission;
    UINAME key;
    gameCacheValueType_t type;
    union {
        int32_t integer;
        float real;
        bool boolean;
        char string[MAX_GAMECACHE_STRING];
        gameCacheUnit_t unit;
    } value;
} gameCacheEntry_t;

/* Named campaign cache owning entries and disk persistence identity. */
typedef struct game_cache_s {
    PATHSTR campaign;
    uint32_t num_entries;
    bool dirty;
    bool retired; /* whole flush retires this handle, not the named sidecar */
    gameCacheEntry_t entries[MAX_GAMECACHE_ENTRIES];
} gameCache_t;

void G_GameCacheInit(gameCache_t *cache, cstring_t campaign);
bool G_GameCacheSave(gameCache_t *cache);
void G_GameCacheFlush(gameCache_t *cache);
void G_GameCacheFlushMission(gameCache_t *cache, cstring_t mission);
void G_GameCacheFlushEntry(gameCache_t *cache, cstring_t mission, cstring_t key, gameCacheValueType_t type);
bool G_GameCacheStoreInteger(gameCache_t *cache, cstring_t mission, cstring_t key, int32_t value);
bool G_GameCacheStoreReal(gameCache_t *cache, cstring_t mission, cstring_t key, float value);
bool G_GameCacheStoreBoolean(gameCache_t *cache, cstring_t mission, cstring_t key, bool value);
bool G_GameCacheStoreString(gameCache_t *cache, cstring_t mission, cstring_t key, cstring_t value);
bool G_GameCacheStoreUnit(gameCache_t *cache, cstring_t mission, cstring_t key, edict_t const *unit);
bool G_GameCacheHave(gameCache_t const *cache, cstring_t mission, cstring_t key, gameCacheValueType_t type);
int32_t G_GameCacheGetInteger(gameCache_t const *cache, cstring_t mission, cstring_t key);
float G_GameCacheGetReal(gameCache_t const *cache, cstring_t mission, cstring_t key);
bool G_GameCacheGetBoolean(gameCache_t const *cache, cstring_t mission, cstring_t key);
cstring_t G_GameCacheGetString(gameCache_t const *cache, cstring_t mission, cstring_t key);
edict_t *G_GameCacheRestoreUnit(gameCache_t const *cache, cstring_t mission, cstring_t key,
                              uint32_t player, vec2_t const *location, float facing);

#endif
