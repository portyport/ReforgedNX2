#include "ai/bot_salve.h"
#include "skills/s_skills.h"

#define BOT_SALVE_MS 2000 // ms between orders, shared by Heroes and other carriers (#1654)
#define BOT_SALVE_RADIUS 600.0f // search distance to the recipient's edge, distinct from cast range
#define BOT_SALVE_LIFE 200.0f // hit points remaining, inclusive, on a 370-life carrier
#define BOT_SALVE_WOUND 50.0f // hit points missing, inclusive, on a 220-life carrier

/* A whole Salve is worthwhile even above 200 life. Below that, a smaller wound also qualifies. */
static edict_t *bot_salve_target(edict_t *unit, uint32_t code) {
    float const heal = S_SpellData(code, 1, 1);
    FILTER_EDICTS(target, target->s.player == unit->s.player && G_BotUnitAlive(target) &&
                  S_SpellInArea(target, &unit->s.origin2, BOT_SALVE_RADIUS)) {
        float const hurt = target->health.max_value - target->health.value;
        if (hurt < BOT_SALVE_WOUND || (target->health.value > BOT_SALVE_LIFE && hurt < heal)) continue;
        if (!unit_affectingcombat(target) && !G_BotUnderItem(target, 0) && S_SpellAllowsTarget(code, unit, target))
            return target;
    }
    return NULL;
}

/* The ordinary order handles cast range, cooldown and the map's healing amount. */
void G_BotUpdateSalves(player_t *player) {
    if (!level.framenum || (uint64_t)level.framenum * FRAMETIME % BOT_SALVE_MS >= FRAMETIME) return;
    FILTER_EDICTS(unit, unit->s.player == PLAYER_NUM(player) && unit->inventory && G_BotUnitAlive(unit)) {
        if (!G_InventoryCanUseItems(unit) || unit_affectingcombat(unit) || G_BotReadingPortal(unit)) continue;
        FOR_LOOP(slot, G_InventoryCapacity(unit)) {
            edict_t *item = G_InventoryItem(unit, slot);
            uint32_t const code = G_ItemUseCode(item);
            if (code != MAKEFOURCC('A','I','r','l') || G_BotHostileNear(player, unit, false)) continue;
            spellTarget_t const aim = { .type = SPELL_TARGET_UNIT, .entity = bot_salve_target(unit, code) };
            if (aim.entity && G_OrderUseItem(unit, item, &aim)) return;
        }
    }
}
