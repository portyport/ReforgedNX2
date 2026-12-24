#include "s_skills.h"
#include "s_carrion_order.h"
#include "s_channel_pulse.h"
#include "s_pulse_marks.h"

#define WAVE_DAMAGE_PHASE 0x80000000u // flag in a wave thinker's variation; set while the falling wave is still to hit
#define WAVE_LEVEL_MASK   0x7fffffffu // mask of a wave thinker's variation; the ability level
#define WAVE_FALL_MS 900u // milliseconds; Blizzard's shards and Rain of Fire's meteors fall before a wave hits, inside the
                          // Cast interval: 1.29.2 hits 0.9 s after the EFFECT for both (Warsmash's 0.8 s was a frame short; #1821)

static uint32_t wave_level(edict_t const *ent) {
    uint32_t const level = ent ? ent->variation & WAVE_LEVEL_MASK : 0;
    return level ? level : 1;
}

#define ID_CARRION_WAVE_HIT MAKEFOURCC('C','W','h','t')
#define ID_CARRION_SWARM MAKEFOURCC('A','U','c','s')
#define ID_BREATH_OF_FIRE MAKEFOURCC('A','N','b','f')
#define ID_BREATH_OF_FROST MAKEFOURCC('A','C','b','f')

/* A breath's cone (Breath of Fire, Breath of Frost, #3095): it widens from its first circle, unlike a wave's band. */
static bool wave_is_breath(uint32_t ability) {
    uint32_t const code = G_AbilityCode(ability);
    return code == ID_BREATH_OF_FIRE || code == ID_BREATH_OF_FROST;
}
#define CARRION_SWARM_MARKER_SECONDS 0.13f // seconds; #1786, first off poll about 0.13 after last contact
static uint32_t carrion_wave_identity;
static float carrion_clamp(float value, float low, float high) { return MIN(high, MAX(low, value)); }

static bool carrion_wave_visited(edict_t *wave, edict_t *target) {
    carrionWave_t *state = G_GetCarrionWave(wave);
    if (!state) return false;
    FILTER_EDICTS(marker, marker->class_id == ID_CARRION_WAVE_HIT &&
                  marker->owner == wave && marker->goalentity == target &&
                  marker->resources == target->spawn_time &&
                  marker->damage == wave->spawn_time && marker->variation == state->identity)
        return true;
    return false;
}

/* #1786. Breath registers a hit even without Haze. Read the wave's saved hit record so this
 * marker cannot start a burn, replace an ignition or outlive the wave that owns it. */
bool S_BreathWaveHit(edict_t *target) {
    FILTER_EDICTS(hit, hit->inuse && hit->class_id == ID_CARRION_WAVE_HIT && hit->goalentity == target &&
                  hit->resources == target->spawn_time) {
        edict_t *wave = hit->owner;
        carrionWave_t const *state = G_GetCarrionWave(wave);
        if (state && hit->damage == wave->spawn_time && hit->variation == state->identity &&
            G_AbilityCode(state->ability) == ID_BREATH_OF_FIRE &&
            S_SpellTargetHasToken(S_SpellBuffId(state->ability, state->level), "BNbf", NULL)) return true;
    }
    return false;
}

static bool carrion_wave_mark_visited(edict_t *wave, edict_t *target) {
    edict_t *marker = G_Spawn();
    carrionWave_t *wave_state = G_GetCarrionWave(wave);
    if (!marker) return false;
    if (!wave_state) { G_FreeEdict(marker); return false; }
    marker->class_id = ID_CARRION_WAVE_HIT;
    marker->svflags |= SVF_NOCLIENT;
    marker->owner = wave;
    marker->damage = wave->spawn_time;
    marker->variation = wave_state->identity;
    marker->goalentity = target;
    marker->resources = target->spawn_time;
    return true;
}

static void carrion_wave_finish(edict_t *wave) {
    carrionWave_t *state = G_GetCarrionWave(wave);
    uint32_t i;
    for (i = 0; i < globals.num_edicts; i++) {
        edict_t *marker = &globals.edicts[i];
        if (!marker->inuse || marker->class_id != ID_CARRION_WAVE_HIT || marker->owner != wave) continue;
        if (marker->damage == wave->spawn_time && state && marker->variation == state->identity)
            G_FreeEdict(marker);
    }
    G_FreeEdict(wave);
}

void carrion_wave_think(edict_t *wave);

static bool blizzard_hits(edict_t *ent, edict_t *target) {
    edict_t *caster = ent->owner;
    return target->inuse && target != caster && S_SpellIsAliveTarget(target) &&
           S_SpellAllowsAreaTargetLevel(ent->class_id, wave_level(ent), caster, target) &&
           (G_UnitTargetType(target) == TARG_GROUND || G_UnitTargetType(target) == TARG_AIR || G_UnitIsStructure(target)) &&
           S_SpellInArea(target, &ent->s.origin2, ent->collision);
}

/* Blizzard counts every eligible target against DataF's per-wave cap, then
 * applies DataD only to structures.  Keep this separate from generic area
 * spells because the building multiplier is specific to Blizzard's fields. */
static void blizzard_wave_damage(edict_t *ent) {
    edict_t *caster = ent->owner;
    uint32_t level = wave_level(ent), ntargets = 0;
    float damage = MAX(1.0f, S_SpellData(ent->class_id, level, 2));
    float maxtotal = ent->velocity;
    float building_scale = S_SpellData(ent->class_id, level, 4);
    cstring_t const marker = S_SpellBuffToken(S_SpellBuffId(ent->class_id, level), 1);

    FILTER_EDICTS(target, blizzard_hits(ent, target)) ntargets++;
    if (maxtotal > 0.0f && ntargets && damage * (float)ntargets > maxtotal)
        damage = MAX(1.0f, maxtotal / (float)ntargets);

    FILTER_EDICTS(target, blizzard_hits(ent, target)) {
        float const amount = damage * (G_UnitIsStructure(target) ? building_scale : 1.0f);
        waveHit_t const hit = { .wave = ent, .buff = marker, .rank = level, .secs = S_UnitInvulnerable(target) ? 0.0f : ent->wait };
        if (amount > 0.0f && S_WaveLands(target, &hit)) S_SpellDamage(target, caster, amount);
    }
}

/* Shard art is presentation only.  Use the authored DataC count and the
 * server RNG so visual placement cannot change which units receive damage. */
static void blizzard_spawn_shards(edict_t *ent) {
    uint32_t level = wave_level(ent);
    uint32_t shards = (uint32_t)MAX(0.0f, S_SpellData(ent->class_id, level, 3));
    cstring_t effect_id = G_AbilityLevel(ent->class_id, level)->efctID;
    uint32_t effect_code = effect_id && strlen(effect_id) >= 4 ? FS_SLKKey(effect_id) : ent->class_id;
#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 keeps Blizzard's shard art and sounds under XHbz in
     * HumanAbilityFunc.txt, before AHbz gained the AbilityData EfctID field. */
    if ((!effect_id || strlen(effect_id) < 4) && G_AbilityCode(ent->class_id) == MAKEFOURCC('A','H','b','z'))
        effect_code = MAKEFOURCC('X','H','b','z');
#endif

    FOR_LOOP(i, shards) {
        float angle = ((float)G_Rand() / (float)G_RAND_MAX) * 2.0f * (float)M_PI;
        float distance = ((float)G_Rand() / (float)G_RAND_MAX) * ent->collision;
        vec2_t point = ent->s.origin2;
        point.x += cosf(angle) * distance;
        point.y += sinf(angle) * distance;
        /* Blizzard's shard EffectArt belongs to its authored EfctID object
         * (XHbz in stock data), not to the casting ability alias itself. */
        G_SpawnAbilityEffectAtPoint(effect_code, WC3_EFFECT_EFFECT, 0, &point, true);
        /* Warsmash emits the EfctID object's Effectsound once per shard.
         * Keep audio presentation on the same authored object as EffectArt. */
        G_PlayAbilityEffectSound(effect_code, &point);
    }
}

