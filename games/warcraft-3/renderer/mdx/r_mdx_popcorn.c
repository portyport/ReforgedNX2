/*
 * r_mdx_popcorn.c -- Plays the particle programs that Reforged's models name (docs/nx/popcorn.md#in-a-model).
 *
 * Each emitter of each drawn entity has a player: an instance of its program, stepped when its model is drawn. A model
 * out of the view is not drawn, and its players wait. One that lies in the view without being drawn has lost its model,
 * as the smoke of a missile that hit: it starts nothing new and plays out. r_mdx_popcorn_draw.c hands the particles to
 * the view's particle pass.
 */
#include "r_mdx_popcorn.h"
#include "r_mdx_classic.h"

#define POPCORN_PLAYERS 2048u // emitters remembered, among them those that played out and must not start again
#define POPCORN_BUCKETS 256u // lists they are found by; a power of two
#define POPCORN_STEP 0.1f // seconds a step may be long; a longer frame takes several
#define POPCORN_GAP 0.25f // seconds between two draws that mean the model was out of the view
#define POPCORN_WARM_STEPS 10u // steps before the first picture of a fire that burned already, and after a gap: a second
#define POPCORN_WARM_BUDGET 8u // players that may take them in one frame; the others start cold
#define POPCORN_LINGER 10.0f // seconds one without a model, or out of the view, is kept
#define POPCORN_AWAY_TICKS 60u // frames of the world after which a portrait's or menu's player is dropped
#define POPCORN_JUMP 5.0f // metres in a frame that are no movement
#define POPCORN_BOUNDS 200.0f // world units about a model without meshes in which its effects lie

static struct {
    mdxProgram_t *programs;
    popcornPlayer_t players[POPCORN_PLAYERS];
    uint16_t buckets[POPCORN_BUCKETS], unused; /* a player's place + 1, so that zeroes are empty lists */
    uint32_t taken;                            /* players ever used; `unused` lists those given back */
    uint32_t tick, warmed, time;               /* of the world's view */
    bool shown;                                /* the map has had a frame */
    struct { uint32_t generation, time, tick; } seen[MAX_GAME_ENTITIES]; /* since when each is there; when last drawn */
} popcorn;

/* Programs. */

/* "SharedFX/Fire/Fire.pkfx" is sharedfx\fire\fire.pkb in the storage. A few models name the file on the disk of the one
 * who made them, down from its _hd.w3mod, or begin with a slash. */
static void MDLX_ProgramPath(cstring_t from, char *out, uint32_t size) {
    for (cstring_t at = from; (at = strcasestr(at, ".w3mod")); ) from = at += 6;
    from += strspn(from, "/\\");
    snprintf(out, size, "%s", from);
    for (char *at = out; *at; at++) if (*at == '/') *at = '\\';
    char *dot = strrchr(out, '.');
    if (dot && !strcasecmp(dot, ".pkfx")) memcpy(dot, ".pkb", 5);
}

static void MDLX_DropProgram(mdxProgram_t *program) {
    if (!program || --program->users) return;
    if (program->shared) {
        mdxProgram_t **at = &popcorn.programs;
        while (*at != program) at = &(*at)->next;
        *at = program->next;
    }
    PKFX_FreeEffect(program->effect);
    ri.MemFree(program);
}

/* NULL for a file that is not there, which the game does not show either. */
static mdxProgram_t *MDLX_ReadProgram(cstring_t path) {
    void *data = NULL;
    if (!*path) return NULL; /* some of Definitive's emitters name none */
    int const size = ri.FS_ReadFile(path, &data);
    if (size <= 0 || !data) {
        if (data) ri.FS_FreeFile(data);
        return NULL;
    }
    mdxProgram_t *program = ri.MemAlloc(sizeof(*program));
    program->users = 1;
    program->effect = PKFX_LoadEffect(data, (uint32_t)size);
    snprintf(program->path, sizeof(program->path), "%s", path);
    ri.FS_FreeFile(data);
    if (program->effect->error[0]) fprintf(stderr, "Effect %s is not played: %s\n", path, program->effect->error);
    return program;
}

