#include "r_mdx.h"
#include "renderer/r_local.h"
#include <ctype.h>

#define PORTRAIT_SHADOW_MARGIN 1.5f // times what the camera shows there: shoulders and hair behind it are in the picture too
#define MDX_CAMERA_VERTICAL_SHARE 0.6f // ratio; 4:3 height/diagonal of the authored FOV; retail 1.29.2 menus
                                       // fit it at every window shape; not for portraits (RDF_PORTRAIT)

//typedef enum {
//    vertexattr_position,
//    vertexattr_color,
//    vertexattr_texcoord,
//    vertexattr_normal,
//    vertexattr_skin1,
//    vertexattr_skin2,
//    vertexattr_boneWeight1,
//    vertexattr_boneWeight2,
//} mdxVertexAttribute_t;


/* What a portrait shows: a place, and how far from it the picture's corners are. */
typedef struct { vec3_t at; float reach; } mdxShown_t;

static bool R_GetModelCameraMatrix(mdxCameraView_t const *camera_view, vec3_t *root, mdxShown_t *shown) {
    mdxModel_t const *model = camera_view->model;
    uint32_t frame = camera_view->frame;
    uint32_t camera_index = camera_view->camera_index;
    float aspect = camera_view->aspect;
    mat4_t *output = camera_view->output;
    if (!model || !model->cameras) {
        return false;
    }

    mdxCamera_t const *camera = model->cameras;
    /* No camera change for normal portraits, which default to index zero. */
    while (camera_index-- && camera->next) camera = camera->next;
    mat4_t projection, view;
    vec3_t eye = camera->pivot;
    vec3_t target = camera->targetPivot;
    vec3_t dir;
    vec3_t up = {0, 0, 1};
    float fov_deg = camera->fieldOfView * (180.0f / (float)M_PI);
    float near_clip = camera->nearClip;
    float far_clip = camera->farClip;
    float roll = 0.0f;

    if (!isfinite(fov_deg) || fov_deg <= 1.0f || fov_deg >= 179.0f) {
        fov_deg = 35.0f;
    }
    if (!isfinite(near_clip) || near_clip < 0.01f) {
        near_clip = 1.0f;
    }
    if (!isfinite(far_clip) || far_clip <= near_clip + 1.0f) {
        far_clip = near_clip + 5000.0f;
    }
    if (!isfinite(aspect) || aspect <= 0.0f) {
        aspect = 1.0f;
    }
    if (camera->translation) {
        vec3_t translation = {0, 0, 0};
        MDLX_GetModelKeytrackValue(model, camera->translation, frame, &translation);
        eye = Vector3_add(&eye, &translation);
    }
    if (camera->targetTranslation) {
        vec3_t targetTranslation = {0, 0, 0};
        MDLX_GetModelKeytrackValue(model, camera->targetTranslation, frame, &targetTranslation);
        target = Vector3_add(&target, &targetTranslation);
    }
    dir = Vector3_sub(&target, &eye);
    if (Vector3_len(&dir) < 0.001f) {
        return false;
    }
    if (camera->roll) {
        MDLX_GetModelKeytrackValue(model, camera->roll, frame, &roll);
        if (isfinite(roll) && fabsf(roll) > 0.0001f) {
            up = Vector3_rotateAroundAxis(&up, &dir, roll);
        }
    }
    /* The authored FieldOfView is the diagonal of a 4:3 frame and the vertical takes its 3/5 share of the angle.
     * Dividing the half-angle tangent by 1.66 instead matched retail for narrow cameras (RoC MainMenu3d, 31 deg)
     * but framed TFT's 60 deg MainMenu3D_exp about 7% too wide, so its waves uncovered the bottom (issue #41). */
    /* Fix (#2895): a portrait is not a 4:3 frame. Its angle spans the diagonal of its own rectangle, 115 by 109 px on
     * the console, so the menus' share drew every head 10 to 18% too large. */
    fov_deg *= tr.viewDef.rdflags & RDF_PORTRAIT ? 1.0f / sqrtf(1.0f + aspect * aspect) : MDX_CAMERA_VERTICAL_SHARE;
    Matrix4_perspective(&projection, fov_deg, aspect, near_clip, far_clip);
    Matrix4_lookAt(&view, &eye, &dir, &up);
    Matrix4_multiply(&projection, &view, output);
    *root = target;
    /* The cameras of the Reforged art aim 10 units ahead of themselves, whatever they show. That stands over the model's
     * origin, so it is where the look passes the vertical there. */
    float const flat = dir.x * dir.x + dir.y * dir.y;
    float const ahead = flat > EPSILON ? MAX(-(eye.x * dir.x + eye.y * dir.y) / flat, 1.0f) : 1.0f;
    vec3_t const look = Vector3_scale(&dir, ahead);
    shown->at = Vector3_add(&eye, &look);
    shown->reach = Vector3_len(&look) * tanf(fov_deg * (float)M_PI / 360.0f) * sqrtf(1.0f + aspect * aspect);
    return true;
}

