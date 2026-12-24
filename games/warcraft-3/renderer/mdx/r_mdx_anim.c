#include "r_mdx.h"
#include "renderer/r_local.h"
#include <ctype.h>

/* Shared state used across anim, geoset, and render translation units.
   Must live in the first file included by the unity build (alphabetically). */
mdlx_state_t mdlx;

/* Forward declarations for functions defined in r_mdx_interpolation.c */
uint32_t GetModelKeyTrackDataTypeSize(MODELKEYTRACKDATATYPE dataType);
uint32_t GetModelKeyTrackTypeSize(MODELKEYTRACKTYPE keyTrackType);
uint32_t GetModelKeyFrameSize(MODELKEYTRACKDATATYPE dataType, MODELKEYTRACKTYPE keyTrackType);
void R_GetKeyframeValue(mdxKeyFrame_t const *left, mdxKeyFrame_t const *right, mdxKeyTrack_t const *keytrack, uint32_t time, handle_t out);
void R_EvalKeyframeValue(void const *left, void const *right, float t, MODELKEYTRACKDATATYPE datatype, MODELKEYTRACKTYPE linetype, handle_t out);

#define MDLX_ATTACHMENT_CHAINS 16 // nodes; an attachment query evaluates up to this many chains, else the skeleton

static mat4_t local_matrices[MDX_MAX_NODES];
mat4_t node_matrices[MDX_MAX_NODES];

/* node_matrices is a single scratch pose, shared by all MDX models. Its
 * generation changes on every bind, so child rendering cannot make an older
 * parent pose look reusable. This is a one-draw hint, not a frame cache.
 * model is set while node_matrices holds at least every attachment node of
 * that pose: a full bind, or chains evaluated for all attachments. Attachment
 * collection is the only reader. */
static struct {
    uint64_t generation;
    mdxModel_t const *model;
    mat4_t transform;
    uint32_t frame, oldframe;
} bound_bone_pose;

uint64_t MDLX_BoundBonePoseGeneration(void) {
    return bound_bone_pose.generation;
}

#ifdef BZ_TESTS
static uint32_t test_mdx_sequence_searches;
void MDLX_TestResetSequenceSearches(void) { test_mdx_sequence_searches = 0; }
uint32_t MDLX_TestSequenceSearches(void) { return test_mdx_sequence_searches; }
#endif

mdxSequence_t const *R_FindSequenceAtTime(mdxModel_t const *model, uint32_t time) {
#ifdef BZ_TESTS
    test_mdx_sequence_searches++;
#endif
    FOR_LOOP(seqIndex, model->num_sequences) {
        mdxSequence_t const *seq = &model->sequences[seqIndex];
        if (seq->interval[0] <= time && seq->interval[1] > time) {
            return seq;
        }
    }
    return NULL;
}

/* Resolve the two sequences an event dispatch compares once, not once per event key: a crowd of units
 * crosses keys of many events every frame. */
mdxEventSpan_t MDLX_EventSpan(mdxModel_t const *model, uint32_t const frames[2], uint32_t const times[2]) {
    return (mdxEventSpan_t){ .model = model, .previous_frame = frames[0], .current_frame = frames[1],
        .previous_time = times[0], .current_time = times[1],
        .previous_seq = model ? R_FindSequenceAtTime(model, frames[0]) : NULL,
        .current_seq = model ? R_FindSequenceAtTime(model, frames[1]) : NULL };
}

bool MDLX_EventKeyCrossedSpan(mdxEventSpan_t const *span, mdxEvent_t const *event, uint32_t key) {
    mdxModel_t const *model = span->model;
    uint32_t const previous_frame = span->previous_frame, current_frame = span->current_frame;
    uint32_t const previous_time = span->previous_time, current_time = span->current_time;
    mdxSequence_t const *previous_seq = span->previous_seq, *current_seq = span->current_seq;

    if (!model || !event) return false;
    if (event->globalSeqId != (uint32_t)-1) {
        uint32_t duration, previous, current;
        if (event->globalSeqId >= (uint32_t)model->num_globalSequences || !model->globalSequences) return false;
        duration = model->globalSequences[event->globalSeqId].value;
        if (!duration) return false;
        if (current_time >= previous_time && current_time - previous_time >= duration) return true;
        previous = previous_time % duration;
        current = current_time % duration;
        return current >= previous ? (key > previous && key <= current)
                                   : (key > previous || key <= current);
    }

    if (!current_seq || key < current_seq->interval[0] || key > current_seq->interval[1]) return false;
    if (previous_seq != current_seq) return key >= current_seq->interval[0] && key <= current_frame;
    if (current_frame >= previous_frame) return key > previous_frame && key <= current_frame;
    return key > previous_frame || key <= current_frame;
}

bool MDLX_EventKeyCrossed(mdxModel_t const *model, mdxEvent_t const *event, uint32_t key,
                          uint32_t previous_frame, uint32_t current_frame,
                          uint32_t previous_time, uint32_t current_time) {
    mdxEventSpan_t const span = MDLX_EventSpan(model, (uint32_t[2]){ previous_frame, current_frame },
                                               (uint32_t[2]){ previous_time, current_time });
    return MDLX_EventKeyCrossedSpan(&span, event, key);
}

bool MDLX_EventObjectId(mdxEvent_t const *event, cstring_t type, char *out, uint32_t out_size) {
    size_t name_len, offset, len;
    if (!event || !type || !out || out_size < 2 || strlen(type) != 3) return false;
    name_len = strnlen(event->node.name, sizeof(event->node.name));
    if (name_len <= 4 || strncmp(event->node.name, type, 3)) return false;
    offset = 4;
    while (offset < name_len && isspace((unsigned char)event->node.name[offset])) offset++;
    len = name_len - offset;
    while (len && isspace((unsigned char)event->node.name[offset + len - 1])) len--;
    if (!len) return false;
    len = MIN(len, (size_t)out_size - 1);
    memcpy(out, event->node.name + offset, len); out[len] = '\0';
    return true;
}

/* Keep the animated node basis and place the child at its transformed pivot. */
bool MDLX_EventWorldTransform(mdxModel_t const *model, mdxEvent_t const *event,
                              renderEntity_t const *entity, mat4_t const *model_transform,
                              mat4_t *out) {
    vec3_t pivot = {0}, local, world;
    if (!model || !event || !entity || !model_transform || !out) return false;
    if (event->node.node_id < MDX_MAX_NODES && model->nodes[event->node.node_id]) {
        mdxNode_t const *node = model->nodes[event->node.node_id];
        MDLX_BindNodeChains(&MAKE(mdxPose_t, .model = model, .transform = model_transform,
                                  .frame = entity->frame, .oldframe = entity->oldframe), &node, 1);
    }
    if (event->node.node_id < (uint32_t)model->num_pivots) pivot = model->pivots[event->node.node_id];
    local = pivot; *out = *model_transform;
    if (event->node.node_id < MDX_MAX_NODES && model->nodes[event->node.node_id]) {
        local = Matrix4_multiply_vector3(&node_matrices[event->node.node_id], &pivot);
        Matrix4_multiply(model_transform, &node_matrices[event->node.node_id], out);
    }
    world = Matrix4_multiply_vector3(model_transform, &local);
    out->v[12] = world.x; out->v[13] = world.y; out->v[14] = world.z;
    return true;
}

static inline uint32_t R_KeyDataSize(MODELKEYTRACKDATATYPE dt) {
    switch (dt) {
        case TDATA_INT1:
        case TDATA_FLOAT1: return 4;
        case TDATA_FLOAT3: return 12;
        case TDATA_FLOAT4: return 16;
        default: return 0;
    }
}

static inline uint32_t R_KeyFrameStride(MODELKEYTRACKDATATYPE dt, MODELKEYTRACKTYPE lt) {
    uint32_t const mult = (lt == TRACK_HERMITE || lt == TRACK_BEZIER) ? 3u : 1u;
    return 4u + R_KeyDataSize(dt) * mult;
}

static inline void R_CopyKeyData(handle_t out, void const *src, MODELKEYTRACKDATATYPE dt) {
    switch (dt) {
        case TDATA_INT1: *(int *)out = *(int const *)src; return;
        case TDATA_FLOAT1: *(float *)out = *(float const *)src; return;
        case TDATA_FLOAT3: *(vec3_t *)out = *(vec3_t const *)src; return;
        case TDATA_FLOAT4: *(quaternion_t *)out = *(quaternion_t const *)src; return;
        default: return;
    }
}

/* Inline the common constant/linear keyframe interpolation paths directly inside the hot anim TU,
 * delegating only Hermite/Bezier splines to r_mdx_interpolation.c. */
static inline void R_EvalKeyFast(void const *left, void const *right, float t,
                                 MODELKEYTRACKDATATYPE dt, MODELKEYTRACKTYPE lt, handle_t out) {
    if (lt == TRACK_NO_INTERP) { R_CopyKeyData(out, left, dt); return; }
    if (lt == TRACK_LINEAR) {
        float const omt = 1.0f - t;
        switch (dt) {
            case TDATA_INT1:
                *(int *)out = (int)(*(int const *)left * omt + *(int const *)right * t);
                return;
            case TDATA_FLOAT1:
                *(float *)out = *(float const *)left * omt + *(float const *)right * t;
                return;
            case TDATA_FLOAT3: {
                vec3_t const *a = left, *b = right;
                *(vec3_t *)out = (vec3_t){ a->x * omt + b->x * t, a->y * omt + b->y * t, a->z * omt + b->z * t };
                return;
            }
            case TDATA_FLOAT4:
                *(quaternion_t *)out = Quaternion_slerp(left, right, t);
                return;
            default: return;
        }
    }
    R_EvalKeyframeValue(left, right, t, dt, lt, out);
}

static mdxKeyFrame_t *R_KeyFrameAt(mdxKeyTrack_t const *track, uint32_t stride, uint32_t index) {
    return (mdxKeyFrame_t *)((string_t)track->values + stride * index);
}

typedef struct {
    uint32_t generation;
    uint32_t last_time;
    uint32_t pause_start;
    uint32_t paused_total;
    bool valid;
    bool paused;
} mdxGlobalSequencePauseState_t;

static mdxGlobalSequencePauseState_t global_sequence_pause[MAX_GAME_ENTITIES];
static bool entity_global_time_valid;
static uint32_t entity_global_time;