/* The model's textures get those of the program, each once; the emitter knows which is whose. */
static void MDLX_AddProgramTextures(mdxModel_t *model, mdxPopcorn_t *corn) {
    pkfxEffect_t const *effect = corn->program->effect;
    uint32_t at = 0;
    mdxTexture_t *textures = ri.MemAlloc((model->num_textures + effect->num_renderers + 1) * sizeof(*textures));
    if (model->num_textures) memcpy(textures, model->textures, model->num_textures * sizeof(*textures));
    SAFE_DELETE(model->textures, ri.MemFree);
    model->textures = textures;
    corn->textures = ri.MemAlloc((effect->num_renderers + 1) * sizeof(*corn->textures));
    FOR_LOOP(i, effect->num_layers) FOR_LOOP(k, effect->layers[i].num_renderers) {
        cstring_t const path = effect->layers[i].renderers[k].texture;
        int found = 0;
        while (found < model->num_textures && strcasecmp(textures[found].path, path)) found++;
        if (found == model->num_textures) {
            textures[found] = (mdxTexture_t){ .nWrapping = 3, .texid = -1 };
            snprintf(textures[found].path, sizeof(textures[found].path), "%s", path);
            model->num_textures++;
        }
        corn->textures[at++] = (uint16_t)found;
    }
}

/* What the visibility track says of a sequence, whose first key it has within it; `else_plays` where it says nothing.
 * The track and the names of `states` agree in 98 of 100 sequences of 3.0.1. */
static bool MDLX_PopcornVisible(mdxKeyTrack_t const *track, mdxSequence_t const *sequence, bool else_plays) {
    size_t const stride = sizeof(mdxKeyFrame_t) + sizeof(float) * (track && track->linetype > TRACK_LINEAR ? 3 : 1);
    if (track) FOR_LOOP(i, track->keyframeCount) {
        mdxKeyFrame_t const *key = (mdxKeyFrame_t const *)((char const *)track->values + i * stride);
        if (key->time >= (int)sequence->interval[0] && key->time <= (int)sequence->interval[1]) return *(float const *)key->data > 0;
    }
    return else_plays;
}

static bool MDLX_ProgramTakes(pkfxEffect_t const *effect, pkfxParameter_t type) {
    FOR_LOOP(i, effect->num_attributes) if (effect->attributes[i].type == type) return true;
    return false;
}

/* An emitter without any of its numbers set has them all at 0, and one without a colour has a black one. */
static void MDLX_FitPopcorn(mdxModel_t const *model, mdxPopcorn_t *corn) {
    bool any = false;
    if (!corn->lifespan && !corn->rate && !corn->speed && !corn->color[3]) corn->lifespan = corn->rate = corn->speed = corn->color[3] = 1;
    if (!corn->color[0] && !corn->color[1] && !corn->color[2]) corn->color[0] = corn->color[1] = corn->color[2] = 1;
    corn->plays = ri.MemAlloc(MAX(1, model->num_sequences) * sizeof(*corn->plays));
    if ((!corn->rate && !corn->rates && MDLX_ProgramTakes(corn->program->effect, PKFX_RATE)) ||
        (!corn->color[3] && !corn->alphas && MDLX_ProgramTakes(corn->program->effect, PKFX_COLOR))) return; /* nothing to see */
    corn->plays[0] = MDLX_PopcornPlays(corn->states, "");
    corn->by_name = !corn->plays[0];
    FOR_LOOP(i, model->num_sequences) {
        bool const named = MDLX_PopcornPlays(corn->states, model->sequences[i].name);
        any |= corn->plays[i] = MDLX_PopcornVisible(corn->visibility, model->sequences + i, named);
    }
    if (!any) FOR_LOOP(i, model->num_sequences) /* a track that is never on: a few of the effects have one */
        corn->plays[i] = corn->states[0] && MDLX_PopcornPlays(corn->states, model->sequences[i].name);
}

void MDLX_LoadPopcorn(mdxModel_t *model) {
    uint32_t played = 0, refused = 0;
    if (!model->popcorn || !ri.FS_ReadFile) return;
    FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) {
        char path[sizeof(corn->path)];
        MDLX_ProgramPath(corn->path, path, sizeof(path));
        for (mdxPopcorn_t *other = model->popcorn; other != corn && !corn->program; other = other->next)
            if (other->program && !strcasecmp(other->program->path, path)) corn->program = other->program, corn->program->users++;
        if (!corn->program) corn->program = MDLX_ReadProgram(path);
        if (!corn->program) continue;
        if (corn->program->effect->error[0]) refused++;
        else played++;
    }
    model->plays_popcorn = played && !refused;
    if (!model->plays_popcorn) return;
    FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) {
        if (!corn->program) continue;
        MDLX_AddProgramTextures(model, corn);
        MDLX_FitPopcorn(model, corn);
    }
}

