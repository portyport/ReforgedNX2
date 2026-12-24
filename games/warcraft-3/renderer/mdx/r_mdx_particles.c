#include "r_mdx.h"
#include "r_mdx_classic.h"
#include "r_mdx_popcorn.h"
#include "renderer/r_emit.h"

#define MDX_EMITTER_ACCUM_SLOTS 2048u // slots; per-entity/emitter fractional accumulators (power of two)
#define MDX_EMITTER_ACCUM_PROBES 64u // slots from an emitter's hash it may take; the one idle longest gives way
#define MDX_EMITTER_ACCUM_STALE_MS 5000u // ms; drop idle slot fractional carry after entity leaves view
#define MDX_XY_QUAD_LEAST_WAY 1e-4f // fraction of the flight along the quad's plane; above a node matrix's rounding

/* Where a view draws an emitter's particles among the layers of their plane; zero where nothing sorts them. */
typedef struct {
    uint32_t owner; /* the emitter of one instance: cparticle_t.emitter_id */
    vec3_t pivot;   /* in the world */
    uint16_t rank;  /* its place in the model's list */
} mdxEmitterOrder_t;

/* Context for the R_EmitParticles spawn callback — carries the evaluated tracks
   and emitter metadata needed to fill a cparticle_t on each spawn. */
typedef struct {
    mdxModel_t const *model; mdxParticleEmitter_t const *emitter;
    mat4_t const *matrix; uint32_t team_id;
    float speed, varia, lat, grav, life, length, width, scale;
    mdxEmitterOrder_t order;
} mdx_pctx_t;

/* Per-instance emission accumulator: models are shared across every tower/torch/unit of a type, so storing
 * one accumulator on mdxParticleEmitter_t pooled fractional rate*dt across sibling instances (#2799). When
 * N * rate * dt approached 1.0, one instance stole credit from siblings and emitted at N*rate while siblings
 * starved or jittered. Open-addressed table keyed on (emitter, number, generation, instance_id) isolates each. */
typedef struct {
    void const *emitter;
    uintptr_t instance_id;
    uint32_t number, generation, time;
    float accum;
} mdxEmitterAccumSlot_t;
static mdxEmitterAccumSlot_t emitter_accum_slots[MDX_EMITTER_ACCUM_SLOTS];

void MDLX_ResetEmitterAccumulators(void) { memset(emitter_accum_slots, 0, sizeof(emitter_accum_slots)); }

void MDLX_ForgetEmitterAccumulators(void const *emitter) {
    if (!emitter) return;
    FOR_LOOP(i, MDX_EMITTER_ACCUM_SLOTS)
        if (emitter_accum_slots[i].emitter == emitter) emitter_accum_slots[i].emitter = NULL;
}

float *MDLX_EmitterAccum(void const *emitter, renderEntity_t const *entity, float *fallback) {
    /* UI sprites already own cloned per-sprite emitter copies; zero-identity test entities keep fallback. */
    if (!emitter || !entity || (tr.viewDef.rdflags & RDF_UI_SPRITE) ||
        (!entity->number && !entity->generation && !entity->instance_id))
        return fallback;
    uintptr_t const hash = (uintptr_t)emitter ^ ((uintptr_t)entity->number * 2654435761u) ^
                           ((uintptr_t)entity->generation * 2246822519u) ^ entity->instance_id;
    uint32_t const now = tr.viewDef.time;
    mdxEmitterAccumSlot_t *slot = NULL, *oldest = NULL;
    uint32_t oldest_age = 0;

    /* Past emitters keep their slots, so the table fills up as units die and shore waves scroll by. The search stops
     * after a few slots: it read all 2048 for each emitter once none was free. */
    FOR_LOOP(i, MDX_EMITTER_ACCUM_PROBES) {
        mdxEmitterAccumSlot_t *cand = emitter_accum_slots + (((hash >> 4) + i) & (MDX_EMITTER_ACCUM_SLOTS - 1u));
        uint32_t const age = now - cand->time;
        if (!cand->emitter ||
            (cand->emitter == emitter && cand->number == entity->number &&
             cand->generation == entity->generation && cand->instance_id == entity->instance_id)) {
            slot = cand;
            break;
        }
        if (!oldest || age > oldest_age) { oldest = cand; oldest_age = age; }
    }
    if (!slot) slot = oldest;
    bool const fresh = slot->emitter != emitter || slot->number != entity->number ||
                       slot->generation != entity->generation || slot->instance_id != entity->instance_id ||
                       (now && slot->time && (now < slot->time || now - slot->time > MDX_EMITTER_ACCUM_STALE_MS));
    if (fresh) {
        *slot = (mdxEmitterAccumSlot_t){
            .emitter = emitter, .instance_id = entity->instance_id,
            .number = entity->number, .generation = entity->generation, .time = now, .accum = 0.0f,
        };
    } else {
        slot->time = now;
    }
    return &slot->accum;
}