mdxSequence_t const *MDLX_FindSequenceByName(mdxModel_t const *model, cstring_t name) {
    FOR_LOOP(i, model->num_sequences) {
        if (!strcmp(model->sequences[i].name, name)) {
            return &model->sequences[i];
        }
    }
    return NULL;
}

static bool R_UIAnimationRatio(cstring_t anim, float *ratio) {
    cstring_t marker;
    char *end = NULL;
    float value;

    if (!anim || !ratio) return false;
    marker = strrchr(anim, '@');
    if (!marker || !marker[1]) return false;
    value = strtof(marker + 1, &end);
    if (end == marker + 1 || !end || *end || !isfinite(value)) return false;
    *ratio = MAX(0.0f, MIN(value, 1.0f));
    return true;
}

static uint32_t R_UISequenceFrame(mdxSequence_t const *seq, cstring_t anim, uint32_t anim_time) {
    uint32_t seq_len, offset;
    float ratio;

    if (!seq) return 0;
    seq_len = seq->interval[1] - seq->interval[0];
    if (seq_len == 0) seq_len = 1;
    if (!R_UIAnimationRatio(anim, &ratio)) {
        /* MDX sequence end is exclusive (R_FindSequenceAtTime). Freezing
         * a one-shot UI sprite at end makes all animation tracks lose their
         * sequence context, including geoset visibility. Hold at end - 1. */
        if (seq->flags & 1) return seq->interval[0] + MIN(anim_time, seq_len - 1);
        return seq->interval[0] + (anim_time % seq_len);
    }

    offset = (uint32_t)floorf(ratio * (float)seq_len);
    if (offset >= seq_len) offset = seq_len - 1;
    return seq->interval[0] + offset;
}

#define MDX_PORTRAIT_MAX_TAGS 16 // max non-numeric tokens parsed from a portrait sequence name or request
#define MDX_PORTRAIT_TAG_LEN 32  // bytes per portrait sequence token including NUL

typedef struct {
    char primary[MDX_PORTRAIT_TAG_LEN];
    char tags[MDX_PORTRAIT_MAX_TAGS][MDX_PORTRAIT_TAG_LEN];
    uint32_t count;
} mdxPortraitTags_t;

static bool R_PortraitTagAllDigits(cstring_t s) {
    if (!s || !*s) return false;
    for (; *s; s++) if (!isdigit((unsigned char)*s)) return false;
    return true;
}

static bool R_PortraitTagsHave(mdxPortraitTags_t const *set, cstring_t token) {
    FOR_LOOP(i, set->count) if (!strcasecmp(set->tags[i], token)) return true;
    return false;
}

/* Split an MDX sequence name or request into its primary family and secondary tags,
 * ignoring punctuation and numeric variant suffixes (e.g. "Portrait - 1", "Stand -2"). */