/* Blizzard and Rain of Fire. Warsmash splits each Blizzard wave into presentation and impact: the
 * authored shards appear first, then their gameplay damage lands 0.8s
 * later.  Keep the phase on the already-serialized variation field so a
 * live channel needs no new save-field or callback-table entry.
 * Wave k's shards fall k x `wait` (the row's Cast) after the channel began and
 * the channel ends at waves x `wait`: the shard fall is a lead inside the
 * interval. This used to wait a full Cast after each impact, 1.8 s a wave and
 * about 12 s for six, where 1.29.2's rows give one wave per second. Absolute
 * deadlines keep frame jitter from stretching the channel. */
static void area_wave_step(edict_t *ent, void (*present)(edict_t *), void (*hit)(edict_t *)) {
    uint32_t const interval = (uint32_t)MAX(FRAMETIME, ent->wait * 1000.0f);
    uint32_t const fall = MIN(WAVE_FALL_MS, interval);

    if (!S_SpellChannelActive(ent)) { S_SpellEndChannel(ent); return; }
    while (ent->freetime <= G_Time()) {
        if (ent->variation & WAVE_DAMAGE_PHASE) {
            hit(ent);
            ent->variation &= WAVE_LEVEL_MASK;
            if (ent->resources > 0)
                ent->resources--;
            ent->freetime += interval - fall;
            if (!S_SpellChannelActive(ent)) { S_SpellEndChannel(ent); return; }
        } else if (!ent->resources) {
            S_SpellEndChannel(ent);
            return;
        } else {
            present(ent);
            ent->variation |= WAVE_DAMAGE_PHASE;
            ent->freetime += fall;
        }
    }
}

void blizzard_think(edict_t *ent) { area_wave_step(ent, blizzard_spawn_shards, blizzard_wave_damage); }

static bool shockwave_target(edict_t *target, edict_t *caster, uint32_t code, uint32_t level) {
    return target->inuse && target != caster && S_SpellIsAliveTarget(target) && S_SpellIsEnemy(caster, target) &&
           S_SpellAllowsAreaTargetLevel(code, level, caster, target);
}

/* The hit marks of `wave` as one flag per edict slot, rebuilt in one pass from the saved marker edicts; markers
 * allocated during this frame's impacts cannot affect its candidates. NULL when out of memory. */
static uint8_t *carrion_wave_visited_map(edict_t *wave, carrionWave_t const *state, uint32_t count) {
    uint8_t *visited = calloc(count, sizeof(*visited));
    if (!visited) return NULL;
    FOR_LOOP(i, count) {
        edict_t const *mark = &globals.edicts[i];
        if (mark->inuse && mark->class_id == ID_CARRION_WAVE_HIT && mark->owner == wave &&
            mark->damage == wave->spawn_time && mark->variation == state->identity && mark->goalentity &&
            mark->goalentity >= globals.edicts && mark->goalentity < globals.edicts + count &&
            mark->resources == mark->goalentity->spawn_time)
            visited[mark->goalentity - globals.edicts] = 1;
    }
    return visited;
}

static float carrion_wave_width(carrionWave_t const *state, float distance) {
    return state->initial_width + (state->final_width - state->initial_width) *
        carrion_clamp(distance / MAX(0.001f, state->travel_distance), 0.0f, 1.0f);
}

/* Return the target's projected distance for cap order. The Dreadlord's wave
 * sweeps a widening circle whose centre leads its projectile by one Area. */
static bool carrion_wave_candidate(edict_t *wave, edict_t *caster, carrionWave_t *state,
                                   edict_t *target, vec2_t const *start, float step,
                                   carrionCandidate_t *hit, bool visited_cached) {
    vec2_t offset;
    float along, across, width;

    /* Fix (#1809): the row's target list decides mechanical units (AUcs `ground,air` takes them); every mechanical
     * unit was dropped on top of it, where 1.29.2's wave hit a Siege Engine as it hit a Footman. */
    if (!S_SpellIsAliveTarget(target) || target == caster ||
        !S_SpellAllowsAreaTargetLevel(state->ability, state->level, caster, target) ||
        !S_SpellIsEnemy(caster, target) ||
        G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE) ||
        (!visited_cached && carrion_wave_visited(wave, target))) return false;

    *hit = MAKE(carrionCandidate_t, .index = target - globals.edicts, .serial = target->serial);
    offset = Vector2_sub(&target->s.origin2, start);
    along = Vector2_dot(&offset, &state->direction);
    if (state->ability == ID_CARRION_SWARM || wave_is_breath(state->ability)) {
        float const section = carrion_clamp(along - state->initial_width, 0.0f, step);
        vec2_t const center = Vector2_mad(start, state->initial_width + section, &state->direction);
        width = carrion_wave_width(state, state->travelled + section);
        if (state->travelled + along < 0.0f ||
            Vector2_distance(&target->s.origin2, &center) > width + MAX(0.0f, target->collision)) return false;
        if (state->ability == ID_CARRION_SWARM) {
            swarm_contact_cell(hit, center, width);
            if (!step) along = 0.0f; /* All contacts in the launch circle are simultaneous. */
        }
    } else {
        if (along < 0.0f || along > step) return false;
        across = offset.x * state->direction.y - offset.y * state->direction.x;
        width = carrion_wave_width(state, state->travelled + along);
        if (fabsf(across) > width + MAX(0.0f, target->collision)) return false;
    }
    hit->along = along;
    return true;
}

static void carrion_wave_hit(edict_t *wave, edict_t *caster, carrionWave_t *state,
                             edict_t *target, cstring_t buff, float share) {
    float applied;
    if (state->capped && state->remaining_damage <= 0.0f) return;
    if (state->capped) share = MIN(share, state->remaining_damage);
    if (state->ability != ID_CARRION_SWARM) share = (float)(int)share;
    if (share <= 0) return;
    if (!carrion_wave_mark_visited(wave, target)) return;
    if (buff && !S_UnitInvulnerable(target))
        (void)S_SpellApplyTimedStatus(target, buff, state->level, CARRION_SWARM_MARKER_SECONDS);
    applied = S_ApplySpellDamage(target, caster, share);
    if (applied <= 0) return;
    /* #2478: hero resistance leaves part of the Swarm budget for the next contact. */
    if (state->ability != ID_CARRION_SWARM) applied = share;
    if (state->capped) state->remaining_damage = MAX(0.0f, state->remaining_damage - applied);
    if (G_AbilityCode(state->ability) == ID_BREATH_OF_FIRE)
        S_BrewmasterBreathHit(caster, target, state);
    else if (G_AbilityCode(state->ability) == ID_BREATH_OF_FROST)
        S_BreathOfFrostHit(caster, target, state->ability, state->level);
}

static void wave_refresh_marker(edict_t *wave, carrionWave_t const *state, cstring_t buff,
                                        vec2_t const *start, float step, uint8_t const *visited, uint32_t count) {
    /* Shockwave's start already includes the initial radius. */
    float const offset = state->ability == ID_CARRION_SWARM ? state->initial_width : 0;
    vec2_t const center = Vector2_mad(start, offset + step, &state->direction);
    float const width = carrion_wave_width(state, state->travelled + step);
    FOR_LOOP(i, count) {
        edict_t *unit = &globals.edicts[i];
        if (!S_SpellIsAliveTarget(unit) || Vector2_distance(&unit->s.origin2, &center) > width + MAX(0.0f, unit->collision))
            continue;
        if (visited ? visited[i] : carrion_wave_visited(wave, unit)) {
            if (state->ability == ID_CARRION_SWARM)
                S_SpellApplyTimedStatus(unit, buff, state->level, CARRION_SWARM_MARKER_SECONDS);
            else if (!S_UnitInvulnerable(unit))
                S_SpellApplyTimedStatus(unit, buff, state->level, FRAMETIME / 1000.0f);
        }
    }
}