/* Sequence-safe frame interpolation for PRE2/PREM tracks: LerpNumber(oldframe, frame, lerpfrac) swept
 * backwards across looping sequence wraps and unrelated intervals between sequences (#2799). */
float MDLX_InterpolatedFrame(mdxModel_t const *model, renderEntity_t const *entity) {
    if (!entity || entity->oldframe == entity->frame) return entity ? (float)entity->frame : 0.0f;
    mdxSequence_t const *seq1 = model ? R_FindSequenceAtTime(model, entity->frame) : NULL;
    mdxSequence_t const *seq0 = model ? R_FindSequenceAtTime(model, entity->oldframe) : NULL;
    if (seq1 && seq1 == seq0) {
        if (entity->frame >= entity->oldframe)
            return LerpNumber((float)entity->oldframe, (float)entity->frame, tr.viewDef.lerpfrac);
        if (!(seq1->flags & 1) && seq1->interval[1] > seq1->interval[0]) {
            uint32_t const start = seq1->interval[0], len = seq1->interval[1] - start;
            uint32_t const step = (entity->frame + len - entity->oldframe) % len;
            return (float)(start + (entity->oldframe - start + (uint32_t)((float)step * tr.viewDef.lerpfrac)) % len);
        }
    }
    return (float)entity->frame;
}

static color32_t MDLX_GetEmitterColor(mdxParticleEmitter_t const *emitter, uint32_t seg) {
    color32_t const color = {
        emitter->SegmentColor[seg*3+0] * 0xff,
        emitter->SegmentColor[seg*3+1] * 0xff,
        emitter->SegmentColor[seg*3+2] * 0xff,
        emitter->Alpha[seg],
    };
    /* Classic shades PRE2 with the unit day/night light (#1162).
     * Enhanced lighting is applied later by the particle shader. */
    if (tr.scene.mode != LIGHTING_CLASSIC || (tr.viewDef.rdflags & RDF_NOWORLDMODEL) ||
        (emitter->node.flags & MDLXNODE_Unshaded_EmitterUsesMdl)) return color;
    return R_W3LitColor(&tr.viewDef.entityLight, color);
}

/* Wire MDX two-phase flipbook ranges (LifeSpan/Decay or Tail/TailDecay) into the generic particle curve.
 * Previously r_mdx_particles.c ignored all four UVAnim structs and swept 0..Rows*Cols-1 linearly (#2799). */
static void mdx_apply_uv_phases(cparticle_t *p, mdxParticleAnimation_t const *life,
                                mdxParticleAnimation_t const *decay, uint32_t total) {
    bool const authored = life->start || life->end || life->repeat ||
                          decay->start || decay->end || decay->repeat;
    if (total <= 1u || !authored) {
        p->use_uv_phases = false;
        return;
    }
    p->use_uv_phases = true;
    p->uv_life_start = (uint16_t)MIN(life->start, 0xffffu);
    p->uv_life_end = (uint16_t)MIN(life->end, 0xffffu);
    p->uv_life_repeat = (uint16_t)MIN(MAX(life->repeat, 1u), 0xffffu);
    p->uv_decay_start = (uint16_t)MIN(decay->start, 0xffffu);
    p->uv_decay_end = (uint16_t)MIN(decay->end, 0xffffu);
    p->uv_decay_repeat = (uint16_t)MIN(MAX(decay->repeat, 1u), 0xffffu);
}