static void R_PortraitParseTags(cstring_t text, mdxPortraitTags_t *out) {
    char words[MDX_PORTRAIT_MAX_TAGS + 1][MDX_PORTRAIT_TAG_LEN];
    uint32_t nwords = 0, len = 0;
    char tok[MDX_PORTRAIT_TAG_LEN];

    memset(out, 0, sizeof(*out));
    if (!text) return;
    for (;;) {
        unsigned char ch = (unsigned char)*text++;
        if (isalnum(ch) || ch == '_') {
            if (len + 1 < sizeof(tok)) tok[len++] = (char)tolower(ch);
            continue;
        }
        if (len) {
            tok[len] = '\0';
            if (!R_PortraitTagAllDigits(tok) && nwords <= MDX_PORTRAIT_MAX_TAGS)
                strlcpy(words[nwords++], tok, sizeof(words[0]));
            len = 0;
        }
        if (!ch) break;
    }
    if (!nwords) return;
    uint32_t start = 1;
    if (nwords > 1 && !strcasecmp(words[0], "alternate")) {
        strlcpy(out->primary, words[1], sizeof(out->primary));
        strlcpy(out->tags[out->count++], "alternate", sizeof(out->tags[0]));
        start = 2;
    } else {
        strlcpy(out->primary, words[0], sizeof(out->primary));
    }
    for (uint32_t i = start; i < nwords; i++) {
        if (!R_PortraitTagsHave(out, words[i]) && out->count < MDX_PORTRAIT_MAX_TAGS)
            strlcpy(out->tags[out->count++], words[i], sizeof(out->tags[0]));
    }
}

/* Match sequences in one primary family ("portrait" or "stand") against required tags.
 * Exact tag sets win; then sequences containing every requested tag with fewest extras;
 * finally (when allow_fallback is true) best overlap or fewest-extra primary sequence. */
static mdxSequence_t const *R_PortraitMatchFamily(mdxModel_t const *mdx, cstring_t primary,
                                                  mdxPortraitTags_t const *req, bool allow_fallback) {
    mdxSequence_t const *contains = NULL, *overlap = NULL, *fallback = NULL;
    uint32_t contains_extras = UINT32_MAX, overlap_matches = 0, overlap_extras = UINT32_MAX;
    uint32_t fallback_extras = UINT32_MAX;
    bool const req_alt = R_PortraitTagsHave(req, "alternate") || R_PortraitTagsHave(req, "alternateex");
    bool const req_upg = R_PortraitTagsHave(req, "upgrade");

    FOR_LOOP(i, mdx->num_sequences) {
        mdxPortraitTags_t seq;
        uint32_t matches = 0, extras;
        R_PortraitParseTags(mdx->sequences[i].name, &seq);
        if (strcasecmp(seq.primary, primary)) continue;
        FOR_LOOP(j, req->count) if (R_PortraitTagsHave(&seq, req->tags[j])) matches++;
        extras = seq.count > matches ? seq.count - matches : 0;
        if (matches == req->count) {
            if (extras == 0) return &mdx->sequences[i];
            if (!allow_fallback &&
                ((!req_alt && (R_PortraitTagsHave(&seq, "alternate") || R_PortraitTagsHave(&seq, "alternateex"))) ||
                 (!req_upg && R_PortraitTagsHave(&seq, "upgrade"))))
                continue;
            if (!contains || extras < contains_extras) {
                contains = &mdx->sequences[i];
                contains_extras = extras;
            }
        }
        if (!allow_fallback) continue;
        if (matches && (!overlap || matches > overlap_matches ||
                        (matches == overlap_matches && extras < overlap_extras))) {
            overlap = &mdx->sequences[i];
            overlap_matches = matches;
            overlap_extras = extras;
        }
        if (extras < fallback_extras) {
            fallback = &mdx->sequences[i];
            fallback_extras = extras;
        }
    }
    if (contains) return contains;
    if (R_PortraitTagsHave(req, "alternateex") && !R_PortraitTagsHave(req, "alternate")) {
        mdxPortraitTags_t alt = *req;
        FOR_LOOP(j, alt.count) if (!strcasecmp(alt.tags[j], "alternateex"))
            strlcpy(alt.tags[j], "alternate", sizeof(alt.tags[0]));
        mdxSequence_t const *matched = R_PortraitMatchFamily(mdx, primary, &alt, false);
        if (matched) return matched;
    }
    return overlap ? overlap : fallback;
}

/* Portrait sequence resolution matching WC3 1.29.2: respect required animation tags
 * (Upgrade First/Second/Third, Alternate), drop Talk before dropping form/upgrade tags,
 * and fall back to Stand when an embedded-camera model has no Portrait sequence. */
