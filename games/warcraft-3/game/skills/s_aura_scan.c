/*
 * s_aura_scan.c - which edicts the aura provider scan (regen_aura_cache_update in s_hero_passives.c) visits (#2166).
 *
 * The scan runs on the first aura query of a frame and again after every S_AuraProviderOwnershipChanged in it: each
 * unit spawned (G_BindEntityData) and each ability a script adds or removes. On DotA 6.83c that is many scans a tick,
 * and a creep wave spawns tens of units in one, so walking every edict, several thousand destructables among them,
 * and resolving every unit's auras each time cost about a quarter of a wave tick.
 *
 * Only an edict with unit ability metadata, unit state or an aura art rawcode (the scan's visit says which) adds
 * anything to the scan. An edict becomes one only in G_InitEdict, G_BindEntityData or G_InitUnitState, which report
 * it here (S_AuraScanTouch), or by an aura art rawcode written on an effect those made. The visit sorts them: hot (an
 * aura provider, or an effect that may be bound) or cold (a unit owning no aura). A cold unit's auras come from the
 * owned-ability cache, which changes only through S_AuraProviderOwnershipChanged, and that touches it; so while the
 * cache is in use (always outside tests) a cold unit stays cold until touched and is carried over unvisited. A scan
 * therefore visits the last scan's hot edicts and the edicts touched since, in edict order, and builds what a full
 * walk would: the same providers and the same effect bindings, first in edict order.
 *
 * A full walk still runs after a reset (a new map, G_PoolsReset on a load, the ability data reloaded), when more
 * edicts were touched than fit, and when level.edict_serial moved by other than the spawns reported: it rebuilds the
 * lists. With every listed scan of the whole wc3-engine suite checked against a full walk, none differed.
 */
#include "s_skills.h"

#define AURA_SCAN_TOUCHED_MAX 1024 // edicts; touched between two scans; a creep wave spawns tens, more walk them all

/* The last scan's cold and hot edicts, ascending ([cur]), and the next scan's ([cur ^ 1]). */
static uint16_t scan_lists[2][2][MAX_ENTITIES];
static uint32_t scan_counts[2], scan_cur;
static uint16_t scan_touched[AURA_SCAN_TOUCHED_MAX];
static uint32_t scan_touch_count, scan_spawns, scan_serial;
static bool scan_valid;
#ifdef BZ_TESTS
static uint32_t test_scan_visits;
uint32_t S_TestAuraScanVisits(void) { return test_scan_visits; }
#endif

/* G_InitEdict (spawned), G_BindEntityData and G_InitUnitState: the edict may now be a candidate. */
void S_AuraScanTouch(edict_t const *ent, bool spawned) {
    scan_spawns += spawned;
    if (scan_touch_count < AURA_SCAN_TOUCHED_MAX) scan_touched[scan_touch_count] = (uint16_t)ent->s.number;
    scan_touch_count++;
}

void S_AuraScanReset(void) { scan_valid = false; scan_counts[0] = scan_counts[1] = scan_touch_count = scan_spawns = 0; }

static int aura_scan_order(void const *a, void const *b) { return (int)*(uint16_t const *)a - (int)*(uint16_t const *)b; }

/* One in-use edict below the edict count: visit it and file it cold or hot for the next scan. */
static void aura_scan_one(uint32_t e, uint32_t *n, auraScanClass_t (*visit)(edict_t *)) {
    edict_t *ent = g_edicts + e;
    auraScanClass_t cls;
    if (e >= (uint32_t)globals.num_edicts || !ent->inuse) return;
#ifdef BZ_TESTS
    test_scan_visits++;
#endif
    if ((cls = visit(ent)) != AURA_SCAN_NONE) scan_lists[scan_cur ^ 1][cls - 1][n[cls - 1]++] = (uint16_t)e;
}

/* Calls visit on every in-use edict that may take part, in edict order: with listed (the ability data has not changed
 * since the last scan) only the last scan's hot and cold edicts and the edicts touched since, the cold ones carried
 * over unvisited with skip_cold (the owned-ability cache is in use); otherwise every edict. Returns whether the scan
 * was listed. */
bool S_AuraScanWalk(bool listed, bool skip_cold, auraScanClass_t (*visit)(edict_t *)) {
    uint16_t const *cold = scan_lists[scan_cur][0], *hot = scan_lists[scan_cur][1];
    uint32_t n[2] = {0}, c = 0, h = 0, t = 0;
    listed = listed && scan_valid && scan_touch_count <= AURA_SCAN_TOUCHED_MAX &&
        level.edict_serial == scan_serial + scan_spawns;
    if (listed) {
        qsort(scan_touched, scan_touch_count, sizeof(*scan_touched), aura_scan_order);
        while (c < scan_counts[0] || h < scan_counts[1] || t < scan_touch_count) {
            uint32_t e = UINT_MAX;
            bool carry;
            if (c < scan_counts[0]) e = cold[c];
            if (h < scan_counts[1]) e = MIN(e, hot[h]);
            if (t < scan_touch_count) e = MIN(e, scan_touched[t]);
            carry = skip_cold && c < scan_counts[0] && cold[c] == e;
            while (c < scan_counts[0] && cold[c] == e) c++;
            for (; h < scan_counts[1] && hot[h] == e; h++) carry = false;
            for (; t < scan_touch_count && scan_touched[t] == e; t++) carry = false;
            if (carry) scan_lists[scan_cur ^ 1][0][n[0]++] = (uint16_t)e;
            else aura_scan_one(e, n, visit);
        }
    } else {
        FOR_LOOP(e, globals.num_edicts) aura_scan_one(e, n, visit);
    }
    scan_cur ^= 1, scan_counts[0] = n[0], scan_counts[1] = n[1], scan_touch_count = scan_spawns = 0;
    scan_serial = level.edict_serial, scan_valid = true;
    return listed;
}
