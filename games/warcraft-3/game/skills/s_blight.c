#include "s_skills.h"
#include "s_hit_clock.h"

/* Resolve the concrete authored ability alias whose AbilityData behavior is Abli.
 * This keeps custom object-data derivatives data-driven instead of hard-coding
 * the stock rawcode. */
static uint32_t blight_growth_ability(edict_t *ent) {
    char alias_name[5] = { 0 };

    if (!ent) return 0;
    if (ent->data.UnitAbilities && ent->data.UnitAbilities->abilList) {
        PARSE_LIST(ent->data.UnitAbilities->abilList, token, parse_segment) {
            uint32_t alias = 0;
            abilityitem_t item;
            if (strlen(token) != 4 || !G_ActorHasSkill(ent, token)) continue;
            memcpy(&alias, token, sizeof(alias));
            item = S_AbilityItem(alias);
            if (item.ability && item.ability->proc == CAbilityBlightGrowth) return alias;
        }
    }
    FOR_LOOP(i, (ent->unit_state ? ARRAY_COUNT(ent->unit_state->overrides.added) : 0)) {
        uint32_t const alias = ent->unit_state->overrides.added[i];
        abilityitem_t item;
        if (!alias) continue;
        memcpy(alias_name, &alias, 4);
        item = S_AbilityItem(alias);
        if (G_ActorHasSkill(ent, alias_name) && item.ability && item.ability->proc == CAbilityBlightGrowth)
            return alias;
    }
    FOR_LOOP(i, ent->unit_state ? MAX_HERO_ABILITIES : 0) {
        heroability_t const *hero = ent->unit_state->ranks + i;
        abilityitem_t item;
        if (!hero->level) continue;
        item = S_AbilityItem(hero->code);
        if (item.ability && item.ability->proc == CAbilityBlightGrowth) return hero->code;
    }
    return 0;
}

/* The first step is due at once: 1.29.2 lays it in the frame CreateUnit makes the unit and the next one interval
 * later (issue #768, tools/parity/probes/create-blight.j). It was due one interval later, so a Ziggurat removed at
 * once left no Blight. */
static void blight_growth_reset(edict_t *ent, uint32_t code, uint32_t now) {
    if (!code) { G_FreeBlightGrowth(ent); return; }
    blightGrowth_t *growth = G_AddBlightGrowth(ent);
    growth->ability = code;
    growth->radius = 0.0f;
    growth->next_update = now;
}

/* One growth step when it is due: DataA more radius each Duration up to Area, painted with Blight when DataB is 1. */
static bool blight_growth_step(edict_t *ent, blightGrowth_t *growth) {
    uint32_t code, level, now;
    float interval, expansion, max_radius;

    /* A unit RemoveUnit took waits for the frame's end to be freed, but takes no step it still owed. */
    if (!ent->inuse || G_IsDeferredFree(ent) || !growth || !(code = growth->ability)) return false;
    /* Fix (#2726): a dead structure steps on to its Area until it is removed (blight-growth-death.j), where ours
     * stopped. A site that dies unfinished has laid nothing and starts nothing. */
    if (M_IsDead(ent) && growth->radius <= 0.0f) return false;
    /* Construction owns the building's incomplete lifecycle.  Passive Abli
     * ticks resume only after the structure is complete; 1.29.2 lays no Blight under a Necropolis site
     * (tools/parity/probes/build-blight.j). */
    if (G_GetConstruction(ent)) return false;
    if (!G_IsUnitAbilityAvailable(ent, code)) return false;
    level = G_UnitAbilityLevel(ent, code);
    if (!level) {
        G_FreeBlightGrowth(ent);
        return false;
    }
    interval = S_SpellDuration(code, level, false);
    /* Retail Bli1 (DataA) is Expansion Amount; previously read DataB which was 0 on Abds/Abdl and 1 on Abgs/Abgl. */
    expansion = S_SpellData(code, level, 1);
    max_radius = S_SpellNumber(code, ABILITY_NUMBER_AREA, level);
    now = S_CastTime(); /* a step inside the frame's timer pass belongs to its own moment */

    if (interval <= 0.0f || expansion <= 0.0f || max_radius <= 0.0f) return false;
    /* Data changes affect future growth, not already-painted world state. */
    growth->radius = MIN(growth->radius, max_radius);
    if (now < growth->next_update) return false;

    if (growth->radius < max_radius) {
        /* Retail Bli2 (DataB) is Creates Blight (1 for Abgs/Abgl, 0 for Abds/Abdl). */
        bool const creates = S_SpellData(code, level, 2) != 0.0f;
        /* Fix (#933): every step the frame owes, each an interval after the one before. One step a frame, the next
         * an interval after the frame, made stock Abgs (0.08 s) grow 64 per 100 ms frame, 640 a second, where 1.29.2
         * grows 800 (tools/parity/probes/create-blight.j). One paint of the last radius covers the ones before. */
        uint32_t const step = (uint32_t)(interval * 1000.0f);
        do growth->radius = MIN(max_radius, growth->radius + expansion), growth->next_update += step;
        while (growth->radius < max_radius && now >= growth->next_update);
        /* Fix (#984): a dispel step keeps the Blight a living Blight Growth source paints, as 1.29.2 does
         * (create-dispel-grid.j); it cleared its whole circle, so a Farm made by a Ziggurat ate its Blight. */
        if (creates) G_SetBlightRadius(&ent->s.origin2, growth->radius, true);
        else G_DispelBlightRadius(&ent->s.origin2, growth->radius);
        BLIGHT_LOG("growth tick radius=%.3f max=%.3f\n", growth->radius, max_radius);
    }
    if (now >= growth->next_update) growth->next_update = now + (uint32_t)(interval * 1000.0f);
    S_QueueFrameBlight(ent);
    return true;
}