/* The plane of one XY quad head, as 1.29.2 lays it (tools/parity/probes/xy-quads.py): flat on the world's ground plane,
 * its texture's top edge along the way the particle flies; an emitter in model space does the same in its node's plane.
 * False when the particle has no way along that plane, where 1.29.2 draws no head. Both axes (right, up) get length 1,
 * since the particle's size already carries the instance's scale.
 * Fix (#2945): the quad took the node's own x and y axes, so emitters tipped to blow along the ground stood on edge. */
static bool mdx_xy_quad_axes(mat4_t const *orientation, vec3_t const *velocity, bool model_space, vec3_t axes[2]) {
    vec3_t const fly = model_space ? *velocity : Matrix4_multiply_vector3(orientation, velocity);
    vec3_t const up = { fly.x, fly.y, 0.0f }, right = { fly.y, -fly.x, 0.0f };
    if (Vector3_len(&up) <= MDX_XY_QUAD_LEAST_WAY * Vector3_len(&fly)) return false;
    axes[0] = model_space ? Matrix4_multiply_vector3(orientation, &right) : right;
    axes[1] = model_space ? Matrix4_multiply_vector3(orientation, &up) : up;
    Vector3_normalize(&axes[0]);
    Vector3_normalize(&axes[1]);
    return true;
}

/* Which way a particle leaves, in its node's space: around the node's z as far as the latitude (radians) allows. A line
 * emitter fans out in the node's y-z plane alone, as 1.29.2 does (tools/parity/probes/emitter-spread.py).
 * Fix (#2942): the flag was ignored, so the Water Elemental's spray was a ball instead of a flat ring on the ground. */
static vec3_t mdx_particle_direction(uint32_t flags, float latitude) {
    if (!(flags & MDLXNODE_LineEmitter)) return FX_GenerateRandomDirection(latitude);
    float const angle = ((float)rand() / (float)RAND_MAX * 2.0f - 1.0f) * latitude;
    return (vec3_t){ 0.0f, sinf(angle), cosf(angle) };
}

static void mdx_spawn_particle(void *raw) {
    mdx_pctx_t *ctx = (mdx_pctx_t *)raw;
    uint32_t const shape = ctx->emitter->FrameFlags, flags = ctx->emitter->node.flags;
    float const rx = (float)rand() / (float)RAND_MAX;
    float const ry = (float)rand() / (float)RAND_MAX;
    float const rv = (float)rand() / (float)RAND_MAX * 2.0f - 1.0f;
    vec3_t origin = {
        (rx - 0.5f) * ctx->length,
        (ry - 0.5f) * ctx->width,
        0.0f,
    };
    vec3_t pivot = { 0, 0, 0 };
    if (ctx->emitter->node.node_id < (uint32_t)ctx->model->num_pivots)
        pivot = ctx->model->pivots[ctx->emitter->node.node_id];
    vec3_t pivoted = Vector3_add(&origin, &pivot);
    vec3_t dir = mdx_particle_direction(flags, ctx->lat * (float)M_PI / 180.0f);
    mat4_t orientation_matrix = *ctx->matrix;
    orientation_matrix.v[12] = orientation_matrix.v[13] = orientation_matrix.v[14] = 0.0f;
    /* Variation is a fractional speed jitter (e.g. 0.02..0.39), not an additive velocity offset. */
    float const speed = ctx->speed * (1.0f + rv * ctx->varia);
    vec3_t const velocity = Vector3_scale(&dir, speed);
    vec3_t axes[2] = {0}; /* an XY quad's right and up; zero draws a billboard */
    bool const head = shape != BZ_MDX_PARTICLE_TAIL && (!(flags & MDLXNODE_XYQuad) ||
        mdx_xy_quad_axes(&orientation_matrix, &velocity, flags & MDLXNODE_ModelSpace, axes));
    if (!head && shape == BZ_MDX_PARTICLE_HEAD) return;
    cparticle_t *p = R_SpawnParticle(); if (!p) return;
    float const scaled_sizes[3] = {
        ctx->emitter->ParticleScaling[0] * ctx->scale,
        ctx->emitter->ParticleScaling[1] * ctx->scale,
        ctx->emitter->ParticleScaling[2] * ctx->scale,
    };
    uint32_t const cols = ctx->emitter->Columns ? ctx->emitter->Columns : 1u;
    uint32_t const rows = ctx->emitter->Rows ? ctx->emitter->Rows : 1u;
    uint32_t const total = cols * rows;

    p->org = Matrix4_multiply_vector3(ctx->matrix, &pivoted);
    p->vel = Matrix4_multiply_vector3(&orientation_matrix, &velocity);
    p->accel = (vec3_t){ 0, 0, -ctx->grav * ctx->scale };
    p->quad_right = axes[0];
    p->quad_up = axes[1];
    p->lifespan = ctx->life; p->time = 0;
    p->midtime = (uint8_t)MIN(255.0f, MAX(0.0f, ctx->emitter->Time * 255.0f + 0.5f));
    p->texture = MDLX_GetTexture(ctx->model, ctx->team_id, ctx->emitter->TextureID, ctx->emitter->ReplaceableId, NULL, 0);
    p->blend_mode = MDLX_ParticleBlendMode(ctx->emitter->FilterMode);
    p->fogged = !(flags & MDLXNODE_Unfogged) && MDLX_BlendTakesFog(p->blend_mode);
    p->priority = ctx->emitter->PriorityPlane;
    p->emitter_id = ctx->order.owner;
    p->placed = ctx->order.owner != 0;
    p->pivot = ctx->order.pivot;
    p->rank = ctx->order.rank;
    p->columns = (uint8_t)MIN(ctx->emitter->Columns, 255u);
    p->rows = (uint8_t)MIN(ctx->emitter->Rows, 255u);
    p->color[0] = MDLX_GetEmitterColor(ctx->emitter, 0);
    p->color[1] = MDLX_GetEmitterColor(ctx->emitter, 1);
    p->color[2] = MDLX_GetEmitterColor(ctx->emitter, 2);
    R_EncodeParticleSize(p, scaled_sizes);
    mdx_apply_uv_phases(p, &ctx->emitter->LifeSpanUVAnim, &ctx->emitter->DecayUVAnim, total);
    if (shape == BZ_MDX_PARTICLE_BOTH && head) {
        cparticle_t *tail = R_SpawnParticle();
        if (tail) { cparticle_t *next = tail->next; *tail = *p; tail->next = next; p = tail; }
        else return;
    }
    if (shape != BZ_MDX_PARTICLE_HEAD) {
        p->tail = Vector3_scale(&p->vel, ctx->emitter->TailLength);
        p->quad_right = p->quad_up = (vec3_t){0}; /* a tail is a streak whatever the XY quad flag says */
        mdx_apply_uv_phases(p, &ctx->emitter->TailUVAnim, &ctx->emitter->TailDecayUVAnim, total);
    }
}