/* Per-view, bounded cross-pass pose snapshot. The normal renderer has one
 * global scratch pose: saving only the active node IDs lets an alpha draw
 * restore its solid-pass result after arbitrary intervening models. No heap,
 * no cross-frame/model-resource references, and no change to key evaluation. */
#define MDLX_VIEW_POSE_ENTRIES 96
#define MDLX_VIEW_POSE_NODES 4096
#define MDLX_LOCAL_POSE_ENTRIES 128
#define MDLX_LOCAL_POSE_NODES 8192

typedef struct {
    renderEntity_t const *entity_ptr;
    renderEntity_t entity_snapshot;
    mdxModel_t const *model;
    mat4_t transform;
    mat4_t view_projection;
    uint32_t view_time, frame, oldframe, global_time;
    float lerpfrac;
    uint16_t start, count;
} mdxViewPoseEntry_t;

typedef struct {
    uint16_t node_id;
    mat4_t matrix;
} mdxViewPoseNode_t;

/* Optional per-view reuse of object-space node matrices between instances of
 * the same model at exactly the same animation sample. World/model transforms
 * are deliberately excluded: R_GetNodeGlobalMatrix rebuilds the pose for the
 * current instance after restoring these local matrices. */
typedef struct {
    mdxModel_t const *model;
    uint32_t frame, oldframe, global_time, lerp_bits;
    uint32_t start, count;
    bool valid;
} mdxLocalPoseEntry_t;

/* Index by scene-array position, NOT by entity->number (which can be shared
 * by synthetic/instanced draw entities). A stamp avoids clearing 16,000 map
 * slots on every view; a wrapped stamp is the only full index reset. The
 * uint8_t slot stores entry index + 1 (96 maximum, zero means missing). */
static struct {
    bool active;
    uint16_t epoch;
    uint16_t scene_epoch[MAX_GAME_ENTITIES];
    uint8_t scene_entry[MAX_GAME_ENTITIES];
    uint32_t count, nodes;
    mdxViewPoseEntry_t entries[MDLX_VIEW_POSE_ENTRIES];
    mdxViewPoseNode_t snapshots[MDLX_VIEW_POSE_NODES];
} view_pose_cache;

static struct {
    bool enabled;
    uint32_t count, nodes;
    uint32_t lookups, hits, stores;
    mdxLocalPoseEntry_t entries[MDLX_LOCAL_POSE_ENTRIES];
    mat4_t matrices[MDLX_LOCAL_POSE_NODES];
} local_pose_cache;

/* Per-view pose samples for instanced crowds: a wave of units spawned together plays the same frames, so
 * 2,000 visible units are often 100-300 distinct samples (model, frame, oldframe, global clock). The first
 * instance of a sample evaluates it and keeps its node matrices; later instances restore them instead of
 * evaluating, then recompute only nodes under a billboard (they face the camera through the instance's own
 * transform). A model with no such node in its bone palettes shares the first instance's palette outright. */
#define MDLX_POSE_SAMPLE_SLOTS 4096 // samples; per-view open-addressed table of distinct poses (power of two)
#define MDLX_POSE_SAMPLE_PROBES 8 // slots; linear probe length before a sample goes uncached
#define MDLX_POSE_SAMPLE_MATRICES (128 * 1024) // matrices; 8 MB of snapshots, about 2,000 sixty-node samples

typedef struct {
    mdxModel_t const *model;
    uint32_t frame, oldframe, global_time, start, palette;
    uint16_t epoch;
} mdxPoseSample_t;

static struct {
    uint16_t epoch;
    mdxPoseSample_t slots[MDLX_POSE_SAMPLE_SLOTS];
    mat4_t *matrices;
    uint32_t used, capacity;
    mdxPoseSample_t *last; /* sample created by the last miss; its palette arrives from the caller */
    uint32_t hits, misses;
} pose_samples;

#ifdef BZ_TESTS
static int test_local_pose_cache_override = -1;
static uint32_t test_local_pose_cache_hits;
void MDLX_TestSetLocalPoseCache(bool enabled) { test_local_pose_cache_override = enabled ? 1 : 0; }
void MDLX_TestClearLocalPoseCacheOverride(void) { test_local_pose_cache_override = -1; }
void MDLX_TestResetLocalPoseCacheHits(void) { test_local_pose_cache_hits = 0; }
uint32_t MDLX_TestLocalPoseCacheHits(void) { return test_local_pose_cache_hits; }
#endif

static struct {
    mdxPoseSample_t const *sample;
    mdxPose_t pose;
    mat4_t transform;
} deferred_pose_sample;

static void MDLX_KeySpanBegin(void);

uint32_t MDLX_EntityClock(void) { return entity_global_time_valid ? entity_global_time : tr.viewDef.time; }

void MDLX_ViewPoseBegin(void) {
    cstring_t setting = ri.CvarString ? ri.CvarString("r_mdx_local_pose_cache", "1") : "1";
    MDLX_KeySpanBegin();
    MDLX_ChildModelsBegin();
    MDLX_DetailBegin();
    if (++view_pose_cache.epoch == 0) {
        memset(view_pose_cache.scene_epoch, 0, sizeof(view_pose_cache.scene_epoch));
        view_pose_cache.epoch = 1;
    }
    view_pose_cache.count = view_pose_cache.nodes = 0;
    view_pose_cache.active = true;
    local_pose_cache.enabled = setting && atoi(setting) != 0;
#ifdef BZ_TESTS
    if (test_local_pose_cache_override >= 0)
        local_pose_cache.enabled = test_local_pose_cache_override != 0;
#endif
    local_pose_cache.count = local_pose_cache.nodes = 0;
    local_pose_cache.lookups = local_pose_cache.hits = local_pose_cache.stores = 0;
    if (++pose_samples.epoch == 0) {
        FOR_LOOP(i, MDLX_POSE_SAMPLE_SLOTS) pose_samples.slots[i].epoch = 0;
        pose_samples.epoch = 1;
    }
    pose_samples.used = pose_samples.hits = pose_samples.misses = 0;
    pose_samples.last = NULL;
    deferred_pose_sample.sample = NULL;
    if (local_pose_cache.enabled)
        memset(local_pose_cache.entries, 0, sizeof(local_pose_cache.entries));
}

void MDLX_ViewPoseEnd(void) {
    static uint32_t stats_start;
    static uint32_t stats_frames, stats_lookups, stats_hits, stats_stores;
    if (local_pose_cache.enabled) {
        uint32_t const now = SDL_GetTicks();
        if (!stats_start) stats_start = now;
        stats_frames++;
        stats_lookups += local_pose_cache.lookups;
        stats_hits += local_pose_cache.hits;
        stats_stores += local_pose_cache.stores;
        if (now - stats_start >= 1000) {
            if (ri.CvarString && atoi(ri.CvarString("r_stats", "0")))
                fprintf(stderr, "[MDXPOSE_CACHE] frames=%u lookups=%u hits=%u stores=%u\n",
                        stats_frames, stats_lookups, stats_hits, stats_stores);
            stats_start = now;
            stats_frames = stats_lookups = stats_hits = stats_stores = 0;
        }
    }
    MDLX_ChildModelsEnd();
    view_pose_cache.active = false;
    view_pose_cache.count = view_pose_cache.nodes = 0;
    local_pose_cache.enabled = false;
}

static uint32_t MDLX_LocalPoseHash(mdxModel_t const *model, uint32_t frame,
                                   uint32_t oldframe, uint32_t global_time,
                                   uint32_t lerp_bits) {
    uintptr_t const addr = (uintptr_t)model;
    uint32_t hash = (uint32_t)(addr >> 4) ^ (uint32_t)(addr >> 19);
    hash ^= frame * 2654435761u;
    hash ^= oldframe * 2246822519u;
    hash ^= global_time * 3266489917u;
    hash ^= lerp_bits * 668265263u;
    hash ^= hash >> 16;
    return hash & (MDLX_LOCAL_POSE_ENTRIES - 1);
}

static mdxLocalPoseEntry_t *MDLX_LocalPoseFind(mdxModel_t const *model,
                                                uint32_t frame, uint32_t oldframe,
                                                uint32_t global_time, uint32_t lerp_bits,
                                                uint32_t *slot_out) {
    uint32_t const slot = MDLX_LocalPoseHash(model, frame, oldframe, global_time, lerp_bits);
    mdxLocalPoseEntry_t *entry = &local_pose_cache.entries[slot];
    if (slot_out) *slot_out = slot;
    if (entry->valid && entry->model == model && entry->frame == frame &&
        entry->oldframe == oldframe && entry->global_time == global_time &&
        entry->lerp_bits == lerp_bits && entry->count == (uint32_t)model->num_nodes &&
        entry->start + entry->count <= local_pose_cache.nodes)
        return entry;
    return NULL;
}

static void MDLX_LocalPoseStore(mdxModel_t const *model, uint32_t frame,
                                uint32_t oldframe, uint32_t global_time,
                                uint32_t lerp_bits, uint32_t slot) {
    mdxLocalPoseEntry_t *entry = &local_pose_cache.entries[slot];
    uint32_t const count = (uint32_t)model->num_nodes;
    if (!count || local_pose_cache.count >= MDLX_LOCAL_POSE_ENTRIES ||
        count > MDLX_LOCAL_POSE_NODES - local_pose_cache.nodes)
        return;
    uint32_t const start = local_pose_cache.nodes;
    FOR_LOOP(i, count)
        local_pose_cache.matrices[start + i] = local_matrices[model->node_list[i]->node_id];
    local_pose_cache.nodes += count;
    local_pose_cache.count++;
    *entry = (mdxLocalPoseEntry_t){
        .model = model, .frame = frame, .oldframe = oldframe,
        .global_time = global_time, .lerp_bits = lerp_bits,
        .start = start, .count = count, .valid = true,
    };
    local_pose_cache.stores++;
}

static void MDLX_LocalPoseRestore(mdxModel_t const *model,
                                  mdxLocalPoseEntry_t const *entry) {
    FOR_LOOP(i, model->num_nodes)
        local_matrices[model->node_list[i]->node_id] =
            local_pose_cache.matrices[entry->start + i];
}

/* Never admit temporary child/sprite entities. Use pointer subtraction only
 * after checking the scene-array range: a draw-local copy is not a cache key.
 * The explicit cap keeps out-of-range views on the uncached render path.
 * Pose caches (this one and the instanced crowd path) key by this slot. */
