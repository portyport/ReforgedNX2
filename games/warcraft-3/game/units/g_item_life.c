/*
 * g_item_life.c -- the hit points of items (#2988, #3025).
 *
 * An item has ItemData's HP (75 in every stock row) and dies under WIDGET_MIN_LIFE. Its death event is a widget's
 * (widget-death-events.md). One that lies on the map stays there dead: it plays its model's Death, nobody sees, picks up
 * or attacks it, and SetWidgetLife brings it back. A carried or hidden one is gone at once. Damage is taken whole,
 * without an attack type or armor. All measured in 1.29.2: docs/games/warcraft-3/item-life.md.
 */
#include "../g_local.h"
#include "skills/s_skills.h"
#include "death_timing.h"
#include "script_order.h"

#define ITEM_DEATH_PARTICLES 2.0f // s a dead item is kept past its Death; 1.29.2's puffs are gone 2.2 s after it

/* An item saved before items had life, or whose row says HP 0, has none to lose. */
bool G_ItemIsDead(edict_t const *item) {
    return G_IsItem(item) && item->health.max_value > 0.0f && item->health.value <= 0.0f;
}

/* Whether the item lies on the map for everyone to see, as a tome just used up still does. */
static bool item_is_shown(edict_t const *item) {
    item_t const *rec = G_ItemState(item);
    return rec && (rec->in_world || rec->pending_use_removal) && !(item->s.renderfx & RF_HIDDEN) && !(item->svflags & SVF_NOCLIENT);
}

/* What an attack order wants of an item. UnitDamageTarget asks for none of it. */
bool G_ItemIsAttackable(edict_t const *item) {
    return item_is_shown(item) && G_GetItem(item)->in_world && item->health.value > 0.0f && !S_UnitInvulnerable(item) && !G_IsDeferredFree(item);
}

void G_InitItemLife(edict_t *item) {
    item->health.value = item->health.max_value = MAX(0, item->data.ItemData->HP);
}

/* Shows a living item's first Stand frame or starts a dead one's Death. Items have no unit state and no move, so
 * G_RunItemDeath plays it and `wait` holds the seconds left. */
static void item_look(edict_t *item, bool alive) {
    animation_t const *anim = G_GetAnimation(item->s.model, alive ? "Stand" : "Death");
    bool const plays = anim && anim->interval[1] > anim->interval[0];
    if (plays) item->s.frame = anim->interval[0];
    if (alive) item->s.renderfx &= ~RF_NO_SHADOW;
    else item->s.renderfx |= RF_NO_SHADOW;
    item->wait = !alive && plays ? (anim->interval[1] - anim->interval[0]) / 1000.0f + ITEM_DEATH_PARTICLES : 0.0f;
    if (!alive) level.pending_consumed_item_cleanup = true;
}

/* Moves a dead item's Death on by a frame and holds its last one, which shows nothing. False once all is over. */
bool G_RunItemDeath(edict_t *item) {
    if (item->wait <= 0.0f || !G_ItemIsDead(item)) return false;
    animation_t const *death = G_GetAnimation(item->s.model, "Death");
    item->wait -= FRAMETIME / 1000.0f;
    if (death && item->s.frame >= death->interval[0] && item->s.frame < death->interval[1])
        item->s.frame = MIN(item->s.frame + FRAMETIME, death->interval[1] - 1);
    return item->wait > 0.0f;
}

/* Takes the item's life and queues what 1.29.2 reports for it: its death, then the drop from `carrier`'s bag. */
void G_EndItemLife(edict_t *item, edict_t *carrier) {
    if (G_ItemIsDead(item)) return;
    item->health.value = 0.0f;
    if (item_is_shown(item)) item_look(item, false);
    G_PublishEvent(item, EVENT_WIDGET_DEATH);
    if (!carrier) return;
    G_PublishEventWithSource(carrier, EVENT_PLAYER_UNIT_DROP_ITEM, item);
    G_PublishEventWithSource(carrier, EVENT_UNIT_DROP_ITEM, item);
}

/* The script natives' death: its triggers have run when they return. */
static void item_end_now(edict_t *item, bool remove) {
    uint32_t const serial = item->serial;
    bool const gone = remove || !item_is_shown(item);
    G_EndItemLife(item, G_GetItem(item)->carrier);
    G_RunEventsNow();
    if (gone && item->inuse && item->serial == serial) G_RemoveItem(item);
}

/* RemoveItem reports a living item's death as well. */
void G_ScriptRemoveItem(edict_t *item) {
    G_CutItemUse(item);
    if (!item->inuse) return; /* an ENDCAST trigger removed it */
    if (!G_IsItem(item) || G_ItemIsDead(item) || item->health.max_value <= 0.0f) G_RemoveItem(item);
    else item_end_now(item, true);
}

void G_SetItemLife(edict_t *item, float life) {
    if (!G_IsItem(item) || item->health.max_value <= 0.0f) return;
    life = MIN(life, item->health.max_value);
    if (life >= WIDGET_MIN_LIFE) {
        bool const was_dead = G_ItemIsDead(item);
        item->health.value = life;
        if (was_dead) item_look(item, true);
    } else if (!G_ItemIsDead(item)) {
        item_end_now(item, false);
    }
}

/* A weapon's or a script's hit. A dead item takes none. A shown item's triggers wait for the frame's queue, or for the
 * native's G_RunEventsNow. */
void G_DamageItem(edict_t *item, float damage) {
    if (!G_IsItem(item) || G_ItemIsDead(item) || damage <= 0.0f) return;
    if (item->health.value - damage >= WIDGET_MIN_LIFE) item->health.value -= damage;
    else if (item_is_shown(item)) G_EndItemLife(item, NULL);
    else item_end_now(item, false);
}
