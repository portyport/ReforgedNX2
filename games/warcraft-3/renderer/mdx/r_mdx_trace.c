/* Warcraft III 1.29.2 MDX ray picking: visible selectable bone-skinned GEOS triangles
 * and animated/parented CLID collision shapes (0x919840 / 0x918850 / 0x918520). */
#include "r_mdx.h"
#include "renderer/r_local.h"

#include <float.h>
#include <math.h>
#include <string.h>

#define MDLX_PICK_MAX_GROUPS 256 // matrix groups; vertexGroups[] is uint8_t so at most 256 distinct groups per geoset

static bool MDLX_BoxValid(box3_t const *b) {
    return isfinite(b->min.x) && isfinite(b->min.y) && isfinite(b->min.z) &&
           isfinite(b->max.x) && isfinite(b->max.y) && isfinite(b->max.z) &&
           b->min.x <= b->max.x && b->min.y <= b->max.y && b->min.z <= b->max.z &&
           (b->min.x < b->max.x || b->min.y < b->max.y || b->min.z < b->max.z);
}

static void MDLX_BoxUnion(box3_t *dst, bool *valid, box3_t const *src) {
    if (!MDLX_BoxValid(src)) return;
    if (!*valid) { *dst = *src; *valid = true; return; }
    dst->min.x = MIN(dst->min.x, src->min.x); dst->min.y = MIN(dst->min.y, src->min.y);
    dst->min.z = MIN(dst->min.z, src->min.z); dst->max.x = MAX(dst->max.x, src->max.x);
    dst->max.y = MAX(dst->max.y, src->max.y); dst->max.z = MAX(dst->max.z, src->max.z);
}

/* The box a model stays in while the animation at `frame` plays, by its mesh and by what the file says of that animation,
 * or of all of them between two: a bird circles far outside its mesh, and a Lordaeron tree's lies folded in the ground. */
bool MDLX_MotionBox(mdxModel_t const *model, uint32_t frame, box3_t *out) {
    box3_t box = { 0 };
    bool valid = false;
    mdxSequence_t const *seq = R_FindSequenceAtTime(model, frame);
    MDLX_BoxUnion(&box, &valid, &model->bounds.box);
    MDLX_BoxUnion(&box, &valid, seq && MDLX_BoxValid(&seq->bounds.box) ? &seq->bounds.box : &model->info.bounds.box);
    if (valid) *out = box;
    return valid;
}

/* Conservative model-local broadphase AABB for mesh ray tracing. Returns false when the
 * model carries no precomputed bounds (e.g. minimal test fixtures), skipping broadphase. */
static bool MDLX_PickBroadphaseBox(mdxModel_t const *model, uint32_t frame, box3_t *out) {
    box3_t box = { 0 };
    bool valid = false;
    mdxSequence_t const *seq = R_FindSequenceAtTime(model, frame);
    if (!model->flags_baked && model->bounds.radius <= 0.0f) return false;
    /* The Reforged files' extents are true ones. The sum of all their bones' ways, which guards against a custom model's stale
     * extents below, is thousands of units for a skeleton of 200: a third of the map was posed and searched each time the
     * pointer asked what is under it, 25 ms on a fast PC and 70 on a Switch 2. */
    if (model->has_hd_material && MDLX_MotionBox(model, frame, out)) return true;
    MDLX_BoxUnion(&box, &valid, &model->bounds.box);
    MDLX_BoxUnion(&box, &valid, &model->info.bounds.box);
    if (seq) MDLX_BoxUnion(&box, &valid, &seq->bounds.box);
    if (!valid) return false;
    float const scale = model->pick_scale > 1.0f ? model->pick_scale : 1.0f;
    if (scale > 1.0f) {
        box.min = Vector3_scale(&box.min, scale);
        box.max = Vector3_scale(&box.max, scale);
    }
    if (model->has_bone_rotation) {
        float const rx = MAX(fabsf(box.min.x), fabsf(box.max.x));
        float const ry = MAX(fabsf(box.min.y), fabsf(box.max.y));
        float const rz = MAX(fabsf(box.min.z), fabsf(box.max.z));
        float const r = sqrtf(rx * rx + ry * ry + rz * rz);
        box.min = (vec3_t){ -r, -r, -r };
        box.max = (vec3_t){  r,  r,  r };
    }
    if (model->pick_motion_pad > 0.0f) {
        float const p = model->pick_motion_pad;
        box.min.x -= p; box.min.y -= p; box.min.z -= p;
        box.max.x += p; box.max.y += p; box.max.z += p;
    }
    *out = box;
    return true;
}