uint32_t MDLX_SceneIndex(renderEntity_t const *entity) {
    uintptr_t base, addr, distance;
    uintptr_t index;
    if (!entity || !tr.viewDef.entities || !tr.viewDef.num_entities) return UINT32_MAX;
    base = (uintptr_t)tr.viewDef.entities;
    addr = (uintptr_t)entity;
    if (addr < base) return UINT32_MAX;
    distance = addr - base;
    if (distance % sizeof(*entity)) return UINT32_MAX;
    index = distance / sizeof(*entity);
    if (index >= tr.viewDef.num_entities || index >= MAX_GAME_ENTITIES) return UINT32_MAX;
    return (uint32_t)index;
}

#ifdef BZ_TESTS
static uint32_t test_mdx_pose_lookup_candidates;
void MDLX_TestResetPoseLookupCandidates(void) { test_mdx_pose_lookup_candidates = 0; }
uint32_t MDLX_TestPoseLookupCandidates(void) { return test_mdx_pose_lookup_candidates; }
#endif

static mdxViewPoseEntry_t const *MDLX_ViewPoseFind(renderEntity_t const *entity) {
    uint32_t index, slot;
    mdxViewPoseEntry_t const *entry;
    if (!view_pose_cache.active) return NULL;
    index = MDLX_SceneIndex(entity);
    if (index == UINT32_MAX || view_pose_cache.scene_epoch[index] != view_pose_cache.epoch)
        return NULL;
    slot = view_pose_cache.scene_entry[index];
    if (!slot || slot > view_pose_cache.count) return NULL;
    entry = &view_pose_cache.entries[slot - 1];
#ifdef BZ_TESTS
    test_mdx_pose_lookup_candidates++;
#endif
    if (entry->entity_ptr == entity && entry->view_time == tr.viewDef.time &&
        entry->lerpfrac == tr.viewDef.lerpfrac &&
        !memcmp(&entry->entity_snapshot, entity, sizeof(*entity)) &&
        !memcmp(&entry->view_projection, &tr.viewDef.viewProjectionMatrix,
                sizeof(entry->view_projection)))
        return entry;
    return NULL;
}

/* Called before alpha-pass transform construction. This includes the model
 * selected for solid rendering, but excludes terrain-fitted replacements:
 * those are map-owned mutable resources and must be re-resolved. */
bool MDLX_ViewPoseCachedDraw(renderEntity_t const *entity, mdxModel_t const **model,
                             mat4_t *transform) {
    mdxViewPoseEntry_t const *entry = MDLX_ViewPoseFind(entity);
    if (!entry || !entity->model || entry->model != entity->model->mdx ||
        !model || !transform) return false;
    *model = entry->model;
    *transform = entry->transform;
    return true;
}

void MDLX_ViewPoseStore(renderEntity_t const *entity, mdxModel_t const *model,
                        mat4_t const *transform, uint32_t frame, uint32_t oldframe) {
    mdxViewPoseEntry_t *entry;
    uint32_t scene_index;
    if (tr.render_phase == RENDER_PHASE_SOLID && !view_pose_cache.active)
        MDLX_ViewPoseBegin(); /* isolated portrait/entity-camera view */
    scene_index = MDLX_SceneIndex(entity);
    if (!view_pose_cache.active || tr.render_phase != RENDER_PHASE_SOLID ||
        scene_index == UINT32_MAX || !entity->model || !model || !transform ||
        model != entity->model->mdx || model->num_nodes < 0 ||
        model->num_nodes > MDX_MAX_NODES ||
        view_pose_cache.count >= MDLX_VIEW_POSE_ENTRIES ||
        view_pose_cache.nodes + (uint32_t)model->num_nodes > MDLX_VIEW_POSE_NODES)
        return;
    entry = &view_pose_cache.entries[view_pose_cache.count++];
    /* Latest store wins, matching the former reverse scan if the same scene
     * entity is drawn more than once during the solid pass. */
    view_pose_cache.scene_epoch[scene_index] = view_pose_cache.epoch;
    view_pose_cache.scene_entry[scene_index] = (uint8_t)view_pose_cache.count;
    *entry = (mdxViewPoseEntry_t){
        .entity_ptr = entity, .entity_snapshot = *entity,
        .model = model, .transform = *transform,
        .view_projection = tr.viewDef.viewProjectionMatrix,
        .view_time = tr.viewDef.time, .frame = frame, .oldframe = oldframe,
        .global_time = entity_global_time, .lerpfrac = tr.viewDef.lerpfrac,
        .start = (uint16_t)view_pose_cache.nodes,
        .count = (uint16_t)model->num_nodes,
    };
    FOR_LOOP(i, model->num_nodes) {
        uint32_t const id = model->node_list[i]->node_id;
        mdxViewPoseNode_t *snapshot = &view_pose_cache.snapshots[view_pose_cache.nodes++];
        snapshot->node_id = (uint16_t)id;
        snapshot->matrix = node_matrices[id];
    }
}

bool MDLX_ViewPoseRestore(renderEntity_t const *entity, mdxModel_t const *model,
                          mat4_t const *transform, uint32_t frame, uint32_t oldframe) {
    mdxViewPoseEntry_t const *entry = MDLX_ViewPoseFind(entity);
    if (tr.render_phase != RENDER_PHASE_ALPHA || !entry || entry->model != model ||
        entry->frame != frame || entry->oldframe != oldframe ||
        entry->global_time != entity_global_time ||
        memcmp(&entry->transform, transform, sizeof(*transform)) ||
        entry->count != (uint32_t)model->num_nodes)
        return false;
    FOR_LOOP(i, entry->count) {
        mdxViewPoseNode_t const *snapshot = &view_pose_cache.snapshots[entry->start + i];
        if (!model->node_list[i] || model->node_list[i]->node_id != snapshot->node_id)
            return false;
    }
    FOR_LOOP(i, entry->count) {
        mdxViewPoseNode_t const *snapshot = &view_pose_cache.snapshots[entry->start + i];
        node_matrices[snapshot->node_id] = snapshot->matrix;
    }
    /* Other callers rely on a unique generation for the currently bound
     * global scratch pose, including attachments after a child bind. */
    bound_bone_pose.generation++;
    if (!bound_bone_pose.generation) bound_bone_pose.generation++;
    bound_bone_pose.model = model;
    bound_bone_pose.transform = *transform;
    bound_bone_pose.frame = frame;
    bound_bone_pose.oldframe = oldframe;
    return true;
}

/* MDX global sequences usually follow view time, but held construction must
 * keep per-entity global tracks (for example a Farm's globally animated saw)
 * at their current phase. Subtract accumulated paused time on resume so the
 * track continues from that phase instead of jumping forward. */
void MDLX_UpdateEntityAnimationPause(renderEntity_t const *entity) {
    uint32_t now = tr.viewDef.time ? tr.viewDef.time : SDL_GetTicks();
    if (entity && entity->number < MAX_GAME_ENTITIES) {
        mdxGlobalSequencePauseState_t *state = &global_sequence_pause[entity->number];
        bool const paused = (entity->flags & RF_MDX_ANIMATION_PAUSED) != 0;
        if (!state->valid || state->generation != entity->generation) {
            *state = (mdxGlobalSequencePauseState_t){ .generation = entity->generation,
                .last_time = now, .pause_start = now, .valid = true, .paused = paused };
        } else {
            if (now < state->last_time) {
                state->paused_total = 0;
                state->pause_start = now;
            }
            state->last_time = now;
            if (paused && !state->paused) {
                state->pause_start = now;
                state->paused = true;
            } else if (!paused && state->paused) {
                state->paused_total += now - state->pause_start;
                state->paused = false;
            }
        }
    }
}

void MDLX_PushEntityAnimationTime(renderEntity_t const *entity, mdxAnimationTimeScope_t *scope) {
    uint32_t now = tr.viewDef.time ? tr.viewDef.time : SDL_GetTicks();
    uint32_t effective = now;
    if (!scope) return;
    scope->previous_valid = entity_global_time_valid;
    scope->previous_time = entity_global_time;
    MDLX_UpdateEntityAnimationPause(entity);
    if (entity && entity->number < MAX_GAME_ENTITIES) {
        mdxGlobalSequencePauseState_t const *state = &global_sequence_pause[entity->number];
        effective = state->paused ? state->pause_start - state->paused_total : now - state->paused_total;
    }
    entity_global_time = effective;
    entity_global_time_valid = true;
    scope->previous_aim = MDLX_AimBegin(entity, now);
    scope->previous_speaker = MDLX_FaceBegin(entity);
}

void MDLX_PopEntityAnimationTime(mdxAnimationTimeScope_t const *scope) {
    if (!scope) return;
    entity_global_time = scope->previous_time;
    entity_global_time_valid = scope->previous_valid;
    MDLX_AimEnd(&scope->previous_aim);
    MDLX_FaceEnd(scope->previous_speaker);
}

/* During a world view many instances sample the same immutable MDX tracks.
 * Cache only their sequence-local search indexes, never evaluated values: the
 * current sample time (including a paused/global-sequence clock) is always
 * resolved normally. A new view invalidates every entry, so model reloads do
 * not leave persistent pointers behind. Standalone keytrack consumers remain
 * uncached. Direct-mapped collisions simply take the original search path. */
#define MDLX_KEY_SPAN_SLOTS 4096

typedef struct {
    uint32_t epoch;
    mdxKeyTrack_t const *track;
    uint32_t stride, count, start, end;
    uint32_t first_index, end_index, right_index;
    bool span_valid, right_valid;
} mdxKeySpanEntry_t;

static struct {
    uint32_t epoch;
    mdxKeySpanEntry_t slots[MDLX_KEY_SPAN_SLOTS];
} key_span_cache;

static void MDLX_KeySpanBegin(void) {
    if (++key_span_cache.epoch == 0) {
        memset(key_span_cache.slots, 0, sizeof(key_span_cache.slots));
        key_span_cache.epoch = 1;
    }
}

