#include "s_skills.h"

#define ID_ASHM MAKEFOURCC('A', 's', 'h', 'm')
#define ID_AHID MAKEFOURCC('A', 'h', 'i', 'd')

static uint32_t shadowmeld_duration_ms(edict_t const *unit, uint32_t field);
static bool shadowmeld_eligible(edict_t const *unit);

static bool shadowmeld_has_carried_ability(edict_t const *unit, uint32_t code) {
    /* No inventory holds no item (G_InventoryItem): answer before G_InventoryCanUseItems parses the unit's abilities,
     * which every creep an aura looked at paid at night (#1268). */
    if (!unit || !unit->inventory || !G_InventoryCanUseItems((edict_t *)unit)) return false;
    FOR_LOOP(slot, G_EffectSlots(unit)) {
        edict_t *item = G_InventoryItem((edict_t *)unit, slot);
        cstring_t abilities = item ? G_ItemAbilityList(item) : NULL;
        if (!abilities) continue;
        PARSE_LIST(abilities, name, parse_segment) {
            uint32_t const alias = strlen(name) == 4 ? FS_SLKKey(name) : 0;
            if (alias == code || (alias && G_AbilityCode(alias) == code)) return true;
        }
    }
    return false;
}

static bool shadowmeld_has_standard(edict_t const *unit) {
    return unit && (G_UnitAbilityLevel(unit, ID_ASHM) != 0 ||
                    shadowmeld_has_carried_ability(unit, ID_ASHM));
}

static bool shadowmeld_has_akama(edict_t const *unit) {
    return unit && G_UnitAbilityLevel(unit, ID_AHID) != 0;
}

static bool shadowmeld_has_ability(edict_t const *unit) {
    return shadowmeld_has_standard(unit) || shadowmeld_has_akama(unit);
}

static bool shadowmeld_ability_available(edict_t const *unit, bool akama) {
    uint32_t code = akama ? ID_AHID : ID_ASHM;
    return unit && (G_UnitAbilityLevel(unit, code) != 0 ? G_IsUnitAbilityAvailable(unit, code) :
                    (!akama && shadowmeld_has_carried_ability(unit, code)));
}

static bool shadowmeld_any_ability_available(edict_t const *unit) {
    return shadowmeld_ability_available(unit, false) || shadowmeld_ability_available(unit, true);
}

#define SHADOWMELD_LIST_CACHE_SIZE 64u // slots; direct-mapped cache on immutable UnitAbilities->abilList pointers (#2775)
#define SHADOWMELD_LIST_CACHE_MASK (SHADOWMELD_LIST_CACHE_SIZE - 1u)

static struct {
    cstring_t list;
    bool has_meld;
} shadowmeld_list_cache[SHADOWMELD_LIST_CACHE_SIZE];

void S_ResetShadowMeldCache(void) {
    memset(shadowmeld_list_cache, 0, sizeof(shadowmeld_list_cache));
}

static bool shadowmeld_abil_list_mentions_meld(cstring_t list) {
    if (!list || !*list || (list[0] == '_' && !list[1])) return false;
    uintptr_t const addr = (uintptr_t)list;
    uint32_t const slot = (uint32_t)(((addr >> 4) ^ (addr >> 10)) & SHADOWMELD_LIST_CACHE_MASK);
    if (shadowmeld_list_cache[slot].list == list) return shadowmeld_list_cache[slot].has_meld;
    bool const hit = strstr(list, "Ashm") != NULL || strstr(list, "Ahid") != NULL;
    shadowmeld_list_cache[slot].list = list;
    shadowmeld_list_cache[slot].has_meld = hit;
    return hit;
}

/* Conservative O(1) gate for units without a shadowMeld_t component (#2775): at night, aura_unit_active asks
 * S_ShadowMeldActive on every unit and source per tick; units without inventory, runtime abilities, hero ranks,
 * or Ashm/Ahid in their authored abilList cannot be melded and skip G_IsNight and G_UnitAbilityLevel. */
static bool shadowmeld_unit_may_have_ability(edict_t const *unit) {
    if (unit->inventory) return true;
    if (unit->unit_state) {
        if (ARRAY_COUNT(unit->unit_state->overrides.added)) return true;
        FOR_LOOP(i, MAX_HERO_ABILITIES)
            if (unit->unit_state->ranks[i].level) return true;
    }
    return shadowmeld_abil_list_mentions_meld(unit->data.UnitAbilities ? unit->data.UnitAbilities->abilList : NULL);
}

/* Retail Shadow Meld is conditional invisibility rather than an RF_HIDDEN
 * lifecycle. Keeping the source as explicit unit state lets the existing
 * player-relative invisibility query decide owner/detector visibility without
 * colliding with RF_HIDDEN uses such as cargo, mines, training, or revival. */
bool S_ShadowMeldActive(edict_t const *unit) {
    shadowMeld_t const *meld = G_GetShadowMeld(unit);
    /* A unit its first update has not reached yet is melded if that update will meld it at once (#1688): 1.29.2
     * read an Archer made at night invisible right after CreateUnit, before any frame ran. */
    if (!meld) {
        /* The hour first: it is one for all units, and the ability is read from three places for each. */
        if (!unit || !unit->inuse || !G_IsNight() || !shadowmeld_unit_may_have_ability(unit)) return false;
        return shadowmeld_eligible(unit) && shadowmeld_duration_ms(unit, 1);
    }
    return unit->inuse && meld->active && shadowmeld_any_ability_available(unit);
}

