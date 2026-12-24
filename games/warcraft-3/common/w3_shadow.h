#ifndef W3_SHADOW_H
#define W3_SHADOW_H

#include "games/warcraft-3/common/w3_pathing.h"

/* war3map.shd as World Editor 1.29.2 bakes it (w3_shadow.c, docs/editor/shadows.md): one byte per pathing cell,
 * W3_SHADOW_DARK or 0, from the sun of UI\MiscData.txt's [Light] over the terrain's heights (its cliff models
 * included) and the placed doodads whose Doodads\Doodads.slk shadow is 1. The editor rebakes the cells an edit
 * changes; maptool -shadows rebakes a whole map to compare with the cells it holds. */

#define W3_SHADOW_DARK 0xFF  // war3map.shd byte of a shadowed cell; a lit cell is 0, no map holds another value
#define W3_SHADOW_STEP 8.0f  // world units over the ground between two height samples of a cell's ray; a quarter
                             // cell, finer than the cliff models' steps (finer steps changed no retail cell)

/* A model as GL-free geometry: every triangle geoset's vertices in its bind pose, three corners per triangle. One
 * allocation; mins and maxs include the origin, as the renderer measures a model's bounds. */
typedef struct {
    ARRAY(vec3_t, verts);
    ARRAY(uint32_t, corners);
    vec3_t mins, maxs;
} w3Mesh_t;

/* What the shadows are baked from: the terrain and the doodads, and from the tables (W3_ShadowsFor, or a test's
 * own) the sun and the models. light is UI\MiscData.txt's [Light] Direction, the vector from the sun to the
 * world; its z is below 0. */
typedef struct {
    w3eFile_t const *w3e;
    dooFile_t const *doo; /* NULL: the map places no doodads */
    vec3_t light;
    /* the cliff model of a tile: its cliff type (the CliffTypes.slk id), its configuration (four of A B C, or of
     * L H X for a ramp, north-west first, as the renderer names its files) and the variation its south-west vertex
     * names; NULL: none */
    w3Mesh_t const *(*cliff)(uint32_t type, char const cfg[5], uint32_t variation, bool ramp, void *user);
    /* a placed doodad's model and the scale its type gives the model (Doodads.slk defScale), which war3map.doo's
     * scale multiplies; NULL: it casts no shadow */
    w3Mesh_t const *(*caster)(dooDoodad_t const *doodad, float *scale, void *user);
    void *user;
} w3Shadows_t;

/* The game's tables the shadows are baked from, in w3ShadowTables_t's order. */
typedef enum { W3_ST_DOODADS, W3_ST_CLIFFS, W3_ST_COUNT } w3ShadowTable_t;

/* A model as read; mesh NULL when it is not in the data or does not read (logged once). */
typedef struct { PATHSTR name; w3Mesh_t *mesh; } w3ShadowModel_t;

/* The tables as W3_LoadShadowTables reads them through the caller's file reader (FS_ReadFile's contract), the
 * sun, and the models read so far. */
typedef struct {
    int (*read)(cstring_t name, void **buf);
    void (*release)(void *buf);
    void *rows[W3_ST_COUNT];
    uint32_t count[W3_ST_COUNT];
    slkIndex_t index[W3_ST_COUNT];
    vec3_t light;
    ARRAY(w3ShadowModel_t, models);
} w3ShadowTables_t;

/* An MDX file's triangle geosets as a mesh, malloc'ed; NULL when it is no MDX this reads (logged by the caller). */
w3Mesh_t *W3_ReadMesh(uint8_t const *mem, size_t size);
/* Read Doodads\Doodads.slk, TerrainArt\CliffTypes.slk and UI\MiscData.txt's [Light]; false, each gap logged, when
 * one is missing or holds no sun below the horizon. read and release are set. */
bool W3_LoadShadowTables(w3ShadowTables_t *t);
void W3_FreeShadowTables(w3ShadowTables_t *t);
/* in's sun and models from the tables for in->w3e and in->doo; the models are read now, and a cliff type or doodad
 * the tables lack is logged with its map named. */
void W3_ShadowsFor(w3ShadowTables_t *t, w3Shadows_t *in, cstring_t map);
/* Whether shd holds one byte per pathing cell of the terrain. */
bool W3_ShadowsFit(w3eFile_t const *w3e, uint32_t bytes);
/* The cells whose shadows a change inside changed (to the heights or a caster) can alter: changed and the cells along
 * the sun from it as far as the highest ground, cliff or doodad model over the lowest ground casts. */
w3CellRect_t W3_ShadowsOver(w3Shadows_t const *in, w3CellRect_t changed);
/* The cells whose shadows a change to the vertices x, y, w by h can alter: the tiles whose ground or cliff model those
 * vertices decide (a tile's cliff type is looked for around it, a ramp's model reaches a tile past its own) and the
 * cells along the sun from them (W3_ShadowsOver). */
w3CellRect_t W3_VertexShadows(w3Shadows_t const *in, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
/* The cells under a placed doodad's model, or false when it casts no shadow. */
bool W3_CasterCells(w3Shadows_t const *in, dooDoodad_t const *doodad, w3CellRect_t *out);
/* Rebake cells inside rect (one byte per pathing cell, row 0 at the south) from the terrain and the casters. False,
 * logged, and nothing written when the sun is not below the horizon or the terrain is under 2 by 2 vertices. */
bool W3_BuildShadows(w3Shadows_t const *in, uint8_t *cells, w3CellRect_t rect);

#endif