static void carrion_wave_sweep(edict_t *wave, edict_t *caster, carrionWave_t *state, vec2_t const *start, float step) {
    uint32_t const count = globals.num_edicts;
    uint32_t eligible = 0;
    float share = state->damage_per_target;
    bool const split = state->ability == ID_CARRION_SWARM && state->capped;
    carrionCandidate_t *candidates = malloc((size_t)count * sizeof(*candidates));
    uint8_t *visited = carrion_wave_visited_map(wave, state, count);
    cstring_t const buff = state->ability == ID_CARRION_SWARM ? S_SpellBuffId(state->ability, state->level) : NULL;
    if (buff && step > 0.0f && (!state->capped || state->remaining_damage > 0.0f))
        wave_refresh_marker(wave, state, buff, start, step, visited, count);
    if (candidates && visited) {
        FOR_LOOP(i, count) {
            edict_t *target = &globals.edicts[i];
            if (!visited[i] && carrion_wave_candidate(wave, caster, state, target, start, step, &candidates[eligible], true))
                eligible++;
        }
        qsort(candidates, eligible, sizeof(*candidates), carrion_candidate_compare);
        FOR_LOOP(i, eligible) {
            edict_t *target = &globals.edicts[candidates[i].index];
            carrionCandidate_t check;
            if (state->capped && state->remaining_damage <= 0.0f) break;
            /* Split the remaining budget once, before the first callback of the group. */
            if (split && (!i || candidates[i].along != candidates[i-1].along)) {
                uint32_t end = i + 1;
                while (end < eligible && candidates[end].along == candidates[i].along) end++;
                share = MIN(state->damage_per_target, state->remaining_damage / (end - i));
            }
            if (!target->inuse || target->serial != candidates[i].serial ||
                !carrion_wave_candidate(wave, caster, state, target, start, step, &check, true)) continue;
            carrion_wave_hit(wave, caster, state, target, buff, share);
        }
    } else {
        /* Preserve spell delivery on allocation failure. */
        carrionCandidate_t prev = {0};
        bool have_previous = false;
        for (;;) {
            carrionCandidate_t best = {0};
            uint32_t tied = 0;
            if (state->capped && state->remaining_damage <= 0.0f) break;
            FOR_LOOP(i, count) {
                edict_t *target = &globals.edicts[i];
                carrionCandidate_t hit;
                if (!carrion_wave_candidate(wave, caster, state, target, start, step, &hit, false)) continue;
                if (have_previous && carrion_candidate_compare(&hit, &prev) <= 0) continue;
                if (!tied || hit.along < best.along) tied = 1, best = hit;
                else if (hit.along == best.along) {
                    tied++;
                    if (carrion_candidate_compare(&hit, &best) < 0) best = hit;
                }
            }
            if (!tied) break;
            if (split && (!have_previous || prev.along != best.along))
                share = MIN(state->damage_per_target, state->remaining_damage / tied);
            carrion_wave_hit(wave, caster, state, &globals.edicts[best.index], buff, share);
            prev = best;
            have_previous = true;
        }
    }
    free(candidates);
    free(visited);
}

void carrion_wave_think(edict_t *wave) {
    carrionWave_t *state = G_GetCarrionWave(wave);
    edict_t *caster;
    vec2_t start;
    float step;
    if (!state || !(caster = wave->owner) || !caster->inuse || caster->spawn_time != state->caster_spawn_time) {
        carrion_wave_finish(wave); return;
    }
    if (state->travelled >= state->travel_distance || state->speed <= 0.0f) {
        carrion_wave_finish(wave); return;
    }
    start = state->previous_position;
    step = MIN(Vector2_distance(&wave->s.origin2, &start), state->travel_distance - state->travelled);
    if (step <= 0.001f) return;
    carrion_wave_sweep(wave, caster, state, &start, step);
    state->travelled += step;
    state->previous_position = wave->s.origin2;
    wave->think = carrion_wave_think;
    if (state->travelled >= state->travel_distance) carrion_wave_finish(wave);
}

/* The shared physics projectile path keeps Crushing Wave presentation moving
 * and interpolated like other Warcraft missiles. Land exactly at the authored
 * DataC endpoint on the final physics step; carrion_wave_think then processes
 * the final swept segment before retiring the projectile. */
static void carrion_wave_arrive(edict_t *wave) {
    channel_t *cast = G_GetChannel(wave);
    if (!cast) return;
    wave->s.origin2 = cast->origin;
    wave->s.origin.x = cast->origin.x;
    wave->s.origin.y = cast->origin.y;
    wave->s.origin.z = CM_GetHeightAtPoint(cast->origin.x, cast->origin.y);
    gi.LinkEntity(wave);
}

static umove_t carrion_wave_visual_move = {
    .animation = "Stand",
    .endfunc = carrion_wave_arrive
};

/* Sends a wave edict whose carrionWave_t is filled in from its previous_position along its direction for its
 * travel_distance at its speed: the missile flies there and lands on the end (carrion_wave_arrive). The shared
 * missile mover travels in 3D toward the support surface, so its velocity is scaled to keep Missilespeed the
 * horizontal ground speed when the start and the end differ in height. False when the channel cannot be added. */
static bool carrion_wave_launch(edict_t *missile, edict_t *caster) {
    carrionWave_t const *state = G_GetCarrionWave(missile);
    channel_t *cast = G_AddChannel(missile);
    vec3_t endpoint;
    float flat, spatial;
    if (!cast) return false;
    cast->owner_spawn_time = caster->spawn_time;
    cast->origin = Vector2_mad(&state->previous_position, state->travel_distance, &state->direction);
    endpoint = MAKE(vec3_t, cast->origin.x, cast->origin.y, CM_GetHeightAtPoint(cast->origin.x, cast->origin.y));
    flat = Vector2_distance(&missile->s.origin2, &cast->origin);
    spatial = Vector3_distance(&missile->s.origin, &endpoint);
    missile->velocity = state->speed / 1000.0f * (flat > 0.0f ? spatial / flat : 1.0f);
    missile->movetype = MOVETYPE_FLYMISSILE;
    missile->aiflags |= AI_PROJECTILE_FIXED_TARGET;
    missile->currentmove = &carrion_wave_visual_move;
    G_StartProjectilePresentation(missile);
    return true;
}

