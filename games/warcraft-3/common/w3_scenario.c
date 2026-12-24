/*
 * w3_scenario.c - players and forces added to and taken from war3map.w3i as the Scenario dialog does
 * (w3_scenario.h, docs/editor/scenario.md). What a new player or force gets is read off the 187 1.29.2 maps
 * (maptool -scenario): every player has no ally priorities unless set, its name a war3map.wts entry "Spieler n"
 * ("Player n" in English maps), every force a name "Streitmacht n"; a map without custom forces has one force holding
 * every player (0xFFFFFFFF), and a start location stands at each player's start (1,059 of 1,065).
 */
#include "games/warcraft-3/common/w3_scenario.h"
#include "games/warcraft-3/common/w3_props.h"
#include "games/warcraft-3/common/w3_models.h"
#include <math.h>
#include <stdlib.h>

#define W3_NAME 64 // bytes; a new player's or force's name: a word of WorldEditStrings.txt and a number

/* The map's start location for a player, NULL when none stands. */
static dooUnit_t *W3_StartOf(unitsFile_t *units, uint32_t number) {
    for (uint32_t i = 0; units && i < ARRAY_COUNT(units->units); i++)
        if (units->units[i].id == (uint32_t)W3_START_LOCATION && units->units[i].player == number) return &units->units[i];
    return NULL;
}

/* A placement's own arrays, before it leaves war3mapUnits.doo. */
static void W3_FreeUnit(dooUnit_t *u) {
    FOR_EACH_ARRAY(dooDropSet_t, d, u->drops) free(d->items);
    free(u->drops), free(u->items), free(u->abilities), free(u->randTable);
}

uint32_t W3_ForceMembers(w3iFile_t const *w3i, w3iForce_t const *f) {
    uint32_t n = 0;
    FOR_EACH_ARRAY(w3iPlayer_t, p, w3i->playerList) n += (f->players >> p->number) & 1;
    return n;
}

void W3_SetForce(w3iFile_t *w3i, uint32_t number, uint32_t index) {
    FOR_LOOP(i, ARRAY_COUNT(w3i->forces))
        w3i->forces[i].players = i == index ? w3i->forces[i].players | 1u << number : w3i->forces[i].players & ~(1u << number);
}

/* Whether another player starts, or has a start location, less than a start location's side from the spot. */
static bool W3_StartTaken(w3iFile_t const *w3i, unitsFile_t const *units, uint32_t number, float const at[2], float side) {
    FOR_EACH_ARRAY(w3iPlayer_t, q, w3i->playerList)
        if (q->number != number && fabsf(q->start[0] - at[0]) < side && fabsf(q->start[1] - at[1]) < side) return true;
    FOR_EACH_ARRAY(dooUnit_t, u, units->units)
        if (u->id == (uint32_t)W3_START_LOCATION && u->player != number && fabsf(u->pos[0] - at[0]) < side && fabsf(u->pos[1] - at[1]) < side) return true;
    return false;
}

/* The spots a start location's side apart are tried in squares around the camera bounds' centre, the centre first,
 * so the first player's stands in the middle and the next ones around it, none on another: a start location on
 * another starts two town halls in one place. Once every spot inside the bounds is taken, the centre it is (logged). */
bool W3_PlaceStart(w3iFile_t *w3i, unitsFile_t *units, uint32_t number, w3UnitSite_t const *start) {
    float const *c = w3i->camera, centre[2] = { (c[0] + c[2]) / 2, (c[1] + c[3]) / 2 };
    float const side = (start->foot ? (float)start->foot->width : 1) * W3_PATH_CELL;
    int32_t const rings = (int32_t)(MAX(c[2] - c[0], c[3] - c[1]) / 2 / side);
    float at[2] = { centre[0], centre[1] };
    w3iPlayer_t *pl = NULL;
    uint32_t seed = 1;
    bool found = false;
    w3UnitSite_t site = *start;
    FOR_EACH_ARRAY(w3iPlayer_t, q, w3i->playerList) if (q->number == number) pl = q;
    if (!pl) return fprintf(stderr, "w3_scenario: player %u is not the map's; no start location for it\n", number), false;
    for (int32_t r = 0; r <= rings && !found; r++) for (int32_t y = -r; y <= r && !found; y++) for (int32_t x = -r; x <= r && !found; x++) {
        if (MAX(abs(x), abs(y)) != r) continue; /* the square's edge: its inside was tried */
        at[0] = centre[0] + (float)x * side, at[1] = centre[1] + (float)y * side;
        found = at[0] >= c[0] && at[0] <= c[2] && at[1] >= c[1] && at[1] <= c[3] && !W3_StartTaken(w3i, units, number, at, side);
    }
    if (!found) {
        fprintf(stderr, "w3_scenario: no free spot for player %u's start location; it stands at the centre\n", number);
        at[0] = centre[0], at[1] = centre[1];
    }
    site.player = number;
    dooUnit_t u = W3_NewUnit(&site, at, &seed);
    FOR_EACH_ARRAY(dooUnit_t, o, units->units) u.editorId = MAX(u.editorId, o->editorId + 1);
    dooUnit_t *more = realloc(units->units, (ARRAY_COUNT(units->units) + 1) * sizeof(*more));
    if (!more) return fprintf(stderr, "w3_scenario: out of memory for player %u's start location\n", number), false;
    units->units = more, more[ARRAY_COUNT(units->units)++] = u;
    memcpy(pl->start, u.pos, sizeof(pl->start)); /* the grid's spot, where the game starts the player */
    return true;
}

