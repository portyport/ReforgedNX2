/*
 * r_mdx_popcorn_draw.c -- Hands the particles of a program to the view's particle pass (renderer/r_particles.c).
 *
 * The programs say where each particle is, so none of them is moved or kept by the pass: each is given anew for one draw
 * (cparticle_t.once), as a quad with its two sides.
 */
#include "r_mdx_popcorn.h"
#include "renderer/r_post.h"

#define POPCORN_TAILS 16u // ribbons of one renderer drawn side by side; one more takes the place of the first

/* Where a ribbon has come to. */
typedef struct {
    bool any;
    uint32_t parent[2];
    vec3_t at;
    float u;
} popcornTail_t;

typedef struct {
    popcornPlayer_t const *player;
    pkfxLayer_t const *layer;
    pkfxRenderer_t const *renderer;
    texture_t const *texture;
    pkfxPage_t const *page;
    vec3_t pivot, right, up; /* the emitter's place; the picture's axes */
    popcornTail_t tails[POPCORN_TAILS];
    uint32_t num_tails;
    float units;   /* world units in a metre of a picture */
    float span[2]; /* where along the picture the ribbon's piece is */
} popcornDraw_t;

/* One part of what a particle has for an input; NULL when the renderer has no such input. */
static pkfxWord_t const *MDLX_PopcornWord(popcornDraw_t const *draw, pkfxInput_t input, uint32_t particle, uint32_t part) {
    uint16_t const index = draw->renderer->inputs[input];
    if (index == PKFX_NONE) return NULL;
    pkfxField_t const *field = draw->layer->fields + index;
    if (part >= field->n) return NULL;
    return field->at == PKFX_NONE ? field->value + part : draw->page->words + (field->at + part) * draw->layer->capacity + particle;
}

static float MDLX_PopcornInput(popcornDraw_t const *draw, pkfxInput_t input, uint32_t particle, uint32_t part, float absent) {
    pkfxWord_t const *word = MDLX_PopcornWord(draw, input, particle, part);
    return word ? word->f : absent;
}

static vec3_t MDLX_PopcornVector(popcornDraw_t const *draw, pkfxInput_t input, uint32_t particle, vec3_t absent) {
    return (vec3_t){ MDLX_PopcornInput(draw, input, particle, 0, absent.x), MDLX_PopcornInput(draw, input, particle, 1, absent.y),
                     MDLX_PopcornInput(draw, input, particle, 2, absent.z) };
}

/* The side of a flat quad across its axis. Nine hundred of the effects' flat rings and glows have no axis at all, or the
 * normal itself, as the artists' own sample of a shimmering plane does: any direction in the plane is right for them. */
static vec3_t MDLX_PopcornAcross(vec3_t const *axis, vec3_t const *normal) {
    vec3_t const right = Vector3_cross(axis, normal);
    if (Vector3_lengthsq(&right) > 1e-12f) return right;
    vec3_t const along = fabsf(normal->y) * 1.01f < Vector3_len(normal) ? (vec3_t){ 0, 1, 0 } : (vec3_t){ 0, 0, 1 };
    return Vector3_cross(&along, normal);
}