static mdxKeySpanEntry_t *MDLX_KeySpanSlot(mdxKeyTrack_t const *track, uint32_t stride,
                                           uint32_t count, uint32_t start, uint32_t end) {
    uintptr_t const addr = (uintptr_t)track;
    uint32_t const hash = (uint32_t)(addr >> 4) ^ (uint32_t)(addr >> 19) ^
                          start * 2654435761u ^ end * 2246822519u;
    mdxKeySpanEntry_t *slot;
    if (!view_pose_cache.active || !key_span_cache.epoch) return NULL;
    slot = &key_span_cache.slots[hash & (MDLX_KEY_SPAN_SLOTS - 1)];
    if (slot->epoch != key_span_cache.epoch || slot->track != track ||
        slot->stride != stride || slot->count != count ||
        slot->start != start || slot->end != end) {
        *slot = (mdxKeySpanEntry_t){
            .epoch = key_span_cache.epoch, .track = track, .stride = stride,
            .count = count, .start = start, .end = end,
        };
    }
    return slot;
}

#ifdef BZ_TESTS
static uint32_t test_mdx_keyframe_bound_searches;
static uint32_t test_mdx_keyframe_span_hits;
static uint32_t test_mdx_keyframe_bracket_hits;
static uint32_t test_mdx_keyframe_bracket_advances;
void MDLX_TestResetKeyframeSearchStats(void) {
    test_mdx_keyframe_bound_searches = 0;
    test_mdx_keyframe_span_hits = 0;
    test_mdx_keyframe_bracket_hits = 0;
    test_mdx_keyframe_bracket_advances = 0;
}
uint32_t MDLX_TestKeyframeBoundSearches(void) { return test_mdx_keyframe_bound_searches; }
uint32_t MDLX_TestKeyframeSpanHits(void) { return test_mdx_keyframe_span_hits; }
uint32_t MDLX_TestKeyframeBracketHits(void) { return test_mdx_keyframe_bracket_hits; }
uint32_t MDLX_TestKeyframeBracketAdvances(void) { return test_mdx_keyframe_bracket_advances; }
#endif

/* MDX key times are authored in ascending order. Restrict binary searches
 * to the current sequence's key span instead of searching the whole track. */
