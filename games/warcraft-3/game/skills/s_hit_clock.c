#include "s_skills.h"
#include "s_hit_clock.h"
#include "s_channel_pulse.h"
#include "s_immolation.h"

/* A timer can cancel an attack, move a target or remove either unit before the hit. Keep only a candidate
 * deadline and the entity incarnation. The owning move must still agree when the clock gets there. */
typedef struct {
    uint32_t index, serial;
    uint64_t remaining;
    enum { HIT_MOVE, HIT_PULSE, HIT_WARD, HIT_SCAN, HIT_BLIGHT } kind;
} frameHit_t;

static frameHit_t frame_hits[MAX_ENTITIES * 4]; /* A detector can also attack, pulse and spread Blight in one frame. */
static uint32_t hit_count, next_hit;

/* More time left in this frame means an earlier hit. Equal hits retain entity order. */
static int hit_compare(void const *a, void const *b) {
    frameHit_t const *x = a, *y = b;
    if (x->remaining != y->remaining) return x->remaining > y->remaining ? -1 : 1;
    if (x->index == y->index) return (int)x->kind - (int)y->kind;
    return (int)x->index - (int)y->index;
}

/* Thinkers whose next step is due at freetime. #1791: a chain's 250 ms strikes can fall between two script callbacks in
 * this frame, as can a Tranquility's beats and its end (#3129). */
static bool thinks_at_freetime(edict_t const *ent) {
    return ent->think == chain_lightning_think || ent->think == S_ChannelPulseThink || ent->think == tranquility_think ||
        (ent->think == impale_wave_think && ent->class_id == IMPALE_ECHO_ID);
}

static bool hit_deadline(edict_t *ent, uint64_t *remaining) {
    if (thinks_at_freetime(ent)) {
        uint32_t const left = G_Time() - ent->freetime;
        if (left >= FRAMETIME) return false;
        *remaining = left * TIMER_TICKS_PER_MS;
        return true;
    }
    if (ent->think == S_SpellTargetApproachThink || ent->think == morph_end) return S_CastFrameDeadline(ent, remaining);
    if (!ent->currentmove || !G_UnitIsWorldActive(ent)) return false;
    if (ent->currentmove->proc == CAbilityBattlestations) return S_BoardFrameDeadline(ent, remaining);
    if (S_IsTimedBolt(ent)) {
        edict_t *target = S_SpellProjectileTarget(ent);
        if (!target || ent->velocity <= 0 || ent->spawn_time == G_Time()) return false;
        float const ms = Vector2_distance(&ent->s.origin2, &target->s.origin2) / ent->velocity;
        if (!(ms <= FRAMETIME)) return false;
        *remaining = FRAMETIME * TIMER_TICKS_PER_MS - (uint64_t)llroundf(ms * TIMER_TICKS_PER_MS);
        return true;
    }
    if (!S_InstantShotPending(ent)) return S_IdleShotDeadline(ent, remaining);
    uint32_t const left = G_Time() - ent->unit_state->attack_hit_time;
    if (left >= FRAMETIME) return false;
    *remaining = left * TIMER_TICKS_PER_MS;
    return true;
}

/* One scan per simulation frame, independent of how often the map's timers expire. */
void S_CollectFrameHits(void) {
    hit_count = next_hit = 0;
    S_BeginFrameRegen();
    FILTER_EDICTS(ent, ent->inuse) {
        uint64_t left;
        if (S_DetectorDeadline(ent, &left))
            frame_hits[hit_count++] = MAKE(frameHit_t, (uint32_t)(ent - globals.edicts), ent->serial, left, HIT_SCAN);
        if (S_BlightFrameDeadline(ent, &left))
            frame_hits[hit_count++] = MAKE(frameHit_t, (uint32_t)(ent - globals.edicts), ent->serial, left, HIT_BLIGHT);
        S_CollectFrameRegen(ent);
        if (S_FireDeadline(ent, &left))
            frame_hits[hit_count++] = MAKE(frameHit_t, (uint32_t)(ent - globals.edicts), ent->serial, left, HIT_PULSE);
        else if (S_WardDeadline(ent, &left))
            frame_hits[hit_count++] = MAKE(frameHit_t, (uint32_t)(ent - globals.edicts), ent->serial, left, HIT_WARD);
        if (!ent->currentmove && ent->think != S_SpellTargetApproachThink && ent->think != morph_end &&
            !thinks_at_freetime(ent)) continue;
        if (hit_deadline(ent, &left))
            frame_hits[hit_count++] = MAKE(frameHit_t, (uint32_t)(ent - globals.edicts), ent->serial, left, HIT_MOVE);
    }
    if (hit_count > 1) qsort(frame_hits, hit_count, sizeof(*frame_hits), hit_compare);
}