static float mdx_matrix_scale(mat4_t const *matrix) {
    vec3_t const axis = { matrix->v[8], matrix->v[9], matrix->v[10] };
    float const len = Vector3_len(&axis);
    return len > EPSILON ? len : 1.0f;
}

/* 1.29.2 sorts an emitter as a whole, by its pivot's distance from the eye: particles spread 40 to either side of it stay
 * on one side of a layer, in portraits (#2034) and in the world (#2942). So the living ones follow where their model is
 * now. A UI sprite has no eye, and its emitters keep the file's order. */
static mdxEmitterOrder_t MDLX_OrderEmitter(renderEntity_t const *entity, mdxModel_t const *model,
                                           mdxParticleEmitter_t const *emitter, mat4_t const *model_matrix,
                                           uint16_t rank) {
    if (tr.viewDef.rdflags & (RDF_UI_SPRITE | RDF_NOPARTICLES)) return (mdxEmitterOrder_t){0};
    vec3_t const pivot = MDLX_OrderPivot(model, emitter->node.node_id);
    uintptr_t const hash = (uintptr_t)emitter ^ ((uintptr_t)entity->number * 2654435761u) ^
                           ((uintptr_t)entity->generation * 2246822519u) ^ entity->instance_id;
    mdxEmitterOrder_t const order = { .owner = (uint32_t)(hash >> 4) | 1u, /* never 0, which is no owner */
                                      .pivot = Matrix4_multiply_vector3(model_matrix, &pivot), .rank = rank };
    R_PlaceParticles(order.owner, &order.pivot);
    return order;
}

