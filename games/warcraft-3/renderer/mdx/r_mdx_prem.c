#include "r_mdx.h"
#include "r_mdx_classic.h"
#include "renderer/r_emit.h"
#include <strings.h>

/* PREM (ParticleEmitter1) emits whole models: the feathers of Medivh's and the Druid of the Talon's crow deaths,
 * the bones and guts every flying unit bursts into, the Treant's leaves. Each particle is a renderer-owned model
 * instance that leaves the emitter's world pivot along a cone around the emitter's local +Z (half-angle Latitude, in
 * radians: stock files store 3.142 for a full sphere), at Speed units per second, falls with Gravity units per
 * second squared along world -Z and lives LifeSpan seconds. Stock data is read in
 * docs/games/warcraft-3/mdx-event-objects.md#particleemitter1-prem. */

#define MDX_MODEL_PARTICLE_MAX 512 // model instances; a dragon's death burst is ~15 and Lightning Bolt ~100 alive
#define MDX_MODEL_PARTICLE_NUMBER 4096 // entity numbers past MAX_GAME_ENTITIES; clear of the 128 SPN children

/* One emitted model, positioned in closed form from its birth so the solid and alpha passes agree. */
typedef struct {
    model_t *model;
    vec3_t org, vel; /* world units, units per second at birth */
    float grav, yaw, scale, life; /* units/s^2 down, radians about world Z, emitter scale, seconds */
    uint32_t start, team, flags, serial;
    bool active;
} mdxModelParticle_t;

/* What one emitter's spawn callback needs: the emitter's world basis and its sampled tracks. */
typedef struct {
    mdxParticleEmitter1_t const *emitter;
    renderEntity_t const *entity;
    mat4_t const *matrix;
    vec3_t org;
    float speed, lat, grav, life, scale;
} mdxModelParticleCtx_t;

static mdxModelParticle_t model_particles[MDX_MODEL_PARTICLE_MAX];
static uint32_t model_particle_serial;

void MDLX_ClearModelParticles(void) {
    memset(model_particles, 0, sizeof(model_particles));
    model_particle_serial = 0;
}

/* Stock PREM paths name the art-tool .MDL; the archive holds the .mdx of the same stem. R_LoadModel's own .mdl
 * retry strips a trailing digit first and would load FeatherPurple.mdx for FeatherPurple1.MDL, a different feather. */
bool MDLX_ModelParticlePath(cstring_t authored, char *out, uint32_t size) {
    cstring_t dot = authored ? strrchr(authored, '.') : NULL;
    int written;

    if (!dot || (strcasecmp(dot, ".mdl") && strcasecmp(dot, ".mdx"))) return false;
    written = snprintf(out, size, "%.*s.mdx", (int)(dot - authored), authored);
    return written > 0 && (uint32_t)written < size;
}

/* Resolve the emitted model once per emitter; a missing one is logged once and the emitter stays silent. The
 * reference is kept until shutdown: releasing it from MDLX_Release could run inside R_FreeUnusedModels' own sweep,
 * after that sweep had already freed the child. The emitted models are a handful of small shared ones. */
static model_t *MDLX_ModelParticleModel(mdxParticleEmitter1_t *emitter) {
    PATHSTR path;
    bool waits;

    if (emitter->resolved) return emitter->particle;
    if (MDLX_ModelParticlePath(emitter->path, path, sizeof(path))) {
        R_W3PartModel(path, &waits);
        if (waits) return NULL;
    }
    emitter->resolved = true;
    if (!MDLX_ModelParticlePath(emitter->path, path, sizeof(path))) {
        /* TODO: EmitterUsesTGA billboards. No stock model has one (the three stock emitters flagged TGA name an
         * .MDL and emit that model), so their size and colour contract is unknown. */
        fprintf(stderr, "MDX: ParticleEmitter1 '%s' emits '%s', which is not a model; texture particles are not "
                "implemented\n", emitter->node.name, emitter->path);
        return NULL;
    }
    emitter->particle = R_LoadRegisteredModel(path);
    if (emitter->particle->modeltype != ID_MDLX || !emitter->particle->mdx ||
        !emitter->particle->mdx->num_sequences) {
        fprintf(stderr, "MDX: ParticleEmitter1 '%s' model '%s' has no MDX sequence; it emits nothing\n",
                emitter->node.name, path);
        R_ReleaseRegisteredModel(emitter->particle);
        emitter->particle = NULL;
    }
    return emitter->particle;
}

/* Reuse a free slot, or the oldest particle when the pool is full. */
static mdxModelParticle_t *MDLX_AllocModelParticle(void) {
    mdxModelParticle_t *oldest = model_particles;

    FOR_LOOP(i, MDX_MODEL_PARTICLE_MAX) {
        if (!model_particles[i].active) return model_particles + i;
        if (model_particles[i].serial < oldest->serial) oldest = model_particles + i;
    }
    return oldest;
}

static void MDLX_SpawnModelParticle(void *raw) {
    mdxModelParticleCtx_t const *ctx = raw;
    mat4_t basis = *ctx->matrix;
    vec3_t const dir = FX_GenerateRandomDirection(ctx->lat);
    vec3_t world_dir;

    basis.v[12] = basis.v[13] = basis.v[14] = 0;
    world_dir = Matrix4_multiply_vector3(&basis, &dir); /* the emitter's rotation and scale, as PRE2 */
    *MDLX_AllocModelParticle() = (mdxModelParticle_t){
        .model = ctx->emitter->particle, .org = ctx->org, .vel = Vector3_scale(&world_dir, ctx->speed),
        .grav = ctx->grav * ctx->scale, .yaw = (float)rand() / (float)RAND_MAX * 2.0f * (float)M_PI,
        .scale = ctx->scale, .life = ctx->life, .start = tr.viewDef.time, .team = ctx->entity->team,
        .flags = ctx->entity->flags & (RF_NO_FOGOFWAR | RF_NO_LIGHTING | RF_PORTRAIT_LIGHTING),
        .serial = ++model_particle_serial, .active = true,
    };
}