static uint32_t R_KeyFrameBound(mdxKeyTrack_t const *track, uint32_t stride, uint32_t time,
                                bool upper, uint32_t lo, uint32_t hi) {
#ifdef BZ_TESTS
    test_mdx_keyframe_bound_searches++;
#endif
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        int32_t keytime = R_KeyFrameAt(track, stride, mid)->time;
        if (keytime < (int32_t)time || (upper && keytime == (int32_t)time)) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Callers computing several tracks of the same pose already know which
 * authored sequence contains each sampled time. Keep the range and global
 * sequence logic here, but avoid repeating the sequence list walk for every
 * translation/rotation/scale track and for every bone. */
static void MDLX_GetModelKeytrackValueResolved(mdxModel_t const *model, mdxKeyTrack_t const *keytrack,
                                                uint32_t time, mdxSequence_t const *sequence,
                                                bool pose_sample, handle_t output) {
    uint32_t interval[2] = { 0, 0 };
    uint32_t stride;

    if (!model || !keytrack || !output || !keytrack->keyframeCount)
        return;
    stride = R_KeyFrameStride(keytrack->datatype, keytrack->linetype);
    if (keytrack->globalSeqId != (uint32_t)-1) {
        mdxKeyFrame_t *first_authored;

        if (keytrack->globalSeqId >= (uint32_t)model->num_globalSequences || !model->globalSequences)
            return;
        interval[0] = 0;
        interval[1] = model->globalSequences[keytrack->globalSeqId].value;

        /* Warsmash treats a global sequence whose first authored key lies
         * beyond the declared duration as a constant equal to that first key.
         * Stock DNC models use this odd contract for their light-node rotation:
         * a zero-duration global sequence points at a later quaternion key. */
        first_authored = R_KeyFrameAt(keytrack, stride, 0);
        if (first_authored->time >= 0 && (uint32_t)first_authored->time > interval[1]) {
            R_CopyKeyData(output, first_authored->data, keytrack->datatype);
            return;
        }

        /* Global sequences follow the render clock instead of entity->frame,
           which loops within the selected sequence. This preserves their full
           range while keeping fixed-time renderer captures deterministic. */
        {
            uint32_t gs_len = interval[1] + 1;
            uint32_t global_time = entity_global_time_valid ? entity_global_time :
                                   (tr.viewDef.time ? tr.viewDef.time : SDL_GetTicks());
            time = gs_len > 0 ? (global_time % gs_len) : 0;
        }
    } else {
        if (!sequence) return;
        interval[0] = sequence->interval[0];
        interval[1] = sequence->interval[1];
    }
    /* Constant tracks are common (bind poses and visibility). Their sole key
     * still belongs to a specific sequence; do not return it in a different
     * interval or skip the global-sequence validation above. */
    if (keytrack->keyframeCount == 1) {
        mdxKeyFrame_t const *key = R_KeyFrameAt(keytrack, stride, 0);
        int32_t const key_time = key->time;
        if (key_time >= (int32_t)interval[0] && key_time <= (int32_t)interval[1])
            R_CopyKeyData(output, key->data, keytrack->datatype);
        return;
    }

    /* The first/last authored keys frequently bracket an entire animation
     * interval. In that case no sequence-bound search is needed at all. MDX
     * key times are signed; some assets use negative lead-in keys. */
    uint32_t const count = keytrack->keyframeCount;
    mdxKeyFrame_t const *track_first = R_KeyFrameAt(keytrack, stride, 0);
    mdxKeyFrame_t const *track_last = R_KeyFrameAt(keytrack, stride, count - 1);
    /* A track can span many authored sequences. Cache the occupied key range
     * only for pose samples inside a live render view; non-pose callers and
     * tests that mutate tracks retain their fully stateless lookup. */
    mdxKeySpanEntry_t *cached = pose_sample ?
        MDLX_KeySpanSlot(keytrack, stride, count, interval[0], interval[1]) : NULL;
    uint32_t first_index, end_index;
    if (cached && cached->span_valid) {
        first_index = cached->first_index;
        end_index = cached->end_index;
#ifdef BZ_TESTS
        test_mdx_keyframe_span_hits++;
#endif
    } else {
        first_index = track_first->time >= (int32_t)interval[0] ? 0 :
            R_KeyFrameBound(keytrack, stride, interval[0], false, 0, count);
        end_index = track_last->time <= (int32_t)interval[1] ? count :
            R_KeyFrameBound(keytrack, stride, interval[1], true, first_index, count);
        if (cached) {
            cached->first_index = first_index;
            cached->end_index = end_index;
            cached->span_valid = true;
            cached->right_valid = false;
        }
    }
    if (first_index >= end_index)
        return;
    mdxKeyFrame_t *first = R_KeyFrameAt(keytrack, stride, first_index);
    mdxKeyFrame_t *last = R_KeyFrameAt(keytrack, stride, end_index - 1);
    if (time >= last->time) {
        /* The interval tail blends back to its first key; keys outside this sequence never participate. */
        uint32_t span = (interval[1] - last->time) + (first->time - interval[0]);
        if (first != last && span && time < interval[1]) {
            float t = (float)(time - last->time) / (float)span;
            R_EvalKeyFast(last->data, first->data, t, keytrack->datatype, keytrack->linetype, output);
        } else {
            R_CopyKeyData(output, last->data, keytrack->datatype);
        }
        return;
    }
    /* A time before the first in-sequence key clamps to that key. With two
     * keys the right bracket is known without searching. Larger tracks search
     * only the sequence's occupied subrange. */
    if ((int32_t)time <= first->time) {
        R_CopyKeyData(output, first->data, keytrack->datatype);
        return;
    }
    uint32_t right_index;
    bool bracket_resolved = false;
    if (end_index - first_index == 2) {
        right_index = first_index + 1;
        bracket_resolved = true;
    } else if (cached && cached->right_valid &&
               cached->right_index > first_index && cached->right_index < end_index &&
               R_KeyFrameAt(keytrack, stride, cached->right_index - 1)->time < (int32_t)time &&
               R_KeyFrameAt(keytrack, stride, cached->right_index)->time >= (int32_t)time) {
        /* Exact lower_bound semantics, including duplicate authored times. */
        right_index = cached->right_index;
        bracket_resolved = true;
#ifdef BZ_TESTS
        test_mdx_keyframe_bracket_hits++;
#endif
    } else if (cached && cached->right_valid &&
               cached->right_index > first_index && cached->right_index < end_index &&
               R_KeyFrameAt(keytrack, stride, cached->right_index)->time < (int32_t)time) {
        /* Forward animation usually advances by one key at a time. Probe a
         * few successors from the previous lower_bound before paying for a
         * full binary search. Large jumps remain bounded by this small cap. */
        uint32_t probe = cached->right_index;
        FOR_LOOP(step, 4) {
            if (probe >= end_index ||
                R_KeyFrameAt(keytrack, stride, probe)->time >= (int32_t)time)
                break;
            probe++;
        }
        if (probe < end_index &&
            R_KeyFrameAt(keytrack, stride, probe)->time >= (int32_t)time) {
            right_index = probe;
            cached->right_index = probe;
            bracket_resolved = true;
#ifdef BZ_TESTS
            test_mdx_keyframe_bracket_advances++;
#endif
        }
    }
    if (!bracket_resolved) {
        right_index = R_KeyFrameBound(keytrack, stride, time, false, first_index + 1, end_index);
        if (cached) {
            cached->right_index = right_index;
            cached->right_valid = true;
        }
    }
    mdxKeyFrame_t *right = R_KeyFrameAt(keytrack, stride, right_index);
    if (right->time == (int32_t)time) {
        R_CopyKeyData(output, right->data, keytrack->datatype);
    } else {
        mdxKeyFrame_t *left = R_KeyFrameAt(keytrack, stride, right_index - 1);
        if (right->time == left->time) {
            R_CopyKeyData(output, left->data, keytrack->datatype);
        } else {
            float const t = (float)(time - left->time) / (float)(right->time - left->time);
            R_EvalKeyFast(left->data, right->data, t, keytrack->datatype, keytrack->linetype, output);
        }
    }
}

/* General consumers remain stateless and reselect their sequence every call.
 * The pose-only shortcut below never changes this public API's semantics. */
void MDLX_GetModelKeytrackValue(mdxModel_t const *model, mdxKeyTrack_t const *keytrack,
                                uint32_t time, handle_t output) {
    mdxSequence_t const *sequence = NULL;
    if (!model || !keytrack || !output || !keytrack->keyframeCount) return;
    if (keytrack->globalSeqId == UINT32_MAX) sequence = R_FindSequenceAtTime(model, time);
    MDLX_GetModelKeytrackValueResolved(model, keytrack, time, sequence, false, output);
}

/* Render-view geoset/layer tracks reuse the per-view key-span cache when a view is active;
 * outside an active view it behaves identically to MDLX_GetModelKeytrackValue. */
void MDLX_GetViewKeytrackValue(mdxModel_t const *model, mdxKeyTrack_t const *keytrack,
                               uint32_t time, handle_t output) {
    mdxSequence_t const *sequence = NULL;
    if (!model || !keytrack || !output || !keytrack->keyframeCount) return;
    if (keytrack->globalSeqId == UINT32_MAX) sequence = R_FindSequenceAtTime(model, time);
    MDLX_GetModelKeytrackValueResolved(model, keytrack, time, sequence, view_pose_cache.active, output);
}

/* This cache is a stack local owned by one MDLX_BindBoneMatrices invocation.
 * It holds exactly the two sampled sequence identities for that pose, never
 * storing key pointers or data across binds, reloads or frame transitions.
 * Resolve lazily: a model with only global-sequence tracks needs no search. */
typedef struct {
    mdxSequence_t const *sequence[2];
    bool resolved[2];
} mdxPoseSequencePair_t;

#ifdef BZ_TESTS
static uint32_t test_mdx_pose_track_samples;
void MDLX_TestResetPoseTrackSamples(void) { test_mdx_pose_track_samples = 0; }
uint32_t MDLX_TestPoseTrackSamples(void) { return test_mdx_pose_track_samples; }
#endif

/* Global tracks ignore frame0/frame1 entirely and sample the global clock.
 * When that clock is a fixed render timestamp or an entity pause-scope
 * timestamp, the two ends of a blended pose necessarily have the same value.
 * Preserve two independent reads when MDLX falls back to live SDL ticks:
 * that clock can advance between the two calls. */
static bool MDLX_PoseTrackUsesStableGlobalClock(mdxKeyTrack_t const *track) {
    return track && track->globalSeqId != UINT32_MAX &&
           (entity_global_time_valid || tr.viewDef.time != 0);
}

static void MDLX_GetPoseKeytrackValue(mdxModel_t const *model, mdxKeyTrack_t const *track,
                                      uint32_t time, uint32_t sample, mdxPoseSequencePair_t *pair,
                                      handle_t output) {
    mdxSequence_t const *sequence = NULL;
    if (!track || !track->keyframeCount) return;
#ifdef BZ_TESTS
    test_mdx_pose_track_samples++;
#endif
    if (track->globalSeqId == UINT32_MAX) {
        if (!pair->resolved[sample]) {
            pair->sequence[sample] = R_FindSequenceAtTime(model, time);
            pair->resolved[sample] = true;
        }
        sequence = pair->sequence[sample];
    }
    MDLX_GetModelKeytrackValueResolved(model, track, time, sequence, true, output);
}

/* Warcraft animated MDX color tracks use BGR component semantics in the file.
 * Convert the float vector to renderer RGB after interpolation. This is not a
 * texture byte-order conversion, so it is identical on GL, GLES, and hosts with
 * or without native BGRA texture-upload support. */
void MDLX_GetAnimatedColorTrackValue(mdxModel_t const *model,
                                     mdxKeyTrack_t const *keytrack,
                                     uint32_t time,
                                     vec3_t *output)
{
    float red;

    if (!model || !keytrack || !output) return;
    MDLX_GetModelKeytrackValue(model, keytrack, time, output);
    red = output->x;
    output->x = output->z;
    output->z = red;
}

/* Static GEOA colors are already RGB. Warsmash swaps them into its BGR shader input, then swaps back in
 * MdxShaders; copying only its first swap here turned the Orc campaign's orange sky blue. */
void MDLX_GetGeosetAnimationStaticColor(mdxGeosetAnim_t const *geosetAnim, vec3_t *output) {
    if (!geosetAnim || !output) return;
    *output = geosetAnim->staticColor;
}

static void R_CalculateNodeMatrix(mdxModel_t const *model, mdxNode_t *node, uint32_t frame1,
                                   uint32_t frame0, mdxPoseSequencePair_t *sequences, mat4_t *matrix) {
    vec3_t vTranslation = { 0, 0, 0 };
    quaternion_t vRotation = { 0, 0, 0, 1 };
    vec3_t vScale = { 1, 1, 1 };
    vec3_t zero_pivot = { 0, 0, 0 };
    vec3_t const *pivot = &zero_pivot;
    /* Helpers, attachments and some bone nodes have no animated TRS. Their
     * local transform is identity regardless of pivot, time or blend factor;
     * parent inheritance and billboarding remain in R_GetNodeGlobalMatrix. */
    if (!node->translation && !node->rotation && !node->scale) {
        Matrix4_identity(matrix);
        return;
    }
    if (node->node_id < (uint32_t)model->num_pivots) {
        pivot = (vec3_t const *)&model->pivots[node->node_id];
    }
    if (frame0 != frame1) {
        if (node->translation) {
            vec3_t t0 = vTranslation, t1 = vTranslation;
            if (MDLX_PoseTrackUsesStableGlobalClock(node->translation)) {
                MDLX_GetPoseKeytrackValue(model, node->translation, frame1, 1, sequences, &t1);
                /* Preserve the original arithmetic, including floating-point
                 * rounding, while eliding the duplicate track evaluation. */
                vTranslation = Vector3_lerp(&t1, &t1, tr.viewDef.lerpfrac);
            } else {
                MDLX_GetPoseKeytrackValue(model, node->translation, frame0, 0, sequences, &t0);
                MDLX_GetPoseKeytrackValue(model, node->translation, frame1, 1, sequences, &t1);
                vTranslation = Vector3_lerp(&t0, &t1, tr.viewDef.lerpfrac);
            }
        }
        if (node->rotation) {
            quaternion_t r0 = vRotation, r1 = vRotation;
            if (MDLX_PoseTrackUsesStableGlobalClock(node->rotation)) {
                MDLX_GetPoseKeytrackValue(model, node->rotation, frame1, 1, sequences, &r1);
                /* Authored quaternions need not be perfectly unit-length:
                 * slerp(q,q,t) is not always bitwise equal to q. */
                vRotation = Quaternion_slerp(&r1, &r1, tr.viewDef.lerpfrac);
            } else {
                MDLX_GetPoseKeytrackValue(model, node->rotation, frame0, 0, sequences, &r0);
                MDLX_GetPoseKeytrackValue(model, node->rotation, frame1, 1, sequences, &r1);
                vRotation = Quaternion_slerp(&r0, &r1, tr.viewDef.lerpfrac);
            }
        }
        if (node->scale) {
            vec3_t s0 = vScale, s1 = vScale;
            if (MDLX_PoseTrackUsesStableGlobalClock(node->scale)) {
                MDLX_GetPoseKeytrackValue(model, node->scale, frame1, 1, sequences, &s1);
                vScale = Vector3_lerp(&s1, &s1, tr.viewDef.lerpfrac);
            } else {
                MDLX_GetPoseKeytrackValue(model, node->scale, frame0, 0, sequences, &s0);
                MDLX_GetPoseKeytrackValue(model, node->scale, frame1, 1, sequences, &s1);
                vScale = Vector3_lerp(&s0, &s1, tr.viewDef.lerpfrac);
            }
        }
    } else {
        if (node->translation) {
            MDLX_GetPoseKeytrackValue(model, node->translation, frame1, 1, sequences, &vTranslation);
        }
        if (node->rotation) {
            MDLX_GetPoseKeytrackValue(model, node->rotation, frame1, 1, sequences, &vRotation);
        }
        if (node->scale) {
            MDLX_GetPoseKeytrackValue(model, node->scale, frame1, 1, sequences, &vScale);
        }
    }
    if (node->translation && !node->rotation && !node->scale) {
        Matrix4_from_translation(matrix, &vTranslation);
    } else if (!node->translation && node->rotation && !node->scale) {
        Matrix4_from_rotation_origin(matrix,  &vRotation, pivot);
    } else {
        Matrix4_from_rotation_translation_scale_origin(matrix, &vRotation, &vTranslation, &vScale, pivot);
    }
}

/* From world space to the camera's front (towards it), right and up, one per row. The projection's rows hold them even for
 * authored cameras and camera roll. The game's picture has its centre above the middle of the screen: that leans the row of
 * the screen's height by 4.3 degrees, and bones turned by it did not face the camera squarely as in 1.29.2 (#3145). So a
 * perspective's front comes from the row of depth, which points straight into the picture. A flat picture has none there.
 * MDX billboard quads lie in YZ, with their normal along +X. Cached for the current viewProjectionMatrix so crowds of
 * billboarded nodes skip repeated normalizes. */
static mat4_t const *MDLX_CameraBasis(void) {
    static mat4_t cached_vp;
    static mat4_t basis;
    static bool valid;
    mat4_t const *vp = &tr.viewDef.viewProjectionMatrix;
    if (!valid || memcmp(&cached_vp, vp, sizeof(*vp))) {
        vec3_t right = {vp->v[0], vp->v[4], vp->v[8]};
        vec3_t up = {vp->v[1], vp->v[5], vp->v[9]};
        vec3_t front = {-vp->v[3], -vp->v[7], -vp->v[11]};
        if (Vector3_len(&front) < 0.001f) front = Vector3_cross(&right, &up);
        Vector3_normalize(&front);
        right = Vector3_mad(&right, -Vector3_dot(&right, &front), &front);
        Vector3_normalize(&right);
        up = Vector3_cross(&front, &right);
        Matrix4_identity(&basis);
        FOR_LOOP(i, 3) {
            basis.m[i][0] = ((float *)&front)[i];
            basis.m[i][1] = ((float *)&right)[i];
            basis.m[i][2] = ((float *)&up)[i];
        }
        cached_vp = *vp;
        valid = true;
    }
    return &basis;
}

/* Turns a bone to the camera about one axis only, as arrows, light streaks and flags do. Measured in 1.29.2 (#3145): X and
 * Y stay where the turns of the bone, its parents and the model put them, while Z always points up in the world. The bone's
 * +X then faces the camera's direction, wherever on the screen it is. With X locked +Y faces it and the bone is mirrored. */
static void MDLX_TurnAboutAxis(mdxModel_t const *model, mat4_t const *model_matrix, mdxNode_t const *node, mat4_t *global) {
    uint32_t const lock = node->flags & MDLXNODE_BillboardedLockX ? 0 : node->flags & MDLXNODE_BillboardedLockY ? 1 : 2;
    uint32_t const facing = lock ? 0 : 1, side = 3 - lock - facing;
    mat4_t const *camera = MDLX_CameraBasis();
    vec3_t const front = {camera->m[0][0], camera->m[1][0], camera->m[2][0]};
    vec3_t const up = {camera->m[0][2], camera->m[1][2], camera->m[2][2]};
    vec3_t pivot = {0, 0, 0}, axes[3], size;
    mat4_t world, inverse, turned;
    if (node->node_id < (uint32_t)model->num_pivots) pivot = *(vec3_t const *)&model->pivots[node->node_id];
    vec3_t const place = Matrix4_multiply_vector3(global, &pivot);

    Matrix4_multiply_affine(model_matrix, global, &world);
    FOR_LOOP(i, 3) ((float *)&size)[i] = Vector3_len((vec3_t const *)world.m[i]);
    if (size.x <= 0 || size.y <= 0 || size.z <= 0) return; /* shrunk to nothing: no direction to keep and nothing to see */
    axes[lock] = lock == 2 ? (vec3_t){0, 0, 1} : *(vec3_t const *)world.m[lock];
    Vector3_normalize(&axes[lock]);
    float const along = Vector3_dot(&front, &axes[lock]);
    axes[facing] = Vector3_mad(&front, -along, &axes[lock]);
    /* Seen along the axis itself, as Z from a camera that looks straight down, the direction is lost in the noise of the view
     * matrix: the bone turned around at random. The bottom of the picture is where it comes from on the way there. */
    if (Vector3_len(&axes[facing]) < 0.01f) axes[facing] = Vector3_scale(&up, -along);
    Vector3_normalize(&axes[facing]);
    axes[side] = lock == 2 ? Vector3_cross(&axes[lock], &axes[facing]) : Vector3_cross(&axes[facing], &axes[lock]);

    Matrix4_identity(&world);
    FOR_LOOP(i, 3) *(vec3_t *)world.m[i] = Vector3_scale(&axes[i], ((float *)&size)[i]);
    inverse = *model_matrix;
    *(vec3_t *)inverse.m[3] = (vec3_t){0, 0, 0};
    Matrix4_inverse(&inverse, &turned);
    Matrix4_multiply_affine(&turned, &world, global);
    vec3_t const moved = Matrix4_multiply_vector3(global, &pivot);
    *(vec3_t *)global->m[3] = Vector3_sub(&place, &moved);
}

mat4_t const *R_GetNodeGlobalMatrix(mdxModel_t const *model, mat4_t const *model_matrix, mdxNode_t const *node) {
    if (!node || node->node_id >= MDX_MAX_NODES) {
        return NULL;
    }
    mat4_t *global_matrix = node_matrices + node->node_id;
    mat4_t *local_matrix = local_matrices+node->node_id;
    if (global_matrix->v[15] == 0) {
        if (node->parent_id != -1 && node->parent_id < MDX_MAX_NODES && model->nodes[node->parent_id]) {
            mat4_t const *parent_matrix = R_GetNodeGlobalMatrix(model, model_matrix, model->nodes[node->parent_id]);
            if (!parent_matrix) {
                return NULL;
            }
            /* An unanimated node has the identity local TRS, so it inherits
             * its parent's already-computed transform directly. Animated
             * TRS and all billboard matrices are affine; avoid the general
             * homogeneous 4x4 multiply on this hot bone-hierarchy path. */
            if (!node->translation && !node->rotation && !node->scale && !MDLX_FaceActive(model))
                *global_matrix = *parent_matrix;
            else
                Matrix4_multiply_affine(parent_matrix, local_matrix, global_matrix);
        } else {
            *global_matrix = *local_matrix;
        }
        if (model->aim_node && node->node_id == model->aim_node->node_id)
            MDLX_AimNode(model, model_matrix, node, global_matrix);
        if (node->flags & MDLXNODE_Billboarded) {
            mat4_t tmp1, tmp2;
            vec3_t pivot = { 0, 0, 0 };
            if (node->node_id < (uint32_t)model->num_pivots) {
                pivot = *(vec3_t const *)(&model->pivots[node->node_id]);
            }
            vec3_t tmppvt = Matrix4_multiply_vector3(global_matrix, &pivot);
            if (node->parent_id != -1 && node->parent_id < MDX_MAX_NODES && model->nodes[node->parent_id]) {
                mat4_t const *parent_matrix = R_GetNodeGlobalMatrix(model, model_matrix, model->nodes[node->parent_id]);
                if (!parent_matrix) {
                    return NULL;
                }
                /* Parent animation may include breathing scale. Extract rotation from unit axes;
                 * scaled columns skewed billboard cancellation even with the correct camera. */
                mat4_t rotation = *parent_matrix;
                FOR_LOOP(i, 3) Vector3_normalize((vec3_t *)rotation.m[i]);
                quaternion_t tmprot = Quaternion_fromMatrix(&rotation);
                tmprot = Quaternion_unm(&tmprot);
                Matrix4_from_rotation_origin(&tmp1, &tmprot, &tmppvt);
                Matrix4_multiply_affine(&tmp1, global_matrix, &tmp2);
                *global_matrix = tmp2;
            }

            Matrix4_multiply(MDLX_CameraBasis(), model_matrix, &tmp2);
            FOR_LOOP(i, 3) Vector3_normalize((vec3_t *)tmp2.m[i]);

            quaternion_t viewrot = Quaternion_fromMatrix(&tmp2);
            viewrot = Quaternion_unm(&viewrot);
            Matrix4_from_rotation_origin(&tmp1, &viewrot, &tmppvt);
            Matrix4_multiply_affine(&tmp1, global_matrix, &tmp2);
            *global_matrix = tmp2;
        } else if (node->flags & MDLXNODE_BillboardedLocked) {
            MDLX_TurnAboutAxis(model, model_matrix, node, global_matrix);
        }
    }
    return global_matrix;
}

void AddSkin(vec3_t *pos, mat4_t const *mat, vec3_t const *org, float weight) {
    if (weight == 0) return;
    vec3_t val = Matrix4_multiply_vector3(mat, org);
    val = Vector3_scale(&val, weight);
    *pos = Vector3_add(pos, &val);
}

/* Cross-frame cache of evaluated (T, R, S) endpoints per (model, frame) for nodes without global sequences.
 * Server snapshots tick at 10 Hz while rendering runs at 300-1200 FPS, so the two snapshot frame endpoints
 * (frame0, frame1) stay identical for 30-120 consecutive frames; caching them eliminates repeated keytrack
 * searches and inner slerps across every frame of a tick. Invalidated when a model is released or rebuilt. */
#define MDLX_TRS_CACHE_SLOTS 2048u // slots; open-addressed (model, frame) TRS table (power of two)
#define MDLX_TRS_CACHE_PROBES 4u // slots; linear probe length before evicting the oldest probe
#define MDLX_TRS_CACHE_NODES (64u * 1024u) // nodes; ~2.5 MB slab for ~2,000 animated model frames

typedef struct {
    vec3_t t;
    quaternion_t r;
    vec3_t s;
} mdxNodeTrs_t;

typedef struct {
    mdxModel_t const *model;
    uint32_t frame, start, last_used;
    uint16_t count;
} mdxTrsCacheEntry_t;

static struct {
    mdxTrsCacheEntry_t slots[MDLX_TRS_CACHE_SLOTS];
    mdxNodeTrs_t *nodes;
    uint32_t used, clock, resets;
} trs_cache;

void MDLX_ForgetTrsModel(mdxModel_t const *model) {
    if (!model || !trs_cache.nodes) return;
    FOR_LOOP(i, MDLX_TRS_CACHE_SLOTS) {
        if (trs_cache.slots[i].model == model) trs_cache.slots[i].model = NULL;
    }
}

static mdxNodeTrs_t const *MDLX_GetFrameTrs(mdxModel_t const *model, uint32_t frame) {
    uint32_t const count = model->num_trs_nodes;
    if (!count || count > MDLX_TRS_CACHE_NODES) return NULL;
    uintptr_t const addr = (uintptr_t)model;
    uint32_t hash = (uint32_t)(addr >> 4) ^ (uint32_t)(addr >> 19) ^ (frame * 2654435761u);
    hash ^= hash >> 15;
    uint32_t const base = (hash * 2246822519u) >> 21; /* top 11 bits: MDLX_TRS_CACHE_SLOTS */
    mdxTrsCacheEntry_t *victim = NULL;
    FOR_LOOP(probe, MDLX_TRS_CACHE_PROBES) {
        mdxTrsCacheEntry_t *slot = &trs_cache.slots[(base + probe) & (MDLX_TRS_CACHE_SLOTS - 1u)];
        if (slot->model == model && slot->frame == frame && slot->count == count) {
            slot->last_used = ++trs_cache.clock;
            return trs_cache.nodes + slot->start;
        }
        if (!slot->model) { victim = slot; break; }
        if (!victim || slot->last_used < victim->last_used) victim = slot;
    }
    if (!trs_cache.nodes) {
        trs_cache.nodes = ri.MemAlloc((long)(MDLX_TRS_CACHE_NODES * sizeof(*trs_cache.nodes)));
        if (!trs_cache.nodes) return NULL;
    }
    if (count > MDLX_TRS_CACHE_NODES - trs_cache.used) {
        memset(trs_cache.slots, 0, sizeof(trs_cache.slots));
        trs_cache.used = 0;
        trs_cache.resets++;
        victim = &trs_cache.slots[base & (MDLX_TRS_CACHE_SLOTS - 1u)];
    }
    uint32_t const start = trs_cache.used;
    mdxNodeTrs_t *out = trs_cache.nodes + start;
    mdxSequence_t const *seq = R_FindSequenceAtTime(model, frame);
    FOR_LOOP(k, count) {
        mdxNode_t const *node = model->node_list[model->trs_node_list[k]];
        out[k].t = (vec3_t){ 0, 0, 0 };
        out[k].r = (quaternion_t){ 0, 0, 0, 1 };
        out[k].s = (vec3_t){ 1, 1, 1 };
        if (node->translation) MDLX_GetModelKeytrackValueResolved(model, node->translation, frame, seq, true, &out[k].t);
        if (node->rotation) MDLX_GetModelKeytrackValueResolved(model, node->rotation, frame, seq, true, &out[k].r);
        if (node->scale) MDLX_GetModelKeytrackValueResolved(model, node->scale, frame, seq, true, &out[k].s);
    }
    trs_cache.used += count;
    *victim = (mdxTrsCacheEntry_t){
        .model = model, .frame = frame, .start = start, .last_used = ++trs_cache.clock, .count = (uint16_t)count,
    };
    return out;
}

static inline void R_BuildNodeLocalMatrix(mdxModel_t const *model, mdxNode_t const *node,
                                          vec3_t const *vTranslation, quaternion_t const *vRotation,
                                          vec3_t const *vScale, mat4_t *matrix) {
    vec3_t const zero_pivot = { 0, 0, 0 };
    vec3_t const *pivot = node->node_id < (uint32_t)model->num_pivots ?
        (vec3_t const *)&model->pivots[node->node_id] : &zero_pivot;
    if (node->translation && !node->rotation && !node->scale) {
        Matrix4_from_translation(matrix, vTranslation);
    } else if (!node->translation && node->rotation && !node->scale) {
        Matrix4_from_rotation_origin(matrix, vRotation, pivot);
    } else {
        Matrix4_from_rotation_translation_scale_origin(matrix, vRotation, vTranslation, vScale, pivot);
    }
}

static void MDLX_BindBoneMatricesEx(mdxModel_t const *model, mat4_t const *model_matrix,
                                    uint32_t frame1, uint32_t frame0, bool use_local_cache) {
    mdxPoseSequencePair_t sequences = { 0 };
    mdxLocalPoseEntry_t *cached_pose = NULL;
    uint32_t pose_slot = 0, lerp_bits = 0;
    bool const can_cache_pose = use_local_cache && local_pose_cache.enabled && entity_global_time_valid;
    if (can_cache_pose) {
        memcpy(&lerp_bits, &tr.viewDef.lerpfrac, sizeof(lerp_bits));
        local_pose_cache.lookups++;
        cached_pose = MDLX_LocalPoseFind(model, frame1, frame0, entity_global_time,
                                         lerp_bits, &pose_slot);
        if (cached_pose) {
            local_pose_cache.hits++;
#ifdef BZ_TESTS
            test_local_pose_cache_hits++;
#endif
        }
    }
    /* Only the nodes this model actually has need their global matrices
     * recomputed.  The old path memset the full 64KB node_matrices array and
     * scanned all MDX_MAX_NODES slots twice; models have tens of nodes, so the
     * compact node_list built at load time is orders of magnitude smaller. */
    if (cached_pose) {
        MDLX_LocalPoseRestore(model, cached_pose);
    } else if (model->flags_baked && view_pose_cache.active && model->num_trs_nodes > 0) {
        mdxNodeTrs_t const *trs1 = MDLX_GetFrameTrs(model, frame1);
        uint32_t const resets_before = trs_cache.resets;
        mdxNodeTrs_t const *trs0 = (frame0 != frame1 && trs1) ? MDLX_GetFrameTrs(model, frame0) : trs1;
        if (trs0 && trs_cache.resets != resets_before) trs1 = MDLX_GetFrameTrs(model, frame1);
        if (trs1 && trs0) {
            float const frac = tr.viewDef.lerpfrac;
            uint32_t tk = 0;
            FOR_LOOP(i, model->num_nodes) {
                mdxNode_t *node = model->node_list[i];
                if (node->flags & MDLXNODE_CachedTrs) {
                    mdxNodeTrs_t const *a = &trs0[tk], *b = &trs1[tk];
                    tk++;
                    if (frame0 == frame1) {
                        R_BuildNodeLocalMatrix(model, node, &b->t, &b->r, &b->s, &local_matrices[node->node_id]);
                    } else {
                        vec3_t t = b->t;
                        quaternion_t r = b->r;
                        vec3_t s = b->s;
                        if (node->translation && (a->t.x != b->t.x || a->t.y != b->t.y || a->t.z != b->t.z))
                            t = (vec3_t){ a->t.x + (b->t.x - a->t.x) * frac,
                                          a->t.y + (b->t.y - a->t.y) * frac,
                                          a->t.z + (b->t.z - a->t.z) * frac };
                        if (node->rotation && (a->r.x != b->r.x || a->r.y != b->r.y ||
                                               a->r.z != b->r.z || a->r.w != b->r.w))
                            r = Quaternion_slerp(&a->r, &b->r, frac);
                        if (node->scale && (a->s.x != b->s.x || a->s.y != b->s.y || a->s.z != b->s.z))
                            s = (vec3_t){ a->s.x + (b->s.x - a->s.x) * frac,
                                          a->s.y + (b->s.y - a->s.y) * frac,
                                          a->s.z + (b->s.z - a->s.z) * frac };
                        R_BuildNodeLocalMatrix(model, node, &t, &r, &s, &local_matrices[node->node_id]);
                    }
                } else if (!node->translation && !node->rotation && !node->scale) {
                    Matrix4_identity(&local_matrices[node->node_id]);
                } else {
                    R_CalculateNodeMatrix(model, node, frame1, frame0, &sequences, &local_matrices[node->node_id]);
                }
            }
        } else {
            FOR_LOOP(i, model->num_nodes) {
                mdxNode_t *node = model->node_list[i];
                R_CalculateNodeMatrix(model, node, frame1, frame0, &sequences, &local_matrices[node->node_id]);
            }
        }
    } else {
        FOR_LOOP(i, model->num_nodes) {
            mdxNode_t *node = model->node_list[i];
            R_CalculateNodeMatrix(model, node, frame1, frame0, &sequences, &local_matrices[node->node_id]);
        }
    }
    FOR_LOOP(i, model->num_nodes)
        node_matrices[model->node_list[i]->node_id].v[15] = 0.0f; /* reset computed flag */
    if (can_cache_pose && !cached_pose)
        MDLX_LocalPoseStore(model, frame1, frame0, entity_global_time, lerp_bits, pose_slot);
    MDLX_PoseFace(model, local_matrices);
    FOR_LOOP(i, model->num_nodes)
        R_GetNodeGlobalMatrix(model, model_matrix, model->node_list[i]);
    bound_bone_pose.generation++;
    /* Generation zero is reserved for an untrusted caller. */
    if (!bound_bone_pose.generation) bound_bone_pose.generation++;
    bound_bone_pose.model = model;
    bound_bone_pose.transform = *model_matrix;
    bound_bone_pose.frame = frame1;
    bound_bone_pose.oldframe = frame0;
}

void MDLX_BindBoneMatrices(mdxModel_t const *model, mat4_t const *model_matrix, uint32_t frame1, uint32_t frame0) {
    MDLX_BindBoneMatricesEx(model, model_matrix, frame1, frame0, true);
}

void MDLX_EnsurePoseSampleRestored(void) {
    if (!deferred_pose_sample.sample) return;
    mdxPoseSample_t const *sample = deferred_pose_sample.sample;
    deferred_pose_sample.sample = NULL;
    mdxModel_t const *model = deferred_pose_sample.pose.model;
    mat4_t const *snapshot = pose_samples.matrices + sample->start;
    FOR_LOOP(i, model->num_nodes)
        node_matrices[model->node_list[i]->node_id] = snapshot[i];
    if (!++bound_bone_pose.generation) bound_bone_pose.generation++;
    bound_bone_pose.model = model;
    bound_bone_pose.transform = deferred_pose_sample.transform;
    bound_bone_pose.frame = deferred_pose_sample.pose.frame;
    bound_bone_pose.oldframe = deferred_pose_sample.pose.oldframe;
}

/* World matrices of a few nodes, for an event or attachment position: evaluate those nodes and their
 * ancestors only, not the whole skeleton (footsteps of a thousand walking units would otherwise rebuild a
 * thousand skeletons a second, on screen or not). The matrices equal a full bind's for these nodes; every
 * other node_matrices entry is stale afterwards, so the full pose generation is spent. */
void MDLX_BindNodeChains(mdxPose_t const *pose, mdxNode_t const *const *nodes, uint32_t count) {
    static uint32_t stamp[MDX_MAX_NODES], epoch;
    mdxModel_t const *model = pose->model;
    mdxPoseSequencePair_t sequences = { 0 };
    if (++epoch == 0) {
        memset(stamp, 0, sizeof(stamp));
        epoch = 1;
    }
    FOR_LOOP(i, count) {
        mdxNode_t const *node = nodes[i];
        while (node && node->node_id < MDX_MAX_NODES && stamp[node->node_id] != epoch) {
            stamp[node->node_id] = epoch;
            R_CalculateNodeMatrix(model, (mdxNode_t *)node, pose->frame, pose->oldframe, &sequences,
                                  &local_matrices[node->node_id]);
            node_matrices[node->node_id].v[15] = 0.0f; /* reset computed flag */
            node = node->parent_id < MDX_MAX_NODES ? model->nodes[node->parent_id] : NULL;
        }
    }
    FOR_LOOP(i, count)
        R_GetNodeGlobalMatrix(model, pose->transform, nodes[i]);
    if (!++bound_bone_pose.generation) bound_bone_pose.generation++;
    bound_bone_pose.model = NULL; /* partial: never reusable as a model's full pose */
    deferred_pose_sample.sample = NULL;
}

static void MDLX_MarkBoundPose(mdxPose_t const *pose) {
    deferred_pose_sample.sample = NULL;
    if (!++bound_bone_pose.generation) bound_bone_pose.generation++;
    bound_bone_pose.model = pose->model;
    bound_bone_pose.transform = *pose->transform;
    bound_bone_pose.frame = pose->frame;
    bound_bone_pose.oldframe = pose->oldframe;
}

static void MDLX_RestorePoseSample(mdxPose_t const *pose, mdxPoseSample_t const *sample, bool view_nodes) {
    mdxModel_t const *model = pose->model;
    mat4_t const *snapshot = pose_samples.matrices + sample->start;
    uint32_t locals = (uint32_t)model->num_nodes;
    FOR_LOOP(i, model->num_nodes)
        node_matrices[model->node_list[i]->node_id] = snapshot[i];
    if (view_nodes) {
        if (model->flags_baked) {
            FOR_LOOP(vi, model->num_view_nodes) {
                mdxNode_t const *node = model->node_list[model->view_node_list[vi]];
                local_matrices[node->node_id] = snapshot[locals++];
                node_matrices[node->node_id].v[15] = 0.0f; /* recompute with this transform */
            }
            FOR_LOOP(vi, model->num_view_nodes)
                R_GetNodeGlobalMatrix(model, pose->transform, model->node_list[model->view_node_list[vi]]);
        } else {
            FOR_LOOP(i, model->num_nodes) {
                mdxNode_t const *node = model->node_list[i];
                if (!(node->flags & MDLXNODE_ViewDependent)) continue;
                local_matrices[node->node_id] = snapshot[locals++];
                node_matrices[node->node_id].v[15] = 0.0f; /* recompute with this transform */
            }
            FOR_LOOP(i, model->num_nodes)
                if (model->node_list[i]->flags & MDLXNODE_ViewDependent)
                    R_GetNodeGlobalMatrix(model, pose->transform, model->node_list[i]);
        }
    }
    MDLX_MarkBoundPose(pose);
}

/* Bind an instanced entity's pose through the sample table. MDLX_SAMPLE_SHARED: *palette is a palette
 * another instance of the sample already wrote, and node_matrices holds this pose only if the model has
 * particle emitters (they read it). MDLX_SAMPLE_BOUND: node_matrices is this instance's full pose; the
 * caller writes a palette and, after a miss, hands its location to MDLX_SetPoseSamplePalette. */
mdxSampleBind_t MDLX_BindPoseSample(mdxPose_t const *pose, uint32_t *palette) {
    mdxModel_t const *model = pose->model;
    uint32_t slot, need;
    mdxPoseSample_t *sample = NULL, *empty = NULL;
    pose_samples.last = NULL;
    deferred_pose_sample.sample = NULL;
    if (!view_pose_cache.active || !entity_global_time_valid || !tr.viewDef.time || model->num_nodes <= 0 ||
        MDLX_AimActive(model) || MDLX_FaceActive(model)) {
        MDLX_BindBoneMatrices(model, pose->transform, pose->frame, pose->oldframe);
        return MDLX_SAMPLE_BOUND;
    }
    {
        uintptr_t const addr = (uintptr_t)model;
        uint32_t hash = (uint32_t)(addr >> 4) ^ (uint32_t)(addr >> 19);
        hash ^= pose->frame * 2654435761u;
        hash ^= pose->oldframe * 2246822519u;
        hash ^= entity_global_time * 3266489917u;
        hash ^= hash >> 15;
        slot = (hash * 668265263u) >> 20; /* top 12 bits: MDLX_POSE_SAMPLE_SLOTS */
    }
    FOR_LOOP(probe, MDLX_POSE_SAMPLE_PROBES) {
        mdxPoseSample_t *candidate = &pose_samples.slots[(slot + probe) & (MDLX_POSE_SAMPLE_SLOTS - 1)];
        if (candidate->epoch != pose_samples.epoch) { empty = candidate; break; }
        if (candidate->model == model && candidate->frame == pose->frame && candidate->oldframe == pose->oldframe &&
            candidate->global_time == entity_global_time) { sample = candidate; break; }
    }
    if (sample) {
        pose_samples.hits++;
        if (!model->view_palette && sample->palette != UINT32_MAX) {
            *palette = sample->palette;
            if (MDLX_ParticlesNeedPose(model)) {
                deferred_pose_sample.sample = sample;
                deferred_pose_sample.pose = *pose;
                deferred_pose_sample.transform = *pose->transform;
            }
            return MDLX_SAMPLE_SHARED;
        }
        MDLX_RestorePoseSample(pose, sample, true);
        return MDLX_SAMPLE_BOUND;
    }
    pose_samples.misses++;
    /* pose_samples already deduplicates (model, frame, oldframe, global_time); skip local_pose_cache stores. */
    MDLX_BindBoneMatricesEx(model, pose->transform, pose->frame, pose->oldframe, false);
    need = (uint32_t)model->num_nodes + model->num_view_nodes;
    if (!empty || need > MDLX_POSE_SAMPLE_MATRICES - pose_samples.used) return MDLX_SAMPLE_BOUND;
    if (pose_samples.used + need > pose_samples.capacity) {
        uint32_t capacity = MAX(pose_samples.capacity, 4096u);
        mat4_t *grown;
        while (capacity < pose_samples.used + need) capacity *= 2;
        capacity = MIN(capacity, (uint32_t)MDLX_POSE_SAMPLE_MATRICES);
        if (!(grown = ri.MemAlloc((long)(capacity * sizeof(*grown))))) return MDLX_SAMPLE_BOUND;
        if (pose_samples.matrices) {
            memcpy(grown, pose_samples.matrices, pose_samples.used * sizeof(*grown));
            ri.MemFree(pose_samples.matrices);
        }
        pose_samples.matrices = grown;
        pose_samples.capacity = capacity;
    }
    *empty = (mdxPoseSample_t){ .model = model, .frame = pose->frame, .oldframe = pose->oldframe,
        .global_time = entity_global_time, .start = pose_samples.used, .palette = UINT32_MAX,
        .epoch = pose_samples.epoch };
    {
        mat4_t *snapshot = pose_samples.matrices + pose_samples.used;
        uint32_t locals = (uint32_t)model->num_nodes;
        FOR_LOOP(i, model->num_nodes) {
            mdxNode_t const *node = model->node_list[i];
            snapshot[i] = node_matrices[node->node_id];
            if (node->flags & MDLXNODE_ViewDependent) snapshot[locals++] = local_matrices[node->node_id];
        }
    }
    pose_samples.used += need;
    pose_samples.last = empty;
    return MDLX_SAMPLE_BOUND;
}

void MDLX_SetPoseSamplePalette(uint32_t palette) {
    if (pose_samples.last) pose_samples.last->palette = palette;
    pose_samples.last = NULL;
}

uint32_t MDLX_PoseSampleHits(void) { return pose_samples.hits; }

void MDLX_ReleasePoseSamples(void) {
    deferred_pose_sample.sample = NULL;
    if (pose_samples.matrices) ri.MemFree(pose_samples.matrices);
    pose_samples.matrices = NULL;
    pose_samples.used = pose_samples.capacity = 0;
    pose_samples.last = NULL;
    if (trs_cache.nodes) ri.MemFree(trs_cache.nodes);
    memset(&trs_cache, 0, sizeof(trs_cache));
}

/* Resolve authored attachment pivots from the same interpolated node pose used
 * for geometry. Callers can filter by a name prefix (for example "Sprite ")
 * without depending on list order in the MDX file. */
uint32_t MDLX_CollectAttachmentPositionsWithPose(mdxModel_t const *model, mat4_t const *model_matrix,
                                      uint32_t frame, uint32_t oldframe, cstring_t prefix,
                                      mdxAttachmentPosition_t *positions, uint32_t max_positions,
                                      uint64_t pose_generation) {
    uint32_t count = 0;
    size_t const prefix_len = prefix ? strlen(prefix) : 0;

    if (!model || !model_matrix || !positions || !max_positions || !model->attachments) {
        return 0;
    }

    /* Skip the bind when no attachment can match the requested prefix. In
     * particular, attachmentless units should never recalculate their bones. */
    if (prefix_len) {
        bool matching = false;
        FOR_EACH_LIST(mdxAttachment_t, candidate, model->attachments) {
            if (!strncasecmp(candidate->node.name, prefix, prefix_len)) {
                matching = true;
                break;
            }
        }
        if (!matching) return 0;
    }

    /* Only the caller holding the generation obtained from its own model
     * rendering may reuse the shared matrices. Another model's bind changes
     * that generation, including when drawing a nested attachment. */
    if (!pose_generation || bound_bone_pose.generation != pose_generation ||
        bound_bone_pose.model != model || bound_bone_pose.frame != frame ||
        bound_bone_pose.oldframe != oldframe ||
        memcmp(&bound_bone_pose.transform, model_matrix, sizeof(*model_matrix))) {
        /* No usable pose: evaluate the matching attachments' chains, or the skeleton if they are many. */
        mdxNode_t const *nodes[MDLX_ATTACHMENT_CHAINS];
        uint32_t chains = 0;
        bool all = true;
        FOR_EACH_LIST(mdxAttachment_t, attachment, model->attachments) {
            uint32_t const id = attachment->node.node_id;
            if (prefix_len && strncasecmp(attachment->node.name, prefix, prefix_len)) continue;
            if (id >= MDX_MAX_NODES || !model->nodes[id]) continue;
            if (chains == MDLX_ATTACHMENT_CHAINS) { all = false; break; }
            nodes[chains++] = model->nodes[id];
        }
        mdxPose_t const pose = { .model = model, .transform = model_matrix, .frame = frame, .oldframe = oldframe };
        if (all) {
            MDLX_BindNodeChains(&pose, nodes, chains);
            /* Every attachment's node is current, so later queries of this pose may reuse it. */
            if (!prefix_len) MDLX_MarkBoundPose(&pose);
        } else {
            MDLX_BindBoneMatrices(model, model_matrix, frame, oldframe);
        }
    }
    FOR_EACH_LIST(mdxAttachment_t, attachment, model->attachments) {
        mdxNode_t const *node = &attachment->node;
        vec3_t pivot = { 0, 0, 0 };
        vec3_t local;
        float visibility = 1.0f;

        if (prefix_len && strncasecmp(node->name, prefix, prefix_len)) {
            continue;
        }
        if (attachment->Visibility) {
            MDLX_GetModelKeytrackValue(model, attachment->Visibility, frame, &visibility);
            if (visibility < EPSILON) {
                continue;
            }
        }
        if (node->node_id < (uint32_t)model->num_pivots) {
            pivot = model->pivots[node->node_id];
        }
        local = pivot;
        if (node->node_id < MDX_MAX_NODES && model->nodes[node->node_id]) {
            local = Matrix4_multiply_vector3(&node_matrices[node->node_id], &pivot);
        }
        positions[count].name = node->name;
        positions[count].path = attachment->path;
        positions[count].index = count;
        positions[count].origin = Matrix4_multiply_vector3(model_matrix, &local);
        Matrix4_multiply(model_matrix, &node_matrices[node->node_id], &positions[count].transform);
        count++;
        if (count == max_positions) {
            break;
        }
    }
    return count;
}

uint32_t MDLX_CollectAttachmentPositions(mdxModel_t const *model, mat4_t const *model_matrix,
                                      uint32_t frame, uint32_t oldframe, cstring_t prefix,
                                      mdxAttachmentPosition_t *positions, uint32_t max_positions) {
    return MDLX_CollectAttachmentPositionsWithPose(model, model_matrix, frame, oldframe,
                                                     prefix, positions, max_positions, 0);
}
