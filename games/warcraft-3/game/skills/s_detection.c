#include "s_skills.h"

#define SCAN_MS 500u // ms between contacts in detection-refresh.j, measured from each detector's birth
#define TRUE_SIGHT MAKEFOURCC('A','t','r','u')
#define MAGIC_SENTRY MAKEFOURCC('A','d','t','s')
#define SENTRY_DETECT MAKEFOURCC('A','d','t','1')
#define SENTRY_WARD MAKEFOURCC('A','e','y','e')

/* Item wards use the same base procedure but were not part of the measured casts. */
static float scan_range(edict_t const *unit) {
    if (unit->summon_ability == SENTRY_WARD) return unit->wait;
    if (unit->summon_ability && G_AbilityCode(unit->summon_ability) == SENTRY_WARD) return 0;
    uint32_t const shade = G_UnitAbilityLevel(unit, TRUE_SIGHT);
    uint32_t const ward = G_UnitAbilityLevel(unit, SENTRY_DETECT);
    uint32_t const tower = G_UnitAbilityLevel(unit, MAGIC_SENTRY);
    float range = shade ? S_SpellRange(TRUE_SIGHT, shade) : 0;
    if (ward) range = MAX(range, S_SpellRange(SENTRY_DETECT, ward));
    if (tower) {
        gameClient_t *owner = G_GetPlayerClientByNumber(unit->s.player);
        if (owner && G_GetPlayerTechResearchedLevel(owner, MAKEFOURCC('R','h','s','e')) > 0)
            range = MAX(range, S_SpellRange(MAGIC_SENTRY, tower));
    }
    return range;
}

/* The edict's spawn time is also its identity. Keep a script's finer birth time separately. */
void S_DetectorBirth(edict_t *unit) {
    if (level.timer_at && unit->spawn_time == G_Time())
        G_AddDetection(unit)->offset = G_Time() - level.timer_at;
}

/* A timer on the boundary observes the old contacts. The next callback sees the scan. */
bool S_DetectorDeadline(edict_t *unit, uint64_t *remaining) {
    if (!(unit->svflags & SVF_MONSTER) && unit->summon_ability != SENTRY_WARD) return false;
    detection_t const *scan = G_GetDetection(unit);
    uint32_t const age = G_Time() - unit->spawn_time + (scan ? scan->offset : 0);
    if (age < SCAN_MS || age % SCAN_MS >= FRAMETIME) return false;
    if (unit->summon_ability != SENTRY_WARD && !S_SpellIsAliveTarget(unit)) return false;
    if (scan_range(unit) <= 0) return false;
    *remaining = (age % SCAN_MS) * TIMER_TICKS_PER_MS;
    return true;
}

/* Testing live distance revealed and hid crossing targets between scans (#1725, #2014). */
void S_ScanDetector(edict_t *d) {
    float const range = scan_range(d);
    detection_t *scan = G_AddDetection(d);
    scan->serial = level.edict_serial;
    memset(scan->contacts, 0, sizeof(scan->contacts));
    FILTER_EDICTS(t, t->inuse && t != d && S_SpellIsEnemy(d, t)) {
        if (Vector2_distance(&d->s.origin2, &t->s.origin2) < range + t->collision)
            scan->contacts[t->s.number / 32] |= 1u << (t->s.number % 32);
    }
}

/* Recheck ownership of the ability so losing research immediately removes Magic Sentry. */
bool S_DetectorContact(edict_t const *detector, edict_t const *target) {
    detection_t const *scan = G_GetDetection(detector);
    uint32_t const n = target->s.number;
    return scan && target->serial <= scan->serial && (scan->contacts[n / 32] & (1u << (n % 32))) &&
        scan_range(detector) > 0;
}
