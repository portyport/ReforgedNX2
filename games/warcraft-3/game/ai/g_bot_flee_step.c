#include "ai/bot_hit.h"
#include "ai/bot_salve.h"
#include "skills/s_skills.h"

#define BOT_FLEE_UNIT_STEP 189.0f // world units; 1.29.2's Footmen, Knight and Rifleman moved this far straight away
                                  // from their attacker (#868); the flee order's length for a unit
#define BOT_FLEE_HERO_STEP 1200.0f // world units; 1.29.2's Mountain Kings and Paladins the same way from a third of
                                   // their life down (BOT_FLEE_HERO_FRACTION); a Hero's flee

/* The flee order: BOT_FLEE_UNIT_STEP for a unit, BOT_FLEE_HERO_STEP for a Hero, straight away from `foe` whichever way
 * the hall lies. Fix (#868): a wounded unit walked to its primary hall and left the fight. */
void G_BotFleeStep(edict_t *unit, edict_t const *foe) {
    vec2_t away = Vector2_sub(&unit->s.origin2, &foe->s.origin2);
    /* The walk order breaks no teleport already begun (the Staff of Teleportation's, G_BotUseCombatItem). Fix: the
     * hero read its Scroll of Town Portal here; 1.29.2's computer heroes never did in six measured flights, one
     * invulnerable 1640 from its hall with the scroll and a ready Staff in its pack. */
    if (G_BotReadingPortal(unit)) return;
    if (Vector2_len(&away) < 1.0f) return; /* on the enemy's own spot no way is away: wait for a step apart */
    Vector2_normalize(&away);
    away = Vector2_mad(&unit->s.origin2, G_UnitIsHero(unit) ? BOT_FLEE_HERO_STEP : BOT_FLEE_UNIT_STEP, &away);
    edict_t *goal = Waypoint_addShared(&away);
    if (!goal) return;
    unit_leavecombat(unit);
    order_move(unit, goal);
    if (unit->goalentity != goal || !move_is_active_order_walk(unit) || G_UnitIsHero(unit)) return;
    G_PublishIssuedPointOrder(unit, G_OrderId("move"), &away, unit->s.player, "move");
    /* A step during the walk-home fight belongs to that fight. A script's move still cancels it. */
    FOR_EACH_ARRAY(botHoming_t, it, level.bots[unit->s.player].homing) {
        if (it->unit != unit || it->spawn_time != unit->spawn_time ||
            (it->state != BOT_HOMING_FIGHT && it->state != BOT_HOMING_STEP)) continue;
        it->state = BOT_HOMING_STEP;
        it->flee_point = away;
    }
}