/* Closed finite Z-aligned cylinder intersection (retail 1.29.2 IntersectCylinder 0x919090). */
static bool MDLX_LineIntersectCylinder(line3_t const *line, vec3_t const *base, float height,
                                       float radius, vec3_t *out) {
    if (!isfinite(radius) || radius <= 0.0f || !isfinite(height)) return false;
    float const zmin = MIN(base->z, base->z + height), zmax = MAX(base->z, base->z + height);
    vec3_t const d = Vector3_sub(&line->b, &line->a);
    float tz0 = 0.0f, tz1 = 1.0f;
    if (fabsf(d.z) < EPSILON) {
        if (line->a.z < zmin || line->a.z > zmax) return false;
    } else {
        float t0 = (zmin - line->a.z) / d.z, t1 = (zmax - line->a.z) / d.z;
        if (t0 > t1) { float tmp = t0; t0 = t1; t1 = tmp; }
        tz0 = MAX(0.0f, t0); tz1 = MIN(1.0f, t1);
        if (tz0 > tz1) return false;
    }
    float const ox = line->a.x - base->x, oy = line->a.y - base->y;
    float const a = d.x * d.x + d.y * d.y;
    float const b = 2.0f * (ox * d.x + oy * d.y);
    float const c = ox * ox + oy * oy - radius * radius;
    float txy0 = 0.0f, txy1 = 1.0f;
    if (a < EPSILON) {
        if (c > 0.0f) return false;
    } else {
        float const disc = b * b - 4.0f * a * c;
        if (disc < 0.0f) return false;
        float const sq = sqrtf(disc);
        txy0 = MAX(0.0f, (-b - sq) / (2.0f * a));
        txy1 = MIN(1.0f, (-b + sq) / (2.0f * a));
        if (txy0 > txy1) return false;
    }
    float const t_enter = MAX(tz0, txy0), t_exit = MIN(tz1, txy1);
    if (t_enter > t_exit) return false;
    if (out) *out = Vector3_lerp(&line->a, &line->b, t_enter);
    return true;
}

/* Blend per-group bone matrices from node_matrices[] to match GPU linear skinning: the mean of every bone of a group. */
static uint32_t MDLX_BuildGeosetGroupMatrices(mdxModel_t const *model, mdxGeoset_t const *geoset,
                                              mat4_t *mats, uint32_t max_groups) {
    if (!geoset->vertexGroups || !geoset->matrixGroupSizes || !geoset->matrices ||
        geoset->num_matrixGroupSizes <= 0 || model->num_nodes <= 0)
        return 0;
    uint32_t const count = MIN((uint32_t)geoset->num_matrixGroupSizes, max_groups);
    uint32_t offset = 0;
    FOR_LOOP(g, count) {
        uint32_t const src_size = (uint32_t)MAX(0, geoset->matrixGroupSizes[g]);
        uint32_t const take = offset < (uint32_t)geoset->num_matrices
            ? MIN(src_size, (uint32_t)geoset->num_matrices - offset) : 0;
        MDLX_MeanMatrix(model, geoset->matrices + offset, take, &mats[g]);
        offset += src_size;
    }
    return count;
}