/* A model of nothing but emitters has no size to be found in the view by. */
void MDLX_BoundPopcorn(mdxModel_t *model) {
    if (!model->plays_popcorn || model->geosets) return;
    FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) {
        vec3_t const at = MDLX_OrderPivot(model, corn->node.node_id);
        box3_t *box = &model->bounds.box;
        box->min = (vec3_t){ MIN(box->min.x, at.x - POPCORN_BOUNDS), MIN(box->min.y, at.y - POPCORN_BOUNDS), MIN(box->min.z, at.z - POPCORN_BOUNDS) };
        box->max = (vec3_t){ MAX(box->max.x, at.x + POPCORN_BOUNDS), MAX(box->max.y, at.y + POPCORN_BOUNDS), MAX(box->max.z, at.z + POPCORN_BOUNDS) };
    }
    model->bounds.radius = MAX(model->bounds.radius, Vector3_distance(&model->bounds.box.min, &model->bounds.box.max) / 2);
}

void MDLX_SharePopcorn(mdxModel_t *model) {
    FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) {
        mdxProgram_t *program = corn->program, *known = popcorn.programs;
        if (!program || program->shared) continue;
        while (known && strcasecmp(known->path, program->path)) known = known->next;
        if (known) {
            known->users++;
            corn->program = known;
            MDLX_DropProgram(program);
        } else {
            program->shared = true;
            program->next = popcorn.programs;
            popcorn.programs = program;
        }
    }
}

/* Players. */

static uint32_t MDLX_PopcornBucket(mdxPopcorn_t const *corn, renderEntity_t const *entity) {
    uintptr_t const key = (uintptr_t)corn / 16 ^ (uintptr_t)entity->number * 2654435761u ^ (uintptr_t)entity->generation * 2246822519u ^
                          entity->instance_id;
    return (uint32_t)(key ^ key >> 13) & (POPCORN_BUCKETS - 1);
}

static popcornPlayer_t *MDLX_FindPlayer(mdxPopcorn_t const *corn, renderEntity_t const *entity) {
    bool const world = !(tr.viewDef.rdflags & RDF_NOWORLDMODEL);
    for (uint32_t at = popcorn.buckets[MDLX_PopcornBucket(corn, entity)]; at; at = popcorn.players[at - 1].next) {
        popcornPlayer_t *player = popcorn.players + at - 1;
        if (player->corn == corn && !player->alone && player->world == world && player->number == entity->number &&
            player->generation == entity->generation && player->instance_id == entity->instance_id) return player;
    }
    return NULL;
}

static void MDLX_DropPlayer(popcornPlayer_t *player) {
    uint16_t const place = (uint16_t)(player - popcorn.players + 1);
    uint16_t *link = popcorn.buckets + player->bucket;
    while (*link != place) link = &popcorn.players[*link - 1].next;
    *link = player->next;
    PKFX_Stop(player->instance);
    *player = (popcornPlayer_t){ .next = popcorn.unused };
    popcorn.unused = place;
}

/* NULL when all are taken: then the effect does not show. */
static popcornPlayer_t *MDLX_AddPlayer(mdxModel_t const *model, mdxPopcorn_t const *corn, renderEntity_t const *entity) {
    uint32_t const bucket = MDLX_PopcornBucket(corn, entity);
    uint32_t place = popcorn.unused;
    if (place) popcorn.unused = popcorn.players[place - 1].next;
    else if (popcorn.taken < POPCORN_PLAYERS) place = ++popcorn.taken;
    else return NULL;
    popcorn.players[place - 1] = (popcornPlayer_t){ .corn = corn, .model = model, .number = entity->number, .generation = entity->generation,
        .instance_id = entity->instance_id, .bucket = (uint16_t)bucket, .next = popcorn.buckets[bucket], .time = tr.viewDef.time,
        .world = !(tr.viewDef.rdflags & RDF_NOWORLDMODEL) };
    popcorn.buckets[bucket] = (uint16_t)place;
    return popcorn.players + place - 1;
}

void MDLX_ForgetPopcorn(mdxModel_t const *model) {
    if (!model->popcorn) return;
    FOR_LOOP(i, popcorn.taken) if (popcorn.players[i].corn && popcorn.players[i].model == model) MDLX_DropPlayer(popcorn.players + i);
}