/* How far its owner sees the unit faded, 0 to 1; hostile and detector visibility belongs to the shared query. In
 * 1.29.2 both the stationary fade and the night counter run evenly and the one that is behind shows: 1.5 s after a
 * walk at night, 2.5 s as night falls, and 2.5 s back to plain once day comes to a unit that stays (#2943). It was a
 * smoothstep of the stationary fade alone. */
float S_ShadowMeldProgress(edict_t const *unit) {
    shadowMeld_t const *meld = G_GetShadowMeld(unit);
    float still = 1.0f;

    if (!meld || !unit->inuse || !(meld->faded || meld->fading) || !shadowmeld_any_ability_available(unit)) return 0.0f;
    if (!meld->faded) {
        uint32_t const fade_ms = shadowmeld_duration_ms(unit, 1);
        if (!fade_ms) return 0.0f;
        still = MIN(1.0f, (float)(G_Time() - meld->fade_start) / (float)fade_ms);
    }
    uint32_t const night_ms = shadowmeld_duration_ms(unit, 2);
    return night_ms ? MIN(still, (float)meld->night_ms / (float)night_ms) : still;
}

static void shadowmeld_set_hide_order(edict_t *unit, bool active) {
    gameClient_t *client;
    shadowMeld_t *meld = G_GetShadowMeld(unit);

    assert(unit && meld);
    if (meld->hide_order_active == active) return;
    meld->hide_order_active = active;
    client = G_GetPlayerClientByNumber(unit->s.player);
    if (client) G_InvalidateCommands(client);
}

bool S_ShadowMeldHideOrdered(edict_t const *unit) {
    shadowMeld_t const *meld = G_GetShadowMeld(unit);
    return meld && meld->hide_order_active;
}

void S_ShadowMeldBreak(edict_t *unit) {
    shadowMeld_t *meld = G_GetShadowMeld(unit);
    if (!meld) return;
    meld->fade_start = 0;
    meld->fading = meld->faded = meld->active = false;
    shadowmeld_set_hide_order(unit, false);
}

/* Shm1 (DataA) is the stationary fade. Zero Shm2 (DataB) gives no additional night wait. */
static uint32_t shadowmeld_duration_ms(edict_t const *unit, uint32_t field) {
    static uint32_t bad_code[2], bad_level[2];
    uint32_t code = shadowmeld_has_standard(unit) ? ID_ASHM :
                    shadowmeld_has_akama(unit) ? ID_AHID : 0;
    uint32_t level = code ? G_UnitAbilityLevel(unit, code) : 0;
    if (!level && code == ID_ASHM && shadowmeld_has_carried_ability(unit, code)) level = 1;
    float const seconds = level ? S_SpellData(code, level, field) : 0.0f;
    double const ms = (double)seconds * 1000.0 + 0.5;
    if (ms >= 1.0 && ms < (double)UINT32_MAX + 1.0) return (uint32_t)ms;
    if (code && (field == 1 || seconds != 0.0f) &&
        (bad_code[field - 1] != code || bad_level[field - 1] != level)) {
        fprintf(stderr, "WC3 Shadow Meld: invalid Shm%u duration for %08x level %u\n", field, code, level);
        bad_code[field - 1] = code;
        bad_level[field - 1] = level;
    }
    return 0;
}

/* Night fills the Shm2 counter and daylight drains it at the same rate (#2039). A unit first updated at night
 * starts with a full counter, including a unit whose Hide order allocated its record before this update. */
static void shadowmeld_advance_night(shadowMeld_t *meld, uint32_t full, bool night) {
    uint32_t const now = G_Time(), dt = now - meld->night_at;
    if (!meld->night_started) {
        meld->night_started = true;
        meld->night_ms = night ? full : 0;
    } else {
        meld->night_ms = MIN(meld->night_ms, full);
        if (night) meld->night_ms += MIN(full - meld->night_ms, dt);
        else meld->night_ms -= MIN(meld->night_ms, dt);
    }
    meld->night_at = now;
}

static bool shadowmeld_stationary(edict_t const *unit) {
    if (!unit || M_IsDead((edict_t *)unit) || G_UnitHasFlag(unit, UNIT_FLAG_TRAINING) || G_GetConstruction(unit) ||
        (unit->svflags & SVF_NOCLIENT) || S_GoldMineWorkerIsInside((edict_t *)unit))
        return false;
    /* Ordinary idle and Hold Position stand moves do not own an ability proc.
     * Movement, Attack, Patrol, Harvest, Repair and other active behaviors do. */
    return !unit->currentmove || !unit->currentmove->proc;
}

static bool shadowmeld_eligible(edict_t const *unit) {
    /* Check stationary state before G_IsNight() so moving and fighting units never read the time-of-day clock (#2775). */
    if (!shadowmeld_stationary(unit) || !G_IsNight()) return false;
    return shadowmeld_any_ability_available(unit);
}