/* The quad's sides, both as long as it is. Sizes are from the middle to the edge. */
static void MDLX_PopcornSides(popcornDraw_t const *draw, uint32_t particle, vec3_t const *at, vec3_t sides[2]) {
    pkfxFacing_t const facing = draw->renderer->facing;
    float const size = MDLX_PopcornInput(draw, PKFX_IN_SIZE, particle, 0, 0);
    float const width = 2 * draw->units * MDLX_PopcornInput(draw, PKFX_IN_SIZE2, particle, 0, size);
    float const height = 2 * draw->units * MDLX_PopcornInput(draw, PKFX_IN_SIZE2, particle, 1, size);
    vec3_t right = draw->right, up = draw->up;
    if (facing >= PKFX_ALONG_AXIS && facing <= PKFX_ALONG_AXIS_CAPSULE) {
        vec3_t const axis = MDLX_PopcornVector(draw, PKFX_IN_AXIS, particle, (vec3_t){ 0, 0, 1 }), view = Vector3_sub(&tr.scene.eye, at);
        float const length = Vector3_len(&axis);
        if (length < 1e-6f && facing != PKFX_ALONG_AXIS) { /* its round ends are left: a dot */
            sides[0] = Vector3_scale(&right, width), sides[1] = Vector3_scale(&up, width);
            return;
        }
        right = Vector3_cross(&axis, &view);
        if (Vector3_lengthsq(&right) > 0) Vector3_normalize(&right);
        sides[0] = Vector3_scale(&right, width);
        sides[1] = Vector3_scale(&axis, length > 0 ? draw->units + (facing == PKFX_ALONG_AXIS ? 0 : width / length) : 0);
        return;
    }
    if (facing == PKFX_FACE_EYE) {
        vec3_t const view = Vector3_sub(&tr.scene.eye, at);
        right = Vector3_cross(&up, &view);
        up = Vector3_cross(&view, &right);
    } else if (facing == PKFX_IN_PLANE) {
        vec3_t const normal = MDLX_PopcornVector(draw, PKFX_IN_NORMAL, particle, (vec3_t){ 0, 0, 1 });
        up = MDLX_PopcornVector(draw, PKFX_IN_AXIS, particle, (vec3_t){ 0, 1, 0 });
        right = MDLX_PopcornAcross(&up, &normal);
        up = Vector3_cross(&normal, &right);
    }
    if (Vector3_lengthsq(&right) > 0) Vector3_normalize(&right);
    if (Vector3_lengthsq(&up) > 0) Vector3_normalize(&up);
    float const angle = MDLX_PopcornInput(draw, PKFX_IN_ROTATION, particle, 0, 0) * (float)M_PI / 180, c = cosf(angle), s = sinf(angle);
    vec3_t const across = Vector3_scale(&right, c), along = Vector3_scale(&up, c);
    sides[0] = Vector3_mad(&across, s, &up);
    sides[1] = Vector3_mad(&along, -s, &right);
    sides[0] = Vector3_scale(&sides[0], width);
    sides[1] = Vector3_scale(&sides[1], height);
}

/* Which part of the texture: left, bottom, right, top, as the quad's corners take them. */
static void MDLX_PopcornPicture(popcornDraw_t const *draw, uint32_t particle, float uv[4]) {
    pkfxRenderer_t const *renderer = draw->renderer;
    float const id = MDLX_PopcornInput(draw, PKFX_IN_FRAME, particle, 0, 0);
    uint32_t const frame = id > 0 && id < 65536 ? (uint32_t)id % (renderer->columns * renderer->rows) : 0;
    float const width = 1.0f / renderer->columns, height = 1.0f / renderer->rows;
    uv[0] = (float)(frame % renderer->columns) * width, uv[2] = uv[0] + width;
    uv[3] = (float)(frame / renderer->columns) * height, uv[1] = uv[3] + height;
    FOR_LOOP(i, 4) uv[i] = uv[i] * MDLX_PopcornInput(draw, PKFX_IN_UV_SCALE, particle, i & 1, 1) +
                           MDLX_PopcornInput(draw, PKFX_IN_UV_OFFSET, particle, i & 1, 0);
    if (renderer->ribbon) uv[0] = draw->span[0], uv[2] = draw->span[1];
    if (renderer->flip_u) { float const left = uv[0]; uv[0] = uv[2], uv[2] = left; }
    if (renderer->flip_v) { float const bottom = uv[1]; uv[1] = uv[3], uv[3] = bottom; }
}

/* The colours reach far beyond 1. A byte each holds them against the brightest, which the pass multiplies again. */
static bool MDLX_PopcornColor(popcornDraw_t const *draw, uint32_t particle, cparticle_t *out) {
    color32_t const tint = draw->player->tint;
    float const tints[4] = { BYTE2FLOAT(tint.r), BYTE2FLOAT(tint.g), BYTE2FLOAT(tint.b), BYTE2FLOAT(tint.a) };
    float color[4], most = 0;
    FOR_LOOP(i, 4) {
        color[i] = MDLX_PopcornInput(draw, PKFX_IN_COLOR, particle, i, 1) * tints[i];
        if (!(color[i] > 0)) color[i] = 0; /* also what is no number */
        if (i < 3) most = MAX(most, color[i]);
    }
    if (!color[3] || (!most && draw->renderer->blend != BLEND_MODE_BLEND)) return false;
    float const alpha = MIN(color[3], 1), rest = draw->renderer->blend == BLEND_MODE_ADD ? color[3] / alpha : 1;
    float const scale = most > 0 ? 255 / most : 0;
    out->color[0] = (color32_t){ .r = (uint8_t)(color[0] * scale), .g = (uint8_t)(color[1] * scale), .b = (uint8_t)(color[2] * scale),
                                 .a = (uint8_t)(alpha * 255 + 0.5f) };
    if (!out->color[0].a) return false;
    out->color[1] = out->color[2] = out->color[0];
    out->gain = most * MIN(rest, 16.0f); /* no effect of 3.0.1 is brighter by its alpha */
    return true;
}

