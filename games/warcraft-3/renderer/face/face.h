#ifndef FACE_H
#define FACE_H

/*
 * face.h -- The faces of the Reforged art while they speak (.facefx_ingame, .animset_ingame), written from the files
 * alone. docs/nx/faces.md holds what is known of the format and how it was found out.
 *
 *   face_file.c   both kinds of file: a table of names, then the rig or the lines
 *   face_pose.c   a line at a time to how far each shape is on, and those to the bones
 *
 * A rig belongs to a model: its shapes ("open", "Blink") and how far each moves which bone. A set has the lines one
 * speaker says, and for each the curves of the shapes. Nothing here knows a model; mdx/r_mdx_face.c does.
 */
#include "common/shared.h"

#define FACE_NAME 64 // bytes of a name with its end; the longest that matters has 43
#define FACE_MAX_SHAPES 128 // shapes of a rig; 3.0.1 has up to 99
#define FACE_NONE 0xffffu // a curve whose shape the rig does not have

/* A shape's share of another one: value * scale + offset. It is always one that stands before. */
typedef struct { uint16_t from; float scale, offset; } faceLink_t;
typedef struct {
    char name[FACE_NAME];
    uint32_t key; /* FACE_Key of the name */
    float min, max;
    bool product; /* of what its curve and links say; else their sum */
    uint32_t first, count; /* links */
} faceShape_t;

/* What a shape does to a bone, all the way on, along the axes of the bone's parent. */
typedef struct {
    uint16_t shape;
    vec3_t move;
    quaternion_t turn; /* less the one that turns nothing */
    vec3_t grow;       /* added to the size */
} faceMove_t;
typedef struct {
    char name[FACE_NAME]; /* without the scene it was made in */
    uint32_t first, count; /* moves */
} faceBone_t;

typedef struct {
    uint32_t num_shapes, num_bones, num_links, num_moves;
    faceShape_t *shapes;
    faceBone_t *bones;
    faceLink_t *links;
    faceMove_t *moves;
} faceRig_t;

typedef struct { float time, value, in, out; } faceKey_t; /* in and out are slopes, a second */
typedef struct { char shape[FACE_NAME]; uint32_t key, first, count; } faceCurve_t; /* key: FACE_Key of the shape */
typedef struct { char name[FACE_NAME]; uint32_t first, count; float end; } faceLine_t; /* curves; seconds */

typedef struct {
    uint32_t num_lines, num_curves, num_keys;
    faceLine_t *lines;
    faceCurve_t *curves;
    faceKey_t *keys;
} faceSet_t;

typedef struct { vec3_t move; quaternion_t turn; vec3_t size; } facePose_t;

/* NULL for a file that is not one, which stderr says if it has a name. The bytes are not needed after. */
faceRig_t *FACE_LoadRig(void const *data, uint32_t size, cstring_t name);
faceSet_t *FACE_LoadSet(void const *data, uint32_t size, cstring_t name);
void FACE_FreeRig(faceRig_t *rig);
void FACE_FreeSet(faceSet_t *set);

/* Equal for equal names, in any case: a line has some 60 curves to find among 99 shapes, every frame. */
uint32_t FACE_Key(cstring_t name);
faceLine_t const *FACE_FindLine(faceSet_t const *set, cstring_t name);
float FACE_CurveValue(faceKey_t const *keys, uint32_t count, float seconds);
/* How far each shape of the rig is on; `on` has room for FACE_MAX_SHAPES. */
void FACE_Shapes(faceRig_t const *rig, faceSet_t const *set, faceLine_t const *line, float seconds, float *on);
/* False for a bone that stays where it is. */
bool FACE_BonePose(faceRig_t const *rig, faceBone_t const *bone, float const *on, facePose_t *pose);

#endif
