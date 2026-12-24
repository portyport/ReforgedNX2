/*
 * s_move_repulse.c — idle flying units push each other apart, as 1.29.2's do (UnitBalance repulse, issue #752).
 *
 * Measured in 1.29.2 on a flat map (docs/games/warcraft-3/flyer-repulse.md): four Gryphon Riders given one
 * GroupPointOrder arrive in its grid, 96 apart for their collision of 8, and drift to 150 apart within a second of
 * stopping; Gargoyles, Hippogryphs and Bat Riders do the same, and Frost Wyrms and Chimaeras (repulseParam 1) drift to
 * 205. Two Gryphons made 40 apart part at up to 130 a second each. Units of another player, ground units and units
 * flying an order neither push nor are pushed. Open Work Work read the four repulse columns and used none, so flyers
 * stood in the ground grid.
 *
 * Move owns it: the pass runs once a frame after every unit moved (G_SolveCollisions) and keeps no state, so a save
 * carries nothing for it.
 */

#include "g_local.h"

#define REPULSE_SPEED 125.0f // world units/s; 1.29.2's Gryphon pair parted at up to 132 a second each, Frost Wyrms 119
#define REPULSE_STILL 0.05f // world units; a smaller push is the distance reached, not a step

/* The distance each repulseParam pushes to, measured on 2 x 2 groups in 1.29.2: Gryphon Rider, Gargoyle,
 * Hippogryph and Bat Rider (0) end 150 apart, Frost Wyrm and Chimaera (1) 205. */
static float const repulse_dist[] = { 150.0f, 205.0f };

/* One repulsing unit of this frame's pass and the push summed for it; rebuilt every frame, never saved. */
typedef struct {
    edict_t *ent;
    vec2_t push;
} repulser_t;

static repulser_t repulse_list[MAX_ENTITIES];

/* A unit that pushes and is pushed: alive, shown, flying, idle (standing or holding position: 1.29.2 neither pushed
 * a Gryphon flying past an idle one nor moved it), with UnitBalance's repulse and a measured repulseParam.
 * TODO: repulseParam 2 and repulseGroup, the boats' and Juggernaut's, are not measured; those units do not push. */
static bool repulse_unit(edict_t const *ent) {
    UnitBalance_t const *row = ent->inuse ? ent->data.UnitBalance : NULL;
    return row && row->repulse && (ent->aiflags & AI_FLYING) && (ent->svflags & SVF_MONSTER) && !M_IsDead(ent) &&
        !(ent->s.renderfx & RF_HIDDEN) && ent->currentmove && ent->currentmove->think == ai_stand &&
        row->repulseParam >= 0 && row->repulseParam < sizeof(repulse_dist) / sizeof(*repulse_dist);
}

/* Each repulsing flyer steps away from its owner's repulsing flyers nearer than its repulseParam's distance: half the
 * shortfall from each, so a pair meets the distance from both sides, at most REPULSE_SPEED a second, and only onto a
 * point it may stand on. Every push is taken from where the units stood when the frame's pass began, so the edicts'
 * order changes nothing; two units on one point part along a line set by the lower edict number, so every client and
 * replay agrees. */
void S_MoveRepulse(void) {
    uint32_t count = 0;

    FOR_LOOP(i, globals.num_edicts)
        if (repulse_unit(g_edicts + i)) repulse_list[count++] = MAKE(repulser_t, .ent = g_edicts + i);
    FOR_LOOP(i, count) {
        edict_t const *self = repulse_list[i].ent;
        float const dist = repulse_dist[(uint32_t)self->data.UnitBalance->repulseParam];
        FOR_LOOP(j, count) {
            edict_t const *other = repulse_list[j].ent;
            vec2_t away = Vector2_sub(&self->s.origin2, &other->s.origin2);
            float d = Vector2_len(&away), side = self->s.number < other->s.number ? 1.0f : -1.0f;
            if (j == i || other->s.player != self->s.player || d >= dist) continue;
            if (d < REPULSE_STILL) {
                float const angle = (float)MIN(self->s.number, other->s.number);
                away = MAKE(vec2_t, side * cosf(angle), side * sinf(angle)), d = 1;
            }
            repulse_list[i].push = Vector2_mad(&repulse_list[i].push, (dist - d) * 0.5f / d, &away);
        }
    }
    FOR_LOOP(i, count) {
        edict_t *self = repulse_list[i].ent;
        vec2_t const *push = &repulse_list[i].push;
        float const len = Vector2_len(push);
        vec2_t dest;
        if (len < REPULSE_STILL) continue;
        dest = Vector2_mad(&self->s.origin2, MIN(len, REPULSE_SPEED * FRAMETIME / 1000.0f) / len, push);
        if (!M_MoveIsValid(self, &dest)) continue;
        self->s.origin2 = dest, self->s.origin.x = dest.x, self->s.origin.y = dest.y;
        gi.LinkEntity(self);
    }
}
