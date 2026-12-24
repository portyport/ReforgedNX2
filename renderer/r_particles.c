#include "r_local.h"
#include "r_shader.h"

#define NUM_PARTICLE_VERTICES 6
#define MAX_PARTICLES 10000
#define BZ_PARTICLE_TEXTURES 4 // textures per ordered batch; static sampler indices keep GLSL 120/140 and GLES3 compatible

typedef struct particle_vertex {
    vec3_t position;
    color32_t color;
    float size;
    vec3_t tail;
    vec3_t quadRight;
    vec3_t quadUp;
    float uv[3];
    uint8_t axis[2];
} particleVertex_t;

typedef struct particlequad_s {
    vec3_t const *point, *tail, *quad_right, *quad_up;
    float u0, v0, u1, v1;
    color32_t color;
    float size;
} particleQuad_t;

typedef struct particleBatch_s {
    texture_t const *textures[BZ_PARTICLE_TEXTURES];
    uint32_t first, count, texcount;
    BLEND_MODE blend_mode;
    bool fogged; /* its particles take the view's distance fog */
    bool linear; /* cparticle_t.linear */
} particleBatch_t;


typedef struct particleState_s {
    mat4_t viewProjection;
    mat4_t textureMatrix;
    mat4_t model;
    vec3_t eye;
    int texture[BZ_PARTICLE_TEXTURES];
    int fogOfWar;
    bool alphaKey;
    float alphaCutoff;
    bool lit;            /* Enhanced lighting lights this batch: blended or opaque, not additive or modulated */
    int light;           /* its colours are display values (0), light (1), or light that is added (2: by its alpha, 3) */
    bool fogEnable;      /* this batch fades into the view's distance fog */
    vec3_t fogColor;
    vec4_t fogParams;    /* start, end, density, fogEquation_t: R_SceneFogParams */
    vec4_t fogShape; /* R_SceneFogShape */
    int distances;       /* R_SetSoftDistances */
    vec4_t soft;         /* 1 / the picture's size; whether there are distances */
    sceneLight_t scene;  /* the view's (tr.scene), set once per pass */
} particleState_t;


typedef struct particleProg_s {
    shaderProg_t prog;
    particleState_t state;
} particleProg_t;



static struct {
    particleProg_t shader;
//    renderTarget_t *rt[FOW_RT_COUNT];
    buffer_t *particles; /* the open pass's particles; its vertices stay until the pass has drawn them all */
    buffer_t *sprites; /* standalone sprites and ribbons, which may draw in between */
    texture_t *texture;
    particleVertex_t vertices[MAX_PARTICLES * NUM_PARTICLE_VERTICES];
} particles_resources = { 0 };

cparticle_t *active_particles, *free_particles;
cparticle_t particles[MAX_PARTICLES];
int cl_numparticles = MAX_PARTICLES;
static uint32_t particle_generation;

#define PARTICLE_UNIT_DISTANCES 6 // texture unit, after the pictures'
static GLuint particle_distances;
static bool particle_soft; /* the last world view showed one that fades at a surface */

bool R_SoftParticlesWanted(void) {
    bool const seen = particle_soft;
    particle_soft = false;
    return seen && atoi(ri.CvarString("r_soft_particles", "1"));
}

/* Where one view's particle draws stand. A view that draws particles opens its alpha pass with R_OpenParticlePass;
 * R_DrawParticlesUnder may then draw those that lie under one blended layer of a model (#2034, #2942). R_DrawParticles
 * draws the rest and closes the pass. */
typedef enum {
    PARTICLE_PASS_CLOSED, /* R_DrawParticles ages and draws every particle */
    PARTICLE_PASS_OPEN,   /* the view draws particles and has drawn none yet */
    PARTICLE_PASS_AGED,   /* aged and in order, and some may be drawn: R_DrawParticles draws the rest */
} particlePass_t;
static particlePass_t particle_pass;

#define PARTICLE_PLACES 4096u // slots, a power of two; a busy view's visible emitters several times over, so probes stay short
#define PARTICLE_PLACE_PROBES 32u // slots from an emitter's hash it may take
#define PARTICLE_GROUP_SLOTS 16384u // slots, a power of two above MAX_PARTICLES: every particle may have its own group

/* Where the emitters of the view being drawn are (R_PlaceParticles), by emitter. */
static struct {
    uint32_t emitter_id, pass;
    vec3_t pivot;
} particle_places[PARTICLE_PLACES];
static uint32_t particle_place_pass = 1;

/* The particles one emitter drew with one priority: they draw together, oldest first. */
typedef struct {
    vec3_t pivot;
    float distance; /* world units from the eye to the pivot; 0 for particles without a place */
    int32_t priority;
    uint32_t emitter_id; /* 0: without a place, kept together by priority alone */
    uint32_t first, count; /* in the draw order */
    uint16_t rank;
} particleGroup_t;

/* The view's particles in draw order, uploaded once; R_DrawParticlesUnder moves through the groups. */
static struct {
    particleGroup_t groups[MAX_PARTICLES];
    cparticle_t *order[MAX_PARTICLES];
    particleBatch_t batches[MAX_PARTICLES];
    uint32_t num_groups, num_batches;
    uint32_t group, batch; /* the first of each that is not drawn yet */
    cparticle_t const *newest; /* the list's head then: another one means particles spawned since */
} particle_run;
/* Standalone billboards can run between models; retain their shadow and fog bindings on units 1 and 2. */
static int const particle_texunits[BZ_PARTICLE_TEXTURES] = {0, 3, 4, 5};

void R_ClearParticles(void) {
    particle_generation++;
    active_particles = free_particles = NULL;
    for (int i = cl_numparticles - 1; i >= 0; i--) particles[i].next = free_particles, free_particles = particles + i;
    particle_pass = PARTICLE_PASS_CLOSED; /* its order holds recycled particles */
    particle_run.num_groups = particle_run.group = 0;
}

/* Reuse the particle pool while keeping independent views out of each other's draw/update lists. */
cparticle_t *R_BeginParticleScene(particleScene_t *scene) {
    cparticle_t *previous = active_particles;
    active_particles = scene->generation == particle_generation ? scene->active : NULL;
    scene->generation = particle_generation;
    return previous;
}

void R_EndParticleScene(particleScene_t *scene, cparticle_t *previous) {
    scene->active = active_particles;
    active_particles = previous;
}

/* Pool resets invalidate retained scene pointers without walking already recycled particles. */
void R_ClearParticleScene(particleScene_t *scene) {
    if (scene->generation == particle_generation) {
        while (scene->active) {
            cparticle_t *p = scene->active;
            scene->active = p->next; p->next = free_particles; free_particles = p;
        }
    }
    *scene = (particleScene_t){0};
}