/* Frame-relative per-instance accumulator emission via R_EmitParticles. */
static void MDLX_RenderHeadEmitter(renderEntity_t const *entity,
                                   mdxModel_t const *model,
                                   mdxParticleEmitter_t *emitter,
                                   mat4_t const *modelMatrix,
                                   float frame,
                                   uint32_t teamID,
                                   mdxEmitterOrder_t order)
{
    GET_PARTICLE_ANIM_PARAM(model, emitter, EmissionRate);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Speed);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Variation);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Latitude);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Gravity);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Width);
    GET_PARTICLE_ANIM_PARAM(model, emitter, Length);
    if (EmissionRate <= 0.0f) return;
    if (emitter->node.node_id >= MDX_MAX_NODES) return;
    mat4_t matrix;
    Matrix4_multiply(modelMatrix, &node_matrices[emitter->node.node_id], &matrix);
    mdx_pctx_t ctx = { model, emitter, &matrix, teamID,
        Speed, Variation, Latitude, Gravity, emitter->LifeSpan, Length, Width, mdx_matrix_scale(&matrix), order };
    float *accum = MDLX_EmitterAccum(emitter, entity, &emitter->accumulator);
    R_EmitParticles(EmissionRate, accum, tr.viewDef.deltaTime, mdx_spawn_particle, &ctx);
}

/* Squirt emitters: EmissionRate is a particle COUNT fired once when its key is reached, not a rate
 * (ThunderClapCaster's ring is 109 particles at one key; as a rate it gave about 20 sparks). Models
 * are shared, so the last sampled frame is remembered per entity+emitter. */
typedef struct {
    mdxParticleEmitter_t const *emitter;
    uintptr_t instance_id;
    uint32_t number, generation;
    float frame;
    uint32_t time;
} mdxSquirtSlot_t;
static mdxSquirtSlot_t squirt_slots[1024];

void MDLX_ResetSquirtCache(void) { memset(squirt_slots, 0, sizeof(squirt_slots)); }

/* Whether a key's time lies in the sequence that plays at `frame`; outside every sequence nothing limits it. */
static bool mdx_key_in_playing_sequence(mdxModel_t const *model, int time, float frame) {
    mdxSequence_t const *seq = R_FindSequenceAtTime(model, (uint32_t)frame);
    return !seq || (time >= (int)seq->interval[0] && time <= (int)seq->interval[1]);
}

static float MDLX_SquirtCount(renderEntity_t const *entity, mdxModel_t const *model, mdxParticleEmitter_t const *emitter, float frame) {
    mdxKeyTrack_t const *track = emitter->keytracks.EmissionRate;
    uintptr_t const hash = (uintptr_t)emitter ^ ((uintptr_t)entity->number * 2654435761u) ^ entity->instance_id;
    uint32_t const now = tr.viewDef.time;
    uint32_t const count_slots = sizeof(squirt_slots) / sizeof(*squirt_slots);
    mdxSquirtSlot_t *slot = NULL, *oldest = NULL;
    uint32_t oldest_age = 0;
    bool fresh;
    float previous, count = 0.0f;
    uint32_t stride;

    /* Probe collisions instead of treating another emitter as a fresh sample.
     * Incarnation and instance identity keep reused edicts and UI models apart. */
    FOR_LOOP(i, count_slots) {
        mdxSquirtSlot_t *candidate = squirt_slots + (((hash >> 4) + i) % count_slots);
        uint32_t const age = now - candidate->time;
        if (!candidate->emitter ||
            (candidate->emitter == emitter && candidate->number == entity->number &&
             candidate->generation == entity->generation && candidate->instance_id == entity->instance_id)) {
            slot = candidate;
            break;
        }
        if (!oldest || age > oldest_age) { oldest = candidate; oldest_age = age; }
    }
    if (!slot) slot = oldest;
    fresh = slot->emitter != emitter || slot->number != entity->number ||
            slot->generation != entity->generation || slot->instance_id != entity->instance_id;
    previous = fresh ? frame : slot->frame;
    slot->emitter = emitter; slot->number = entity->number; slot->generation = entity->generation;
    slot->instance_id = entity->instance_id; slot->frame = frame; slot->time = now;
    if (!track || !track->keyframeCount || track->datatype != TDATA_FLOAT1) return 0.0f;
    stride = sizeof(int) + sizeof(float) * (track->linetype > TRACK_LINEAR ? 3 : 1);
    FOR_LOOP(i, track->keyframeCount) {
        mdxKeyFrame_t const *k = (mdxKeyFrame_t const *)((uint8_t const *)track->values + i * stride);
        float const value = *(float const *)k->data;
        float const t = (float)k->time;
        bool crossed;
        if (value <= 0.0f) continue;
        if (fresh) crossed = frame >= t && frame - t < 250.0f; /* first sample of a new unit lags its key */
        else if (frame >= previous) crossed = t > previous && t <= frame;
        else crossed = t <= frame && frame - t < 200.0f; /* loop restart */
        /* Fix (#2915): a change of sequence jumps over the keys of the ones between, and each burst there fired: a
         * killed Goblin Sapper, from Stand to Death, flashed with the blast of its "death spell". */
        if (crossed && mdx_key_in_playing_sequence(model, k->time, frame)) count += value;
    }
    return count;
}