void MDLX_ReleasePopcorn(mdxPopcorn_t *corn) {
    SAFE_DELETE(corn->next, MDLX_ReleasePopcorn);
    MDLX_ReleaseModelNode(&corn->node);
    SAFE_DELETE(corn->rates, ri.MemFree);
    SAFE_DELETE(corn->alphas, ri.MemFree);
    SAFE_DELETE(corn->visibility, ri.MemFree);
    SAFE_DELETE(corn->textures, ri.MemFree);
    SAFE_DELETE(corn->plays, ri.MemFree);
    MDLX_DropProgram(corn->program);
    ri.MemFree(corn);
}

void MDLX_ResetPopcorn(void) {
    FOR_LOOP(i, popcorn.taken) if (popcorn.players[i].corn) MDLX_DropPlayer(popcorn.players + i);
    memset(popcorn.seen, 0, sizeof(popcorn.seen));
    popcorn.shown = false;
}

/* What the model and the game give the program. The scale is for sizes: places are scaled by the matrix. */
static void MDLX_SetPopcornParameters(popcornPlayer_t *player, renderEntity_t const *entity, float rate, float alpha, float scale) {
    mdxPopcorn_t const *corn = player->corn;
    pkfxEffect_t const *effect = corn->program->effect;
    player->scale = scale;
    FOR_LOOP(i, effect->num_attributes) {
        float *out = player->instance->attributes[i];
        switch (effect->attributes[i].type) {
        case PKFX_SPEED: out[0] = corn->speed; break;
        case PKFX_RATE: out[0] = rate; break;
        case PKFX_LIFESPAN: out[0] = corn->lifespan; break;
        case PKFX_SCALE: out[0] = scale; player->scale = 1; break; /* it sizes its particles itself */
        case PKFX_WEATHER_SIZE: if (player->side > 0) out[0] = out[1] = player->side / POPCORN_UNITS; break;
        case PKFX_WEATHER_RATE: if (player->side > 0) out[0] = player->density; break;
        case PKFX_COLOR: memcpy(out, corn->color, 3 * sizeof(*out)); out[3] = alpha; break;
        case PKFX_TEAM_COLOR: {
            color32_t const team = R_TeamColor(TEAM_INDEX(entity->team));
            out[0] = BYTE2FLOAT(team.r), out[1] = BYTE2FLOAT(team.g), out[2] = BYTE2FLOAT(team.b), out[3] = 1;
            break;
        }
        default: break;
        }
    }
}

/* The emitter's place in metres, turned and scaled as its node is. */
static mat4_t MDLX_PopcornPlace(mdxModel_t const *model, mdxPopcorn_t const *corn, mat4_t const *model_matrix) {
    vec3_t const pivot = MDLX_OrderPivot(model, corn->node.node_id);
    mat4_t place;
    Matrix4_multiply(model_matrix, &node_matrices[corn->node.node_id], &place);
    vec3_t const at = Matrix4_multiply_vector3(&place, &pivot);
    place.v[12] = at.x / POPCORN_UNITS, place.v[13] = at.y / POPCORN_UNITS, place.v[14] = at.z / POPCORN_UNITS;
    return place;
}

static float MDLX_PopcornGround(float x, float y) { return R_GetHeightAtPoint(x * POPCORN_UNITS, y * POPCORN_UNITS) / POPCORN_UNITS; }

static void MDLX_SetPopcornScene(void) {
    vec3_t const *eye = &tr.scene.eye;
    pkfx_scene.time = (float)tr.viewDef.time / 1000;
    pkfx_scene.eye[0] = eye->x / POPCORN_UNITS, pkfx_scene.eye[1] = eye->y / POPCORN_UNITS, pkfx_scene.eye[2] = eye->z / POPCORN_UNITS;
    pkfx_scene.view_size[0] = (float)tr.drawableSize.width, pkfx_scene.view_size[1] = (float)tr.drawableSize.height;
    pkfx_scene.ground = tr.world && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL) ? MDLX_PopcornGround : NULL;
}

/* Steps over the time since the last draw. After a gap a second is enough for all but the slowest smoke. */
static void MDLX_StepPlayer(popcornPlayer_t *player) {
    uint32_t const now = tr.viewDef.time;
    float left = now > player->time ? (float)(now - player->time) / 1000 : 0;
    player->time = now;
    if (left > POPCORN_GAP) {
        player->instance->teleported = true;
        left = popcorn.warmed++ < POPCORN_WARM_BUDGET ? MIN(left, POPCORN_WARM_STEPS * POPCORN_STEP) : POPCORN_STEP;
    }
    for (; left > 0; left -= POPCORN_STEP) PKFX_Step(player->instance, MIN(left, POPCORN_STEP));
    if (player->instance->num_particles) return;
    PKFX_Stop(player->instance);
    player->instance = NULL;
}