/* A vertex of a mesh with weights by vertex, in the bound pose. */
static vec3_t MDLX_SkinPoint(mdxModel_t const *model, mdxGeoset_t const *geoset, uint32_t vertex) {
    uint16_t const *skin = geoset->skin + (size_t)vertex * MDX_SKIN_NUMBERS;
    vec3_t sum = { 0 };
    float total = 0;
    FOR_LOOP(i, MAX_SKIN_BONES) {
        float const weight = skin[MAX_SKIN_BONES + i];
        int const node = skin[i] < geoset->num_matrices ? geoset->matrices[skin[i]] : -1;
        if (!weight || node < 0 || node >= MDX_MAX_NODES || !model->nodes[node]) continue;
        vec3_t const p = Matrix4_multiply_vector3(&node_matrices[node], &geoset->vertices[vertex]);
        sum.x += p.x * weight, sum.y += p.y * weight, sum.z += p.z * weight;
        total += weight;
    }
    if (!total) return geoset->vertices[vertex];
    return (vec3_t){ sum.x / total, sum.y / total, sum.z / total };
}

/* The vertices of a mesh in the bound pose. A triangle's corners are shared by some six others, and a Reforged bridge
 * has thousands: posed for each corner, the ground below two heroes took a sixth of a picture's time. NULL for a mesh
 * that no bone moves. Good until the next call. */
static vec3_t const *MDLX_PoseVertices(mdxModel_t const *model, mdxGeoset_t const *geoset) {
    static vec3_t *posed;
    static uint32_t room;
    uint32_t const count = (uint32_t)MAX(0, geoset->num_vertices);
    mat4_t group_mats[MDLX_PICK_MAX_GROUPS];
    bool const weights = geoset->skin && model->num_nodes > 0;
    uint32_t const groups = weights ? 0 : MDLX_BuildGeosetGroupMatrices(model, geoset, group_mats, MDLX_PICK_MAX_GROUPS);
    if (!weights && !groups) return NULL;
    if (count > room) {
        SAFE_DELETE(posed, ri.MemFree);
        posed = ri.MemAlloc((size_t)count * sizeof(*posed));
        room = count;
    }
    FOR_LOOP(i, count)
        posed[i] = weights ? MDLX_SkinPoint(model, geoset, i)
                           : Matrix4_multiply_vector3(group_mats + MIN((uint8_t)geoset->vertexGroups[i], groups - 1),
                                                      geoset->vertices + i);
    return posed;
}

static renderEntity_t const *MDLX_RemapTraceEntity(renderEntity_t const *ent, mdxModel_t const *model,
                                                   renderEntity_t *scratch) {
    if (ent->flags & RF_HAS_LUMBER) {
        *scratch = *ent;
        scratch->frame = MDLX_RemapAnimation(model, scratch->frame, "Lumber");
        scratch->oldframe = MDLX_RemapAnimation(model, scratch->oldframe, "Lumber");
        return scratch;
    }
    if (ent->flags & RF_HAS_GOLD) {
        *scratch = *ent;
        scratch->frame = MDLX_RemapAnimation(model, scratch->frame, "Gold");
        scratch->oldframe = MDLX_RemapAnimation(model, scratch->oldframe, "Gold");
        return scratch;
    }
    return ent;
}

/* Trace visible selectable GEOS triangles in their current bone-skinned pose (1.29.2 0x918850).
 * Old code tested un-animated bind pose and culled by geoset->default_bounds, which dropped
 * animated/hovering custom models and models with zero/stale per-geoset extents. */