/* The selected point establishes direction; authored DataC controls travel. */
static void carrion_swarm_spawn_missile(edict_t *caster, uint32_t code, uint32_t level,
                                       vec2_t const *point) {
    bool const breath = wave_is_breath(code);
    cstring_t art = G_AbilityEffectArt(code, WC3_EFFECT_MISSILE, 0);
    cstring_t speed_text = S_SpellString(code, "Missilespeed", 0);
    float speed = speed_text ? (float)atof(speed_text) : 0.0f;
    vec2_t offset = Vector2_sub(point, &caster->s.origin2);
    float distance = Vector2_len(&offset);
    float travel = MAX(0.0f, S_SpellData(code, level, 3));
    float initial_width = MAX(0.0f, S_SpellNumber(code, ABILITY_NUMBER_AREA, level));
    float final_width = MAX(0.0f, S_SpellData(code, level, 4));
    vec2_t direction;
    edict_t *missile;
    carrionWave_t *state;

#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 omits AUcs MissileArt and Missilespeed; the 1.29 row authors
     * these same retail values. */
    if ((!art || !*art) && code == MAKEFOURCC('A','U','c','s'))
        art = "Abilities\\Spells\\Undead\\CarrionSwarm\\CarrionSwarmMissile.mdl";
    if (speed <= 0.0f && code == MAKEFOURCC('A','U','c','s')) speed = 1100.0f;
#endif
    if (distance <= 0.0f || travel <= 0.0f) return;
    /* A custom wave row can inherit its base profile's flight speed. */
    if ((!isfinite(speed) || speed <= 0.0f) && G_AbilityCode(code) != code) {
        speed_text = S_SpellString(G_AbilityCode(code), "Missilespeed", 0);
        speed = speed_text ? (float)atof(speed_text) : 0.0f;
    }
    /* TODO: rows without a usable profile still need a travelling wave.
     * Use the measured 1.29.2 speed for the corresponding spell family. */
    if (!isfinite(speed) || speed <= 0.0f) {
        speed = breath ? 1050.0f : 1100.0f;
        fprintf(stderr, "WC3 %.4s: missing missile speed, using %.0f\n", (cstring_t)&code, speed);
    }
    direction = Vector2_scale(&offset, 1.0f / distance);
    missile = G_Spawn();
    if (!missile) return;
    missile->class_id = code;
    missile->owner = caster;
    missile->s.player = caster->s.player;
    missile->s.origin = caster->s.origin;
    missile->s.origin2 = caster->s.origin2;
    missile->facing = atan2f(direction.y, direction.x);
    /* A zero model is an invisible wave, not a gameplay failure. */
    missile->s.model = (art && *art) ? G_RegisterModel(art) : 0;
    /* The authored Crushing Wave missile needs about 3x its default size in
     * game. Scale proportionally from stock DataD=300 so customized aliases
     * keep the same visual relationship to their final wave area. */
    if (code == MAKEFOURCC('A','C','c','v') || code == MAKEFOURCC('A','C','c','2') ||
        code == MAKEFOURCC('A','C','c','3'))
        missile->s.scale = MAX(1.0f, final_width / 100.0f);
    G_InheritUnitTeamColor(missile, caster);
    state = G_AddCarrionWave(missile);
    if (!state) { G_FreeEdict(missile); return; }
    state->caster_spawn_time = caster->spawn_time;
    if (++carrion_wave_identity == 0) ++carrion_wave_identity;
    state->identity = carrion_wave_identity;
    state->ability = code;
    state->level = level;
    state->direction = direction;
    state->previous_position = caster->s.origin2;
    state->travel_distance = travel;
    state->speed = speed;
    state->initial_width = initial_width;
    state->final_width = final_width;
    state->damage_per_target = MAX(0.0f, S_SpellData(code, level, 1));
    state->remaining_damage = MAX(0.0f, S_SpellData(code, level, 2));
    state->capped = state->remaining_damage > 0.0f;
    if (!carrion_wave_launch(missile, caster)) { G_FreeEdict(missile); return; }
    missile->think = carrion_wave_think;
    if (code == ID_CARRION_SWARM || breath)
        carrion_wave_sweep(missile, caster, state, &state->previous_position, 0.0f);
}

/* Breath of Fire inherits Carrion Swarm's widening front. The old instant
 * corridor cut off targets whose bodies overlap the final circle (#1824). */
void S_BrewmasterBreathOfFire(edict_t *caster, vec2_t const *point, uint32_t code) {
    if (!caster || !point) return;
    G_SpawnAbilityEffectTarget(code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    carrion_swarm_spawn_missile(caster, code, S_SpellLevel(caster, code), point);
}

/* Shockwave's wave, as measured in 1.29.2 (shockwave.md): a circle of the authored area, widening from Area to
 * DataD over the travel, whose centre moves from `start` by `step` this frame. It hits every enemy within the circle
 * plus the enemy's collision on the way, once. The cap splits what is left equally among the victims of the frame
 * that reaches it; later victims take nothing. */
static void shockwave_sweep(edict_t *wave, edict_t *caster, carrionWave_t *state, vec2_t const *start, float step) {
    uint32_t const count = globals.num_edicts;
    uint8_t *visited = carrion_wave_visited_map(wave, state, count);
    uint32_t *hits = malloc((size_t)count * sizeof(*hits)), n = 0;
    float damage;
    cstring_t const buff = S_SpellBuffId(state->ability, state->level);
    if (buff && step > 0) wave_refresh_marker(wave, state, buff, start, step, visited, count);

    if (hits && !(state->capped && state->remaining_damage <= 0.0f)) {
        FOR_LOOP(i, count) {
            edict_t *target = &globals.edicts[i];
            vec2_t offset, near;
            float along, width;
            if (!shockwave_target(target, caster, state->ability, state->level) ||
                (visited ? visited[i] : carrion_wave_visited(wave, target))) continue;
            offset = Vector2_sub(&target->s.origin2, start);
            along = carrion_clamp(Vector2_dot(&offset, &state->direction), 0.0f, step);
            near = Vector2_mad(start, along, &state->direction);
            width = state->initial_width + (state->final_width - state->initial_width) *
                carrion_clamp((state->travelled + along) / MAX(0.001f, state->travel_distance), 0.0f, 1.0f);
            if (Vector2_distance(&target->s.origin2, &near) <= width + MAX(0.0f, target->collision)) hits[n++] = i;
        }
        damage = state->capped && n && state->damage_per_target * n > state->remaining_damage ?
            state->remaining_damage / n : state->damage_per_target;
        FOR_LOOP(i, n) {
            edict_t *target = &globals.edicts[hits[i]];
            if (damage <= 0.0f || !target->inuse || !carrion_wave_mark_visited(wave, target)) continue;
            if (buff && !S_UnitInvulnerable(target))
                S_SpellApplyTimedStatus(target, buff, state->level, CARRION_SWARM_MARKER_SECONDS);
            if (S_SpellDamage(target, caster, damage) && state->capped)
                state->remaining_damage = MAX(0.0f, state->remaining_damage - damage);
        }
    }
    free(hits);
    free(visited);
}

/* Each frame the wave sweeps the stretch it travelled since the last one, by time at its Missilespeed, so the
 * missile's own step does not move the damage; it ends after DataC. The cast tick's hits were made at the cast. */
void shockwave_wave_think(edict_t *wave) {
    carrionWave_t *state = G_GetCarrionWave(wave);
    edict_t *caster = wave->owner;
    float goal, step;
    if (!state || !caster || !caster->inuse || caster->spawn_time != state->caster_spawn_time) {
        carrion_wave_finish(wave);
        return;
    }
    goal = MIN(state->travel_distance, state->speed * (float)(G_Time() - wave->spawn_time) / 1000.0f);
    step = goal - state->travelled;
    if (step > 0.001f) {
        shockwave_sweep(wave, caster, state, &state->previous_position, step);
        state->travelled = goal;
        state->previous_position = Vector2_mad(&state->previous_position, step, &state->direction);
    }
    if (state->travelled >= state->travel_distance) carrion_wave_finish(wave);
}

/* Rain of Fire's burn: one per unit, which each wave that hits it renews (#1821). It ticks with the wave and then
 * once a second until Dur - 1 s after the last wave, waves + Dur - 1 ticks in all (1.29.2: 190 at level 1, where a
 * burn per wave gave 240). These small save-safe thinkers do not belong to the caster's channel: a canceled cast
 * stops future waves, but a landed burn runs on. Identity storage prevents slot reuse from redirecting burn damage. */
#define RAIN_FIRE_BURN_TICK_MS 1000u // milliseconds; one tick a second, the waves' own cadence in every stock row

void rain_of_fire_burn_think(edict_t *burn) {
    edict_t *target = S_SpellChannelTarget(burn);
    edict_t *source = S_SpellChannelOwner(burn);
    uint32_t const now = G_Time();
    /* A spent burn stays until its next tick is due, so a wave landing in the frame of its last tick renews it
     * instead of starting a second burn that would tick again at once. */
    if (!target || !S_SpellIsAliveTarget(target) || (!burn->resources && now >= burn->freetime)) {
        G_FreeEdict(burn);
        return;
    }
    if (S_HoldPausedBurn(target, RAIN_FIRE_BURN_TICK_MS, &burn->freetime, NULL)) return;
    while (burn->resources && now >= burn->freetime) {
        /* Advance before damage: death callbacks can retire this target. */
        burn->resources--;
        burn->freetime += RAIN_FIRE_BURN_TICK_MS;
        S_SpellTickDamage(target, source, S_SpellData(burn->class_id, wave_level(burn), 5), TICK_PLAIN);
        if (!burn->inuse) return;
        if (!S_SpellIsAliveTarget(target) ||
            target->spawn_time != G_GetChannel(burn)->target_spawn_time) break;
    }
    if (!S_SpellIsAliveTarget(target)) G_FreeEdict(burn);
}

static bool rain_of_fire_hits(edict_t const *wave, edict_t *target) {
    cstring_t mask;
    bool structure;
    uint32_t type;
    uint32_t const rank = wave_level(wave);
    if (!S_SpellIsAliveTarget(target) ||
        (G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE) ||
         unit_hasstatusstate(target, WC3_STATUS_STATE_INVULNERABLE)) ||
        S_UnitIsCycloned(target) || S_UnitSpellImmune(target) ||
        !S_SpellInArea(target, &wave->s.origin2, wave->collision)) return false;
    structure = G_UnitIsStructure(target);
    type = G_UnitTargetType(target);
    /* Stock Rain of Fire deliberately deals friendly fire even if the ability
     * row names enemies. Preserve authored unit-type restrictions, but do not
     * route this special-case through the normal hostile-area relationship
     * filter. Caster, allies, enemies and neutrals can all be hit. */
    mask = G_AbilityLevel(wave->class_id, rank)->targs;
    if (mask) {
        uint32_t const bits = S_SpellTargetMask(mask);
        if (bits & BZ_TARG_BIT(TARG_NONE)) return false;
        if ((bits & (BZ_TARG_BIT(TARG_AIR) | BZ_TARG_BIT(TARG_GROUND) | BZ_TARG_BIT(TARG_STRUCTURE))) &&
            !((bits & BZ_TARG_BIT(TARG_AIR)) && type == TARG_AIR) &&
            !((bits & BZ_TARG_BIT(TARG_GROUND)) && type == TARG_GROUND) &&
            !((bits & BZ_TARG_BIT(TARG_STRUCTURE)) && structure)) return false;
        if ((bits & BZ_TARG_BIT(TARG_ORGANIC)) && target->targtype == TARG_MECHANICAL) return false;
        if ((bits & BZ_TARG_BIT(TARG_MECHANICAL)) && target->targtype != TARG_MECHANICAL) return false;
    }
    return true;
}

