#ifndef UNITS_HERO_REVIVAL_H
#define UNITS_HERO_REVIVAL_H

#include "core/component.h"
#include "server/game.h"

/* Persistent Hero death/revival queue state; awaiting revival differs from queued revival.
 * It lives on the Hero edict; queue_next links the Hero into a producer's production chain
 * without borrowing hero->build, which may have independent gameplay use. */
typedef struct {
    component_t component;
    bool awaiting;
    bool reviving;
    edict_t *producer;
    edict_t *queue_next;
    uint32_t player;
    int32_t gold, lumber;
    float progress;
} revival_t;

/* How a dead Hero comes back: queued at an Altar, priced and restored by Misc's Revive* keys, or bought at once at a
 * Tavern (Aawa), by its Awaken* keys. Owned by Train's revival helper (s_train.c); read by G_ReviveHeroAs, the
 * Hero's command button (hud_unit.c) and Awaken (s_awaken.c). Indexes their key tables. */
typedef enum { HERO_RETURN_REVIVE, HERO_RETURN_AWAKEN, HERO_RETURN_COUNT } heroReturn_t;

/* HeroReviveValues' answer: what the return charges, and the seconds an Altar's queue takes (0 at a Tavern). */
typedef struct {
    uint32_t gold, lumber;
    float seconds;
} heroCost_t;

/* A dead Hero's place among its player's on the cards of Altars and Taverns (revive_slots.c). */
#define REVIVE_SLOTS 32 // Heroes of one player dead at once; the card shows 12, a map's player owns a few more
void G_ResetReviveSlots(void); // a new map
void G_TakeReviveSlot(edict_t *hero);
uint32_t G_GetReviveSlots(uint32_t player, edict_t *heroes[REVIVE_SLOTS]);

/* Transient set of Heroes queued in the same frame. Only progress persists between frames. */
typedef struct {
    uint32_t time;
    uint32_t heroes[(MAX_GAME_ENTITIES + 31) / 32];
} revivalStarts_t;

/* Multiple Altars may start revivals during one timer callback. Expire the whole set on the next order frame. */
static inline void revival_started(revivalStarts_t *starts, uint32_t time, uint32_t id) {
    if (starts->time != time) *starts = (revivalStarts_t){ .time = time };
    starts->heroes[id / 32] |= 1u << (id % 32);
}

static inline bool revival_just_started(revivalStarts_t const *starts, uint32_t time, uint32_t id) {
    return starts->time == time && (starts->heroes[id / 32] & (1u << (id % 32)));
}

#endif
