/*
 * s_graveyard.c - the corpses a Graveyard lays round itself (Create Corpse, Agyd, #3076).
 *
 * 1.29.2 (tools/parity/probes/grave-slots.j): DataA places lie evenly on a circle of DataC, the first one north of the
 * building, the next ones clockwise. Every Cool the first free place gets a corpse of type UnitID, Neutral Passive's. With
 * all of them taken the clock stands until a corpse is gone, and a whole Cool starts then. The corpses do not decay while
 * the Graveyard stands; once it falls they start as fresh ones (grave-corpses.j).
 * Ours counted every corpse of that type nearby, a fallen Ghoul's or the next Graveyard's too, laid its own on a spiral of
 * DataB, the radius of the gravestones, gave them to the building's player and let them rot from the start.
 */

#include "s_skills.h"
#include "s_graveyard.h"
#include "units/corpse_decay.h"

#define ID_GRAVEYARD_CORPSE MAKEFOURCC('A', 'g', 'y', 'd')
#define GRAVEYARD_PLACES 32u // places, a bit each in graveyard_free_place; stock DataA is 5, more stay 32

/* What the ability's row says at the Graveyard's level. */
typedef struct {
    uint32_t unit, places, cool; /* corpse type, how many it keeps, milliseconds between two */
    float radius;
} graveyardRow_t;

/* False for a building that lays no corpses: dead, unfinished (a construction, or the self-link of an old one) or
 * without the ability's data. */
static bool graveyard_row(edict_t *graveyard, graveyardRow_t *row) {
    uint32_t const level = graveyard && !M_IsDead(graveyard) && !G_GetConstruction(graveyard) &&
        graveyard->build != graveyard ? G_UnitAbilityLevel(graveyard, ID_GRAVEYARD_CORPSE) : 0;
    if (!level) return false;
    float const cool = S_SpellNumber(ID_GRAVEYARD_CORPSE, ABILITY_NUMBER_COOLDOWN, level);
    row->unit = S_SpellUnitId(ID_GRAVEYARD_CORPSE, level);
    row->places = (uint32_t)MIN((float)GRAVEYARD_PLACES, MAX(0.0f, S_SpellData(ID_GRAVEYARD_CORPSE, level, 1)));
    row->radius = MAX(0.0f, S_SpellData(ID_GRAVEYARD_CORPSE, level, 3));
    row->cool = (uint32_t)(MAX(0.0f, cool) * 1000.0f);
    return row->unit && row->places && row->cool;
}

/* Whether the Graveyard laid this corpse and still keeps it from decaying. One that was raised and fell again, one a
 * Meat Wagon took and one a script told to go on decaying are nobody's. */
static bool graveyard_keeps(edict_t const *graveyard, edict_t const *corpse) {
    return corpse->inuse && corpse->owner == graveyard && (corpse->aiflags & AI_CORPSE_SUSPENDED) && M_IsDead(corpse);
}

/* The first place without a corpse, row->places when there is none. A corpse holds the place its bearing is nearest to:
 * one whose place was blocked lies a few cells beside it. */
static uint32_t graveyard_free_place(edict_t const *graveyard, graveyardRow_t const *row) {
    uint32_t taken = 0, count = 0;
    FILTER_EDICTS(corpse, graveyard_keeps(graveyard, corpse)) {
        vec2_t const off = Vector2_sub(&corpse->s.origin2, &graveyard->s.origin2);
        float const turn = 0.25f - atan2f(off.y, off.x) / (2.0f * (float)M_PI); /* clockwise from north, -0.25 to 0.75 */
        taken |= 1u << ((uint32_t)(lroundf(turn * (float)row->places) + (long)row->places) % row->places);
        count++;
    }
    if (count >= row->places) return row->places;
    FOR_LOOP(i, row->places) if (!(taken & (1u << i))) return i;
    return row->places;
}

static void graveyard_lay(edict_t *graveyard, graveyardRow_t const *row, uint32_t place) {
    float const angle = (float)M_PI / 2 - 2.0f * (float)M_PI * (float)place / (float)row->places;
    vec2_t const at = { graveyard->s.origin2.x + cosf(angle) * row->radius,
                        graveyard->s.origin2.y + sinf(angle) * row->radius };
    edict_t *corpse = unit_place(PLAYER_NEUTRAL_PASSIVE, row->unit, &at, 0.0f);
    if (!corpse) return;
    corpse->owner = graveyard;
    G_LayCorpse(corpse, false);
    if (corpse->inuse && !G_IsDeferredFree(corpse)) G_SuspendDecay(corpse, true); /* unless a region's filter removed it */
}

/* The Graveyard's clock: freetime is when the next corpse comes, 0 while every place is taken. */
void graveyard_think(edict_t *thinker) {
    edict_t *graveyard = S_SpellChannelOwner(thinker);
    graveyardRow_t row;
    if (!graveyard_row(graveyard, &row)) {
        G_FreeEdict(thinker);
        return;
    }
    if (thinker->freetime) {
        uint32_t place;
        if (G_Time() < thinker->freetime) return;
        if ((place = graveyard_free_place(graveyard, &row)) < row.places) graveyard_lay(graveyard, &row, place);
        thinker->freetime = 0;
    }
    if (graveyard_free_place(graveyard, &row) < row.places) thinker->freetime = G_Time() + row.cool;
}

/* One that has just come, by a script, lays its first corpse at once. A built one is finished long after it came and
 * waits a whole Cool first. */
static void graveyard_ensure(edict_t *graveyard) {
    graveyardRow_t row;
    if (!graveyard_row(graveyard, &row)) return;
    FILTER_EDICTS(ent, ent->inuse && ent->owner == graveyard && ent->think == graveyard_think) return;
    edict_t *thinker = S_SpellIdentityThinker(graveyard, ID_GRAVEYARD_CORPSE, NULL);
    if (!thinker) return;
    thinker->think = graveyard_think;
    thinker->freetime = G_Time() <= graveyard->spawn_time + FRAMETIME ? MAX(1u, G_Time()) : G_Time() + row.cool;
    graveyard_think(thinker);
}

/* Its place is free from now on, and wherever the wagon drops it, it decays like any other. */
void S_GraveyardCorpseTaken(edict_t *corpse) {
    if (!corpse->owner || !graveyard_keeps(corpse->owner, corpse) ||
        !G_UnitAbilityLevel(corpse->owner, ID_GRAVEYARD_CORPSE)) return;
    corpse->owner = NULL, corpse->aiflags &= ~AI_CORPSE_SUSPENDED;
}

BZ_ABILITY_PROC(CAbilityGraveyard) {
    if (msg == A_DEATH || msg == A_UNIT_REMOVE) /* nobody keeps them any longer */
        FILTER_EDICTS(corpse, graveyard_keeps(ent, corpse)) corpse->owner = NULL, G_FreshCorpse(corpse);
    if (msg != A_UPDATE) return false;
    graveyard_ensure(ent);
    return true;
}