cparticle_t *R_SpawnParticle(void) {
    if (!free_particles) return NULL;
    cparticle_t *p = free_particles;
    free_particles = p->next;
    p->next = active_particles;
    active_particles = p;
    p->blend_mode = BLEND_MODE_ADD;
    p->emitter_id = 0;
    p->tail = (vec3_t){0};
    p->quad_right = p->quad_up = (vec3_t){0};
    p->use_uv_curve = false;
    p->use_uv_phases = false;
    p->priority = 0;
    p->rank = 0;
    p->placed = p->drawn = p->fogged = false;
    p->once = p->shown = p->use_uv_rect = p->linear = false;
    p->gain = 1.0f;
    p->soft = 0;
    p->uv_start = p->uv_mid = p->uv_end = 0;
    p->uv_life_start = p->uv_life_end = p->uv_life_repeat = 0;
    p->uv_decay_start = p->uv_decay_end = p->uv_decay_repeat = 0;
    p->size_value_scale = p->size_time_scale = 1.0f;
    return p;
}

void R_DiscardParticle(cparticle_t *particle) {
    cparticle_t **link;

    if (!particle) return;
    for (link = &active_particles; *link && *link != particle; link = &(*link)->next) {}
    if (!*link) return;
    *link = particle->next;
    particle->next = free_particles;
    free_particles = particle;
}

/* Count an effect's logical particles; weather head/tail render copies have no owner key. */
uint32_t R_CountParticlesForEmitter(uint32_t emitter_id) {
    uint32_t count = 0;

    if (!emitter_id) return 0;
    FOR_EACH_LIST(cparticle_t, p, active_particles) {
        if (p->emitter_id == emitter_id && p->time <= p->lifespan)
            ++count;
    }
    return count;
}

/* The slot that holds an emitter's place in this view, or the free one it may take. */
static uint32_t R_ParticlePlaceSlot(uint32_t emitter_id) {
    uint32_t const hash = emitter_id * 2654435761u >> 16;
    FOR_LOOP(i, PARTICLE_PLACE_PROBES) {
        uint32_t const slot = (hash + i) & (PARTICLE_PLACES - 1u);
        if (particle_places[slot].pass != particle_place_pass || particle_places[slot].emitter_id == emitter_id) return slot;
    }
    return PARTICLE_PLACES;
}

/* Say where an emitter is in the view being drawn. Its living particles follow it, since 1.29.2 orders an emitter as a
 * whole (#2034); when it is gone they stay where it was last. */
void R_PlaceParticles(uint32_t emitter_id, vec3_t const *pivot) {
    static bool warned;
    uint32_t const slot = R_ParticlePlaceSlot(emitter_id);
    if (slot < PARTICLE_PLACES) {
        particle_places[slot].emitter_id = emitter_id;
        particle_places[slot].pass = particle_place_pass;
        particle_places[slot].pivot = *pivot;
    } else if (!warned) {
        fprintf(stderr, "Renderer: more particle emitters in view than places (%u); older particles keep their order\n",
                PARTICLE_PLACES);
        warned = true;
    }
}

