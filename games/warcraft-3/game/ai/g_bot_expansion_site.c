#include "g_local.h"
#include "skills/s_skills.h"

/*
 * Where a computer's expansion hall goes (#1605), measured in 1.29.2 with the stock human.ai expanding at once on Plunder
 * Isle (docs/games/warcraft-3/ai-expansion-site.md). Of the sites the Town Hall may stand on, its Peasant went
 * to the one nearest the mine on the 64-unit build grid, (-576,-512) off mine (1920,2752) and (512,576) off mine
 * (-1856,-2944): each the lower x of two sites 770.7 away. Open Work Work scanned 32-unit rings and took the first site.
 */

#define BOT_EXP_STEP 64.0f // world units; both of 1.29.2's expansion halls stood on the 64-unit build grid
#define BOT_EXP_CELLS 18 // 64-unit steps searched each way from the mine; 1152 units, 384 past the closest a hall may be
#define BOT_EXP_SIDE (2 * BOT_EXP_CELLS + 1) // grid sites on each side of the searched square

/* One site of the search: where, and how far from the mine. */
typedef struct {
    vec2_t at;
    float dist;
} botExpSite_t;

/* Nearest first; of two as near, the lower x (both measured pairs), then the lower y (BZ_COMPAT_GUESS: no measured pair
 * shared an x). */
static int bexp_compare(void const *pa, void const *pb) {
    botExpSite_t const *a = pa, *b = pb;
    if (a->dist != b->dist) return a->dist < b->dist ? -1 : 1;
    if (a->at.x != b->at.x) return a->at.x < b->at.x ? -1 : 1;
    return a->at.y < b->at.y ? -1 : a->at.y > b->at.y;
}

/* The grid sites round MINE a hall of HALL_ID may go to, nearest first, on the hall's own build grid. A hall that takes
 * gold back starts WC3_GOLD_MINE_MIN_DISTANCE out, as its placement allows no nearer; one that takes none (Necropolis,
 * Tree of Life) a step out, never on the mine's centre. Pathing, reach and the build order's own checks are the
 * caller's. */
vec2_t const *G_BotExpansionSites(vec2_t const *mine, uint32_t hall_id, uint32_t *count) {
    static botExpSite_t sites[BOT_EXP_SIDE * BOT_EXP_SIDE];
    static vec2_t out[BOT_EXP_SIDE * BOT_EXP_SIDE];
    float const min = S_UnitTypeReturnsGold(hall_id) ? WC3_GOLD_MINE_MIN_DISTANCE : BOT_EXP_STEP;
    uint32_t total = 0;
    FOR_LOOP(i, BOT_EXP_SIDE) FOR_LOOP(j, BOT_EXP_SIDE) {
        vec2_t at = { mine->x + ((int32_t)i - BOT_EXP_CELLS) * BOT_EXP_STEP, mine->y + ((int32_t)j - BOT_EXP_CELLS) * BOT_EXP_STEP };
        float dist;
        G_SnapBuildingPoint(hall_id, &at);
        if ((dist = Vector2_distance(&at, mine)) >= min) sites[total++] = MAKE(botExpSite_t, .at = at, .dist = dist);
    }
    qsort(sites, total, sizeof(*sites), bexp_compare);
    FOR_LOOP(i, total) out[i] = sites[i].at;
    *count = total;
    return out;
}