#ifdef BZ_TESTS
float MDLX_TestSquirtCount(renderEntity_t const *entity, mdxModel_t const *model, mdxParticleEmitter_t const *emitter, float frame) {
    return MDLX_SquirtCount(entity, model, emitter, frame);
}
#endif

/* Only one-shot animations stop emitting when held on their final frame.
 * Still emit from idle/Stand loops with equal snapshot frames (e.g. waterfalls
 * and persistent auras), and during the transition into a final frame. */
static bool MDLX_OneShotEmitterFinished(renderEntity_t const *entity, mdxModel_t const *model) {
    mdxSequence_t const *seq;

    if (!MDLX_FrameHeld(entity)) return false;
    seq = R_FindSequenceAtTime(model, entity->frame);
    return seq && (seq->flags & 1) && seq->interval[1] > seq->interval[0] &&
           entity->frame == seq->interval[1] - 1;
}

void MDLX_RenderParticleEmitters(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix) {
    if ((!model->emitters && !model->emitters1 && !model->plays_popcorn) || (model->muted & MUTE_PARTICLES)) return;
    /* Paused Human construction is explicitly marked by the game. The older
     * non-selectable hold also protects dead destructables whose model is
     * missing a suitable one-shot sequence. Existing particles still drain. */
    bool const held = (entity->flags & RF_MDX_EMISSION_PAUSED) ||
                      ((entity->flags & RF_NOT_SELECTABLE) && MDLX_FrameHeld(entity)) ||
                      MDLX_OneShotEmitterFinished(entity, model);
    if (model->plays_popcorn) MDLX_RenderPopcorn(entity, model, model_matrix, !held);
    if (held) return;
    float const frame = MDLX_InterpolatedFrame(model, entity);
    uint16_t rank = 0;

    if (model->emitters1) MDLX_EmitModelParticles(entity, model, model_matrix);
    FOR_EACH_LIST(mdxParticleEmitter_t, emitter, model->emitters) {
        float visibility = 1.0f;
        mdxEmitterOrder_t const order = MDLX_OrderEmitter(entity, model, emitter, model_matrix, rank++);

        if (emitter->keytracks.Visibility) {
            MDLX_GetModelKeytrackValue(model, emitter->keytracks.Visibility, (uint32_t)frame, &visibility);
            if (visibility < EPSILON)
                continue;
        }
        if (emitter->Squirt && emitter->keytracks.EmissionRate) {
            float const count = MDLX_SquirtCount(entity, model, emitter, frame);
            if (count > 0.0f && emitter->node.node_id < MDX_MAX_NODES) {
                MDLX_EnsurePoseSampleRestored();
                mat4_t matrix;
                Matrix4_multiply(model_matrix, &node_matrices[emitter->node.node_id], &matrix);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Speed);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Variation);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Latitude);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Gravity);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Width);
                GET_PARTICLE_ANIM_PARAM(model, emitter, Length);
                mdx_pctx_t ctx = { model, emitter, &matrix, TEAM_INDEX(entity->team),
                    Speed, Variation, Latitude, Gravity, emitter->LifeSpan, Length, Width, mdx_matrix_scale(&matrix),
                    order };
                for (uint32_t n = (uint32_t)MIN(count, 512.0f); n > 0; n--) mdx_spawn_particle(&ctx);
            }
            continue;
        }
        MDLX_EnsurePoseSampleRestored();
        MDLX_RenderHeadEmitter(entity, model, emitter, model_matrix, frame, TEAM_INDEX(entity->team), order);
    }
}