static bool MDLX_TraceModelMeshEx(renderEntity_t const *ent, mdxModel_t const *model, mat4_t const *matmodel,
                                  line3_t const *line, bool buried, vec3_t *intersection) {
    mat4_t invmodel;
    Matrix4_inverse(matmodel, &invmodel);
    line3_t const linelocal = {
        Matrix4_multiply_vector3(&invmodel, &line->a),
        Matrix4_multiply_vector3(&invmodel, &line->b),
    };
    box3_t broad;
    if (MDLX_PickBroadphaseBox(model, ent->frame, &broad) && !Line3_intersect_box3(&linelocal, &broad, NULL))
        return false;

    bool any_visible = false;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        if (!(geoset->selectable & 4) && geoset->vertices && geoset->triangles && geoset->num_triangles >= 3 &&
            MDLX_IsGeosetVisible(model, geoset, ent->frame)) {
            any_visible = true;
            break;
        }
    }
    if (!any_visible) return false;

    if (model->num_nodes > 0) {
        mdxAnimationTimeScope_t scope;
        MDLX_PushEntityAnimationTime(ent, &scope);
        MDLX_BindBoneMatrices(model, matmodel, ent->frame, ent->oldframe);
        MDLX_PopEntityAnimationTime(&scope);
    }

    vec3_t best_point = { 0 };
    float best_distance = FLT_MAX;
    bool hit = false;
    FOR_EACH_LIST(mdxGeoset_t, geoset, model->geosets) {
        if ((geoset->selectable & 4) || !geoset->vertices || !geoset->triangles || geoset->num_triangles < 3 ||
            !MDLX_IsGeosetVisible(model, geoset, ent->frame))
            continue;
        vec3_t const *const posed = MDLX_PoseVertices(model, geoset);
        vec3_t const *const at = posed ? posed : geoset->vertices;
        uint32_t const n_verts = (uint32_t)MAX(0, geoset->num_vertices);
        FOR_LOOP(i, (uint32_t)geoset->num_triangles / 3u) {
            uint32_t const i0 = (uint16_t)geoset->triangles[i * 3 + 0];
            uint32_t const i1 = (uint16_t)geoset->triangles[i * 3 + 1];
            uint32_t const i2 = (uint16_t)geoset->triangles[i * 3 + 2];
            if (i0 >= n_verts || i1 >= n_verts || i2 >= n_verts) continue;
            triangle3_t const tri = { at[i0], at[i1], at[i2] };
            vec3_t local_point;
            if (Line3_intersect_triangle(&linelocal, &tri, &local_point)) {
                vec3_t const point = Matrix4_multiply_vector3(matmodel, &local_point);
                /* Fix (#2769): a Gold Mine's rocks go on 100 units below the ground, so the bare ground in front of
                 * it counted as the mine. 1.29.2 hits a mesh only where it stands out of the terrain. */
                if (!buried && tr.world && point.z < R_GetHeightAtPoint(point.x, point.y) - 1.0f) continue;
                float const distance = Vector3_distance(&line->a, &point);
                if (distance < best_distance) { best_distance = distance; best_point = point; hit = true; }
            }
        }
    }
    if (hit && intersection) *intersection = best_point;
    return hit;
}

static bool MDLX_LineFinite(line3_t const *l) {
    return isfinite(l->a.x) && isfinite(l->a.y) && isfinite(l->a.z) &&
           isfinite(l->b.x) && isfinite(l->b.y) && isfinite(l->b.z);
}

static bool MDLX_NodeNeedsEval(mdxModel_t const *model, mdxNode_t const *node) {
    if (!node || node->node_id >= MDX_MAX_NODES || model->nodes[node->node_id] != node) return false;
    return node->parent_id != -1 || node->translation || node->rotation || node->scale ||
           (node->flags & MDLXNODE_FacesCamera);
}