static edict_t *rain_of_fire_find_burn(uint32_t code, edict_t *target) {
    FILTER_EDICTS(burn, burn->think == rain_of_fire_burn_think && burn->class_id == code &&
                  S_SpellChannelTarget(burn) == target) return burn;
    return NULL;
}

/* A wave on `target`: renew its burn so it ticks through Dur - 1 s from now, or start one that ticks now, and renew
 * BNrd, the burn's buff, for Dur. A second Rain of Fire, whose waves do no damage here, renews it too and takes it over
 * with its damage, unless the burn is a stronger one's; the ticks stay where they were (#3202, pulse-ranks.j). */
static void rain_of_fire_burn(edict_t *wave, edict_t *target, uint32_t rank) {
    float const dps = S_SpellData(wave->class_id, rank, 5), dur = S_SpellResistantDuration(wave->class_id, rank, target);
    uint32_t const ticks = (uint32_t)(MAX(0.0f, dur) + 0.5f), last = G_Time() + (ticks - 1) * RAIN_FIRE_BURN_TICK_MS;
    cstring_t const burnbuf = S_SpellBuffToken(G_AbilityLevel(wave->class_id, rank)->buffID, 0);
    edict_t *burn = rain_of_fire_find_burn(wave->class_id, target);
    if (burn && wave_level(burn) > rank) return;
    if (burnbuf && dur > 0.0f) S_SpellApplyTimedStatus(target, burnbuf, rank, dur);
    if (dps <= 0.0f || !ticks || !S_SpellIsAliveTarget(target)) return;
    if (burn) {
        burn->owner = wave->owner, G_GetChannel(burn)->owner_spawn_time = wave->owner ? wave->owner->spawn_time : 0;
        burn->variation = rank;
        burn->resources = burn->freetime > last ? 0 : (last - burn->freetime) / RAIN_FIRE_BURN_TICK_MS + 1;
        return;
    }
    if (!(burn = S_SpellIdentityThinker(wave->owner, wave->class_id, target))) return;
    burn->svflags |= SVF_NOCLIENT;
    burn->variation = rank; /* its ticks read DataE (wave_level) */
    burn->resources = ticks;
    burn->freetime = G_Time();
    burn->think = rain_of_fire_burn_think;
    rain_of_fire_burn_think(burn); /* the first tick lands with the wave */
}

/* Rain of Fire's XErf EffectArt is an impact with a finite Birth sequence.
 * DataC is the number of visible shards per wave; presentation must not
 * consume the simulation RNG or determine which targets take damage. A
 * local integer sequence gives stable, save-friendly spatial distribution.
 * Clamp malformed custom map counts to avoid exhausting the edict pool. */
#define RAIN_FIRE_MAX_VISUAL_SHARDS 64u

