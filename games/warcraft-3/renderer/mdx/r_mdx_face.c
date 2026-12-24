/*
 * r_mdx_face.c -- The mouth, eyes and brows of a model that speaks (docs/nx/faces.md#on-a-model).
 *
 * A model of the Reforged art names its face (its FAFX chunk), and its bones' places at rest are in BPOS. The client says
 * which line it speaks and how far that is (renderEntity_t.voice). While it does, the bones of the face leave the model's
 * animation, whose own talking is the same for all lines, and take what the line has for them. What moves the head goes on.
 *
 * Files are read when somebody first speaks, on the main thread: a tenth of a millisecond each.
 */
#include "r_mdx.h"
#include "games/warcraft-3/renderer/face/face.h"

#define FACE_FADE 0.15f // seconds between the animation's face and the line's, at both ends
#define FACE_SETS 6u // speakers whose lines are kept, a hundred KB each

typedef struct {
    mdxNode_t const *node;
    faceBone_t const *bone;
    vec3_t axes[3]; /* the parent's at rest, in the model's space */
} mdxFaceBone_t;

struct mdxFace_s {
    mdxFileName_t path;
    float (*rests)[12]; /* of each node: three axes and the place. Dropped once `bones` are there */
    uint32_t num_rests, num_bones;
    bool asked;
    faceRig_t *rig;
    mdxFaceBone_t *bones;
};

mdxModel_t const *mdx_speaker; /* whose pose is evaluated now, while its face is a line's */

static struct {
    struct { char path[MAX_PATHLEN]; faceSet_t *set; uint32_t used; } sets[FACE_SETS];
    uint32_t clock;
    faceRig_t const *rig; faceLine_t const *line; float seconds; /* whose `on` is, and when: a frame asks in every pass */
    float on[FACE_MAX_SHAPES], share; /* of the speaker */
} face;

/* The chunks. */

blockReadCode_t MDLX_ReadFAFX(sizeBuf_t *sb, mdxModel_t *model) {
    mdxObjectName_t node;
    mdxFileName_t path;
    while (!model->face && sb->readcount + sizeof(node) + sizeof(path) <= sb->cursize) {
        MSG_Read(sb, node, sizeof(node));
        MSG_Read(sb, path, sizeof(path));
        path[sizeof(path) - 1] = '\0';
        if (!*path) continue; /* half of the models that have the chunk have no face */
        model->face = ri.MemAlloc(sizeof(*model->face));
        *model->face = (mdxFace_t){ 0 };
        memcpy(model->face->path, path, sizeof(path));
    }
    return BLOCKREAD_OK;
}

/* Only a face needs the places at rest: every other bone moves about its pivot. FAFX stands before BPOS. */
blockReadCode_t MDLX_ReadBPOS(sizeBuf_t *sb, mdxModel_t *model) {
    mdxFace_t *const own = model->face;
    uint32_t const count = sb->cursize >= 4 ? (uint32_t)MSG_ReadLong(sb) : 0;
    if (!own || own->rests || !count || count > MDX_MAX_NODES || count * sizeof(*own->rests) > sb->cursize - 4) return BLOCKREAD_OK;
    own->rests = ri.MemAlloc(count * sizeof(*own->rests));
    own->num_rests = count;
    MSG_Read(sb, own->rests, count * sizeof(*own->rests));
    return BLOCKREAD_OK;
}

void MDLX_FreeFace(mdxFace_t *own) {
    if (own->rig && face.rig == own->rig) face.rig = NULL; /* a load given up on another thread has none */
    FACE_FreeRig(own->rig);
    SAFE_DELETE(own->rests, ri.MemFree);
    SAFE_DELETE(own->bones, ri.MemFree);
    ri.MemFree(own);
}

/* The files. */

/* "Units/Human/Arthas/Arthas.facefx" is units\human\arthas\arthas.facefx_ingame in the storage. */
static void *MDLX_ReadFaceFile(cstring_t from, uint32_t *size, char *path) {
    void *data = NULL;
    snprintf(path, MAX_PATHLEN, "%s_ingame", from + strspn(from, "/\\"));
    for (char *at = path; *at; at++) if (*at == '/') *at = '\\';
    int const length = ri.FS_ReadFile(path, &data);
    *size = length > 0 ? (uint32_t)length : 0;
    if (!*size && data) ri.FS_FreeFile(data), data = NULL;
    return data;
}

/* NULL for a file that is not there: not every speaker of 3.0.1 has one. That is kept as well. */
static faceSet_t const *MDLX_FaceSet(cstring_t name) {
    uint32_t oldest = 0, size;
    char path[MAX_PATHLEN];
    FOR_LOOP(i, FACE_SETS) {
        if (face.sets[i].used && !strcasecmp(face.sets[i].path, name)) {
            face.sets[i].used = ++face.clock;
            return face.sets[i].set;
        }
        if (face.sets[i].used < face.sets[oldest].used) oldest = i;
    }
    FACE_FreeSet(face.sets[oldest].set);
    face.line = NULL;
    void *data = MDLX_ReadFaceFile(name, &size, path);
    face.sets[oldest].set = data ? FACE_LoadSet(data, size, path) : NULL;
    if (data) ri.FS_FreeFile(data);
    snprintf(face.sets[oldest].path, sizeof(face.sets[oldest].path), "%s", name);
    face.sets[oldest].used = ++face.clock;
    return face.sets[oldest].set;
}

void MDLX_ForgetFaceSets(void) {
    FOR_LOOP(i, FACE_SETS) FACE_FreeSet(face.sets[i].set);
    memset(&face, 0, sizeof(face));
    mdx_speaker = NULL;
}

