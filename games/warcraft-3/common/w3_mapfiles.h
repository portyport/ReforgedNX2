#ifndef W3_MAPFILES_H
#define W3_MAPFILES_H

#include "games/warcraft-3/common/w3_codec.h"

/* File-shaped structs of the Warcraft III map files, one per file, in on-disk field order. The grammar of each is a
 * schema table in w3_mapfiles.c; W3_DecodeFile and W3_EncodeFile turn a file's bytes into its struct and back, byte
 * for byte. Consumers: the map document (w3_mapdoc.c), tools/maptool.c and the editor. Formats are described field by
 * field in docs/games/warcraft-3/file-formats/map.md. */

#define W3E_MAGIC MAKEFOURCC('W', '3', 'E', '!') // war3map.w3e's first four bytes
#define DOO_MAGIC MAKEFOURCC('W', '3', 'd', 'o') // war3map.doo's and war3mapUnits.doo's
#define WPM_MAGIC MAKEFOURCC('M', 'P', '3', 'W') // war3map.wpm's

/* Layout choices a file does not record itself; the map document derives them from war3map.w3i and keeps the one
 * that reads the file exactly. */
enum {
    W3L_EXT = 1,   /* object data: each modification carries level and data-pointer words (w3a, w3q, w3d) */
    W3L_SKIN = 2,  /* placements: a skin rawcode follows the scale (maps saved by 1.32+) */
    W3L_LOCAL = 4, /* cameras: local pitch, yaw and roll before the name (maps saved by 1.31+) */
};

/* Every decoded file starts with this: the bytes after its last field (normally none) and its layout bits. */
typedef struct {
    ARRAY(uint8_t, tail);
    uint32_t layout;
} w3FileHead_t;

/* ---- war3map.w3i: map properties, formats 18 (RoC), 25 (TFT), 28 to 33 (1.31 and later) ---- */
typedef struct {
    uint32_t number, type, race, flags;
    char *name;
    float start[2];
    uint32_t allyLow, allyHigh;
    uint32_t enemyLow, enemyHigh; /* format 31+ */
} w3iPlayer_t;

typedef struct {
    uint32_t flags, players;
    char *name;
} w3iForce_t;

typedef struct { uint32_t players, id, level, avail; } w3iUpgrade_t;
typedef struct { uint32_t players, id; } w3iTech_t;

typedef struct {
    uint32_t chance;
    ARRAY(uint32_t, ids); /* one rawcode per column of the table */
} w3iUnitRow_t;

typedef struct {
    uint32_t number;
    char *name;
    uint32_t columns;
    ARRAY(uint32_t, kinds); /* per column: 0 unit, 1 building, 2 item */
    ARRAY(w3iUnitRow_t, rows);
} w3iUnitTable_t;

typedef struct { uint32_t chance, id; } w3iItem_t;
typedef struct { ARRAY(w3iItem_t, items); } w3iItemSet_t;

typedef struct {
    uint32_t number;
    char *name;
    ARRAY(w3iItemSet_t, sets);
} w3iItemTable_t;

typedef struct {
    w3FileHead_t head;
    uint32_t format, saves, editor;
    uint32_t game[4]; /* format 28+: major, minor, patch, build of the game that saved it */
    char *name, *author, *desc, *players;
    float camera[8];
    int32_t margins[4]; /* left, right, bottom, top: tiles outside the playable area */
    uint32_t width, height, flags;
    uint8_t ground;
    uint32_t background; /* 18: campaign background; 25+: loading screen number */
    char *loadModel, *loadText, *loadTitle, *loadSub;
    uint32_t dataset;    /* 18: loading screen number; 25+: game data set */
    char *prolModel, *prolText, *prolTitle, *prolSub;
    uint32_t fogStyle;
    float fogStart, fogEnd, fogDense;
    uint8_t fogColor[4];
    uint32_t weather;
    char *soundEnv;
    uint8_t light;
    uint8_t water[4];
    uint32_t script;            /* 28+: 0 JASS, 1 Lua */
    uint32_t modes, dataVer;    /* 31+ */
    uint32_t zoomDef, zoomMax;  /* 32+ */
    uint32_t zoomMin;           /* 33+ */
    ARRAY(w3iPlayer_t, playerList);
    ARRAY(w3iForce_t, forces);
    bool hasUpg, hasTech, hasUnits, hasItems; /* trailing tables present: some maps end after the forces */
    ARRAY(w3iUpgrade_t, upgrades);
    ARRAY(w3iTech_t, techs);
    ARRAY(w3iUnitTable_t, unitTables);
    ARRAY(w3iItemTable_t, itemTables); /* 25+ */
} w3iFile_t;