/* Insert a new deadline in the unplayed suffix, reclaiming spent entries and the unit's old slot
 * of that kind so repeated orders stay bounded. */
static void queue_hit(frameHit_t hit) {
    uint32_t count = 0;
    for (uint32_t i = next_hit; i < hit_count; i++) {
        if (frame_hits[i].index == hit.index && frame_hits[i].kind == hit.kind) continue;
        frame_hits[count++] = frame_hits[i];
    }
    next_hit = 0;
    hit_count = count + 1;
    while (count && hit_compare(&hit, &frame_hits[count - 1]) < 0) {
        frame_hits[count] = frame_hits[count - 1];
        count--;
    }
    frame_hits[count] = hit;
}

/* A timer can order a turn after collection. */
void S_QueueFrameMove(edict_t *unit) {
    uint64_t left;
    if (!level.timer_at || level.timer_at == level.time || !hit_deadline(unit, &left)) return;
    queue_hit(MAKE(frameHit_t, (uint32_t)(unit - globals.edicts), unit->serial, left, HIT_MOVE));
}

/* The Blight step after the one just taken, or the second one of a structure a timer made, when it falls in this frame. */
void S_QueueFrameBlight(edict_t *source) {
    uint64_t left;
    if (!level.timer_at || !S_BlightFrameDeadline(source, &left)) return;
    queue_hit(MAKE(frameHit_t, (uint32_t)(source - globals.edicts), source->serial, left, HIT_BLIGHT));
}

/* The next step of a unit's fires after the one just taken, or the first of one a timer lit, if it falls in this frame. */
void S_QueueFrameFire(edict_t *unit) {
    uint64_t left;
    if (!level.timer_at || !S_FireDeadline(unit, &left)) return;
    queue_hit(MAKE(frameHit_t, (uint32_t)(unit - globals.edicts), unit->serial, left, HIT_PULSE));
}

bool S_NextFrameHit(uint64_t *remaining) {
    if (next_hit == hit_count) return false;
    *remaining = frame_hits[next_hit].remaining;
    return true;
}

void S_RunFrameHit(void) {
    frameHit_t const hit = frame_hits[next_hit++];
    edict_t *ent = globals.edicts + hit.index;
    uint64_t left;
    if (!ent->inuse || ent->serial != hit.serial || G_IsDeferredFree(ent)) return;
    if (hit.kind == HIT_SCAN) {
        if (S_DetectorDeadline(ent, &left) && left == hit.remaining) S_ScanDetector(ent);
        return;
    }
    if (hit.kind == HIT_BLIGHT) {
        if (S_BlightFrameDeadline(ent, &left) && left == hit.remaining) S_BlightFrameStep(ent);
        return;
    }
    if (hit.kind == HIT_WARD) {
        if (S_WardDeadline(ent, &left) && left == hit.remaining) S_WardCheck(ent);
        return;
    }
    if (hit.kind == HIT_PULSE) {
        if (!S_FireDeadline(ent, &left) || left != hit.remaining) return;
        S_FireStep(ent);
        G_RunEventsNow(); /* a script heard of the damage at the frame's end, up to 0.1 s after a burn (#3216) */
        if (S_FireDeadline(ent, &left) && left < hit.remaining) S_QueueFrameFire(ent); /* never the same step again */
        return;
    }
    if (!hit_deadline(ent, &left) || left != hit.remaining || G_IsDeferredFree(ent->goalentity)) return;
    if (ent->currentmove && ent->currentmove->proc == CAbilityBattlestations) ent->currentmove->think(ent);
    else if (thinks_at_freetime(ent)) ent->think(ent);
    else if (ent->think == S_SpellTargetApproachThink) S_SpellTargetApproachThink(ent);
    else if (ent->think == morph_end) {
        bool const effect = !ent->freetime;
        morph_end(ent);
        if (effect) G_RunEventsNow(); /* #2193. The next map timer already saw the free EFFECT. */
    } else if (S_IsTimedBolt(ent)) {
        if (!G_MissileTargetHidden(ent)) ent->currentmove->endfunc(ent);
    } else if (S_InstantShotPending(ent)) S_ReleaseInstantShot(ent);
    else S_StartIdleShot(ent);
}