/* Trace CLID collision shapes in their current animated node pose (1.29.2 0x918520). */
static bool MDLX_TraceCollisionShapes(renderEntity_t const *ent, mdxModel_t const *model,
                                      mat4_t const *matmodel, line3_t const *line, vec3_t *intersection) {
    mdxNode_t const *nodes[MDX_MAX_NODES];
    uint32_t eval_count = 0;
    FOR_EACH_LIST(mdxCollisionShape_t, shape, model->collisionShapes) {
        if (eval_count < MDX_MAX_NODES && MDLX_NodeNeedsEval(model, &shape->node))
            nodes[eval_count++] = &shape->node;
    }
    if (eval_count > 0) {
        mdxAnimationTimeScope_t scope;
        mdxPose_t const pose = { .model = model, .transform = matmodel, .frame = ent->frame, .oldframe = ent->oldframe };
        MDLX_PushEntityAnimationTime(ent, &scope);
        MDLX_BindNodeChains(&pose, nodes, eval_count);
        MDLX_PopEntityAnimationTime(&scope);
    }

    vec3_t best_point = { 0 };
    float best_distance = FLT_MAX;
    bool hit = false;
    FOR_EACH_LIST(mdxCollisionShape_t, shape, model->collisionShapes) {
        mat4_t world_mat = *matmodel;
        if (MDLX_NodeNeedsEval(model, &shape->node))
            Matrix4_multiply_affine(matmodel, &node_matrices[shape->node.node_id], &world_mat);
        vec3_t point = { 0 };
        bool shape_hit = false;
        if (shape->type == SHAPETYPE_BOX || shape->type == SHAPETYPE_CYLINDER) {
            mat4_t inv_world;
            Matrix4_inverse(&world_mat, &inv_world);
            line3_t const local_line = {
                Matrix4_multiply_vector3(&inv_world, &line->a),
                Matrix4_multiply_vector3(&inv_world, &line->b),
            };
            vec3_t local_pt;
            if (!MDLX_LineFinite(&local_line)) continue;
            if (shape->type == SHAPETYPE_BOX) {
                box3_t const box = { .min = shape->vertex[0], .max = shape->vertex[1] };
                shape_hit = Line3_intersect_box3(&local_line, &box, &local_pt) != 0;
            } else {
                float const height = shape->vertex[1].z - shape->vertex[0].z;
                shape_hit = MDLX_LineIntersectCylinder(&local_line, &shape->vertex[0], height, shape->radius, &local_pt);
            }
            if (shape_hit) point = Matrix4_multiply_vector3(&world_mat, &local_pt);
        } else if (shape->type == SHAPETYPE_SPHERE) {
            sphere3_t const sphere = {
                .center = Matrix4_multiply_vector3(&world_mat, &shape->vertex[0]),
                .radius = shape->radius * ent->scale,
            };
            shape_hit = Line3_intersect_sphere3(line, &sphere, &point) != 0;
        }
        if (shape_hit) {
            float const distance = Vector3_distance(&line->a, &point);
            if (distance < best_distance) { best_distance = distance; best_point = point; hit = true; }
        }
    }
    if (hit && intersection) *intersection = best_point;
    return hit;
}

bool MDLX_TraceWalkableSurface(renderEntity_t const *ent, line3_t const *line, vec3_t *intersection) {
    renderEntity_t remapped;
    mat4_t matmodel;
    if (!ent || !line || !ent->model || !ent->model->mdx || !isfinite(ent->scale) || ent->scale <= 0.0f)
        return false;
    mdxModel_t const *model = ent->model->mdx;
    ent = MDLX_RemapTraceEntity(ent, model, &remapped);
    R_GetEntityMatrix(ent, &matmodel);
    return MDLX_TraceModelMeshEx(ent, model, &matmodel, line, true, intersection);
}

/* Retail 1.29.2 (0x919840 / 0x60e0f0) tests both visible selectable GEOS triangles and
 * CLID shapes, ranking direct GEOS mesh hits above CLID-only hits. Old code skipped GEOS
 * whenever CLID existed, breaking upper tower roofs and mesh-over-CLID overlap picking. */
bool MDLX_TraceModel(renderEntity_t const *ent, line3_t const *line, vec3_t *intersection, traceHitTier_t *tier) {
    renderEntity_t remapped;
    mat4_t matmodel;
    if (!ent || !line || !ent->model || !ent->model->mdx || !isfinite(ent->scale) || ent->scale <= 0.0f)
        return false;
    mdxModel_t const *model = ent->model->mdx;
    ent = MDLX_RemapTraceEntity(ent, model, &remapped);
    R_GetEntityMatrix(ent, &matmodel);
    if (MDLX_TraceModelMeshEx(ent, model, &matmodel, line, false, intersection)) {
        if (tier) *tier = R_TRACE_HIT_MESH;
        return true;
    }
    if (model->collisionShapes && MDLX_TraceCollisionShapes(ent, model, &matmodel, line, intersection)) {
        if (tier) *tier = R_TRACE_HIT_VOLUME;
        return true;
    }
    if (tier) *tier = R_TRACE_HIT_NONE;
    return false;
}