static mdxSequence_t const *R_SelectPortraitSequence(mdxModel_t const *mdx, cstring_t anim) {
    mdxPortraitTags_t req, base;
    mdxSequence_t const *seq;

    R_PortraitParseTags(anim, &req);
    bool const is_stand = !strcasecmp(req.primary, "stand");
    if (strcasecmp(req.primary, "portrait") && !is_stand) return NULL;
    if (R_PortraitTagsHave(&req, "talk")) {
        seq = R_PortraitMatchFamily(mdx, "portrait", &req, false);
        if (seq) return seq;
    }
    memset(&base, 0, sizeof(base));
    FOR_LOOP(i, req.count) {
        if (strcasecmp(req.tags[i], "talk"))
            strlcpy(base.tags[base.count++], req.tags[i], sizeof(base.tags[0]));
    }
    seq = R_PortraitMatchFamily(mdx, "portrait", &base, true);
    if (seq) return seq;
    return R_PortraitMatchFamily(mdx, "stand", &base, true);
}

static mdxSequence_t const *R_SelectUISequence(mdxModel_t const *mdx, cstring_t anim) {
    mdxSequence_t const *seq = NULL;
    cstring_t sequence = anim;
    bool const fdf_sprite_coords = anim && anim[0] == '#' && anim[1] == '!';
    char trimmed[sizeof(mdxObjectName_t) + 1];

    if (!mdx) {
        return NULL;
    }
    if (fdf_sprite_coords) {
        sequence += 2;
    } else if (sequence && sequence[0] == '#') {
        sequence++;
    }
    if (anim && anim[0] == '#' &&
        (!fdf_sprite_coords || *sequence == '#' || isdigit((unsigned char)*sequence))) {
        if (*sequence == '#') sequence++;
        char *end = NULL;
        unsigned long index = strtoul(sequence, &end, 10);
        if (end && (*end == '\0' || *end == '@') && index < (unsigned long)mdx->num_sequences) {
            seq = &mdx->sequences[index];
        }
    } else if (sequence && *sequence) {
        cstring_t ratio = strchr(sequence, '@');
        if (ratio) {
            size_t len = MIN((size_t)(ratio - sequence), sizeof(trimmed) - 1);
            memcpy(trimmed, sequence, len);
            trimmed[len] = '\0';
            sequence = trimmed;
        }
        seq = MDLX_FindSequenceByName(mdx, sequence);
    }
    if (!seq && mdx->cameras && sequence && *sequence) {
        seq = R_SelectPortraitSequence(mdx, sequence);
    }
#ifdef WC3_DEBUG_GLUE
    if (!seq && anim && *anim && mdx->sequences && mdx->num_sequences > 0) {
        static char last_missing[sizeof(mdxObjectName_t) + 1];
        char missing[sizeof(last_missing)];
        cstring_t ratio = strchr(anim, '@');
        size_t len = ratio ? (size_t)(ratio - anim) : strlen(anim);

        len = MIN(len, sizeof(missing) - 1);
        memcpy(missing, anim, len); missing[len] = '\0';
        if (strcmp(last_missing, missing)) {
            fprintf(stderr, "WC3 glue: missing sequence \"%s\"; falling back to sequence 0 \"%s\"\n",
                    missing, mdx->sequences[0].name);
            snprintf(last_missing, sizeof(last_missing), "%s", missing);
        }
    }
#endif
    if (!seq && mdx->sequences && mdx->num_sequences > 0) {
        seq = &mdx->sequences[0];
    }
    return seq;
}

bool MDLX_ExtractCamera(mdxCameraView_t const *view) {
    vec3_t root;
    vec3_t lightAngles = { 10, 270, 0 };
    mdxShown_t shown;
    bool ok;
    if (!view) return false;
    ok = R_GetModelCameraMatrix(view, &root, &shown);
    if (ok && view->light && view->portrait) {
        MDLX_FitPortraitLight(&shown.at, shown.reach * PORTRAIT_SHADOW_MARGIN, view->light);
    } else if (ok && view->light) {
        Matrix4_sunLight(&lightAngles, &root, PORTRAIT_SHADOW_SIZE, view->light);
    }
    return ok;
}