/* Its colour says how strongly it bends the picture across and along, and no light falls on it. */
static void MDLX_AddPopcornShimmer(popcornDraw_t const *draw, uint32_t particle, vec3_t const *at, vec3_t const sides[2]) {
    shimmerQuad_t quad = { .at = *at, .sides = { sides[0], sides[1] }, .soft = draw->renderer->soft * draw->units, .texture = draw->texture };
    FOR_LOOP(i, 2) quad.strength[i] = MDLX_PopcornInput(draw, PKFX_IN_COLOR, particle, i, 1);
    quad.alpha = MDLX_PopcornInput(draw, PKFX_IN_COLOR, particle, 3, 1) * BYTE2FLOAT(draw->player->tint.a);
    if (!(quad.alpha > 0) || !isfinite(quad.strength[0] + quad.strength[1])) return;
    MDLX_PopcornPicture(draw, particle, quad.uv);
    R_AddShimmer(&quad);
}

/* A particle of the pass with everything but its shape; false when there is none left. */
static bool MDLX_AddPopcorn(popcornDraw_t const *draw, uint32_t particle, vec3_t const *at, vec3_t const sides[2]) {
    cparticle_t like = { 0 };
    if (!isfinite(at->x + at->y + at->z + Vector3_lengthsq(sides) + Vector3_lengthsq(sides + 1))) return true;
    if (Vector3_lengthsq(sides) <= 0) return true;
    if (draw->renderer->distortion) return MDLX_AddPopcornShimmer(draw, particle, at, sides), true;
    if (!MDLX_PopcornColor(draw, particle, &like)) return true;
    cparticle_t *out = R_SpawnParticle();
    if (!out) return false;
    out->once = out->linear = true;
    out->org = *at;
    out->vel = out->accel = (vec3_t){ 0 };
    out->quad_right = sides[0];
    out->quad_up = sides[1];
    memcpy(out->color, like.color, sizeof(out->color));
    out->gain = like.gain;
    out->soft = draw->renderer->soft * draw->units;
    memset(out->size, 1, sizeof(out->size));
    out->time = 0;
    out->lifespan = 1;
    out->midtime = 0;
    out->columns = out->rows = 1;
    out->use_uv_rect = true;
    MDLX_PopcornPicture(draw, particle, out->uv_rect);
    out->texture = draw->texture;
    out->blend_mode = draw->renderer->blend;
    out->fogged = MDLX_BlendTakesFog(out->blend_mode);
    out->emitter_id = draw->player->id;
    out->placed = true;
    out->pivot = draw->pivot;
    out->rank = (uint16_t)(0x8000 - draw->renderer->order); /* of one emitter the higher rank draws first */
    return true;
}

static vec3_t MDLX_PopcornAt(popcornDraw_t const *draw, uint32_t particle) {
    vec3_t const at = MDLX_PopcornVector(draw, PKFX_IN_POSITION, particle, (vec3_t){ 0 });
    return Vector3_scale(&at, POPCORN_UNITS);
}

static bool MDLX_PopcornShown(popcornDraw_t const *draw, uint32_t particle) {
    pkfxWord_t const *word = MDLX_PopcornWord(draw, PKFX_IN_ENABLED, particle, 0);
    return !word || word->i;
}