bool W3_AddPlayer(w3iFile_t *w3i, wtsFile_t *wts, unitsFile_t *units, w3NewPlayer_t const *p) {
    char name[W3_NAME];
    uint32_t at = 0;
    FOR_EACH_ARRAY(w3iPlayer_t, q, w3i->playerList) {
        if (q->number == p->number) return fprintf(stderr, "w3_scenario: player %u is the map's already\n", p->number), false;
        at += q->number < p->number;
    }
    if (p->number >= W3_NeutralSlot(w3i))
        return fprintf(stderr, "w3_scenario: player %u is past the map's player slots\n", p->number), false;
    w3iPlayer_t *list = realloc(w3i->playerList, (ARRAY_COUNT(w3i->playerList) + 1) * sizeof(*list));
    if (!list) return fprintf(stderr, "w3_scenario: out of memory for a player\n"), false;
    w3i->playerList = list;
    memmove(list + at + 1, list + at, (ARRAY_COUNT(w3i->playerList) - at) * sizeof(*list));
    ARRAY_COUNT(w3i->playerList)++;
    dooUnit_t const *start = W3_StartOf(units, p->number);
    float const centre[2] = { (w3i->camera[0] + w3i->camera[2]) / 2, (w3i->camera[1] + w3i->camera[3]) / 2 };
    bool ok = true;
    list[at] = (w3iPlayer_t){ .number = p->number, .type = p->type, .race = p->race };
    memcpy(list[at].start, start ? start->pos : centre, sizeof(list[at].start));
    if (!start && p->start && units) ok = W3_PlaceStart(w3i, units, p->number, p->start);
    snprintf(name, sizeof(name), "%s %u", p->word ? p->word : "", p->number + 1);
    ok &= W3_SetText(&list[at].name, wts, name);
    bool held = false;
    FOR_EACH_ARRAY(w3iForce_t, f, w3i->forces) held |= (f->players >> p->number) & 1;
    if (!held && ARRAY_COUNT(w3i->forces)) w3i->forces[0].players |= 1u << p->number;
    if (!ok) fprintf(stderr, "w3_scenario: out of memory for player %u's name or start location\n", p->number);
    return ok;
}

bool W3_RemovePlayer(w3iFile_t *w3i, unitsFile_t *units, uint32_t number) {
    uint32_t const bit = 1u << number, n = ARRAY_COUNT(w3i->playerList);
    FOR_LOOP(i, n) {
        if (w3i->playerList[i].number != number) continue;
        free(w3i->playerList[i].name);
        memmove(&w3i->playerList[i], &w3i->playerList[i + 1], (n - i - 1) * sizeof(w3iPlayer_t));
        ARRAY_COUNT(w3i->playerList)--;
        FOR_EACH_ARRAY(w3iForce_t, f, w3i->forces) if (f->players != ~0u) f->players &= ~bit;
        FOR_EACH_ARRAY(w3iPlayer_t, p, w3i->playerList) p->allyLow &= ~bit, p->allyHigh &= ~bit;
        for (dooUnit_t *u; (u = W3_StartOf(units, number));) {
            W3_FreeUnit(u);
            memmove(u, u + 1, (size_t)(units->units + ARRAY_COUNT(units->units) - u - 1) * sizeof(*u));
            ARRAY_COUNT(units->units)--;
        }
        return true;
    }
    return false;
}

bool W3_AddForce(w3iFile_t *w3i, wtsFile_t *wts, cstring_t word) {
    char name[W3_NAME];
    w3iForce_t *list = realloc(w3i->forces, (ARRAY_COUNT(w3i->forces) + 1) * sizeof(*list));
    if (!list) return fprintf(stderr, "w3_scenario: out of memory for a force\n"), false;
    w3i->forces = list;
    w3iForce_t *f = &list[ARRAY_COUNT(w3i->forces)++];
    *f = (w3iForce_t){ 0 };
    snprintf(name, sizeof(name), "%s %u", word ? word : "", ARRAY_COUNT(w3i->forces));
    if (W3_SetText(&f->name, wts, name)) return true;
    return fprintf(stderr, "w3_scenario: out of memory for a force's name\n"), false;
}

bool W3_RemoveForce(w3iFile_t *w3i, uint32_t index) {
    uint32_t const n = ARRAY_COUNT(w3i->forces);
    if (index >= n || W3_ForceMembers(w3i, &w3i->forces[index])) return false;
    free(w3i->forces[index].name);
    memmove(&w3i->forces[index], &w3i->forces[index + 1], (n - index - 1) * sizeof(w3iForce_t));
    ARRAY_COUNT(w3i->forces)--;
    return true;
}