/* The milliseconds an effect has played already when its entity comes into the view: none for a new entity, or for one
 * that was in the view and turns the effect on now. */
static uint32_t MDLX_PlayedUnseen(renderEntity_t const *entity, mdxSequence_t const *sequence) {
    uint32_t const most = (uint32_t)(1000 * POPCORN_WARM_STEPS * POPCORN_STEP);
    if (!entity->number || entity->number >= MAX_GAME_ENTITIES || (tr.viewDef.rdflags & RDF_NOWORLDMODEL)) return 0;
    bool const known = popcorn.seen[entity->number].time && popcorn.seen[entity->number].generation == entity->generation;
    if (popcorn.shown && (!known || tr.viewDef.time - popcorn.seen[entity->number].time <= (uint32_t)(1000 * POPCORN_GAP) ||
                          popcorn.tick - popcorn.seen[entity->number].tick <= 1)) return 0;
    return sequence && (sequence->flags & 1) ? MIN(most, entity->frame - sequence->interval[0]) : most;
}

/* A player for an emitter that is turned on. What the old one still shows goes on alone. */
static popcornPlayer_t *MDLX_StartPlayer(popcornPlayer_t *old, mdxModel_t const *model, mdxPopcorn_t const *corn,
                                         renderEntity_t const *entity, mat4_t const *place) {
    static uint32_t serial;
    if (old && old->instance) old->alone = POPCORN_STEP, old->instance->running = false;
    popcornPlayer_t *player = old && !old->alone ? old : MDLX_AddPlayer(model, corn, entity);
    if (!player) return NULL;
    player->id = ++serial * 2 + 1;
    player->instance = PKFX_Start(corn->program->effect, place, serial * 2654435761u | 1);
    player->time = tr.viewDef.time;
    if (!old) player->time -= MIN(player->time, MDLX_PlayedUnseen(entity, R_FindSequenceAtTime(model, entity->frame)));
    return player;
}

/* An emitter begins where a sequence turns it on, and anew where one that does not loop starts over or, if it is one of
 * those the emitter is for, follows another: a second attack. */
static bool MDLX_PopcornBegins(popcornPlayer_t const *player, renderEntity_t const *entity, mdxSequence_t const *sequence) {
    if (!player || !player->on) return true;
    if (!sequence || !(sequence->flags & 1)) return false;
    bool const same = player->frame >= sequence->interval[0] && player->frame <= sequence->interval[1];
    return same ? entity->frame < player->frame : player->corn->by_name;
}

/* A player's turn in a frame, `on` being set. */
static void MDLX_TurnPlayer(popcornPlayer_t *player, renderEntity_t const *entity, mat4_t const *place, float const rate_alpha[2]) {
    player->frame = entity->frame;
    player->tick = popcorn.tick;
    player->away = 0;
    if (!player->instance) return;
    float const *at = player->instance->at, *m = place->v;
    float const scale = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
    vec3_t const moved = { m[12] - at[0], m[13] - at[1], m[14] - at[2] };
    player->instance->running = player->on;
    player->instance->teleported |= Vector3_lengthsq(&moved) > POPCORN_JUMP * POPCORN_JUMP;
    player->tint = entity->tint_valid || entity->tint.a ? entity->tint : COLOR32_WHITE;
    PKFX_Place(player->instance, place);
    MDLX_SetPopcornParameters(player, entity, rate_alpha[0], rate_alpha[1], scale);
    MDLX_StepPlayer(player);
    MDLX_DrawPopcorn(player);
}

static void MDLX_PlayPopcorn(mdxModel_t const *model, mdxPopcorn_t const *corn, renderEntity_t const *entity,
                             mat4_t const *model_matrix, bool emits) {
    mdxSequence_t const *sequence = R_FindSequenceAtTime(model, entity->frame);
    popcornPlayer_t *player = MDLX_FindPlayer(corn, entity);
    float rate = corn->rate, alpha = corn->color[3];
    if (corn->rates) MDLX_GetModelKeytrackValue(model, corn->rates, entity->frame, &rate);
    if (corn->alphas) MDLX_GetModelKeytrackValue(model, corn->alphas, entity->frame, &alpha);
    bool const on = emits && corn->plays[sequence ? sequence - model->sequences : 0];
    if (!player && !on) return;
    mat4_t const place = MDLX_PopcornPlace(model, corn, model_matrix);
    if (on && MDLX_PopcornBegins(player, entity, sequence) && !(player = MDLX_StartPlayer(player, model, corn, entity, &place))) return;
    player->on = on;
    MDLX_TurnPlayer(player, entity, &place, (float[2]){ rate, alpha });
}

