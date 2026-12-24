/* world/unit_tint.c - the colour one player sees a unit in: its authored or scripted vertex colour with the tint and
 * the fade of its state over it. 1.29.2 draws a unit and its portrait in the same one (portrait-fade.j, #2943;
 * docs/games/warcraft-3/unit-vertex-color.md). Drawing leaves the authoritative vertex_color as it is; the simulation
 * takes the script's alpha from it once a state has drawn the unit (G_SettleUnitTint). */
#include "world/unit_tint.h"
#include "skills/s_skills.h"
#include "units/ghost_draw.h"

#define WC3_FADED_ALPHA 0.5f // of 1; 1.29.2 draws ethereal units, and for their owner invisible and melded ones, at half
#define WC3_PHASE_SHIFT_ALPHA 0.0f // of 1; a phase-shifted unit and its portrait vanish until it returns

/* Measured on a white model: 1.29.2 showed 94, 126, 62 at half alpha over black, and 19, 95, 254 (portrait-fade.j). */
static color32_t const ethereal_tint = { .r = 191, .g = 255, .b = 127, .a = 255 };
static color32_t const illusion_tint = { .r = 19, .g = 95, .b = 255, .a = 255 };

/* How a unit's states draw it. */
typedef struct {
    bool taken; // a state draws the unit, so the alpha a script gave it counts no more
    bool ethereal; // in the ethereal green, which takes the place of every other colour
    float alpha; // of 1; what the states leave of it
} unitLook_t;

/* How far the unit has faded into an invisibility, 0 to 1. Every invisibility ends at the same half, and two fades at
 * once go no further (a Banished unit with Permanent Invisibility); multiplying them drew such a unit at a quarter. */
static float unit_hidden(edict_t const *unit) {
    return S_UnitHasInvisibilityState(unit) ? 1.0f : MAX(S_WindWalkProgress((edict_t *)unit),
        MAX(S_PermanentInvisibilityProgress(unit), S_ShadowMeldProgress(unit)));
}

/* A burrowed Crypt Fiend is taken but whole: 1.29.2 shows it so to its owner (tint-morph.j, #2989), and it was drawn at
 * half here like the invisibility it shares its flag with. */
static unitLook_t unit_look(edict_t const *unit) {
    bool const dissolves = G_UnitIsDissipating(unit), burrowed = S_UnitIsBurrowed(unit);
    bool const ethereal = unit_hasstatusstate(unit, WC3_STATUS_STATE_ETHEREAL);
    bool const shifted = S_UnitHasStatus(unit, MAKEFOURCC('B','p','s','h'));
    float const hidden = !unit->unit_state || burrowed ? 0.0f : unit_hidden(unit);
    float const alpha = G_UnitDissipatePresentationAlpha(unit) * (shifted ? WC3_PHASE_SHIFT_ALPHA : 1.0f);
    return MAKE(unitLook_t, .taken = dissolves || burrowed || ethereal || shifted || hidden > 0.0f, .ethereal = ethereal,
        .alpha = alpha * (1.0f - (1.0f - WC3_FADED_ALPHA) * (ethereal ? 1.0f : hidden)));
}

bool G_UnitStateDraws(edict_t const *unit) { return !(unit->svflags & SVF_STATIC_SCENERY) && unit_look(unit).taken; }

/* Fix (#2989): 1.29.2 forgets a script's alpha once a state has drawn the unit, and shows it whole in the script's RGB
 * when the state is over. The alpha came back here. */
void G_SettleUnitTint(edict_t *unit) {
    if (unit->vertex_color.a == 255 || !G_UnitHasFlag(unit, UNIT_FLAG_VERTEX_COLOR_SET)) return;
    if (G_UnitStateDraws(unit)) unit->vertex_color.a = 255;
}

/* Hero dissipation, ethereal form, Phase Shift and the fade into invisibility show to every viewer who sees the unit;
 * only the illusion's blue is for the owner and shared vision. Fix (#2990): the fade was for the owner alone too, so an
 * enemy saw a Blademaster whole until he vanished. 1.29.2's enemy sees him fade to half, as his owner does
 * (wind-walk-view.j), and sees a unit with Permanent Invisibility that he detects at half.
 * Fix (#2989): a state's colour and alpha take the place of the script's or the type's, as in 1.29.2 (tint-order.j).
 * Multiplied, a unit a script made a quarter opaque was nearly gone while invisible, and Banish was no longer green on
 * a coloured unit. */
bool G_UnitTint(edict_t *viewer, edict_t const *unit, color32_t *out) {
    unitLook_t look = { .alpha = 1.0f };
    uint32_t player;
    color32_t color;
    bool tint;

    if (!unit || !unit->inuse || !out) return false;
    tint = G_UnitHasFlag(unit, UNIT_FLAG_VERTEX_COLOR_SET);
    color = tint ? unit->vertex_color : COLOR32_WHITE;
    /* Doodads and destructables never have any of these states, and they are most edicts (6,000 of 8,500 on Divide
     * and Conquer, each with an empty unit_state): asking every one of them for both statuses, for each recipient,
     * was over half the tint pass (#1269). */
    if (!(unit->svflags & SVF_STATIC_SCENERY)) look = unit_look(unit);
    if (look.ethereal) color = ethereal_tint;

    /* Most entities have no authored tint, no fade and are no illusion. Reject those before the potentially expensive
     * FoW/detector queries, which decide for all others. */
    if (!tint && look.alpha >= 1.0f && !(unit->aiflags & AI_ILLUSION)) return false;

    if (viewer && viewer->client) {
        player = viewer->client->ps.number;
        if (unit->s.player != player && !G_FowPlayerCanSeeEntity(player, unit)) return false;
        if ((unit->aiflags & AI_ILLUSION) &&
            (unit->s.player == player || G_FowPlayersShareVision(player, unit->s.player))) {
            color = illusion_tint;
            tint = true;
        }
    }

    if (!tint && look.alpha >= 1.0f) return false;
    if (look.taken) color.a = 255;
    color.a = (uint8_t)MIN(255, MAX(0, (int)((float)color.a * look.alpha + 0.5f)));
    *out = color;
    return true;
}
