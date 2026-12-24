#include "s_skills.h"
#include "s_hit_clock.h"

/* Timer-visible regeneration (#2172, #2453, #1890). Rebuild the list from
 * saved statuses, grid instances and active morphs each frame. */
typedef struct {
    uint32_t serial, frame;
    float rate;
    enum { MANA_NORMAL, MANA_DEFER, MANA_ADVANCE } mana;
    double carry;
} regenStep_t;

static regenStep_t regen_steps[MAX_ENTITIES];
static uint32_t active[MAX_ENTITIES], count;

void S_BeginFrameRegen(void) {
    FOR_LOOP(i, count) regen_steps[active[i]] = MAKE(regenStep_t, 0);
    count = 0;
}

bool S_FrameRegenPaid(edict_t const *ent) {
    regenStep_t const *step = regen_steps + ent->s.number;
    return step->rate > 0 && step->frame == G_Time() && step->serial == ent->serial;
}

static regenStep_t *regen_step(edict_t *ent) {
    regenStep_t *step = regen_steps + ent->s.number;
    if (!step->rate && !step->mana) active[count++] = ent->s.number;
    if (step->serial != ent->serial) *step = MAKE(regenStep_t, 0);
    step->serial = ent->serial;
    step->frame = G_Time();
    return step;
}

void S_TrackMorphMana(edict_t *caster, bool defer) {
    regen_step(caster)->mana = defer ? MANA_DEFER : MANA_ADVANCE;
}

bool S_ManaRegenDeferred(edict_t const *ent) {
    regenStep_t const *step = regen_steps + ent->s.number;
    return step->mana == MANA_DEFER && step->frame == G_Time() && step->serial == ent->serial;
}

static void track_regen(edict_t *ent, float rate) {
    if (rate <= 0) return;
    regenStep_t *step = regen_step(ent);
    step->rate = rate;
    step->carry = 0;
}

void S_CollectFrameRegen(edict_t *ent) {
    if (ent->think == S_SpellTargetApproachThink) S_CollectMorphMana(ent);
    if (!ent->unit_state || ent->health.value >= ent->health.max_value || ent->health.value <= 0) return;
    heroabilitystatus_t const *stun = unit_findstatus(ent, MAKEFOURCC('B','s','t','u'));
    if ((stun && stun->source_ability && G_AbilityCode(stun->source_ability) == MAKEFOURCC('A','U','i','n')) ||
        S_RegenGridHasBuff(ent, MAKEFOURCC('B','o','a','r')) || S_TranquilityRegen(ent) > 0.0f)
        track_regen(ent, G_HealthRegenRate(ent));
}

void S_StartWardRegen(edict_t *ent, float previous) {
    float const rate = G_HealthRegenRate(ent);
    if (rate <= 0 || previous < 0) return;
    if (!S_FrameRegenPaid(ent) && previous > 0)
        G_AddHealth(ent, previous * (FRAMETIME - (G_Time() - S_CastTime())) / 1000.0f);
    track_regen(ent, rate);
}

/* A source that ends between two frames: the rest of this one pays what is left. The unit stays on the list, so a rate
 * of nothing is the smallest above it. */
void S_EndFrameRegen(edict_t *ent) {
    if (S_FrameRegenPaid(ent)) regen_step(ent)->rate = MAX(G_HealthRegenRate(ent), FLT_MIN);
}

void S_AdvanceFrameRegen(uint64_t ticks) {
    if (!ticks) return;
    FOR_LOOP(i, count) {
        edict_t *ent = globals.edicts + active[i];
        regenStep_t *step = regen_steps + active[i];
        if (!ent->inuse || ent->serial != step->serial || ent->health.value <= 0 || G_IsDeferredFree(ent)) continue;
        if (step->mana == MANA_ADVANCE && G_UnitIsWorldActive(ent))
            G_RunManaRegen(ent, ticks / (1000.0f * TIMER_TICKS_PER_MS));
        if (!step->rate) continue;
        /* Many short timers must not round each increment down to zero. */
        double const hp = ent->health.value + step->carry + step->rate * (ticks / (1000.0 * TIMER_TICKS_PER_MS));
        /* 1.29.2 exposes only accrued HP. At 0.25 HP/s, 370 + 0.0025 reads
         * 370.0024719 before the burn, the float below the exact sum. */
        float const value = (float)hp;
        G_SetHealth(ent, MIN(value > hp ? nextafterf(value, 0) : value, ent->health.max_value));
        step->carry = hp >= ent->health.max_value ? 0 : hp - ent->health.value;
    }
}