/* A world placement can have both a camera and a Stand family. UI selection may choose the portrait
 * backdrop or sequence zero (often Birth). Prefer an untagged stand, then a tagged one such as a tower's
 * Stand Ready Attack. Only a model with no Stand at all needs its first sequence. */
static mdxSequence_t const *R_WorldStand(mdxModel_t const *mdx) {
    mdxSequence_t const *tagged = NULL;
    FOR_LOOP(i, mdx->num_sequences) {
        mdxSequence_t const *seq = &mdx->sequences[i];
        cstring_t suffix = seq->name + strlen("Stand");
        if (strncasecmp(seq->name, "Stand", strlen("Stand"))) continue;
        if (*suffix && *suffix != ' ' && *suffix != '-') continue;
        if (!suffix[strspn(suffix, " -0123456789")]) return seq;
        if (!tagged) tagged = seq;
    }
    return tagged ? tagged : mdx->num_sequences ? mdx->sequences : NULL;
}

bool MDLX_SetEntityAnimationFrame(model_t const *model, cstring_t anim, renderEntity_t *entity) {
    if (!model || !model->mdx || !entity) {
        return false;
    }
    mdxModel_t const *mdx = model->mdx;
    bool const stand = !(entity->flags & RF_PORTRAIT_LIGHTING) && anim && !strcasecmp(anim, "Stand");
    mdxSequence_t const *seq = stand ? R_WorldStand(mdx) : R_SelectUISequence(mdx, anim);
    if (!seq) {
        return false;
    }
    /* Use the viewDef time when available. UI callers (glue scene, portraits)
     * zero-initialise their viewDef and call SetEntityAnimFrame before
     * RenderFrame, so tr.viewDef.time is still 0. Fall back to the wall clock
     * unless the animation string supplies an explicit @ratio. A portrait is the HUD's: it talks on while a pause
     * holds the scene, where it froze with the world (#2108). */
    uint32_t anim_time = entity->flags & RF_PORTRAIT_LIGHTING ? R_HudTime() : tr.viewDef.time;
    if (anim_time == 0) anim_time = SDL_GetTicks();
    entity->frame = R_UISequenceFrame(seq, anim, anim_time);
    entity->oldframe = entity->frame;
    return true;
}

/* State copies own only their runtime list and accumulator, never shared model keytracks. */
static void MDLX_FreeSprite(mdxSprite_t *state) {
    R_ClearParticleScene(&state->particles);
    while (state->emitters) {
        mdxParticleEmitter_t *emitter = state->emitters;
        state->emitters = emitter->next; ri.MemFree(emitter);
    }
    ri.MemFree(state);
}

/* Runtime particle state belongs to the UI instance, even when models and keytracks are shared. `view` carries the
 * HUD's clock the sprite is drawn on. */
static mdxSprite_t *MDLX_SpriteState(mdxModel_t *model, drawSprite_t const *sprite, viewDef_t const *view) {
    void const *id = sprite->id ? sprite->id : model;
    mdxSprite_t *state = NULL, **link = &model->sprites;
    while (*link) {
        mdxSprite_t *item = *link;
        if (item->id == id && item->scope == sprite->scope) state = item;
        else if (item->time + view->deltaTime < view->time) {
            *link = item->next; MDLX_FreeSprite(item); continue;
        }
        link = &item->next;
    }
    if (!state) {
        mdxParticleEmitter_t **link;
        state = ri.MemAlloc(sizeof(*state));
        *state = (mdxSprite_t){ .id = id, .scope = sprite->scope, .next = model->sprites };
        model->sprites = state; link = &state->emitters;
        FOR_EACH_LIST(mdxParticleEmitter_t, src, model->emitters) {
            *link = ri.MemAlloc(sizeof(**link)); **link = *src;
            (*link)->accumulator = 0; (*link)->next = NULL; link = &(*link)->next;
        }
    }
    if (state->time + view->deltaTime < view->time) {
        R_ClearParticleScene(&state->particles);
        FOR_EACH_LIST(mdxParticleEmitter_t, emitter, state->emitters) emitter->accumulator = 0;
    }
    state->time = view->time;
    return state;
}