/* Moves the ribbon that a particle belongs to on to it, and gives where it was; false for its first particle. */
static bool MDLX_FollowPopcornRibbon(popcornDraw_t *draw, uint32_t particle, popcornTail_t *before) {
    pkfxWord_t const *a = MDLX_PopcornWord(draw, PKFX_IN_PARENT, particle, 0), *b = MDLX_PopcornWord(draw, PKFX_IN_PARENT, particle, 1);
    popcornTail_t const now = { true, { a ? a->u : 0, b ? b->u : 0 }, MDLX_PopcornAt(draw, particle),
                                MDLX_PopcornInput(draw, PKFX_IN_TEXTURE_U, particle, 0, 0.5f) };
    popcornTail_t *tail = NULL;
    FOR_LOOP(i, POPCORN_TAILS) if (draw->tails[i].any && !memcmp(draw->tails[i].parent, now.parent, sizeof(now.parent))) tail = draw->tails + i;
    if (tail) *before = *tail;
    else tail = draw->tails + draw->num_tails++ % POPCORN_TAILS, before->any = false;
    *tail = now;
    return before->any;
}

/* A quad between each two neighbours of a ribbon, turned to the eye. */
static bool MDLX_AddPopcornRibbon(popcornDraw_t *draw, uint32_t particle) {
    popcornTail_t before;
    if (!MDLX_FollowPopcornRibbon(draw, particle, &before)) return true;
    vec3_t const to = MDLX_PopcornAt(draw, particle), way = Vector3_sub(&to, &before.at);
    vec3_t const middle = Vector3_mad(&before.at, 0.5f, &way), view = Vector3_sub(&tr.scene.eye, &middle);
    vec3_t sides[2] = { way, Vector3_cross(&view, &way) };
    if (Vector3_lengthsq(&sides[1]) > 0) Vector3_normalize(&sides[1]);
    sides[1] = Vector3_scale(&sides[1], 2 * draw->units * MDLX_PopcornInput(draw, PKFX_IN_SIZE, particle, 0, 0));
    draw->span[0] = before.u, draw->span[1] = MDLX_PopcornInput(draw, PKFX_IN_TEXTURE_U, particle, 0, 0.5f);
    return MDLX_AddPopcorn(draw, particle, &middle, sides);
}

/* The oldest first, as the pass draws them. */
static bool MDLX_DrawPopcornPage(popcornDraw_t *draw) {
    FOR_LOOP(i, draw->page->count) {
        vec3_t sides[2];
        if (!MDLX_PopcornShown(draw, i)) continue;
        if (draw->renderer->ribbon) {
            if (!MDLX_AddPopcornRibbon(draw, i)) return false;
            continue;
        }
        vec3_t const at = MDLX_PopcornAt(draw, i);
        MDLX_PopcornSides(draw, i, &at, sides);
        if (!MDLX_AddPopcorn(draw, i, &at, sides)) return false;
    }
    return true;
}

void MDLX_DrawPopcorn(popcornPlayer_t const *player) {
    pkfxInstance_t const *instance = player->instance;
    if (!instance) return;
    pkfxEffect_t const *effect = instance->effect;
    float const *m = tr.viewDef.viewProjectionMatrix.v, *at = instance->at;
    popcornDraw_t draw = { .player = player, .units = POPCORN_UNITS * player->scale,
                           .right = { m[0], m[4], m[8] }, .up = { m[1], m[5], m[9] },
                           .pivot = { at[0] * POPCORN_UNITS, at[1] * POPCORN_UNITS, at[2] * POPCORN_UNITS } };
    uint32_t renderer = 0;
    Vector3_normalize(&draw.right);
    Vector3_normalize(&draw.up);
    R_PlaceParticles(player->id, &draw.pivot);
    FOR_LOOP(i, effect->num_layers) {
        draw.layer = effect->layers + i;
        FOR_LOOP(k, draw.layer->num_renderers) {
            uint32_t const texture = player->corn->textures[renderer++];
            draw.renderer = draw.layer->renderers + k;
            draw.texture = player->model->textures[texture].resolved;
            if (!draw.texture) continue;
            memset(draw.tails, 0, sizeof(draw.tails));
            for (uint32_t page = instance->first[i]; page != PKFX_NONE; page = draw.page->next) {
                draw.page = PKFX_Page(page);
                if (!MDLX_DrawPopcornPage(&draw)) return;
            }
        }
    }
}