#define SHADER_TYPE particleState_t
static const shader_desc_t sd_particle = {
    .Name = "particle",
    .Uniforms = {
        UNIFORM(viewProjection, UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(textureMatrix,  UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(model,          UT_FLOAT_MAT4, PRECISION_HIGH),
        UNIFORM(eye,            UT_FLOAT_VEC3, PRECISION_HIGH),
        UNIFORM(texture,        UT_SAMPLER_2D, PRECISION_LOW, BZ_PARTICLE_TEXTURES),
        UNIFORM(fogOfWar,       UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(alphaKey,       UT_BOOL,       PRECISION_LOW),
        UNIFORM(alphaCutoff,    UT_FLOAT,      PRECISION_LOW),
        UNIFORM(lit,            UT_BOOL,       PRECISION_LOW),
        UNIFORM(light,          UT_INT,        PRECISION_LOW),
        UNIFORM(fogEnable,      UT_BOOL,       PRECISION_LOW),
        UNIFORM(fogColor,       UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM(fogParams,      UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(fogShape,       UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM(distances,      UT_SAMPLER_2D, PRECISION_LOW),
        UNIFORM(soft,           UT_FLOAT_VEC4, PRECISION_HIGH),
        UNIFORM_AT(scene.mode,     lightMode, UT_INT,        PRECISION_LOW),
        UNIFORM_AT(scene.fogMask,  fogMask,   UT_INT,        PRECISION_LOW),
        UNIFORM_AT(scene.toSun,    toSun,     UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM_AT(scene.sunColor, sunColor,  UT_FLOAT_VEC3, PRECISION_LOW),
        UNIFORM_AT(scene.ambient,  ambient,   UT_FLOAT_VEC3, PRECISION_LOW),
    },
    .Attributes = {
        ATTRIB(position, attrib_position,     UT_FLOAT_VEC3),
        ATTRIB(color,    attrib_color,        UT_COLOR),
        ATTRIB(texcoord, attrib_texcoord,     UT_FLOAT_VEC3),
        ATTRIB(size,     attrib_particleSize, UT_FLOAT),
        ATTRIB(tail,     attrib_particleTail, UT_FLOAT_VEC3),
        ATTRIB(quadRight, attrib_particleQuadRight, UT_FLOAT_VEC3),
        ATTRIB(quadUp, attrib_particleQuadUp, UT_FLOAT_VEC3),
        ATTRIB(axis,     attrib_particleAxis, UT_FLOAT_VEC2),
    },
    .Shared = {
        SHARED(color,    UT_COLOR),
        SHARED(texcoord, UT_FLOAT_VEC3),
        SHARED(texcoord2, UT_FLOAT_VEC3),
        SHARED(worldPos, UT_FLOAT_VEC3),
    },
    .VertexBody =
        "vec4 vert() {\n"
        "  mat4 m = u_viewProjection;\n"
        "  vec3 cameraLeft = normalize(vec3(m[0][0], m[1][0], m[2][0]));\n"
        "  vec3 left = cameraLeft * a_size;\n"
        "  vec3 up = normalize(vec3(m[0][1], m[1][1], m[2][1])) * a_size;\n"
        "  vec3 pos;\n"
        "  v_color = a_color;\n"
        "  if (dot(a_quadRight, a_quadRight) > 0.0) {\n"
        "    if (u_light != 0) v_color.rgb *= a_tail.x;\n" /* cparticle_t.gain */
        "    pos = a_position + a_quadRight * ((a_axis.x - 0.5) * a_size) + a_quadUp * ((a_axis.y - 0.5) * a_size);\n"
        "  } else if (dot(a_tail, a_tail) > 0.0) {\n"
        "    vec3 point = a_position - a_tail * (1.0 - a_axis.y);\n"
        "    vec3 side = cross(normalize(a_tail), u_eye - point);\n"
        "    float sideLength = length(side);\n"
        "    if (sideLength < 0.0001) side = cameraLeft; else side /= sideLength;\n"
        "    pos = point + side * ((a_axis.x - 0.5) * a_size);\n"
        "  } else {\n"
        "    mat3 bb_mat = mat3(left, up, a_position);\n"
        "    pos = bb_mat * vec3(a_axis - vec2(0.5), 1.0);\n"
        "  }\n"
        "  v_texcoord = a_texcoord;\n"
        "  v_texcoord2 = vec3((u_textureMatrix * vec4(pos, 1.0)).xy, u_light != 0 ? a_tail.y : 0.0);\n" /* 1 / cparticle_t.soft */
        "  v_worldPos = pos;\n"
        "  return u_viewProjection * vec4(pos, 1.0);\n"
        "}\n",
    /* Waterfalls are PRE2-only models; the old unfogged particle pass exposed the whole effect through black FOW. */
    .FragmentBody =
        BZ_ENHANCED_FOG_GLSL
        BZ_ENHANCED_PARTICLE_GLSL
        BZ_FOW_OBJECT_GLSL
        "vec4 frag() {\n"
        "  vec4 col;\n"
        "  if (v_texcoord.z < 0.5) col = texture(u_texture[0], v_texcoord.xy);\n"
        "  else if (v_texcoord.z < 1.5) col = texture(u_texture[1], v_texcoord.xy);\n"
        "  else if (v_texcoord.z < 2.5) col = texture(u_texture[2], v_texcoord.xy);\n"
        "  else col = texture(u_texture[3], v_texcoord.xy);\n"
        "  if (u_light != 0) {\n"
        "    vec3 sum = pow(col.rgb, vec3(2.2)) * v_color.rgb;\n"
        "    col.a *= v_color.a;\n"
        "    if (u_soft.z > 0.0 && v_texcoord2.z > 0.0) {\n"
        "      vec2 away = texture(u_distances, gl_FragCoord.xy * u_soft.xy).rg;\n"
        "      float fade = clamp(((away.r + away.g / 255.0) * 8192.0 - 1.0 / gl_FragCoord.w) * v_texcoord2.z, 0.0, 1.0);\n"
        "      if (u_light == 3) sum *= fade; else col.a *= fade;\n"
        "    }\n"
        "    if (u_light == 2) sum *= col.a;\n"
        "    col.rgb = pow(clamp(sum, 0.0, 1.0), vec3(u_light == 1 ? 1.0 / 2.2 : 1.0 / 1.45));\n" /* see glBlendFunc */
        "  } else {\n"
        "    col *= v_color;\n"
        "  }\n"
        /* No shadow lookup at a particle yet: full sun (1.0). */
        "  if (u_lightMode == LIGHTING_ENHANCED && u_lit)\n"
        "    col.rgb = enh_particle_light(col.rgb, normalize(v_worldPos - u_eye), u_toSun, u_sunColor, u_ambient,\n"
        "                                 col.a, 1.0);\n"
        "#ifdef USE_FOGOFWAR\n"
        "  col.rgb = apply_fow_object(col.rgb, texture(u_fogOfWar, v_texcoord2.xy).r, 0.0);\n"
        "#endif\n"
        BZ_SCENE_FOG_GLSL
        "#ifdef BZ_USE_MSAA\n"
        "  if (u_alphaKey) {\n"
        "    float edge = max(fwidth(col.a), 1.0 / 255.0);\n"
        "    col.a = smoothstep(u_alphaCutoff - edge, u_alphaCutoff + edge, col.a);\n"
        "  } else\n"
        "#endif\n"
        "  if (col.a < u_alphaCutoff) discard;\n"
        "  return col;\n"
        "}\n",
};
#undef SHADER_TYPE

/* Emit one billboard, tail or flat quad in the batch's first texture slot. */
static particleVertex_t *R_AddParticleQuad(particleVertex_t *buffer, particleQuad_t const *quad) {
    static uint8_t const axis[NUM_PARTICLE_VERTICES][2] = {{0,0}, {255,0}, {255,255}, {255,255}, {0,255}, {0,0}};
    static uint8_t const uv_index[NUM_PARTICLE_VERTICES][2] = {{0,1}, {2,1}, {2,3}, {2,3}, {0,3}, {0,1}};
    float const uv[4] = {quad->u0, quad->v0, quad->u1, quad->v1};
    particleVertex_t base = {
        .position = *quad->point,
        .color = quad->color,
        .size = quad->size,
        .tail = quad->tail ? *quad->tail : (vec3_t){0},
        .quadRight = quad->quad_right ? *quad->quad_right : (vec3_t){0},
        .quadUp = quad->quad_up ? *quad->quad_up : (vec3_t){0},
    };

    FOR_LOOP(i, NUM_PARTICLE_VERTICES) {
        base.uv[0] = uv[uv_index[i][0]];
        base.uv[1] = uv[uv_index[i][1]];
        base.axis[0] = axis[i][0];
        base.axis[1] = axis[i][1];
        *buffer++ = base;
    }
    return buffer;
}

particleVertex_t *R_AddParticle(particleVertex_t *buffer,
              vec3_t const *point,
              vec3_t const *tail,
              vec3_t const *quad_right,
              vec3_t const *quad_up,
              color32_t uvr,
              color32_t color,
              float size)
{
    uint8_t *uv = (uint8_t *)&uvr;
    particleQuad_t const quad = {
        .point = point, .tail = tail, .quad_right = quad_right, .quad_up = quad_up,
        .u0 = BYTE2FLOAT(uv[0]), .v0 = BYTE2FLOAT(uv[1]),
        .u1 = BYTE2FLOAT(uv[2]), .v1 = BYTE2FLOAT(uv[3]),
        .color = color, .size = size,
    };
    return R_AddParticleQuad(buffer, &quad);
}

/* The order groups draw in: a lower authored priority first, as BloodElfBall's FireBack (-10) and FireFront (100) name it
 * (#940), then the farther emitter, then of two as far the last of the model (#2034). */
static int R_CompareParticleGroups(void const *a, void const *b) {
    particleGroup_t const *lhs = a, *rhs = b;
    if (lhs->priority != rhs->priority) return lhs->priority < rhs->priority ? -1 : 1;
    if (lhs->distance != rhs->distance) return lhs->distance > rhs->distance ? -1 : 1;
    if (lhs->rank != rhs->rank) return (int)rhs->rank - (int)lhs->rank;
    return lhs->emitter_id < rhs->emitter_id ? -1 : lhs->emitter_id > rhs->emitter_id;
}

/* Age the view's particles and free the expired ones. The list stays in spawn order, the newest first. */
void R_UpdateParticles(void) {
    float const seconds = tr.viewDef.deltaTime / 1000.f;
    for (cparticle_t **link = &active_particles; *link;) {
        cparticle_t *p = *link;
        if (!p->once) p->time += seconds;
        p->drawn = false;
        if (p->once ? p->shown : p->time > p->lifespan) {
            *link = p->next;
            p->next = free_particles;
            free_particles = p;
        } else link = &p->next;
    }
}

/* Put the particles the pass has not drawn yet in draw order: group them by emitter, sort the groups, and lay out each
 * one's particles from the oldest to the newest.
 * Fix (#1184): equal priorities drew newest first, so the oldest, faded puff of a smoke trail covered the fresh ones
 * and a Shade's trail read brighter than 1.29.2's; retail puts the newest on top (one puff every 0.5 s shows a
 * sawtooth of that period). Returns how many there are. */
static uint32_t R_OrderParticles(void) {
    static uint16_t slots[PARTICLE_GROUP_SLOTS]; /* a group's index + 1 */
    static uint16_t owner[MAX_PARTICLES], moved[MAX_PARTICLES]; /* a particle's group; a group's index after the sort */
    uint32_t total = 0, num = 0, first = 0;

    memset(slots, 0, sizeof(slots));
    FOR_EACH_LIST(cparticle_t, p, active_particles) {
        if (p->drawn) continue;
        uint32_t const id = p->placed ? p->emitter_id : 0;
        uint32_t const key = id ^ ((uint32_t)p->priority << 16 | p->rank);
        uint32_t slot = (key * 2654435761u >> 16) & (PARTICLE_GROUP_SLOTS - 1u);
        particleGroup_t *group;
        for (;; slot = (slot + 1u) & (PARTICLE_GROUP_SLOTS - 1u)) {
            group = particle_run.groups + (slots[slot] ? slots[slot] - 1u : num);
            if (!slots[slot] || (group->emitter_id == id && group->priority == p->priority && group->rank == p->rank)) break;
        }
        if (!slots[slot]) {
            uint32_t const place = id ? R_ParticlePlaceSlot(id) : PARTICLE_PLACES;
            bool const here = place < PARTICLE_PLACES && particle_places[place].pass == particle_place_pass;
            *group = (particleGroup_t){ .pivot = here ? particle_places[place].pivot : p->pivot, .emitter_id = id,
                                        .priority = p->priority, .rank = p->rank, .first = num };
            if (id) group->distance = Vector3_distance(&group->pivot, &tr.scene.eye);
            slots[slot] = (uint16_t)++num;
        }
        p->pivot = group->pivot;
        group->count++;
        owner[total++] = (uint16_t)(group - particle_run.groups);
    }
    if (num > 1) qsort(particle_run.groups, num, sizeof(*particle_run.groups), R_CompareParticleGroups);
    FOR_LOOP(i, num) {
        particleGroup_t *group = particle_run.groups + i;
        moved[group->first] = (uint16_t)i; /* `first` held its index before the sort */
        first += group->count;
        group->first = first; /* the list runs from the newest: each group fills from its end */
    }
    total = 0;
    FOR_EACH_LIST(cparticle_t, p, active_particles)
        if (!p->drawn) particle_run.order[--particle_run.groups[moved[owner[total++]]].first] = p;
    particle_run.num_groups = num;
    return total;
}

static inline float R_ParticleLerp(float a, float b, float t) {
    return a * (1.0f - t) + b * t;
}

color32_t FX_LerpColor(color32_t a, color32_t b, float t) {
    return (color32_t) {
        .r = (uint8_t)R_ParticleLerp(a.r, b.r, t),
        .g = (uint8_t)R_ParticleLerp(a.g, b.g, t),
        .b = (uint8_t)R_ParticleLerp(a.b, b.b, t),
        .a = (uint8_t)R_ParticleLerp(a.a, b.a, t),
    };
}

float FX_BlendFloat(uint8_t const *values, float k, float midtime) {
    k = MIN(MAX(k, 0.0f), 1.0f);
    if (k > midtime) {
        return R_ParticleLerp(values[1], values[2], (k - midtime) / MAX(1.0f - midtime, 0.0001f));
    } else {
        return R_ParticleLerp(values[0], values[1], k / MAX(midtime, 0.0001f));
    }
}

color32_t FX_BlendColor(cparticle_t const *p) {
    float k = p->lifespan > 0.0f ? MIN(MAX(p->time / p->lifespan, 0.0f), 1.0f) : 0.0f;
    float t = (float)p->midtime / (float)0xff;
    if (k > t) {
        return FX_LerpColor(p->color[1], p->color[2], (k - t) / MAX(1.0f - t, 0.0001f));
    } else {
        return FX_LerpColor(p->color[0], p->color[1], k / MAX(t, 0.0001f));
    }
}

/* One VBO replacement owns the whole pass; material runs draw ranges without replacing in-flight data. */
static void R_UploadParticles(buffer_t const *buffer, particleVertex_t const *pv) {
    R_Call(glBindVertexArray, buffer->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, buffer->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(particleVertex_t) * (pv - particles_resources.vertices), particles_resources.vertices, GL_DYNAMIC_DRAW);
}

/* Keep interleaved textures in vertex order; blend or fog changes and a full sampler set end the batch. */
static uint32_t R_ParticleTextureSlot(particleBatch_t *batch, cparticle_t const *p) {
    texture_t const *texture = p->texture ? p->texture : particles_resources.texture;
    if (batch->count && (batch->blend_mode != p->blend_mode || batch->fogged != p->fogged || batch->linear != p->linear))
        return BZ_PARTICLE_TEXTURES;
    FOR_LOOP(i, batch->texcount)
        if (batch->textures[i] == texture) return i;
    if (batch->texcount == BZ_PARTICLE_TEXTURES) return BZ_PARTICLE_TEXTURES;
    batch->blend_mode = p->blend_mode;
    batch->fogged = p->fogged;
    batch->linear = p->linear;
    batch->textures[batch->texcount] = texture;
    return batch->texcount++;
}

/* One uninterrupted pass owns common uniforms, FOW and two-sided culling; immediate draws start a new pass. */
static GLboolean R_BeginParticleDraws(mat4_t const *matrix) {
    GLboolean const cull_enabled = glIsEnabled(GL_CULL_FACE);
    particles_resources.shader.state.model = *matrix;
    particles_resources.shader.state.viewProjection = tr.viewDef.viewProjectionMatrix;
    particles_resources.shader.state.eye = tr.viewDef.camerastate[0].eye;
    particles_resources.shader.state.scene = tr.scene;
    particles_resources.shader.state.fogColor = tr.viewDef.fogColor;
    particles_resources.shader.state.fogParams = R_SceneFogParams(&tr.viewDef);
    particles_resources.shader.state.fogShape = R_SceneFogShape(&tr.viewDef);
    particles_resources.shader.state.textureMatrix = tr.viewDef.textureMatrix;
    if (particle_distances) {
        R_ActiveTexture(GL_TEXTURE0 + PARTICLE_UNIT_DISTANCES);
        R_BindGLTexture(GL_TEXTURE_2D, particle_distances);
    }
#ifdef USE_FOGOFWAR
    R_ActiveTexture(GL_TEXTURE2);
    R_BindGLTexture(GL_TEXTURE_2D, (tr.viewDef.rdflags & RDF_NOWORLDMODEL) ? tr.texture[TEX_WHITE]->texid : R_GetFogOfWarTexture());
#endif
    if (cull_enabled) R_Call(glDisable, GL_CULL_FACE);
    return cull_enabled;
}

/* Bind only changes within this pass; the caller's stack cache cannot outlive intervening model/UI draws. */
static void R_DrawParticleBatch(particleBatch_t const *batch, texture_t const **bound) {
    BLEND_MODE blend_mode = batch->blend_mode;
    FOR_LOOP(i, BZ_PARTICLE_TEXTURES) {
        texture_t const *texture = batch->textures[i < batch->texcount ? i : 0];
        if (bound[i] == texture) continue;
        R_ActiveTexture(GL_TEXTURE0 + particle_texunits[i]);
        R_BindGLTexture(GL_TEXTURE_2D, texture->texid);
        bound[i] = texture;
    }
    R_ActiveTexture(GL_TEXTURE0);
    particles_resources.shader.state.alphaKey = blend_mode == BLEND_MODE_ALPHAKEY;
    /* Fix (#3162): alpha key kept texels from 128 on and the other modes all of them, so modulated smoke darkened a
     * whole square where 1.29.2 leaves its transparent texels out. */
    particles_resources.shader.state.alphaCutoff = R_AlphaCutoff(blend_mode);
    /* Smoke, dust and blood take the scene's light; additive and modulated effects (fire, magic) glow as authored. */
    particles_resources.shader.state.lit = blend_mode == BLEND_MODE_BLEND || blend_mode == BLEND_MODE_NONE ||
        blend_mode == BLEND_MODE_ALPHAKEY;
    particles_resources.shader.state.light = !batch->linear ? 0 : blend_mode == BLEND_MODE_ADD ? 2 : blend_mode == BLEND_MODE_ADDALPHA ? 3 : 1;
    /* Fix (#3131): the program knew no distance fog, so smoke stood bright over ground that had faded to black. */
    particles_resources.shader.state.fogEnable = batch->fogged && tr.viewDef.fogEnable;
    R_SetAlphaKeyState(blend_mode == BLEND_MODE_ALPHAKEY);
    if (blend_mode == BLEND_MODE_NONE) {
        R_Call(glDisable, GL_BLEND);
        R_Call(glDepthMask, GL_TRUE);
        R_Call(glBlendFunc, GL_ONE, GL_ZERO);
    } else if (blend_mode != BLEND_MODE_ALPHAKEY) {
        R_Call(glEnable, GL_BLEND);
        R_Call(glDepthMask, GL_FALSE);
        switch (blend_mode) {
        case BLEND_MODE_ADD:
        case BLEND_MODE_ADDALPHA:
            /* Shared particle legacy: ADD means alpha-weighted additive, ADDALPHA unweighted additive. The picture holds
             * display values, so light cannot just be added: d = pow(pow(d, 2.2) + light, 1 / 2.2). A blend comes close to
             * that with d += (1 - d) * pow(light, 1 / 1.45), 0.04 off at most times for up to six layers. */
            R_Call(glBlendFunc, !batch->linear && blend_mode == BLEND_MODE_ADD ? GL_SRC_ALPHA : GL_ONE,
                   batch->linear ? GL_ONE_MINUS_SRC_COLOR : GL_ONE);
            break;
        case BLEND_MODE_MODULATE:
            R_Call(glBlendFunc, GL_ZERO, GL_SRC_COLOR);
            break;
        case BLEND_MODE_MODULATE_2X:
            R_Call(glBlendFunc, GL_DST_COLOR, GL_SRC_COLOR);
            break;
        default:
            R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            break;
        }
    }
    R_StatsDraw(GL_TRIANGLES, batch->count, 1);
    R_ApplyShader(&particles_resources.shader);
    R_Call(glDrawArrays, GL_TRIANGLES, batch->first, batch->count);
}

/* Standalone sprites and ribbons replace their own buffer before their immediate draw. */
static void R_FlushParticles(texture_t const *texture, mat4_t const *matrix, particleVertex_t *pv, BLEND_MODE blend_mode) {
    R_UploadParticles(particles_resources.sprites, pv);
    texture_t const *bound[BZ_PARTICLE_TEXTURES] = {0};
    GLboolean const cull_enabled = R_BeginParticleDraws(matrix);
    R_DrawParticleBatch(&(particleBatch_t){ .textures = {texture ? texture : particles_resources.texture}, .texcount = 1, .count = (uint32_t)(pv - particles_resources.vertices), .blend_mode = blend_mode }, bound);
    if (cull_enabled) R_Call(glEnable, GL_CULL_FACE);
}

/* Resolve one particle's atlas cell index from its optional two-phase curve (life/decay with repeat),
 * three-point curve, or default linear sweep across rows * columns. */
static uint32_t FX_ParticleFrameIndex(cparticle_t const *p) {
    uint32_t const columns = p->columns ? p->columns : 1;
    uint32_t const rows = p->rows ? p->rows : 1;
    uint32_t const total = columns * rows;
    float k = (p->lifespan > 0.0f) ? (p->time / p->lifespan) : 0.0f;
    uint32_t frame;

    k = MIN(MAX(k, 0.0f), 1.0f);
    if (p->use_uv_phases) {
        float const mid = BYTE2FLOAT(p->midtime);
        bool const decay = k > mid;
        uint32_t const start = decay ? p->uv_decay_start : p->uv_life_start;
        uint32_t const end = decay ? p->uv_decay_end : p->uv_life_end;
        uint32_t const rep = MAX((uint32_t)(decay ? p->uv_decay_repeat : p->uv_life_repeat), 1u);
        float const u = decay
            ? ((1.0f - mid) > 0.0001f ? MIN(MAX((k - mid) / (1.0f - mid), 0.0f), 1.0f) : 1.0f)
            : (mid > 0.0001f ? MIN(MAX(k / mid, 0.0f), 1.0f) : 1.0f);
        uint32_t const span = end >= start ? (end - start + 1u) : (start - end + 1u);
        uint32_t const step = u >= 1.0f ? (span - 1u) : ((uint32_t)(u * (float)(rep * span)) % span);
        frame = end >= start ? (start + step) : (start - step);
    } else if (p->use_uv_curve) {
        float mid = BYTE2FLOAT(p->midtime);
        float value;
        if (k > mid)
            value = R_ParticleLerp(p->uv_mid, p->uv_end, (k - mid) / MAX(1.0f - mid, 0.0001f));
        else
            value = R_ParticleLerp(p->uv_start, p->uv_mid, k / MAX(mid, 0.0001f));
        frame = (uint32_t)MAX(value, 0.0f);
    } else {
        /* Default sprite-sheet animation advances over each particle's lifetime,
         * not a global clock, so independent particles do not strobe in sync. */
        frame = (uint32_t)(k * (float)total);
    }
    if (frame >= total) frame = total - 1;
    return frame;
}

static color32_t FX_GetFrame(cparticle_t const *p) {
    uint32_t columns = p->columns ? p->columns : 1;
    uint32_t rows = p->rows ? p->rows : 1;
    uint32_t frame = FX_ParticleFrameIndex(p);
    uint32_t u = frame % columns;
    uint32_t v = frame / columns;
    uint32_t usize = 256 / columns;
    uint32_t vsize = 256 / rows;
    /* BLP rows are stored top-down, while the billboard quad maps +Y to V=1. */
    return (color32_t) {
        usize * u,
        vsize * (v + 1) - 1,
        usize * (u + 1) - 1,
        vsize * v,
    };
}

/* Order the particles the pass has not drawn yet, build their quads and batches, and upload them once. */
static void R_PrepareParticles(void) {
    particleVertex_t *pv = particles_resources.vertices;
    particlePerf_t stats = {0};
    particleBatch_t batch = {0};
    uint32_t const num = R_OrderParticles();

    particle_run.newest = active_particles;
    particle_run.num_batches = particle_run.group = particle_run.batch = 0;
    FOR_LOOP(i, num) {
        cparticle_t *p = particle_run.order[i];
        uint32_t slot = R_ParticleTextureSlot(&batch, p);
        if (slot == BZ_PARTICLE_TEXTURES) {
            stats.blends += batch.blend_mode != p->blend_mode;
            stats.texfull += batch.blend_mode == p->blend_mode;
            stats.batches++; stats.texsum += batch.texcount;
            particle_run.batches[particle_run.num_batches++] = batch;
            batch = (particleBatch_t){ .first = batch.first + batch.count };
            slot = R_ParticleTextureSlot(&batch, p);
        }
        /* Kinematics: org = org0 + vel0*t + 1/2*accel*t^2. The original engine
         * integrates gravity per-frame (semi-implicit Euler), which over a
         * particle's life is the 1/2*a*t^2 closed form below; applying the full
         * a*t^2 made gravity-driven particles fall ~2x too fast. */
        float const t = p->time;
        float const half_t2 = 0.5f * t * t;
        vec3_t const org = {
            p->org.x + p->vel.x * t + p->accel.x * half_t2,
            p->org.y + p->vel.y * t + p->accel.y * half_t2,
            p->org.z + p->vel.z * t + p->accel.z * half_t2,
        };
        color32_t const col = FX_BlendColor(p);
        float const size = p->size_value_scale * FX_BlendFloat(p->size, t * p->size_time_scale,
                                                               BYTE2FLOAT(p->midtime));
        color32_t const uvr = FX_GetFrame(p);
        uint8_t const *uv = (uint8_t const *)&uvr;
        float const u0 = p->use_uv_rect ? p->uv_rect[0] : BYTE2FLOAT(uv[0]), v0 = p->use_uv_rect ? p->uv_rect[1] : BYTE2FLOAT(uv[1]);
        float const u1 = p->use_uv_rect ? p->uv_rect[2] : BYTE2FLOAT(uv[2]), v1 = p->use_uv_rect ? p->uv_rect[3] : BYTE2FLOAT(uv[3]);
        float const fslot = (float)slot;
        vec3_t const qr = p->quad_right, qu = p->quad_up, tail = p->linear ? (vec3_t){ p->gain, p->soft > 0 ? 1 / p->soft : 0 } : p->tail;
        particle_soft |= p->soft > 0 && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL);
        p->shown = true;
        static uint8_t const ax[6][2] = {{0,0}, {255,0}, {255,255}, {255,255}, {0,255}, {0,0}};
        float const us[6] = { u0, u1, u1, u1, u0, u0 };
        float const vs[6] = { v0, v0, v1, v1, v1, v0 };
        /* Fix (#1943): a tail (the shader's path when it has no XY quad) runs its texture's U along the streak, U0 at
         * the head (axis.y 1) and U1 at the tail end, with V across it. U across drew Forcewall's ForceField.blp
         * (blue to white along U) as solid white sheets; 1.29.2 shows streaks white at the ground and blue at the top. */
        bool const streak = Vector3_lengthsq(&tail) > 0 && Vector3_lengthsq(&qr) <= 0;
        /* Write directly to each output vertex to avoid stack store-to-load forwarding stalls. */
        FOR_LOOP(k, NUM_PARTICLE_VERTICES) {
            particleVertex_t *d = pv + k;
            d->position = org;
            d->color = col;
            d->size = size;
            d->tail = tail;
            d->quadRight = qr;
            d->quadUp = qu;
            d->uv[0] = streak ? (ax[k][1] ? u0 : u1) : us[k];
            d->uv[1] = streak ? (ax[k][0] ? v1 : v0) : vs[k];
            d->uv[2] = fslot;
            d->axis[0] = ax[k][0];
            d->axis[1] = ax[k][1];
        }
        pv += NUM_PARTICLE_VERTICES;
        batch.count += NUM_PARTICLE_VERTICES;
        stats.alive++;
    }
    if (!stats.alive) return;
    particle_run.batches[particle_run.num_batches++] = batch;
    stats.batches++; stats.texsum += batch.texcount;
    R_UploadParticles(particles_resources.particles, pv);
    stats.bytes = (uint64_t)stats.alive * NUM_PARTICLE_VERTICES * sizeof(particleVertex_t);
    R_ProfileParticles(&stats);
}

/* Whether a group lies under a layer of this priority, `distance` from the eye. */
static bool R_ParticleGroupUnder(particleGroup_t const *group, int32_t priority, float distance) {
    return group->priority < priority || (group->priority == priority && group->distance >= distance);
}

/* Draw the groups from the first undrawn one up to `last`. A batch may reach beyond them: it draws in parts. */
static void R_DrawParticleGroups(uint32_t last) {
    if (particle_run.group >= last) return;
    particleGroup_t const *end = particle_run.groups + last - 1;
    uint32_t const from = particle_run.groups[particle_run.group].first * NUM_PARTICLE_VERTICES;
    uint32_t const to = (end->first + end->count) * NUM_PARTICLE_VERTICES;
    texture_t const *bound[BZ_PARTICLE_TEXTURES] = {0};
    mat4_t matrix;

    Matrix4_identity(&matrix);
    R_Call(glBindVertexArray, particles_resources.particles->vao);
    GLboolean const cull_enabled = R_BeginParticleDraws(&matrix);
    for (; particle_run.batch < particle_run.num_batches; particle_run.batch++) {
        particleBatch_t part = particle_run.batches[particle_run.batch];
        uint32_t const batch_end = part.first + part.count;
        if (part.first >= to) break;
        part.first = MAX(part.first, from);
        part.count = MIN(batch_end, to) - part.first;
        R_DrawParticleBatch(&part, bound);
        if (batch_end > to) break;
    }
    if (cull_enabled) R_Call(glEnable, GL_CULL_FACE);
    R_SetAlphaKeyState(false);
    particle_run.group = last;
}

void R_SetSoftDistances(GLuint texture, size2_t size) {
    particle_distances = texture;
    particles_resources.shader.state.soft = texture ? (vec4_t){ 1.0f / size.width, 1.0f / size.height, 1, 0 } : (vec4_t){ 0 };
}

void R_OpenParticlePass(void) { particle_pass = PARTICLE_PASS_OPEN; }

/* Whether an open pass has particles left that R_DrawParticlesUnder would draw. The first call ages and orders them. */
bool R_ParticlesUnder(int32_t priority, float distance) {
    if (particle_pass == PARTICLE_PASS_CLOSED) return false;
    if (particle_pass == PARTICLE_PASS_OPEN) {
        R_UpdateParticles();
        R_PrepareParticles();
        particle_pass = PARTICLE_PASS_AGED;
    }
    return particle_run.group < particle_run.num_groups &&
           R_ParticleGroupUnder(particle_run.groups + particle_run.group, priority, distance);
}

/* Draw what an open pass has left of the particles that lie under a model's layer: those of a lower priority plane, and
 * those of its plane whose emitter is as far from the eye as the layer or farther. 1.29.2 draws a plane that way, far to
 * near and a layer after the particles as far as it, in portraits (#2034) and in the world (#2942).
 * The Wisp's black backdrop (-100) so darkens the ground under its additive glow instead of covering it (#940), and the
 * Banshee's robe lies over its glow, whose emitter is in the body (#2218). */
void R_DrawParticlesUnder(int32_t priority, float distance) {
    if (!R_ParticlesUnder(priority, distance)) return;
    uint32_t last = particle_run.group + 1;
    while (last < particle_run.num_groups && R_ParticleGroupUnder(particle_run.groups + last, priority, distance)) last++;
    R_DrawParticleGroups(last);
}

void R_DrawParticles(void) {
    bool const aged = particle_pass == PARTICLE_PASS_AGED;
    particle_pass = PARTICLE_PASS_CLOSED;
    if (!aged) R_UpdateParticles();
    /* Particles spawned since an earlier draw of this pass are new: no time to add, only an order to take. */
    if (aged && particle_run.newest != active_particles && particle_run.group) {
        particleGroup_t const *drawn = particle_run.groups + particle_run.group - 1;
        FOR_LOOP(i, drawn->first + drawn->count) particle_run.order[i]->drawn = true;
    }
    if (!aged || particle_run.newest != active_particles) R_PrepareParticles();
    R_DrawParticleGroups(particle_run.num_groups);
    particle_run.num_groups = particle_run.group = 0;
    particle_place_pass++; /* the next view's emitters tell their own places */
}

/* Draw a single camera-facing (billboarded) sprite at a world position, reusing the particle
 * billboard pipeline. BLP textures are stored top-down and the particle shader maps a quad's top
 * vertex to V=1, so the UV rect is V-flipped to keep the sprite upright (top of image at top of quad). */
void R_DrawBillboardSprite(texture_t const *texture, vec3_t const *origin, float size, color32_t color) {
    mat4_t matrix;
    particleVertex_t *pv = particles_resources.vertices;
    color32_t const uv = { 0, 255, 255, 0 };

    if (!texture) texture = particles_resources.texture;
    Matrix4_identity(&matrix);
    pv = R_AddParticle(pv, origin, NULL, NULL, NULL, uv, color, size);
    R_FlushParticles(texture, &matrix, pv, BLEND_MODE_BLEND);
    R_SetAlphaKeyState(false);
}

/* The offset from a ribbon's line to its edge at one point: across the sum of the directions of the segments that meet
 * there, as wide as anywhere else, and turned to the eye. Nothing at the two ends. */
static vec3_t R_RibbonSide(ribbonDraw_t const *draw, uint32_t point, vec3_t const *eye) {
    vec3_t const *at = draw->points + point;
    vec3_t before, after, along, view, side;
    if (!point || point + 1 == draw->point_count) return (vec3_t){ 0 };
    before = Vector3_sub(at, at - 1), after = Vector3_sub(at + 1, at);
    Vector3_normalize(&before); Vector3_normalize(&after);
    along = Vector3_add(&before, &after), view = Vector3_sub(eye, at);
    side = Vector3_cross(&along, &view);
    Vector3_normalize(&side);
    return Vector3_scale(&side, draw->half_width);
}

/* Write a ribbon's quads, two triangles a segment that share their edge with the next segment's. The particle shader
 * leaves a vertex without a size where it is. Fix (#3165): each segment was a quad of its own, which gaped and doubled
 * at the bends, and ended as wide as it began. 1.29.2's strips (input-lightning-bolts.j) join along one edge. The top of
 * the texture lies on the left as seen from the first point, and its middle on both end points, so it runs straight
 * into them. */
static particleVertex_t *R_AddRibbon(particleVertex_t *pv, ribbonDraw_t const *draw, vec3_t const *eye) {
    particleVertex_t const *limit = particles_resources.vertices + MAX_PARTICLES * NUM_PARTICLE_VERTICES;
    float const step = 1.0f / (float)(draw->point_count - 1);
    vec3_t side = { 0 };
    FOR_LOOP(i, draw->point_count - 1) {
        static uint8_t const corner[NUM_PARTICLE_VERTICES][2] = { {0,0}, {0,1}, {1,1}, {1,1}, {1,0}, {0,0} }; /* point, edge */
        vec3_t const next = R_RibbonSide(draw, i + 1, eye);
        if (pv + NUM_PARTICLE_VERTICES > limit) break;
        FOR_LOOP(k, NUM_PARTICLE_VERTICES) {
            uint32_t const point = i + corner[k][0], edge = corner[k][1];
            bool const tip = !point || point + 1 == draw->point_count;
            *pv++ = (particleVertex_t){
                .position = Vector3_mad(draw->points + point, edge ? -1.0f : 1.0f, corner[k][0] ? &next : &side),
                .color = draw->color,
                .uv = { draw->texcoord + (float)point * step, tip ? 0.5f : edge ? 0.0f : 1.0f, 0.0f },
            };
        }
        side = next;
    }
    return pv;
}

void R_DrawRibbon(ribbonDraw_t const *draw) {
    GLboolean const depth_enabled = glIsEnabled(GL_DEPTH_TEST);
    mat4_t matrix;

    if (draw->point_count < 2 || draw->half_width <= 0.0f) return;
    Matrix4_identity(&matrix);
    if (!draw->depth_test && depth_enabled) R_Call(glDisable, GL_DEPTH_TEST);
    R_FlushParticles(draw->texture, &matrix, R_AddRibbon(particles_resources.vertices, draw, &tr.scene.eye), draw->blend_mode);
    if (!draw->depth_test && depth_enabled) R_Call(glEnable, GL_DEPTH_TEST);
    R_SetAlphaKeyState(false);
}

static buffer_t *R_MakeParticlesVertexArrayObject(void) {
    buffer_t *buf = ri.MemAlloc(sizeof(buffer_t));

    R_Call(glGenVertexArrays, 1, &buf->vao);
    R_Call(glGenBuffers, 1, &buf->vbo);
    R_Call(glBindVertexArray, buf->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, buf->vbo);

    R_Call(glEnableVertexAttribArray, attrib_position);
    R_Call(glEnableVertexAttribArray, attrib_color);
    R_Call(glEnableVertexAttribArray, attrib_texcoord);
    R_Call(glEnableVertexAttribArray, attrib_particleSize);
    R_Call(glEnableVertexAttribArray, attrib_particleTail);
    R_Call(glEnableVertexAttribArray, attrib_particleQuadRight);
    R_Call(glEnableVertexAttribArray, attrib_particleQuadUp);
    R_Call(glEnableVertexAttribArray, attrib_particleAxis);
    
    R_Call(glVertexAttribPointer, attrib_position, 3, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, position));
    R_Call(glVertexAttribPointer, attrib_color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct particle_vertex), FOFS(particle_vertex, color));
    R_Call(glVertexAttribPointer, attrib_texcoord, 3, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, uv));
    R_Call(glVertexAttribPointer, attrib_particleSize, 1, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, size));
    R_Call(glVertexAttribPointer, attrib_particleTail, 3, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, tail));
    R_Call(glVertexAttribPointer, attrib_particleQuadRight, 3, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, quadRight));
    R_Call(glVertexAttribPointer, attrib_particleQuadUp, 3, GL_FLOAT, GL_FALSE, sizeof(struct particle_vertex), FOFS(particle_vertex, quadUp));
    R_Call(glVertexAttribPointer, attrib_particleAxis, 2, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct particle_vertex), FOFS(particle_vertex, axis));
    return buf;
}