/* Particle lists must be returned before the model and its shared emitter tracks disappear. */
void MDLX_ReleaseSprites(mdxModel_t *model) {
    while (model->sprites) {
        mdxSprite_t *state = model->sprites;
        model->sprites = state->next;
        MDLX_FreeSprite(state);
    }
}

void MDLX_DrawSpriteInstance(drawSprite_t const *sprite, color32_t tint) {
    model_t const *model = sprite->model;
    cstring_t anim = sprite->anim;
    float x = sprite->x, y = sprite->y;
    renderEntity_t entity;
    viewDef_t viewdef;
    viewDef_t saved_viewdef;
    bool const fdf_sprite_coords = anim && anim[0] == '#' && anim[1] == '!';

    if (!model || !model->mdx) {
        return;
    }
    mdxModel_t *mdx = model->mdx;
    mdxSequence_t const *seq = R_SelectUISequence(mdx, anim);

    if (!model || !model->mdx || !seq) {
        return;
    }

    memset(&entity, 0, sizeof(entity));
    memset(&viewdef, 0, sizeof(viewdef));
    entity.scale = sprite->scale ? sprite->scale : 1;
    entity.model = model;
    entity.skin = sprite->skin;
    entity.skin_slot = sprite->skin_slot;
    entity.tint = tint.a ? tint : COLOR32_WHITE;
    /* A sprite is the HUD's and plays on its clock, frames and particles alike (viewDef_t.hud_ahead). */
    entity.frame = R_UISequenceFrame(seq, anim, R_HudTime() - sprite->start_time);
    entity.oldframe = entity.frame;
    entity.instance_id = (uintptr_t)(sprite->id ? sprite->id : model);
    viewdef.scissor = (rect_t) { 0, 0, 1, 1 };
    viewdef.num_entities = 1;
    viewdef.entities = &entity;
    viewdef.rdflags |= RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_UI_SPRITE;
    viewdef.viewport = (struct rect) {0,0,1,1};

    entity.flags |= RF_NO_FOGOFWAR | RF_NO_SHADOW | RF_NO_LIGHTING;

    rect_t screen = R_UISceneRect();
    entity.origin = fdf_sprite_coords
        ? (vec3_t){x, y, 0}
        : (vec3_t){x, screen.y + screen.h - y, 0};
    Matrix4_ortho(&viewdef.viewProjectionMatrix, screen.x, screen.x + screen.w, screen.y, screen.y + screen.h, 0.0f, 100.0f);
    Matrix4_scale(&viewdef.viewProjectionMatrix, &(vec3_t){1, 1, 0});

    saved_viewdef = tr.viewDef;
    viewdef.time = R_HudTime();
    viewdef.deltaTime = saved_viewdef.deltaTime + saved_viewdef.hud_step;
    viewdef.camerastate[0].eye = (vec3_t){0, 0, 100};
    particleScene_t empty = {0};
    mdxSprite_t *state = mdx->emitters ? MDLX_SpriteState(mdx, sprite, &viewdef) : NULL;
    particleScene_t *scene = state ? &state->particles : &empty;
    mdxParticleEmitter_t *emitters = mdx->emitters;
    cparticle_t *previous = R_BeginParticleScene(scene);
    if (state) mdx->emitters = state->emitters;
    tr.viewDef = viewdef;

    R_RenderView();
    mdx->emitters = emitters;
    R_EndParticleScene(scene, previous);
    tr.viewDef = saved_viewdef;
}

void MDLX_DrawSpriteTinted(model_t const *model, cstring_t anim, float x, float y, color32_t tint) {
    MDLX_DrawSpriteInstance(&MAKE(drawSprite_t, .model = model, .anim = anim, .x = x, .y = y, .id = model), tint);
}

void MDLX_DrawSprite(model_t const *model, cstring_t anim, float x, float y) {
    MDLX_DrawSpriteTinted(model, anim, x, y, COLOR32_WHITE);
}

void MDLX_Init(void) {
    mdlx.shader = R_ModelShader();
}

void MDLX_Shutdown(void) {
    /* mdlx.shader is the shared model shader, released by the renderer. */
}