/* Called from MDLX_RenderParticleEmitters in the solid pass, after its emission holds, with the entity's pose bound. */
void MDLX_EmitModelParticles(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix) {
    float const frame = MDLX_InterpolatedFrame(model, entity);

    /* TODO: portraits, HUD models and entity-camera scenes do not draw world children, so they do not emit.
     * Particle models do not emit model particles of their own: no stock particle model has a PREM, and the cap
     * keeps a custom one that emits itself from filling the pool. */
    if ((tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_USE_ENTITY_CAMERA)) ||
        entity->number >= MAX_GAME_ENTITIES + MDX_MODEL_PARTICLE_NUMBER) return;
    FOR_EACH_LIST(mdxParticleEmitter1_t, emitter, model->emitters1) {
        float visible = 1.0f;
        mat4_t matrix;
        vec3_t pivot = { 0 }, axis;

        if (emitter->keytracks.Visibility)
            MDLX_GetModelKeytrackValue(model, emitter->keytracks.Visibility, frame, &visible);
        if (visible < EPSILON || emitter->node.node_id >= MDX_MAX_NODES || !MDLX_ModelParticleModel(emitter))
            continue;
        GET_PARTICLE_ANIM_PARAM(model, emitter, EmissionRate);
        GET_PARTICLE_ANIM_PARAM(model, emitter, Speed);
        GET_PARTICLE_ANIM_PARAM(model, emitter, Latitude);
        GET_PARTICLE_ANIM_PARAM(model, emitter, Gravity);
        GET_PARTICLE_ANIM_PARAM(model, emitter, LifeSpan);
        if (EmissionRate <= 0.0f || LifeSpan <= 0.0f) continue;
        MDLX_EnsurePoseSampleRestored();
        Matrix4_multiply(model_matrix, &node_matrices[emitter->node.node_id], &matrix);
        if (emitter->node.node_id < (uint32_t)model->num_pivots) pivot = model->pivots[emitter->node.node_id];
        axis = (vec3_t){ matrix.v[8], matrix.v[9], matrix.v[10] };
        mdxModelParticleCtx_t ctx = { emitter, entity, &matrix, Matrix4_multiply_vector3(&matrix, &pivot),
            Speed, Latitude, Gravity, LifeSpan, Vector3_len(&axis) };
        float *accum = MDLX_EmitterAccum(emitter, entity, &emitter->accumulator);
        R_EmitParticles(EmissionRate, accum, tr.viewDef.deltaTime, MDLX_SpawnModelParticle, &ctx);
    }
}

/* World transform of a live particle at a presentation time: closed-form flight, upright, turned about Z. */
bool MDLX_ModelParticleTransform(uint32_t slot, uint32_t now, mat4_t *out) {
    mdxModelParticle_t const *p = slot < MDX_MODEL_PARTICLE_MAX ? model_particles + slot : NULL;
    float t, c, s;

    if (!p || !p->active || now - p->start >= (uint32_t)(p->life * 1000.0f)) return false;
    t = (float)(now - p->start) / 1000.0f;
    c = cosf(p->yaw) * p->scale; s = sinf(p->yaw) * p->scale;
    *out = (mat4_t){ .v = { c, s, 0, 0,  -s, c, 0, 0,  0, 0, p->scale, 0,
        p->org.x + p->vel.x * t, p->org.y + p->vel.y * t, p->org.z + p->vel.z * t - 0.5f * p->grav * t * t, 1 } };
    return true;
}

/* Draw every live particle with the world's event children (solid then alpha pass); retire the expired ones. */
void MDLX_DrawModelParticles(void) {
    FOR_LOOP(i, MDX_MODEL_PARTICLE_MAX) {
        mdxModelParticle_t *p = model_particles + i;
        mdxSequence_t const *seq;
        uint32_t span, age;
        mat4_t matrix;

        if (!p->active) continue;
        if (!MDLX_ModelParticleTransform(i, tr.viewDef.time, &matrix)) { p->active = false; continue; }
        /* The first sequence plays from birth (stock particle models have one Stand, or two variants of it). */
        seq = p->model->mdx->sequences;
        span = MAX(seq->interval[1] - seq->interval[0], 1u);
        age = tr.viewDef.time - p->start;
        age = (seq->flags & 1) ? MIN(age, span - 1) : age % span;
        renderEntity_t child = {
            .model = p->model, .number = MAX_GAME_ENTITIES + MDX_MODEL_PARTICLE_NUMBER + i, .generation = p->serial,
            .team = p->team, .flags = p->flags | RF_NO_SHADOW | RF_NO_UBERSPLAT, .scale = p->scale,
            .frame = seq->interval[0] + age, .oldframe = seq->interval[0] + age, .tint = COLOR32_WHITE,
        };
        MDLX_RenderClassicEffects(&child, p->model->mdx, &matrix);
        MDX_RenderModel(&child, p->model->mdx, &matrix);
    }
}