void MDLX_RenderPopcorn(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix, bool emits) {
    if (tr.viewDef.rdflags & RDF_NOPARTICLES) return;
    MDLX_EnsurePoseSampleRestored();
    MDLX_SetPopcornScene();
    FOR_EACH_LIST(mdxPopcorn_t, corn, model->popcorn) {
        if (!corn->program || corn->node.node_id >= MDX_MAX_NODES) continue;
        if (corn == model->hero_glow && (entity->effect_flags & EFX_NO_TEAM_GLOW)) continue;
        MDLX_PlayPopcorn(model, corn, entity, model_matrix, emits);
    }
    if (entity->number < MAX_GAME_ENTITIES && !(tr.viewDef.rdflags & RDF_NOWORLDMODEL)) popcorn.seen[entity->number].tick = popcorn.tick;
}

void MDLX_PlayPopcornAt(popcornSpot_t const *spot) {
    renderEntity_t const entity = { .instance_id = spot->key };
    mat4_t place;
    if (!spot->model->plays_popcorn || (tr.viewDef.rdflags & RDF_NOPARTICLES)) return;
    Matrix4_identity(&place);
    MDLX_SetPopcornScene();
    FOR_EACH_LIST(mdxPopcorn_t, corn, spot->model->popcorn) {
        popcornPlayer_t *player = corn->program ? MDLX_FindPlayer(corn, &entity) : NULL;
        if (!corn->program || (!player && !spot->on)) continue;
        vec3_t const pivot = MDLX_OrderPivot(spot->model, corn->node.node_id), at = Vector3_add(&spot->origin, &pivot);
        place.v[12] = at.x / POPCORN_UNITS, place.v[13] = at.y / POPCORN_UNITS, place.v[14] = at.z / POPCORN_UNITS;
        if (!player && popcorn.warmed >= POPCORN_WARM_BUDGET) continue; /* in the next frame: it starts as if it had always played */
        bool const fresh = !player;
        if (spot->on && (!player || !player->on) && !(player = MDLX_StartPlayer(player, spot->model, corn, &entity, &place))) return;
        if (fresh) player->time -= MIN(player->time, (uint32_t)(1000 * POPCORN_STEP * POPCORN_WARM_STEPS));
        player->on = spot->on;
        player->side = spot->side;
        player->density = spot->density;
        MDLX_TurnPlayer(player, &entity, &place, (float[2]){ corn->rate, corn->color[3] });
    }
}

/* One that was not drawn with a model in this frame. */
static void MDLX_PlayAlone(popcornPlayer_t *player, float seconds) {
    if (!player->world) {
        if (popcorn.tick - player->tick > POPCORN_AWAY_TICKS) MDLX_DropPlayer(player);
        return;
    }
    if (player->instance) {
        float const *at = player->instance->at;
        vec3_t const place = { at[0] * POPCORN_UNITS, at[1] * POPCORN_UNITS, at[2] * POPCORN_UNITS };
        if (player->alone || Frustum_ContainsPoint(&tr.viewDef.frustum, &place)) {
            player->alone += seconds;
            player->instance->running = false;
            MDLX_StepPlayer(player);
            MDLX_DrawPopcorn(player);
        }
    }
    player->away += seconds;
    if (player->away > POPCORN_LINGER || (player->alone && !player->instance)) MDLX_DropPlayer(player);
}

void MDLX_FinishPopcorn(void) {
    uint32_t const now = tr.viewDef.time;
    float const seconds = now > popcorn.time ? MIN((float)(now - popcorn.time) / 1000, POPCORN_GAP) : 0;
    if (popcorn.taken) MDLX_SetPopcornScene();
    FOR_LOOP(i, popcorn.taken)
        if (popcorn.players[i].corn && (popcorn.players[i].alone || popcorn.players[i].tick != popcorn.tick)) MDLX_PlayAlone(popcorn.players + i, seconds);
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        if (entity->number >= MAX_GAME_ENTITIES || (popcorn.seen[entity->number].time && popcorn.seen[entity->number].generation == entity->generation)) continue;
        popcorn.seen[entity->number].generation = entity->generation;
        popcorn.seen[entity->number].time = popcorn.shown ? MAX(1, now) : 1;
    }
    popcorn.shown |= tr.viewDef.num_entities > 0;
    popcorn.time = now;
    popcorn.warmed = 0;
    popcorn.tick++;
}