/* ---- war3map.w3e: terrain ---- */
#pragma pack(push, 1)
typedef struct {
    uint16_t height;  /* 0x2000 is ground zero */
    uint16_t water;   /* water level in the low 14 bits, map edge flag 0x4000 */
    uint8_t ground;   /* low nibble ground tile, high nibble ramp/blight/water/boundary flags */
    uint8_t detail;   /* ground variation and cliff variation */
    uint8_t cliff;    /* high nibble cliff tile, low nibble layer height */
} w3eVertex_t;

typedef struct {
    uint16_t height, water, ground; /* version 12: 6 ground bits and 10 flag bits */
    uint8_t detail, cliff;
} w3eVertex12_t;

typedef struct { uint32_t id, z, x, y; } dooSpecial_t;  /* a terrain doodad on a w3e vertex */
typedef struct { uint32_t type, x, y; uint8_t color[4]; } mmpIcon_t;
#pragma pack(pop)

typedef struct {
    w3FileHead_t head;
    uint32_t magic, version;
    uint8_t tileset;
    uint32_t custom;
    ARRAY(uint32_t, grounds);
    ARRAY(uint32_t, cliffs);
    uint32_t width, height;
    float center[2];
    ARRAY(w3eVertex_t, verts);     /* version 11 */
    ARRAY(w3eVertex12_t, verts12); /* version 12 */
} w3eFile_t;

/* Where a TerrainArt table's id names its tileset: a ground tile's first letter (Terrain.slk's Ldrt), a cliff type's
 * second (CliffTypes.slk's CLdi). A map whose war3map.w3e is not custom lists exactly its tileset's tiles and cliff
 * types, in the tables' order (maptool -tileset; docs/editor/tileset.md). */
typedef enum { W3_TILESET_TILE = 0, W3_TILESET_CLIFF = 1 } w3TilesetAt_t;
static inline bool W3_InTileset(uint32_t id, uint8_t tileset, w3TilesetAt_t at) {
    return (uint8_t)(id >> (8 * at)) == tileset;
}

/* ---- war3map.doo and war3mapUnits.doo: placements ---- */
typedef struct { uint32_t id, chance; } dooDrop_t;
typedef struct { ARRAY(dooDrop_t, items); } dooDropSet_t;

typedef struct {
    uint32_t id, variation;
    float pos[3], angle, scale[3];
    uint32_t skin;
    uint8_t flags, life;
    uint32_t dropTable;           /* version 8 */
    ARRAY(dooDropSet_t, drops);   /* version 8 */
    uint32_t editorId;
} dooDoodad_t;

typedef struct {
    w3FileHead_t head;
    uint32_t magic, version, subver;
    ARRAY(dooDoodad_t, doodads);
    bool hasSpecial;
    uint32_t specialVer;
    ARRAY(dooSpecial_t, specials);
} dooFile_t;

typedef struct { uint32_t slot, id; } dooInventory_t;
typedef struct { uint32_t id, active, level; } dooAbility_t;

typedef struct {
    uint32_t id, variation;
    float pos[3], angle, scale[3];
    uint32_t skin;
    uint8_t flags;
    uint32_t player;
    uint8_t unknown[2];
    int32_t life, mana;
    uint32_t dropTable;            /* subversion 11 */
    ARRAY(dooDropSet_t, drops);
    uint32_t gold;
    float acquire;
    uint32_t level;
    uint32_t stats[3];             /* subversion 11: strength, agility, intelligence */
    ARRAY(dooInventory_t, items);
    ARRAY(dooAbility_t, abilities);
    uint32_t random;               /* 0 any of a level, 1 from a w3i group, 2 from its own table; any other value
                                    * (-1, or 641 on a gold mine of the retail (4)Roundabout) carries no data */
    uint32_t randLevel;            /* random 0: level (24 bits) and item class */
    uint32_t randGroup, randPos;   /* random 1 */
    ARRAY(dooDrop_t, randTable);   /* random 2 */
    uint32_t color, waygate, editorId;
} dooUnit_t;

typedef struct {
    w3FileHead_t head;
    uint32_t magic, version, subver;
    ARRAY(dooUnit_t, units);
} unitsFile_t;

/* ---- war3map.w3r: regions ---- */
typedef struct {
    float rect[4]; /* left, bottom, right, top */
    char *name;
    uint32_t index, weather;
    char *sound;
    uint8_t color[4]; /* blue, green, red, end byte */
} w3rRegion_t;

typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(w3rRegion_t, regions);
} w3rFile_t;

/* ---- war3map.w3c: cameras ---- */
typedef struct {
    float target[2], zoffset, rotation, aoa, distance, roll, fov, farz, nearz;
    float local[3]; /* W3L_LOCAL */
    char *name;
} w3cCamera_t;

typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(w3cCamera_t, cameras);
} w3cFile_t;

/* ---- war3map.w3s: sounds, version 1 ---- */
typedef struct {
    char *name, *path, *eax;
    uint32_t flags, fadeIn, fadeOut;
    int32_t volume;
    float pitch, pitchVar;
    int32_t priority, channel;
    float minDist, maxDist, cutoff, coneIn, coneOut;
    int32_t coneVol;
    float coneDir[3];
} w3sSound_t;

typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(w3sSound_t, sounds);
} w3sFile_t;

/* ---- war3map.imp: imported files ---- */
typedef struct {
    uint8_t flags; /* 5 or 8: under war3mapImported\, 10 or 13: the path as written */
    char *path;
} impEntry_t;

typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(impEntry_t, files);
} impFile_t;

/* ---- war3map.mmp: minimap icons ---- */
typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(mmpIcon_t, icons);
} mmpFile_t;

/* ---- war3map.wpm: pathing cells, war3map.shd: shadow cells, war3map.j: script text ---- */
typedef struct {
    w3FileHead_t head;
    uint32_t magic, version, width, height;
    ARRAY(uint8_t, cells);
} wpmFile_t;

typedef struct {
    w3FileHead_t head;
    ARRAY(uint8_t, bytes);
} blobFile_t;

/* ---- war3map.w3u, w3t, w3b, w3d, w3a, w3h, w3q: object data ---- */
typedef enum { OBJ_INT, OBJ_REAL, OBJ_UNREAL, OBJ_STRING } objType_t;

typedef struct {
    uint32_t id, type, level, pointer; /* level and pointer: W3L_EXT */
    union { int32_t i; float f; char *s; } value;
    uint32_t end;
} objMod_t;

typedef struct {
    uint32_t flag; /* version 3 */
    ARRAY(objMod_t, mods);
} objSet_t;

typedef struct {
    uint32_t base, id; /* id is 0 for a changed standard object */
    ARRAY(objSet_t, sets); /* versions 1 and 2 hold one set */
} objRecord_t;

typedef struct {
    w3FileHead_t head;
    uint32_t version;
    ARRAY(objRecord_t, original);
    ARRAY(objRecord_t, custom);
} objFile_t;

/* ---- war3map.wts: trigger strings ---- */
typedef struct {
    char *lead;  /* everything from the previous entry up to the text: "STRING 1", a comment, "{" and its newline */
    char *text;  /* the string itself, without the newline before "}" */
    char *close; /* the newline and "}" */
    uint32_t id;
} wtsString_t;

typedef struct {
    w3FileHead_t head; /* tail: whatever follows the last "}" */
    ARRAY(wtsString_t, strings);
} wtsFile_t;

/* Every map file with a codec. W3F_RAW is any other file, kept byte for byte. */
typedef enum {
    W3F_RAW,
    W3F_W3I,
    W3F_W3E,
    W3F_DOO,
    W3F_UNITS,
    W3F_W3R,
    W3F_W3C,
    W3F_W3S,
    W3F_WTS,
    W3F_J,
    W3F_WPM,
    W3F_SHD,
    W3F_W3U,
    W3F_W3T,
    W3F_W3B,
    W3F_W3D,
    W3F_W3A,
    W3F_W3H,
    W3F_W3Q,
    W3F_IMP,
    W3F_MMP,
    W3F_WTG, /* war3map.wtg and war3map.wct are held as their bytes: w3_triggers.c reads both as one */
    W3F_WCT,
    W3F_MISC, /* war3mapMisc.txt and war3mapSkin.txt: text, edited a key at a time (w3_misc.h) */
    W3F_SKIN,
    W3F_COUNT
} w3FileKind_t;

/* What the other files need to know from war3map.w3i to pick their layouts. */
typedef struct {
    uint32_t format; /* w3i format, 0 without a w3i */
    uint32_t game;   /* major * 100 + minor of the game that saved the map (format 28+), else 0 */
} w3MapCtx_t;

w3FileKind_t W3_FileKind(cstring_t path);
cstring_t W3_FileKindName(w3FileKind_t kind);
w3MapCtx_t W3_MapContext(w3iFile_t const *info);

/* Decode a file into a new struct of its kind; NULL with the reason in err when its bytes do not fit the format. */
void *W3_DecodeFile(w3FileKind_t kind, uint8_t const *data, uint32_t size, w3MapCtx_t const *ctx, char *err,
                    size_t errsz);
/* Encode a decoded file; *out is malloc'ed. */
bool W3_EncodeFile(w3FileKind_t kind, void const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz);
void W3_FreeFile(w3FileKind_t kind, void *file);
/* Free what one record of a placement file (W3F_DOO: dooDoodad_t, W3F_UNITS: dooUnit_t) holds, not the record. */
void W3_ReleaseRecord(w3FileKind_t kind, void *rec);
/* A deep copy of one placement record of file into copy (freed by W3_ReleaseRecord), and whether two records of file
 * write the same bytes: the editor's properties dialogs edit a copy and make an edit only of a change. */
bool W3_CopyRecord(w3FileKind_t kind, void const *file, void const *rec, void *copy);
bool W3_SameRecord(w3FileKind_t kind, void const *file, void const *a, void const *b);

#endif
