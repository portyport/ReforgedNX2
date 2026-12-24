/*
 * face_file.c -- Reads .facefx_ingame (a rig) and .animset_ingame (the lines of a speaker): docs/nx/faces.md#the-files.
 *
 * Both begin with tables of the classes in them, which say nothing we need, and then have their names twice, each time
 * as a binary tree. A name is found by its number. The trees check themselves, so they are searched for: every node has
 * its place in the walk as a serial, and a tree has as many nodes as it says.
 */
#include "face.h"
#include <stdlib.h>

#define FACE_TREE_FROM 0x40u // no names stand before this
#define FACE_TREE_WITHIN 4096u // bytes in which the first tree begins
#define FACE_MAX_NAMES 4096u // of a file; the most in 3.0.1 is some hundreds
#define FACE_TREE_DEEP 32 // nodes from the root to a leaf
#define FACE_LINE_MARK 336u // between the two times a line's name stands
#define FACE_MAX_ITEMS 65536u // links, moves or curves of one thing: a file that says more is broken

typedef struct { uint8_t const *data; uint32_t size, at; bool bad; } faceReader_t;
typedef struct { uint8_t const *text; uint32_t length; } faceName_t;
typedef struct { faceName_t *names; uint32_t count; } faceNames_t;

static uint32_t Face_U32(faceReader_t *r) {
    if (r->bad || r->size - r->at < 4) { r->bad = true; return 0; }
    uint8_t const *at = r->data + r->at;
    r->at += 4;
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static float Face_Float(faceReader_t *r) {
    union { uint32_t u; float f; } const value = { .u = Face_U32(r) };
    return isfinite(value.f) ? value.f : 0;
}

/* A count of items that take `each` bytes or more, so that one gone wrong asks for no memory. */
static uint32_t Face_Count(faceReader_t *r, uint32_t each) {
    uint32_t const count = Face_U32(r);
    if (count > FACE_MAX_ITEMS || count > (r->size - r->at) / each) r->bad = true;
    return r->bad ? 0 : count;
}

/* One node and what hangs on it. The first tree is in the order of the numbers, the second in that of the names. */
static void Face_Tree(faceReader_t *r, faceNames_t *names, bool by_name, uint32_t *serial, uint32_t *found, int depth) {
    uint32_t const place = Face_U32(r);
    faceName_t name = { 0 };
    uint32_t number = 0;
    if (r->bad || place == UINT32_MAX) return;
    if (place != (*serial)++ || depth > FACE_TREE_DEEP) { r->bad = true; return; }
    if (!by_name) number = Face_U32(r);
    name.length = Face_U32(r);
    if (r->bad || name.length > r->size - r->at) { r->bad = true; return; }
    name.text = r->data + r->at;
    r->at += name.length;
    if (by_name) number = Face_U32(r);
    Face_U32(r); Face_U32(r); /* height; the node above */
    if (r->bad || number >= names->count || names->names[number].text) { r->bad = true; return; }
    names->names[number] = name;
    ++*found;
    Face_Tree(r, names, by_name, serial, found, depth + 1);
    Face_Tree(r, names, by_name, serial, found, depth + 1);
    r->at += 2; /* balance */
    if (r->at > r->size) r->bad = true;
}

/* The tree at `at`, whose end is given, or 0. */
static uint32_t Face_ReadTree(faceReader_t const *file, uint32_t at, bool by_name, faceNames_t *names) {
    faceReader_t r = { file->data, file->size, at, false };
    uint32_t found = 0;
    names->count = Face_U32(&r);
    if (r.bad || names->count < 2 || names->count > FACE_MAX_NAMES) return 0;
    uint32_t serial = Face_U32(&r);
    r.at -= 4;
    if (serial > FACE_MAX_NAMES) return 0;
    names->names = calloc(names->count, sizeof(*names->names));
    if (!names->names) return 0;
    Face_Tree(&r, names, by_name, &serial, &found, 0);
    if (!r.bad && found == names->count) return r.at;
    free(names->names);
    names->names = NULL;
    return 0;
}

/* Leaves the reader behind the names, whose list the caller frees. */
static bool Face_ReadNames(faceReader_t *r, faceNames_t *names) {
    for (uint32_t at = FACE_TREE_FROM; at < FACE_TREE_WITHIN && at + 8 < r->size; at++) {
        uint32_t const end = Face_ReadTree(r, at, false, names);
        if (!end) continue;
        free(names->names);
        names->names = NULL;
        r->at = Face_ReadTree(r, end, true, names);
        return r->at != 0;
    }
    return false;
}

/* "human_arthas_rig_cin:jaw_bind_jnt" is jaw_bind_jnt in the scene human_arthas_rig_cin. */
static void Face_Name(faceReader_t *r, faceNames_t const *names, char *out) {
    uint32_t const number = Face_U32(r);
    out[0] = '\0';
    if (r->bad || number >= names->count) { r->bad = true; return; }
    faceName_t name = names->names[number];
    FOR_LOOP(i, name.length) if (name.text[name.length - 1 - i] == ':') {
        name.text += name.length - i;
        name.length = i;
        break;
    }
    snprintf(out, FACE_NAME, "%.*s", (int)MIN(name.length, FACE_NAME - 1u), (char const *)name.text);
}

/* Theirs is across, up, forward; a model's is forward, across, up. */
static vec3_t Face_Vector(faceReader_t *r) {
    float const across = Face_Float(r), up = Face_Float(r), forward = Face_Float(r);
    return (vec3_t){ forward, across, up };
}

/* They turn the other way about the same axes. */
static quaternion_t Face_Turn(faceReader_t *r) {
    float const w = Face_Float(r);
    vec3_t const axis = Face_Vector(r);
    return (quaternion_t){ -axis.x, -axis.y, -axis.z, w };
}

#define FACE_REST 84u // bytes of a bone where it rests, twice, and its weight: the model has its own rest
#define FACE_BONE 96u // bytes a bone takes at least
#define FACE_MOVE 44u
#define FACE_SHAPE 28u // bytes a shape takes at least
#define FACE_LINK 16u // bytes a link takes at least
#define FACE_PRODUCT 1u // how a shape puts its links together; all with another number have one link or none

/* Bones and their moves, read twice: once to count. */
static void Face_ReadBones(faceReader_t *r, faceNames_t const *names, faceRig_t *rig, bool keep) {
    rig->num_bones = Face_Count(r, FACE_BONE);
    rig->num_moves = 0;
    for (uint32_t i = 0; i < rig->num_bones && !r->bad; i++) {
        faceBone_t bone = { .first = rig->num_moves };
        Face_U32(r); /* never set */
        Face_Name(r, names, bone.name);
        r->at += MIN(FACE_REST, r->size - r->at);
        bone.count = Face_Count(r, FACE_MOVE);
        for (uint32_t k = 0; k < bone.count && !r->bad; k++) {
            uint32_t const shape = Face_U32(r);
            faceMove_t move = { .shape = (uint16_t)MIN(shape, FACE_NONE) };
            move.move = Face_Vector(r);
            move.turn = Face_Turn(r);
            move.grow = Face_Vector(r);
            if (keep) rig->moves[rig->num_moves] = move;
            rig->num_moves++;
        }
        if (keep) rig->bones[i] = bone;
    }
}

static void Face_ReadShapes(faceReader_t *r, faceNames_t const *names, faceRig_t *rig, bool keep) {
    rig->num_shapes = Face_Count(r, FACE_SHAPE);
    rig->num_links = 0;
    if (rig->num_shapes > FACE_MAX_SHAPES) r->bad = true;
    for (uint32_t i = 0; i < rig->num_shapes && !r->bad; i++) {
        faceShape_t shape = { .first = rig->num_links };
        Face_U32(r); /* whether it moves bones, which they say themselves */
        shape.min = Face_Float(r);
        Face_U32(r); /* one part of it */
        shape.max = Face_Float(r);
        Face_U32(r);
        shape.product = Face_U32(r) == FACE_PRODUCT;
        shape.count = Face_Count(r, FACE_LINK);
        for (uint32_t k = 0; k < shape.count && !r->bad; k++) {
            uint32_t const from = Face_U32(r);
            Face_U32(r); Face_U32(r); /* a straight line, always */
            uint32_t const params = Face_Count(r, 4);
            faceLink_t link = { .from = (uint16_t)MIN(from, FACE_NONE), .scale = 1 };
            FOR_LOOP(p, params) {
                float const value = Face_Float(r);
                if (p < 2) *(p ? &link.offset : &link.scale) = value;
            }
            if (from >= i) r->bad = true; /* FACE_Shapes goes through them once */
            if (keep) rig->links[rig->num_links] = link;
            rig->num_links++;
        }
        if (keep) rig->shapes[i] = shape;
    }
    if (Face_Count(r, 4) != rig->num_shapes) r->bad = true;
    for (uint32_t i = 0; i < rig->num_shapes && !r->bad; i++) {
        char name[FACE_NAME];
        Face_Name(r, names, name);
        if (!keep) continue;
        memcpy(rig->shapes[i].name, name, sizeof(name));
        rig->shapes[i].key = FACE_Key(name);
    }
}

static bool Face_ReadRig(faceReader_t *r, faceNames_t const *names, faceRig_t *rig) {
    Face_U32(r); Face_U32(r); /* 0, 1 */
    uint32_t const at = r->at;
    Face_ReadBones(r, names, rig, false);
    uint32_t const shapes = r->at;
    Face_ReadShapes(r, names, rig, false);
    if (r->bad) return false;
    rig->bones = calloc(rig->num_bones + 1, sizeof(*rig->bones));
    rig->moves = calloc(rig->num_moves + 1, sizeof(*rig->moves));
    rig->shapes = calloc(rig->num_shapes + 1, sizeof(*rig->shapes));
    rig->links = calloc(rig->num_links + 1, sizeof(*rig->links));
    if (!rig->bones || !rig->moves || !rig->shapes || !rig->links) return false;
    r->at = at;
    Face_ReadBones(r, names, rig, true);
    r->at = shapes;
    Face_ReadShapes(r, names, rig, true);
    return !r->bad;
}

faceRig_t *FACE_LoadRig(void const *data, uint32_t size, cstring_t name) {
    faceReader_t r = { data, size, 0, false };
    faceNames_t names = { 0 };
    faceRig_t *rig = calloc(1, sizeof(*rig));
    if (rig && Face_ReadNames(&r, &names) && Face_ReadRig(&r, &names, rig)) {
        free(names.names);
        return rig;
    }
    if (name) fprintf(stderr, "Face %s is not read: no rig in it\n", name);
    free(names.names);
    FACE_FreeRig(rig);
    return NULL;
}

void FACE_FreeRig(faceRig_t *rig) {
    if (!rig) return;
    free(rig->bones); free(rig->moves); free(rig->shapes); free(rig->links);
    free(rig);
}

/* Does a line begin here: its name on both sides of the mark, the class of a line before it. */
static bool Face_AtLine(faceReader_t const *file, uint32_t at, faceNames_t const *names) {
    faceReader_t r = { file->data, file->size, at, false };
    static char const kind[] = "FxAnim";
    Face_U32(&r);
    uint32_t const name = Face_U32(&r);
    Face_U32(&r);
    uint32_t const type = Face_U32(&r);
    if (Face_U32(&r) != FACE_LINE_MARK || Face_U32(&r) != name) return false;
    return !r.bad && name < names->count && type < names->count && names->names[type].length == sizeof(kind) - 1 &&
           !memcmp(names->names[type].text, kind, sizeof(kind) - 1);
}

/* Between the lines stand their sounds and words, which the lips do not need: the next line is looked for. */
static void Face_ReadLines(faceReader_t *r, faceNames_t const *names, faceSet_t *set, bool keep) {
    set->num_lines = set->num_curves = set->num_keys = 0;
    while (!r->bad && r->at + 28 <= r->size) {
        if (!Face_AtLine(r, r->at, names)) { r->at++; continue; }
        faceLine_t line = { .first = set->num_curves };
        Face_U32(r);
        Face_Name(r, names, line.name);
        r->at += 16;
        line.count = Face_Count(r, 8);
        for (uint32_t i = 0; i < line.count && !r->bad; i++) {
            faceCurve_t curve = { .first = set->num_keys };
            Face_Name(r, names, curve.shape);
            curve.key = FACE_Key(curve.shape);
            curve.count = Face_Count(r, sizeof(faceKey_t));
            for (uint32_t k = 0; k < curve.count && !r->bad; k++) {
                float const time = Face_Float(r), value = Face_Float(r), in = Face_Float(r), out = Face_Float(r);
                if (keep) set->keys[set->num_keys] = (faceKey_t){ time, value, in, out };
                line.end = MAX(line.end, time);
                set->num_keys++;
            }
            if (keep) set->curves[set->num_curves] = curve;
            set->num_curves++;
        }
        if (keep) set->lines[set->num_lines] = line;
        set->num_lines++;
    }
}

static bool Face_ReadSet(faceReader_t *r, faceNames_t const *names, faceSet_t *set) {
    FOR_LOOP(i, 4) Face_U32(r); /* 0, 1, 1, 0 */
    uint32_t const count = Face_U32(r), at = r->at;
    Face_ReadLines(r, names, set, false);
    if (r->bad || set->num_lines != count) return false;
    set->lines = calloc(set->num_lines + 1, sizeof(*set->lines));
    set->curves = calloc(set->num_curves + 1, sizeof(*set->curves));
    set->keys = calloc(set->num_keys + 1, sizeof(*set->keys));
    if (!set->lines || !set->curves || !set->keys) return false;
    r->at = at;
    Face_ReadLines(r, names, set, true);
    return true;
}

faceSet_t *FACE_LoadSet(void const *data, uint32_t size, cstring_t name) {
    faceReader_t r = { data, size, 0, false };
    faceNames_t names = { 0 };
    faceSet_t *set = calloc(1, sizeof(*set));
    if (set && Face_ReadNames(&r, &names) && Face_ReadSet(&r, &names, set)) {
        free(names.names);
        return set;
    }
    if (name) fprintf(stderr, "Face %s is not read: no lines in it\n", name);
    free(names.names);
    FACE_FreeSet(set);
    return NULL;
}

void FACE_FreeSet(faceSet_t *set) {
    if (!set) return;
    free(set->lines); free(set->curves); free(set->keys);
    free(set);
}