static uint32_t rain_of_fire_visual_random(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static void rain_of_fire_wave_presentation(edict_t *wave) {
    uint32_t const rank = wave_level(wave);
    uint32_t const effect_code = G_AbilityEffectCode(wave->class_id, rank);
    uint32_t const art_code = G_AbilityEffectArt(wave->class_id, WC3_EFFECT_EFFECT, 0)
        ? wave->class_id : effect_code;
    float const authored = S_SpellData(wave->class_id, rank, 3);
    uint32_t const shards = !isfinite(authored) || authored <= 0.0f ? 0 :
        (uint32_t)MIN(authored, (float)RAIN_FIRE_MAX_VISUAL_SHARDS);
    uint32_t seed = wave->spawn_time ^ ((uint32_t)wave->s.number * 2654435761u) ^
        (wave->resources * 2246822519u);
    cstring_t art = G_AbilityEffectArt(art_code, WC3_EFFECT_EFFECT, 0);

    /* RainOfFireWave belongs to the effect object, not to ANrf's caster.
     * One wave sound is preferable to replaying a full sample for every
     * simultaneous shard. Ability-specific overrides retain precedence. */
    if (G_AbilityEffectSoundIndex(wave->class_id, false))
        G_PlayAbilityEffectSound(wave->class_id, &wave->s.origin2);
    else if (effect_code != wave->class_id)
        G_PlayAbilityEffectSound(effect_code, &wave->s.origin2);

    if (!art || !*art || wave->collision <= 0.0f) return;
    FOR_LOOP(i, shards) {
        float const angle = (float)((double)rain_of_fire_visual_random(&seed) / 4294967296.0) *
            (2.0f * (float)M_PI);
        float const radius = sqrtf((float)((double)rain_of_fire_visual_random(&seed) / 4294967296.0)) *
            wave->collision;
        vec2_t point = wave->s.origin2;
        point.x += cosf(angle) * radius;
        point.y += sinf(angle) * radius;
        /* A one-shot Birth should finish even if the channel is cancelled.
         * Never give the impact entity the channel thinker as its owner. */
        G_SpawnAbilityEffectAtPoint(art_code, WC3_EFFECT_EFFECT, 0, &point, true);
    }
}

static void rain_of_fire_wave_damage(edict_t *wave) {
    uint32_t const rank = wave_level(wave);
    float amount = MAX(0.0f, S_SpellData(wave->class_id, rank, 2));
    float const limit = wave->velocity;
    float const building_multiplier = MAX(0.0f, S_SpellData(wave->class_id, rank, 4));
    cstring_t const marker = S_SpellBuffToken(S_SpellBuffId(wave->class_id, rank), 1);
    uint32_t count = 0;

    FILTER_EDICTS(target, rain_of_fire_hits(wave, target)) count++;
    if (!count) return;
    /* DataF caps the pre-building-reduction damage across this wave. Stock
     * caps take effect above five targets. */
    if (limit > 0.0f && amount * (float)count > limit)
        amount = limit / (float)count;
    FILTER_EDICTS(target, rain_of_fire_hits(wave, target)) {
        float const scaled = amount * (G_UnitIsStructure(target) ? building_multiplier : 1.0f);
        waveHit_t const hit = { .wave = wave, .buff = marker, .rank = rank, .secs = wave->wait };
        if (scaled <= 0.0f) continue;
        if (S_WaveLands(target, &hit) ? !S_SpellDamage(target, wave->owner, scaled) : S_BuffTimeStands(target)) continue;
        if (!M_IsDead(target) && !G_UnitIsStructure(target)) rain_of_fire_burn(wave, target, rank);
    }
}

/* Fix (#1821): each wave's meteors fall WAVE_FALL_MS before it hits, as Blizzard's shards do; before, the wave hit
 * at the EFFECT together with its art. */
void rain_of_fire_think(edict_t *ent) { area_wave_step(ent, rain_of_fire_wave_presentation, rain_of_fire_wave_damage); }

#define CHANNEL_MEMBERSHIP_MS 500u // ms between recipient scans, independent of individual damage times

/* Starfall anchors its area at the caster. Each recipient has its own clock. */
void starfall_think(edict_t *ent) {
    uint32_t const now = G_Time();
    if (!S_SpellChannelActive(ent) || (ent->spawn_time && now >= ent->spawn_time)) {
        S_RefreshChannelPulses(ent, NULL);
        S_SpellEndAreaPresentation(ent);
        S_SpellEndChannel(ent);
        return;
    }
    if (now < ent->freetime) return;
    S_RefreshChannelPulses(ent, ent->owner);
    ent->freetime = now + CHANNEL_MEMBERSHIP_MS;
}

/* Name=Blizzard
 * Ubertip="Calls down an icy storm that damages enemy units in a target area."
 */
/* Blizzard: channeled point-target AoE.  AB_CHANNEL flag causes the unified
 * pipeline to lock the caster via channel_code/cast_origin; spell_run_frame()
 * enforces movement-cancel.  The thinker entity runs the per-wave damage. */
BZ_SIMPLE_SPELL_PROC(AbilityBlizzard) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    uint32_t waves = (uint32_t)S_SpellData(spell->code, level, 1);
    float area = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    float wave_interval = S_SpellNumber(spell->code, ABILITY_NUMBER_CAST, level);
    edict_t *thinker;

#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 AHbz authors its one-second wave interval in Dur and Cast=0.
     * Later data moved that interval to Cast and set Dur=0. */
    if (G_AbilityCode(spell->code) == MAKEFOURCC('A','H','b','z') && wave_interval <= 0.0f) {
        float const legacy_interval = S_SpellDuration(spell->code, level, false);
        if (legacy_interval > 0.0f) wave_interval = legacy_interval;
    }
#endif

    thinker = S_SpellChannelThinker(caster, spell->code);
    thinker->s.origin2 = st.point;
    thinker->s.origin.x = st.point.x;
    thinker->s.origin.y = st.point.y;
    thinker->collision = area > 0 ? area : 200.0f;
    thinker->resources = waves ? waves : 1;
    thinker->variation = level;
    thinker->velocity = S_SpellData(spell->code, level, 6); /* DataF = Max Damage per Wave */
    thinker->wait = wave_interval;
    thinker->think = blizzard_think;
    /* The first shards fall as the channel begins. Cast is the interval
     * between waves, not a delay before the first one: delaying it too made a
     * six-wave Blizzard channel a further second. */
    thinker->freetime = G_Time();
    blizzard_think(thinker);
}

/* Name=Carrion Swarm
 * Ubertip="Sends a wave of bats that damages enemy units in a line."
 */
/* Carrion Swarm damages enemy units in a widening cone from the caster to the
 * selected point. */
BZ_SIMPLE_SPELL_PROC(AbilityCarrionSwarm) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    vec2_t const target_point = st.type == SPELL_TARGET_UNIT && st.entity
        ? st.entity->s.origin2 : st.point;

    carrion_swarm_spawn_missile(caster, spell->code, level, &target_point);
}

/* Name=Shockwave
 * Ubertip="A wave of force that ripples outward, causing <AOsh,DataA1> damage to land units in a line."
 */
/* Shockwave uses the authored damage, cap, travel distance, and corridor width
 * rather than treating the line spell as a circular point-target burst. */
/* Shockwave sends its wave the full DataC along the cast direction even when clicked closer to the Tauren
 * Chieftain. The wave's centre starts its area ahead of him: 1.29.2 hit Footmen up to 276 ahead on the cast tick and
 * not 305, and up to 1080 at its end and not 1100, with a 125 area and a 31 collision (shockwave.md). Its art may
 * be missing; the wave still travels. */
void S_ShockwaveExecute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    vec2_t const at = st.type == SPELL_TARGET_UNIT && st.entity ? st.entity->s.origin2 : st.point;
    vec2_t const offset = Vector2_sub(&at, &caster->s.origin2);
    float const distance = Vector2_len(&offset), travel = S_SpellData(spell->code, level, 3);
    float const area = MAX(0.0f, S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level));
    float const final = S_SpellData(spell->code, level, 4);
    cstring_t speed_text = S_SpellString(spell->code, "Missilespeed", 0);
    if ((!speed_text || atof(speed_text) <= 0.0) && G_AbilityCode(spell->code) != spell->code)
        speed_text = S_SpellString(G_AbilityCode(spell->code), "Missilespeed", 0);
    cstring_t art = G_AbilityEffectArt(spell->code, WC3_EFFECT_MISSILE, 0);
    float const speed = speed_text && atof(speed_text) > 0.0 ? (float)atof(speed_text) : 1050.0f;
    carrionWave_t *state;
    edict_t *wave;

    if (distance <= 0.0f || !(wave = G_Spawn())) return;
    if (!(state = G_AddCarrionWave(wave))) { G_FreeEdict(wave); return; }
    if (++carrion_wave_identity == 0) ++carrion_wave_identity;
    *state = MAKE(carrionWave_t, .component = state->component, .caster_spawn_time = caster->spawn_time,
        .identity = carrion_wave_identity, .ability = spell->code, .level = level,
        .direction = Vector2_scale(&offset, 1.0f / distance), .travel_distance = travel > 0.0f ? travel : distance,
        .speed = speed, .initial_width = area, .final_width = final > 0.0f ? final : area,
        .damage_per_target = MAX(1.0f, S_SpellData(spell->code, level, 1)),
        .remaining_damage = MAX(0.0f, S_SpellData(spell->code, level, 2)));
    state->capped = state->remaining_damage > 0.0f;
    state->previous_position = Vector2_mad(&caster->s.origin2, area, &state->direction);
    wave->spawn_time = G_Time(); /* when the wave set out: its travel is timed from here (shockwave_wave_think) */
    wave->class_id = spell->code;
    wave->owner = caster;
    wave->s.player = caster->s.player;
    wave->s.origin2 = state->previous_position;
    wave->s.origin = MAKE(vec3_t, wave->s.origin2.x, wave->s.origin2.y, CM_GetHeightAtPoint(wave->s.origin2.x, wave->s.origin2.y));
    wave->facing = atan2f(state->direction.y, state->direction.x);
    wave->s.model = art && *art ? G_RegisterModel(art) : 0; /* a zero model is an invisible wave */
    G_InheritUnitTeamColor(wave, caster);
    if (!carrion_wave_launch(wave, caster)) { G_FreeEdict(wave); return; }
    wave->think = shockwave_wave_think;
    shockwave_sweep(wave, caster, state, &state->previous_position, 0.0f);
}

