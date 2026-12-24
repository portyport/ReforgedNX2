/*
 * s_regen_grid.c — the check grid of a non-hero source's Aoar and Aarm regeneration auras (#1579).
 *
 * 1.29.2 does not give a Fountain of Health's rate while a unit stands in reach. Each source checks every 0.5 s on a
 * grid one frame after it spawned, the first time 0.5 s in (foh4: a Priest made beside a Fountain of Mana, short of
 * mana from the start, got its first instance at 0.55 s). Every fourth grid point, from 2 s on, gives every hurt
 * unit in reach a 4 s instance of DataA (times
 * the maximum with DataB set) per second; any check gives one to a hurt unit its previous check did not find in
 * reach. Instances of a row without a BuffID stack (two overlap at rest, and two sources' add up), a row with one
 * renews its single instance whichever source checks, and an instance runs on at full life and out of reach; each
 * source keeps its own phase. Measured in foh1-foh7
 * (docs/games/warcraft-3/regeneration-auras.md#check-grid). Hero-carried rows and Aabr were not measured on the grid
 * and stay on s_hero_passives.c's live refresh; the recipient art stays there too.
 */
#include "s_skills.h"
#include "s_hit_clock.h"

#define RGRID_WARD MAKEFOURCC('A','h','w','d') // Healing Ward summon
#define RGRID_TICK_MS 500    // ms; a source's check interval: foh1 contact instances start at the first check after
#define RGRID_PERIOD_MS 2000 // ms; every fourth check gives every hurt unit in reach an instance (foh1, foh6)
#define RGRID_LIFE_MS 4000   // ms; an instance's length: foh1's resting units regained 2x DataA from the second check

/* A named buff is one instance on the unit; a row without one stacks (foh6: Aoar's Boar against ACnr's blank). */
static bool rgrid_named(abilityLevel_t const *row) {
    return row->buffID && *row->buffID && strcmp(row->buffID, "-") && strcmp(row->buffID, "_");
}

static bool rgrid_hurt(edict_t const *unit, bool mana) {
    return mana ? unit->mana.max_value > 0.0f && unit->mana.value < unit->mana.max_value
        : unit->health.value > 0.0f && unit->health.value < unit->health.max_value;
}

/* The seen slot of a source family, or -1. */
static int32_t rgrid_seen(regenGrid_t const *grid, edict_t const *source, bool mana) {
    FOR_LOOP(i, REGEN_GRID_SEEN)
        if (grid->seen[i].number == (uint32_t)source->s.number && grid->seen[i].spawn_time == source->spawn_time &&
            grid->seen[i].family == (uint32_t)mana) return (int32_t)i;
    return -1;
}

/* A new instance, or a named row's renewed one. With every slot running the earliest-ending gives way. */
static void rgrid_give(edict_t *unit, regenGrid_t *grid, bool mana, uint32_t alias, uint32_t lvl, bool named) {
    uint32_t pick = 0;
    bool renew = false;
    FOR_LOOP(i, REGEN_GRID_STACK) {
        if (named && grid->inst[mana][i].end_ms > level.time && grid->inst[mana][i].alias == alias) {
            pick = i, renew = true;
            break;
        }
        if (grid->inst[mana][i].end_ms < grid->inst[mana][pick].end_ms) pick = i;
    }
    /* TODO: 1.29.2's cap was not reached in foh1-foh7 (two fountains gave 4 at once); a unit stepping in and out
     * keeps adding contact instances. Logged so a map that gets here shows it. */
    if (!renew && grid->inst[mana][pick].end_ms > level.time)
        fprintf(stderr, "regen grid: unit %d has %d instances running; the earliest-ending gives way\n",
                unit->s.number, REGEN_GRID_STACK);
    grid->inst[mana][pick].end_ms = level.time + RGRID_LIFE_MS;
    grid->inst[mana][pick].alias = alias, grid->inst[mana][pick].level = lvl;
}

/* One source family's check: the instance it gives, and whether the next check finds the unit new in reach. */
static void rgrid_check(edict_t *unit, edict_t *source, bool mana, uint32_t alias, uint32_t lvl, bool periodic) {
    abilityLevel_t const *row = G_AbilityLevel(alias, lvl);
    bool const reach = S_RegenAuraReaches(source, unit, row);
    regenGrid_t *grid = G_GetRegenGrid(unit);
    int32_t seen = grid ? rgrid_seen(grid, source, mana) : -1;

    if (!reach) {
        if (seen >= 0) grid->seen[seen].number = 0;
        return;
    }
    grid = G_AddRegenGrid(unit);
    if (seen < 0) {
        FOR_LOOP(i, REGEN_GRID_SEEN) if (!grid->seen[i].number) { seen = (int32_t)i; break; }
        if (seen < 0) {
            /* TODO: no map has put a unit in reach of more grid sources; it misses this contact instance. */
            fprintf(stderr, "regen grid: unit %d is in reach of more than %d sources\n", unit->s.number,
                    REGEN_GRID_SEEN);
        } else {
            grid->seen[seen].number = (uint32_t)source->s.number, grid->seen[seen].spawn_time = source->spawn_time;
            grid->seen[seen].family = mana;
            periodic = true;
        }
    }
    if (periodic && rgrid_hurt(unit, mana)) rgrid_give(unit, grid, mana, alias, lvl, rgrid_named(row));
}

bool S_RegenGridSource(edict_t const *source) { return !G_UnitIsHero(source); }

bool S_WardDeadline(edict_t *source, uint64_t *remaining) {
    if (source->summon_ability != RGRID_WARD || !source->unit_state) return false;
    uint32_t const age = G_Time() - source->spawn_time;
    if (age < RGRID_TICK_MS || age % RGRID_TICK_MS >= FRAMETIME) return false;
    *remaining = (age % RGRID_TICK_MS) * TIMER_TICKS_PER_MS;
    return true;
}