static mdxNode_t const *MDLX_FaceNode(mdxModel_t const *model, cstring_t name) {
    FOR_LOOP(i, model->num_nodes) if (!strncasecmp(model->node_list[i]->name, name, sizeof(mdxObjectName_t))) return model->node_list[i];
    return NULL;
}

static void MDLX_LoadFace(mdxModel_t const *model, mdxFace_t *own) {
    char path[MAX_PATHLEN];
    uint32_t size;
    void *data = MDLX_ReadFaceFile(own->path, &size, path);
    own->asked = true;
    own->rig = data ? FACE_LoadRig(data, size, path) : NULL;
    if (data) ri.FS_FreeFile(data);
    if (own->rig) own->bones = ri.MemAlloc((own->rig->num_bones + 1) * sizeof(*own->bones));
    FOR_LOOP(i, own->rig ? own->rig->num_bones : 0) {
        mdxFaceBone_t bone = { .bone = own->rig->bones + i, .axes = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } } };
        bone.node = MDLX_FaceNode(model, bone.bone->name);
        if (!bone.node || !bone.bone->count) continue;
        if ((uint32_t)bone.node->parent_id < own->num_rests) memcpy(bone.axes, own->rests[bone.node->parent_id], sizeof(bone.axes));
        own->bones[own->num_bones++] = bone;
    }
    SAFE_DELETE(own->rests, ri.MemFree);
}

/* A pose. */

/* Poses evaluated until MDLX_FaceEnd are this entity's; returns whose they were before. */
mdxModel_t const *MDLX_FaceBegin(renderEntity_t const *entity) {
    mdxModel_t const *const previous = mdx_speaker;
    voiceLine_t const *const voice = entity ? entity->voice : NULL;
    mdx_speaker = NULL;
    if (!voice || !voice->set || !entity->model || entity->model->modeltype != ID_MDLX || !entity->model->mdx) return previous;
    mdxModel_t const *const model = entity->model->mdx;
    mdxFace_t *const own = model->face;
    if (!own) return previous;
    if (!own->asked) MDLX_LoadFace(model, own);
    if (!own->num_bones) return previous;
    faceSet_t const *set = MDLX_FaceSet(voice->set);
    faceLine_t const *line = FACE_FindLine(set, voice->line);
    if (!line) return previous;
    face.share = MIN(voice->seconds, line->end + FACE_FADE - voice->seconds) / FACE_FADE;
    face.share = MAX(0, MIN(face.share, 1));
    if (face.share <= 0) return previous;
    if (face.rig != own->rig || face.line != line || face.seconds != voice->seconds)
        FACE_Shapes(own->rig, set, line, voice->seconds, face.on);
    face.rig = own->rig; face.line = line; face.seconds = voice->seconds;
    mdx_speaker = model;
    return previous;
}

void MDLX_FaceEnd(mdxModel_t const *previous) { mdx_speaker = previous; }

/* What the pose does about the node's pivot, along the model's axes. */
static void MDLX_FaceMatrix(mdxModel_t const *model, mdxFaceBone_t const *bone, facePose_t const *pose, mat4_t *out) {
    vec3_t const pivot = bone->node->node_id < (uint32_t)model->num_pivots ? model->pivots[bone->node->node_id] : (vec3_t){ 0, 0, 0 };
    vec3_t unit[3], move = { 0, 0, 0 }, turn = { 0, 0, 0 };
    float const *const moves = (float const *)&pose->move, *const turns = (float const *)&pose->turn;
    float const *const sizes = (float const *)&pose->size;
    FOR_LOOP(i, 3) {
        unit[i] = bone->axes[i];
        Vector3_normalize(&unit[i]);
        move = Vector3_mad(&move, moves[i], &bone->axes[i]);
        turn = Vector3_mad(&turn, turns[i], &unit[i]);
    }
    vec3_t const origin = { 0, 0, 0 };
    quaternion_t const rotation = { turn.x, turn.y, turn.z, pose->turn.w };
    mat4_t rotate, grow;
    Matrix4_from_rotation_origin(&rotate, &rotation, &origin);
    Matrix4_identity(&grow);
    FOR_LOOP(column, 3) FOR_LOOP(row, 3) {
        grow.m[column][row] = 0;
        FOR_LOOP(i, 3) grow.m[column][row] += ((float const *)&unit[i])[column] * sizes[i] * ((float const *)&unit[i])[row];
    }
    Matrix4_multiply_affine(&rotate, &grow, out);
    vec3_t const moved = Matrix4_multiply_vector3(out, &pivot);
    *(vec3_t *)out->m[3] = (vec3_t){ pivot.x + move.x - moved.x, pivot.y + move.y - moved.y, pivot.z + move.z - moved.z };
}

/* `locals` has the animation's matrix of each node. */
void MDLX_PoseFace(mdxModel_t const *model, mat4_t *locals) {
    mdxFace_t const *const own = model->face;
    if (!MDLX_FaceActive(model)) return;
    FOR_LOOP(i, own->num_bones) {
        mdxFaceBone_t const *bone = own->bones + i;
        mat4_t *const local = locals + bone->node->node_id, spoken;
        facePose_t pose;
        FACE_BonePose(own->rig, bone->bone, face.on, &pose);
        MDLX_FaceMatrix(model, bone, &pose, &spoken);
        /* The turns between the two are small, so there is no harm in going straight from one to the other. */
        if (face.share >= 1) *local = spoken;
        else FOR_LOOP(k, 16) local->v[k] += (spoken.v[k] - local->v[k]) * face.share;
    }
}