BZ_SIMPLE_SPELL_PROC(AbilityShockwave) {
    S_ShockwaveExecute(caster, st, spell);
}

/* Name=Rain of Fire
 * Ubertip="Calls down waves of fire that damage enemy units in a target area."
 */
BZ_SIMPLE_SPELL_PROC(AbilityRainOfFire) {
    uint32_t const level = S_SpellLevel(caster, spell->code);
    uint32_t const waves = (uint32_t)MAX(1.0f, S_SpellData(spell->code, level, 1));
    float const cast_interval = S_SpellNumber(spell->code, ABILITY_NUMBER_CAST, level);
    /* Cast is the wave interval, as for Blizzard, whose field family (Hbz1..6)
     * Rain of Fire shares: 1 in every 1.29.2 row. Dur is each wave's burn, as
     * ANrf's tooltip says ("damage per second for <ANrf,Dur1> seconds"); it was
     * read as the whole channel here, six waves 0.5 s apart. */
    /* TODO: a row with no positive Cast keeps the one-second interval every
     * stock row authors; no data says what retail does with Cast 0. */
    float const interval = cast_interval > 0.0f ? cast_interval : 1.0f;
    edict_t *thinker = S_SpellChannelThinker(caster, spell->code);
    if (!thinker) return;
    thinker->s.origin2 = st.point;
    thinker->s.origin.x = st.point.x;
    thinker->s.origin.y = st.point.y;
    thinker->s.origin.z = CM_GetHeightAtPoint(st.point.x, st.point.y);
    thinker->s.sound = (uint16_t)G_AbilityEffectSoundIndex(spell->code, true);
    if (!thinker->s.sound) {
        uint32_t const effect_code = G_AbilityEffectCode(spell->code, level);
        if (effect_code != spell->code)
            thinker->s.sound = (uint16_t)G_AbilityEffectSoundIndex(effect_code, true);
    }
    thinker->collision = MAX(0.0f, S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level));
    thinker->resources = waves;
    thinker->variation = level;
    thinker->velocity = MAX(0.0f, S_SpellData(spell->code, level, 6));
    thinker->wait = MAX(0.001f, interval);
    thinker->freetime = G_Time();
    thinker->think = rain_of_fire_think;
    rain_of_fire_think(thinker);
}

/* Death and Decay deals the authored percentage of each enemy's maximum life
 * on every pulse; unlike Rain of Fire, DataA is not a fixed damage amount. */
#define DEATH_AND_DECAY_AREA_EFFECT_COUNT 10
#define DEATH_AND_DECAY_PULSE_MS 1000u // milliseconds; AUdd authors no interval, Udd1 is "Max Life Drained per Second (%)"

umove_t death_and_decay_area_effect_move = { "stand", NULL, G_FreeEdict, NULL };

static bool death_and_decay_hits_tree(edict_t const *target, vec2_t const *origin, float radius) {
    return target && target->inuse && target->targtype == TARG_TREE && G_IsDestructable(target) &&
           !G_GetDestructable(target)->dead && !G_UnitHasFlag(target, UNIT_FLAG_INVULNERABLE) &&
           Vector2_distance(&target->s.origin2, origin) <= radius;
}

static edict_t *death_and_decay_spawn_area_effect(edict_t *owner, uint32_t code,
                                                   uint32_t effect_code, vec2_t const *point) {
    edict_t *effect = G_SpawnOwnedAbilityEffectAtPoint(owner, code, WC3_EFFECT_AREA_EFFECT, 0, point);
    if (!effect) effect = G_SpawnOwnedAbilityEffectAtPoint(owner, code, WC3_EFFECT_EFFECT, 0, point);
    if (!effect && effect_code != code)
        effect = G_SpawnOwnedAbilityEffectAtPoint(owner, effect_code, WC3_EFFECT_AREA_EFFECT, 0, point);
    if (!effect && effect_code != code)
        effect = G_SpawnOwnedAbilityEffectAtPoint(owner, effect_code, WC3_EFFECT_EFFECT, 0, point);
    if (!effect) return NULL;
    effect->s.scale = 1.0f;
    unit_setmove(effect, &death_and_decay_area_effect_move);
    if (effect->animation) effect->s.frame = effect->animation->interval[0];
    return effect;
}

static void death_and_decay_spawn_area_effects(edict_t *thinker, uint32_t code,
                                                uint32_t level, vec2_t const *center,
                                                float radius) {
    uint32_t effect_code = G_AbilityEffectCode(code, level);
    uint32_t seed = (thinker->spawn_time ^ thinker->s.number * 2654435761u ^ G_Time());
    if (!seed) seed = 1;

    FOR_LOOP(i, DEATH_AND_DECAY_AREA_EFFECT_COUNT) {
        float const angle = S_ChannelRandom(&seed) * (2.0f * (float)M_PI);
        float const distance = sqrtf(S_ChannelRandom(&seed)) * radius;
        vec2_t point = { center->x + cosf(angle) * distance,
                         center->y + sinf(angle) * distance };
        edict_t *effect = death_and_decay_spawn_area_effect(thinker, code, effect_code, &point);
        if (!effect) break;
    }
}

/* Unit damage follows each target's entry. The area art and trees retain
 * their one-second beat, with a second BUdd scan between emissions. */
void death_and_decay_think(edict_t *ent) {
    uint32_t const serial = ent->serial, now = G_Time();
    edict_t *caster = ent->owner;
    if (!S_SpellChannelActive(ent) || (ent->spawn_time && now >= ent->spawn_time)) {
        S_RefreshChannelPulses(ent, NULL);
        S_SpellEndAreaPresentation(ent);
        S_SpellEndChannel(ent);
        return;
    }
    if (now < ent->freetime) {
        uint32_t const remaining = ent->freetime - now;
        if (remaining <= CHANNEL_MEMBERSHIP_MS && remaining > CHANNEL_MEMBERSHIP_MS - FRAMETIME)
            S_RefreshChannelPulses(ent, caster);
        return;
    }
    S_RefreshChannelPulses(ent, caster);
    death_and_decay_spawn_area_effects(ent, ent->class_id, S_SpellLevel(caster, ent->class_id),
                                      &ent->s.origin2, ent->collision);
    FILTER_EDICTS(target, death_and_decay_hits_tree(target, &ent->s.origin2, ent->collision)) {
        G_DestructableApplyDamage(target, caster, MAX(1.0f, target->health.max_value * ent->wait));
        if (!S_AreaChannelContinues(ent, serial)) return;
    }
    ent->freetime = now + DEATH_AND_DECAY_PULSE_MS;
}

/* Name=Death and Decay
 * Ubertip="Damages enemy units in a target area over time."
 */
static void death_and_decay_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *thinker = S_SpellChannelThinker(caster, spell->code);
    thinker->s.origin2 = st.point;
    thinker->s.origin.x = st.point.x;
    thinker->s.origin.y = st.point.y;
    thinker->collision = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    thinker->wait = S_SpellData(spell->code, level, 1);
    thinker->spawn_time = G_Time() + (uint32_t)(MAX(0.1f, S_SpellDuration(spell->code, level, true)) * 1000.0f);
    thinker->think = death_and_decay_think;
    thinker->variation = (uint32_t)G_Rand();
    {
        uint32_t effect_code = G_AbilityEffectCode(spell->code, level);
        if (G_AbilityEffectSoundIndex(spell->code, false))
            G_PlayAbilityEffectSound(spell->code, &st.point);
        else if (effect_code != spell->code)
            G_PlayAbilityEffectSound(effect_code, &st.point);
        int loop_sound = G_AbilityEffectSoundIndex(spell->code, true);
        if (!loop_sound && effect_code != spell->code)
            loop_sound = G_AbilityEffectSoundIndex(effect_code, true);
        if (loop_sound) thinker->s.sound = (uint16_t)loop_sound;
    }
    death_and_decay_think(thinker);
}