#define DOT_TEXTURE 8

float dottexture[DOT_TEXTURE][DOT_TEXTURE] = {
    {0,0,0,0,0,0,0,0},
    {0,0,1,1,1,1,0,0},
    {0,1,2,2,2,2,1,0},
    {0,1,2,2,2,2,1,0},
    {0,1,2,2,2,2,1,0},
    {0,1,2,2,2,2,1,0},
    {0,0,1,1,1,1,0,0},
    {0,0,0,0,0,0,0,0},
};

void R_InitParticles(void) {
    color32_t data[DOT_TEXTURE][DOT_TEXTURE];
    FOR_LOOP(x, DOT_TEXTURE) FOR_LOOP(y, DOT_TEXTURE) {
        data[x][y].r = 0xff;
        data[x][y].g = 0xff;
        data[x][y].b = 0xff;
        data[x][y].a = dottexture[x][y] * 127;
    }
    
    particles_resources.texture = R_AllocateTexture(DOT_TEXTURE, DOT_TEXTURE);
    R_LoadTextureMipLevel(particles_resources.texture, &(texMip_t){ data, DOT_TEXTURE, DOT_TEXTURE, 0, PIXEL_RGBA });

    static char const *particle_defines =
#ifdef USE_FOGOFWAR
        "#define USE_FOGOFWAR 1\n"
#endif
#ifdef BZ_USE_MSAA
        "#define BZ_USE_MSAA 1\n"
#endif
        "";
    memset(&particles_resources.shader, 0, sizeof(particles_resources.shader));
    R_LoadShader(&sd_particle, particle_defines, &particles_resources.shader);
    /* The scene contract reserves unit 2 for FOW; particles omit the shadow sampler that normally occupies unit 1. */
    particles_resources.shader.state.fogOfWar = 2;
    particles_resources.shader.state.distances = PARTICLE_UNIT_DISTANCES;
    memcpy(particles_resources.shader.state.texture, particle_texunits, sizeof(particle_texunits));
    particles_resources.particles = R_MakeParticlesVertexArrayObject();
    particles_resources.sprites = R_MakeParticlesVertexArrayObject();
    R_ClearParticles();
}

void R_ShutdownParticles(void) {
    R_ReleaseVertexArrayObject(particles_resources.particles);
    R_ReleaseVertexArrayObject(particles_resources.sprites);
    R_DeleteShader(&particles_resources.shader.prog);
    memset(&particles_resources.shader, 0, sizeof(particles_resources.shader));
}