static void shadowmeld_update(edict_t *unit) {
    if (!unit || !unit->inuse) return;
    shadowMeld_t *meld = G_GetShadowMeld(unit);
    bool const first = !meld;

    if (first && !shadowmeld_has_ability(unit)) return;
    if (first) meld = G_AddShadowMeld(unit);
    uint32_t const night_ms = shadowmeld_duration_ms(unit, 2);
    bool const night = G_IsNight();
    shadowmeld_advance_night(meld, night_ms, night);
    if (!shadowmeld_any_ability_available(unit)) {
        S_ShadowMeldBreak(unit);
        return;
    }
    uint32_t const fade_ms = shadowmeld_duration_ms(unit, 1);
    bool const stationary = shadowmeld_stationary(unit);
    if (!fade_ms || !stationary || !night) {
        meld->faded = meld->faded && fade_ms && stationary;
        meld->fade_start = 0;
        meld->fading = meld->active = false;
        return;
    }
    /* A unit made standing at night starts with a completed fade (#1688). */
    if (first) meld->faded = true;
    if (!meld->faded) {
        if (!meld->fading) {
            meld->fade_start = G_Time();
            meld->fading = true;
        } else if (G_Time() - meld->fade_start >= fade_ms) {
            meld->fading = false;
            meld->faded = true;
        }
    }
    meld->active = meld->faded && meld->night_ms == night_ms;
}

/* Both stock Shadow Meld (Ashm) and Shadow Meld (Akama) (Ahid) own the
 * passive/update state and expose Warcraft's no-target "ambush" Hide order.
 * They stay separate handlers because retail ability metadata treats them as
 * distinct effect classes.  The Akama variant additionally disables automatic
 * enemy acquisition even when the player has not explicitly issued Hide. */
static intptr_t shadowmeld_common(edict_t *ent, abilityMsg_t msg, abilityCall_t const *call, bool akama) {
    shadowMeld_t *meld = G_GetShadowMeld(ent);
    switch (msg) {
    case A_UPDATE:
        if (meld || shadowmeld_ability_available(ent, akama)) shadowmeld_update(ent);
        return ent && shadowmeld_has_ability(ent);
    case A_NO_ACQUIRE:
        return ent && shadowmeld_ability_available(ent, akama) &&
               ((meld && meld->hide_order_active) || (akama && shadowmeld_has_akama(ent)));
    case A_NO_RETALIATE:
    case A_TOGGLE_ON:
        return ent && shadowmeld_ability_available(ent, akama) && meld && meld->hide_order_active;
    case A_MOVE_LEAVE:
        /* Fix (#1688): a stand or hold move (no procedure) replacing the stand keeps the unit melded, as stop and hold
         * position did in 1.29.2; only a behaviour with a procedure (walk, attack, cast) or an unknown one breaks it. */
        if (call && !call->next_move_proc) return false;
        if (meld && (meld->active || meld->fading || meld->faded || meld->hide_order_active)) {
            S_ShadowMeldBreak(ent);
            return true;
        }
        return false;
    case A_ORDER_ACCEPTED:
        /* Fix (#1688): stop and hold position leave the unit where it is, so 1.29.2 kept a hidden Archer hidden
         * through them and through Hide (probe unit-shadowmeld.j, D, E and F); the engine broke it and faded it in
         * again. They still end an explicit Hide. Any other order shows the unit. */
        if (!ent || !call || !call->order || !strcmp(call->order, "ambush")) return false;
        if (!strcmp(call->order, "stop") || !strcmp(call->order, "holdposition")) {
            if (meld) shadowmeld_set_hide_order(ent, false);
        } else S_ShadowMeldBreak(ent);
        return false;
    case A_DISABLE:
    case A_DEATH:
    case A_UNIT_REMOVE:
        S_ShadowMeldBreak(ent);
        return true;
    case A_UNIT_INIT:
        if (ent && !shadowmeld_has_ability(ent)) S_ShadowMeldBreak(ent);
        return false;
    case A_VALIDATE:
        return ent && G_IsNight() && shadowmeld_ability_available(ent, akama);
    case A_EXECUTE:
        if (!ent || !G_IsNight() || !shadowmeld_ability_available(ent, akama)) return false;
        order_stop_cleanup(ent);
        meld = G_AddShadowMeld(ent);
        shadowmeld_set_hide_order(ent, true);
        if (!meld->active) {
            meld->fade_start = 0;
            meld->fading = meld->faded = false;
        }
        return true;
    default:
        return CAbilitySimpleSpell(ent, msg, call);
    }
}

BZ_ABILITY_PROC(CAbilityShadowMeld) {
    return shadowmeld_common(ent, msg, call, false);
}

/* Ahid is the distinct Shadow Meld (Akama) effect class.  Keep its permanent
 * no-auto-acquire policy local to that class; do not collapse it into Ashm.
 * The current classic data baseline remains night-only. */
BZ_ABILITY_PROC(CAbilityShadowMeldAkama) {
    return shadowmeld_common(ent, msg, call, true);
}