/* Fix (#2726): the step ENT owes inside the running frame, so the timer pass takes it between the map's timers.
 * Every step came in the unit update after them, and a script saw the Blight of the frame before: at 0.5 s a removed
 * Ziggurat had grown to 384 where 1.29.2 had 448, and its replacement was moved to the Blight it found. An older step
 * (a site just finished, an ability made available again) stays with the unit update. One tick early: 1.29.2 takes a
 * step due at a timer's own moment first (blight-growth-clock.j). */
bool S_BlightFrameDeadline(edict_t *ent, uint64_t *remaining) {
    blightGrowth_t const *growth = G_GetBlightGrowth(ent);
    if (!growth || !growth->ability || G_Time() - growth->next_update >= FRAMETIME || G_GetConstruction(ent)) return false;
    uint32_t const ability_level = G_UnitAbilityLevel(ent, growth->ability);
    if (!ability_level || growth->radius >= S_SpellNumber(growth->ability, ABILITY_NUMBER_AREA, ability_level)) return false;
    *remaining = (G_Time() - growth->next_update) * TIMER_TICKS_PER_MS + 1;
    return true;
}

void S_BlightFrameStep(edict_t *ent) { blight_growth_step(ent, G_GetBlightGrowth(ent)); }

/* Retail 1.29.2 Abli (AbilityMetaData Bli1/Bli2): DataA is the radius grown
 * each Duration interval (64 in stock rows), DataB selects create (1) vs
 * dispel (0), and Area is the maximum radius.  This is a passive unit update;
 * there is no command-card cursor or active cast.
 * A_UNIT_INIT/A_ENABLE cache the concrete alias so units without Blight Growth
 * do not parse their ability lists every simulation frame. */
BZ_ABILITY_PROC(CAbilityBlightGrowth) {
    uint32_t code;
    blightGrowth_t *growth = G_GetBlightGrowth(ent);

    if (!ent) return false;
    switch (msg) {
    case A_UNIT_INIT:
        code = blight_growth_ability(ent);
        blight_growth_reset(ent, code, S_CastTime());
        return code != 0;
    case A_ENABLE:
        code = call && call->item ? call->item->code : 0;
        if (code) blight_growth_reset(ent, code, S_CastTime());
        return code != 0;
    case A_DISABLE:
        code = call && call->item ? call->item->code : 0;
        if (growth && (!code || growth->ability == code))
            G_FreeBlightGrowth(ent);
        return true;
    case A_UNIT_REMOVE:
        G_FreeBlightGrowth(ent);
        return true;
    case A_UNIT_STAND:
        /* CreateUnit stands the unit it made, and a finished site stands: the due first step lands then, in that
         * frame, not at the next unit update. Never claims the stand. */
        blight_growth_step(ent, growth);
        return false;
    case A_UPDATE:
        return blight_growth_step(ent, growth);
    default:
        return false;
    }
}