BZ_ABILITY_PROC(CAbilityDeathAndDecay) {
    if (msg == A_EXECUTE && call && call->target && call->item) {
        death_and_decay_execute(ent, *call->target, call->item);
        return true;
    }
    if (msg == A_CANCEL && call && call->item) {
        FILTER_EDICTS(thinker, thinker->inuse && thinker->think == death_and_decay_think &&
                      thinker->class_id == call->item->code && S_SpellChannelOwner(thinker) == ent)
            S_RefreshChannelPulses(thinker, NULL);
        return true;
    }
    if (msg == A_STATUS_DEATH && call && call->status.slot) {
        unit_removestatus_deferred(ent, call->status.slot, STATUS_REMOVE_DEATH);
        return true;
    }
    return CAbilitySimpleSpell(ent, msg, call);
}

static void area_damage_status_execute(edict_t *caster, spellTarget_t st, abilityitem_t const *spell) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    float radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    float duration = S_SpellDuration(spell->code, level, false);
    float const damage = MAX(1.0f, S_SpellData(spell->code, level, 1));
    cstring_t buff = S_SpellBuffId(spell->code, level);

#if BZ_COMPAT_WORKAROUNDS
    /* RoC 1.0 predates Thunder Clap's BuffID column; stock AHtc still applies
     * BHtc with its authored duration and DataC/DataD movement/attack slows. */
    if ((!buff || strlen(buff) < 4) && spell->code == MAKEFOURCC('A','H','t','c')) buff = "BHtc";
#endif

    FILTER_EDICTS(target, target->inuse && target != caster && S_SpellIsAliveTarget(target) &&
                  S_SpellHurtsSide(spell->code, caster, target) && G_UnitTargetType(target) == TARG_GROUND &&
                  !G_UnitIsStructure(target) && !G_UnitIsMechanical(target) &&
                  S_SpellInArea(target, &caster->s.origin2, radius)) {
        if (S_SpellDamage(target, caster, damage) && !M_IsDead(target) && buff && strlen(buff) >= 4 && duration > 0.0f)
            S_SpellApplyTimedStatusFromAbility(target, spell->code, level, buff,
                                               S_SpellResistantDuration(spell->code, level, target));
    }
}

/* Name=Thunder Clap
 * Ubertip="Slams the ground, damaging and slowing nearby enemy units."
 */
BZ_SIMPLE_SPELL_PROC(AbilityThunderClap) {
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_CASTER, 0, caster, NULL, true);
    area_damage_status_execute(caster, st, spell);
}

static bool frost_nova_current_unit(edict_t const *unit, uint32_t serial) {
    return unit->inuse && unit->serial == serial && !G_IsDeferredFree(unit);
}

/* Name=Frost Nova
 * Ubertip="Blasts nearby enemy units with frost, damaging and slowing them."
 */
BZ_SIMPLE_SPELL_PROC(AbilityFrostNova) {
    edict_t *primary = st.entity;
    uint32_t const caster_serial = caster->serial, primary_serial = primary->serial;
    uint32_t rank = S_SpellLevel(caster, spell->code);
    float radius = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, rank);
    cstring_t buff = S_SpellBuffId(spell->code, rank);
    bool primary_in_area = false;
#if BZ_COMPAT_WORKAROUNDS
    /* RoC AbilityData omits BuffID; stock Frost Nova uses Bfro. */
    if ((!buff || strlen(buff) < 4) && G_AbilityCode(spell->code) == MAKEFOURCC('A','U','f','n')) buff = "Bfro";
#endif
    vec2_t const center = primary->s.origin2;
    /* The cast impact is a presentation event. Spell immunity or full damage
     * absorption must not suppress Frost Nova's visible burst. */
    G_SpawnAbilityEffectTarget(spell->code, WC3_EFFECT_EFFECT, 0, primary, NULL, true);
    /* Nova notifies its primary target at zero before the area hit or slow is applied (#1788), and hits it for the ring's
     * and the aimed damage apart. The creeps' 'ACfn' and a map's own did neither here, while both do in 1.29.2 (#3103,
     * buff-splash.j). */
    if (frost_nova_current_unit(primary, primary_serial) &&
        S_SpellIsAliveTarget(primary) && !S_SharesSpells(caster, primary) &&
        S_SpellAllowsTarget(spell->code, caster, primary) && !S_UnitSpellImmune(primary) && !S_UnitInvulnerable(primary)) {
        (void)S_SpellTouch(primary, caster); /* a lost target still takes the ring with it */
        if (!frost_nova_current_unit(caster, caster_serial)) return;
    }
    /* The ring takes enemies alone, the aimed unit also a neutral one (alliance-spells.j). */
    FILTER_EDICTS(target, (target == primary || S_SpellIsEnemy(caster, target)) &&
                  S_SpellAllowsTarget(spell->code, caster, target) &&
                  S_SpellInArea(target, &center, radius)) {
        uint32_t const target_serial = target == primary ? primary_serial : target->serial;
        float const damage = S_SpellData(spell->code, rank, 1);
        if (!frost_nova_current_unit(target, target_serial)) continue;
        if (target == primary) primary_in_area = true;
        if (S_SpellDamage(target, caster, damage) && !M_IsDead(target) &&
            frost_nova_current_unit(target, target_serial)) {
            if (buff && strlen(buff) >= 4) {
                heroabilitystatus_t *status = S_SpellApplyTimedStatus(
                    target, buff, rank, S_SpellResistantDuration(spell->code, rank, target));
                if (status) unit_status_enabletargetart(target, status, "origin");
            }
        }
        if (!frost_nova_current_unit(caster, caster_serial)) return;
    }
    /* Resolve the directed hit after the area pass. A script can cancel the area hit without cancelling this one. */
    if (primary_in_area && frost_nova_current_unit(primary, primary_serial) && S_SpellIsAliveTarget(primary) &&
        !S_SharesSpells(caster, primary) && S_SpellAllowsTarget(spell->code, caster, primary))
        S_SpellDamage(primary, caster, S_SpellData(spell->code, rank, 2));
}

/* Name=Starfall
 * Ubertip="Calls down falling stars that damage nearby enemy units over time."
 */
BZ_SIMPLE_SPELL_PROC(AbilityStarfall) {
    uint32_t level = S_SpellLevel(caster, spell->code);
    edict_t *thinker = S_SpellChannelThinker(caster, spell->code);
    thinker->s.origin2 = caster->s.origin2;
    thinker->s.origin.x = caster->s.origin.x;
    thinker->s.origin.y = caster->s.origin.y;
    thinker->collision = S_SpellNumber(spell->code, ABILITY_NUMBER_AREA, level);
    thinker->velocity = MAX(0.0f, S_SpellData(spell->code, level, 2));
    thinker->variation = (uint32_t)G_Rand();
    {
        float const dur = S_SpellDuration(spell->code, level, false);
        thinker->spawn_time = G_Time() + (uint32_t)(MAX(1.0f, dur > 0.0f ? dur : S_SpellDuration(spell->code, level, true)) * 1000.0f);
    }
    S_SpellBeginAreaPresentation(thinker, spell->code, level, &thinker->s.origin2);
    thinker->think = starfall_think;
    starfall_think(thinker);
}