void S_WardCheck(edict_t *source) {
    uint32_t alias, lvl;
    edict_t *provider;
    for (uint32_t i = 0; (provider = S_RegenAuraSource(i, false, &alias, &lvl)); i++) {
        if (provider != source || !alias || !S_RegenGridSource(source)) continue;
        abilityLevel_t const *row = G_AbilityLevel(alias, lvl);
        if (!rgrid_named(row) || strcmp(row->buffID, "Boar")) return;
        bool const periodic = (S_CastTime() - source->spawn_time) % RGRID_PERIOD_MS == 0;
        FILTER_EDICTS(unit, unit->inuse && unit->unit_state && !G_IsDeferredFree(unit)) {
            if (!S_RegenAuraReaches(source, unit, row) && !G_GetRegenGrid(unit)) continue;
            float const previous = G_HealthRegenRate(unit);
            rgrid_check(unit, source, false, alias, lvl, periodic);
            if (S_RegenGridHasBuff(unit, MAKEFOURCC('B','o','a','r'))) S_StartWardRegen(unit, previous);
        }
        return;
    }
}

/* The running instances' sum per second; S_RegenerationHealthAura/ManaAura take it when above the live sources. */
float S_RegenGridAmount(edict_t const *unit, bool mana) {
    regenGrid_t const *grid = G_GetRegenGrid(unit);
    float sum = 0.0f;
    if (!grid) return 0.0f;
    FOR_LOOP(i, REGEN_GRID_STACK) {
        if (grid->inst[mana][i].end_ms <= level.time) continue;
        abilityLevel_t const *row = G_AbilityLevel(grid->inst[mana][i].alias, grid->inst[mana][i].level);
        sum += row->data[0].number * (row->data[1].number == 0.0f ? 1.0f
            : mana ? unit->mana.max_value : unit->health.max_value);
    }
    return sum;
}

/* Does a life instance of a row with a BuffID run on `unit` (a Healing Ward's Boar)? A computer Hero places no ward
 * while it does: hwd1-4's Paladins waited out the buff's 2.8-4.1 s after leaving a ward's reach (g_bot_ward.c). */
bool S_RegenGridHasBuff(edict_t const *unit, uint32_t buff) {
    regenGrid_t const *grid = G_GetRegenGrid(unit);
    FOR_LOOP(i, grid ? REGEN_GRID_STACK : 0) {
        if (grid->inst[0][i].end_ms <= level.time) continue;
        abilityLevel_t const *row = G_AbilityLevel(grid->inst[0][i].alias, grid->inst[0][i].level);
        if (rgrid_named(row) && (!buff || (strlen(row->buffID) >= 4 && FS_SLKKey(row->buffID) == buff))) return true;
    }
    return false;
}

bool S_RegenGridNamedRunning(edict_t const *unit) { return S_RegenGridHasBuff(unit, 0); }

/* Runs each frame for each unit (S_UpdateUnitPassiveEffects): the checks of the sources whose 0.5 s grid point is
 * this frame, then the record freed once nothing runs and no source holds the unit in reach. */
void S_UpdateRegenGrid(edict_t *unit) {
    regenGrid_t *grid;
    uint32_t alias, lvl;
    edict_t *source;
    bool held = false;

    FOR_LOOP(mana, 2) {
        for (uint32_t i = 0; (source = S_RegenAuraSource(i, mana, &alias, &lvl)); i++) {
            /* #2172: the extra frame delayed a Witch Doctor's first heal past 0.50 s. Match the
             * concrete summon alias because the item AIhw shares its base code but has its own phase. */
            bool const ward = !mana && source->summon_ability == RGRID_WARD;
            if (ward && alias && S_FrameRegenPaid(unit)) {
                abilityLevel_t const *row = G_AbilityLevel(alias, lvl);
                if (rgrid_named(row) && !strcmp(row->buffID, "Boar")) continue;
            }
            int32_t const offs = (int32_t)(level.time - source->spawn_time) - (ward ? 0 : FRAMETIME);
            if (!alias || !S_RegenGridSource(source) || offs < RGRID_TICK_MS || offs % RGRID_TICK_MS >= FRAMETIME)
                continue;
            rgrid_check(unit, source, mana, alias, lvl, offs % RGRID_PERIOD_MS < FRAMETIME);
        }
    }
    if (!(grid = G_GetRegenGrid(unit))) return;
    /* Fix (#3236): PauseUnit stops an instance's time as it stops every buff's, while the sources go on giving new ones.
     * They pile up, so 1.29.2 heals a unit at a Fountain twice as fast within 2 s of its pause (held-ticks.j). */
    FOR_LOOP(i, S_BuffTimeStands(unit) ? 2 * REGEN_GRID_STACK : 0) {
        uint32_t *const end = &grid->inst[i / REGEN_GRID_STACK][i % REGEN_GRID_STACK].end_ms;
        if (*end > level.time) *end += FRAMETIME;
    }
    FOR_LOOP(i, REGEN_GRID_SEEN) {
        edict_t const *seen = grid->seen[i].number ? g_edicts + grid->seen[i].number : NULL;
        /* A freed or reused source slot never checks again under this identity. */
        if (seen && (!seen->inuse || seen->spawn_time != grid->seen[i].spawn_time)) grid->seen[i].number = 0;
        held = held || grid->seen[i].number;
    }
    for (uint32_t i = 0; i < 2 * REGEN_GRID_STACK; i++)
        held = held || grid->inst[i / REGEN_GRID_STACK][i % REGEN_GRID_STACK].end_ms > level.time;
    if (!held) G_FreeRegenGrid(unit);
}
