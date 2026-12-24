#include "ai/bot_hit.h"
#include "ai/bot_salve.h"
#include "skills/s_skills.h"

#define BOT_INVUL_LIFE 100.0f // hit points inclusive; 1.29.2 blocked hits at 100 and took them at 101 (#1651)

/* #1651: the one-second scan wasted Invisibility beside a paused enemy. A hostile hit from beyond
 * the old 800 range also triggered it below a third of life, even when the hit itself crossed no threshold. */
static bool bot_hit_wants_item(edict_t *unit, edict_t const *item, edict_t *attacker) {
    uint32_t const code = G_ItemUseCode(item);
    if (!code) return false;
    uint32_t const kind = G_AbilityCode(code);
    if (kind == MAKEFOURCC('A','I','f','s')) return G_BotNeedsSummon(unit);
    /* #1652: the old scan spent Speed even against slower attackers. Equal speeds also keep it. */
    if (kind == MAKEFOURCC('A','I','s','a'))
        return S_UnitMoveSpeed(unit) < S_UnitMoveSpeed(attacker) && !G_BotUnderItem(unit, code);
    bool const invul = kind == MAKEFOURCC('A','I','v','u');
    if (!invul && kind != MAKEFOURCC('A','I','v','i')) return G_BotWantsHitRestore(unit, item);
    if (S_UnitInvulnerable(unit) || S_UnitIsInvisibleToPlayer(unit, attacker->s.player)) return false;
    /* A distant hit also spent Invulnerability. The old proximity scan wasted it before a hit. */
    return invul ? unit->health.value <= BOT_INVUL_LIFE :
        unit->health.value < unit->health.max_value * BOT_FLEE_HERO_FRACTION;
}

/* Each drink changes the next item's eligibility. Snapshot identities in acquisition order before callbacks. */
void G_BotUseHitItems(edict_t *unit, edict_t *attacker) {
    spellTarget_t const aim = { .type = SPELL_TARGET_NONE };
    struct { edict_t *item; uint32_t serial; } pending[MAX_INVENTORY];
    uint32_t count = 0, seen = 0;
    uint32_t const cap = MIN(G_InventoryCapacity(unit), MAX_INVENTORY);
    uint32_t const serial = unit->serial, owner = unit->s.player;
    uint32_t const source = attacker->serial;
    FOR_LOOP(i, MAX_INVENTORY) {
        uint32_t const entry = unit->inventory->pickup_order[i];
        if (!entry || entry > cap || (seen & (1u << (entry - 1)))) continue;
        seen |= 1u << (entry - 1);
        edict_t *item = G_InventoryItem(unit, entry - 1);
        item_t const *state = G_ItemState(item);
        if (!state || state->carrier != unit || state->inventory_slot != (int32_t)(entry - 1)) continue;
        pending[count].item = item;
        pending[count++].serial = item->serial;
    }
    FOR_LOOP(i, count) {
        edict_t *item = pending[i].item;
        if (!attacker->inuse || attacker->serial != source) break;
        if (!G_BotUnitAlive(unit) || unit->serial != serial || unit->s.player != owner || G_IsDeferredFree(unit)) break;
        if (!item->inuse || item->serial != pending[i].serial || G_IsDeferredFree(item)) continue;
        item_t const *state = G_ItemState(item);
        if (!state || state->carrier != unit || state->inventory_slot < 0) continue;
        uint32_t const slot = (uint32_t)state->inventory_slot;
        if (slot >= G_InventoryCapacity(unit) || G_InventoryItem(unit, slot) != item) continue;
        if (bot_hit_wants_item(unit, item, attacker)) G_OrderUseItem(unit, item, &aim);
    }
}
