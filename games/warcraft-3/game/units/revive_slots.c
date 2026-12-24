/*
 * revive_slots.c — the slot each dead Hero's button holds on every card that brings Heroes back (#3239).
 *
 * Measured in 1.29.2 (tools/parity/probes/input-revive-card.j): a Hero takes its player's lowest free slot as it becomes
 * revivable, so six killed at once stood in the order their death times ended. It keeps the slot until it lives again
 * or is removed. The slots after it do not close up, not even while it is being revived, and the next Hero to die takes
 * the gap. The buttons used to stand in entity order and close up.
 */

#include "g_local.h"

/* Process-owned, outside the save: a loaded game's dead Heroes take slots in entity order (G_GetReviveSlots). */
static struct { edict_t *hero; uint32_t spawn_time; } revive_slots[MAX_PLAYERS][REVIVE_SLOTS];

void G_ResetReviveSlots(void) { memset(revive_slots, 0, sizeof(revive_slots)); }

static edict_t *revive_slot_hero(uint32_t player, uint32_t slot) {
    edict_t *hero = revive_slots[player][slot].hero;
    return hero && hero->inuse && hero->spawn_time == revive_slots[player][slot].spawn_time && hero->s.player == player &&
           G_UnitIsHero(hero) && G_HeroAwaitsRevival(hero) ? hero : NULL;
}

void G_TakeReviveSlot(edict_t *hero) {
    uint32_t const player = hero->s.player;
    uint32_t free = REVIVE_SLOTS;
    if (player >= MAX_PLAYERS) return;
    FOR_LOOP(i, REVIVE_SLOTS) {
        /* A Hero that lived again gave its slot up, though nobody has taken it since. */
        if (revive_slots[player][i].hero == hero) revive_slots[player][i].hero = NULL;
        if (free == REVIVE_SLOTS && !revive_slot_hero(player, i)) free = i;
    }
    if (free == REVIVE_SLOTS) {
        fprintf(stderr, "G_TakeReviveSlot: player %u has over %d dead Heroes, %.4s gets no button\n", (unsigned)player, REVIVE_SLOTS, (char const *)&hero->class_id);
        return;
    }
    revive_slots[player][free].hero = hero;
    revive_slots[player][free].spawn_time = hero->spawn_time;
}

/* The player's dead Heroes by slot, NULL for a slot that is free; returns how many slots reach to the last one. */
uint32_t G_GetReviveSlots(uint32_t player, edict_t *heroes[REVIVE_SLOTS]) {
    uint32_t count = 0;
    if (player >= MAX_PLAYERS) return 0;
    /* A save's Heroes, and one given to this player when it was dead, have no slot yet. */
    FILTER_EDICTS(hero, hero->inuse && hero->s.player == player && G_HeroAwaitsRevival(hero) && G_UnitIsHero(hero)) {
        bool held = false;
        FOR_LOOP(i, REVIVE_SLOTS) held |= revive_slot_hero(player, i) == hero;
        if (!held) G_TakeReviveSlot(hero);
    }
    FOR_LOOP(i, REVIVE_SLOTS) if ((heroes[i] = revive_slot_hero(player, i))) count = i + 1;
    return count;
}
