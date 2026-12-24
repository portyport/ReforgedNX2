#include "games/warcraft-3/common/w3_mapfiles.h"
#include <ctype.h>
#include <stdlib.h>

#define W3_SKIN_GAME 132  // major*100+minor; 1.32 added a skin rawcode to every placement (see world_placements.inc)
#define W3_LOCAL_GAME 131 // major*100+minor; 1.31 added local pitch, yaw and roll to cameras

static bool OBJ_Value(mcIO_t *io, void *rec);
static void OBJ_FreeValue(void *rec);
static bool WTS_Strings(mcIO_t *io, void *rec);
static void WTS_Free(void *rec);

/* ---- war3map.w3i ---- */
#define I_GE(v) MC_IF(MC_ROOT, w3iFile_t, format, MC_GE, v)
#define I_HAS(f) MC_IF(MC_ROOT, w3iFile_t, f, MC_SET, 0)

static mcField_t const w3i_player[] = {
    MC_ROW(w3iPlayer_t, number, MC_U32),
    MC_ROW(w3iPlayer_t, type, MC_U32),
    MC_ROW(w3iPlayer_t, race, MC_U32),
    MC_ROW(w3iPlayer_t, flags, MC_U32),
    MC_ROW(w3iPlayer_t, name, MC_STR),
    MC_ROW(w3iPlayer_t, start, MC_F32, .count = 2),
    MC_ROW(w3iPlayer_t, allyLow, MC_U32),
    MC_ROW(w3iPlayer_t, allyHigh, MC_U32),
    MC_ROW(w3iPlayer_t, enemyLow, MC_U32, I_GE(31)),
    MC_ROW(w3iPlayer_t, enemyHigh, MC_U32, I_GE(31)),
    MC_ENDROW,
};

static mcField_t const w3i_force[] = {
    MC_ROW(w3iForce_t, flags, MC_U32),
    MC_ROW(w3iForce_t, players, MC_U32),
    MC_ROW(w3iForce_t, name, MC_STR),
    MC_ENDROW,
};

static mcField_t const w3i_upgrade[] = {
    MC_ROW(w3iUpgrade_t, players, MC_U32),
    MC_ROW(w3iUpgrade_t, id, MC_U32),
    MC_ROW(w3iUpgrade_t, level, MC_U32),
    MC_ROW(w3iUpgrade_t, avail, MC_U32),
    MC_ENDROW,
};

static mcField_t const w3i_tech[] = {
    MC_ROW(w3iTech_t, players, MC_U32),
    MC_ROW(w3iTech_t, id, MC_U32),
    MC_ENDROW,
};

static mcField_t const w3i_unit_row[] = {
    MC_ROW(w3iUnitRow_t, chance, MC_U32),
    MC_ARR(w3iUnitRow_t, ids, MC_RAW, MC_N_FIELD, 4, MC_REF(MC_PARENT, w3iUnitTable_t, columns)),
    MC_ENDROW,
};

static mcField_t const w3i_unit_table[] = {
    MC_ROW(w3iUnitTable_t, number, MC_U32),
    MC_ROW(w3iUnitTable_t, name, MC_STR),
    MC_ROW(w3iUnitTable_t, columns, MC_U32),
    MC_ARR(w3iUnitTable_t, kinds, MC_RAW, MC_N_FIELD, 4, MC_REF(MC_SELF, w3iUnitTable_t, columns)),
    MC_ARR(w3iUnitTable_t, rows, MC_LIST, MC_N_U32, sizeof(w3iUnitRow_t), .sub = w3i_unit_row),
    MC_ENDROW,
};

static mcField_t const w3i_item_set[] = {
    MC_ARR(w3iItemSet_t, items, MC_RAW, MC_N_U32, sizeof(w3iItem_t)),
    MC_ENDROW,
};

static mcField_t const w3i_item_table[] = {
    MC_ROW(w3iItemTable_t, number, MC_U32),
    MC_ROW(w3iItemTable_t, name, MC_STR),
    MC_ARR(w3iItemTable_t, sets, MC_LIST, MC_N_U32, sizeof(w3iItemSet_t), .sub = w3i_item_set),
    MC_ENDROW,
};

static mcField_t const w3i_file[] = {
    MC_ROW(w3iFile_t, format, MC_U32),
    MC_ROW(w3iFile_t, saves, MC_U32),
    MC_ROW(w3iFile_t, editor, MC_U32),
    MC_ROW(w3iFile_t, game, MC_U32, .count = 4, I_GE(28)),
    MC_ROW(w3iFile_t, name, MC_STR),
    MC_ROW(w3iFile_t, author, MC_STR),
    MC_ROW(w3iFile_t, desc, MC_STR),
    MC_ROW(w3iFile_t, players, MC_STR),
    MC_ROW(w3iFile_t, camera, MC_F32, .count = 8),
    MC_ROW(w3iFile_t, margins, MC_U32, .count = 4),
    MC_ROW(w3iFile_t, width, MC_U32),
    MC_ROW(w3iFile_t, height, MC_U32),
    MC_ROW(w3iFile_t, flags, MC_U32),
    MC_ROW(w3iFile_t, ground, MC_U8),
    MC_ROW(w3iFile_t, background, MC_U32),
    MC_ROW(w3iFile_t, loadModel, MC_STR, I_GE(25)),
    MC_ROW(w3iFile_t, loadText, MC_STR),
    MC_ROW(w3iFile_t, loadTitle, MC_STR),
    MC_ROW(w3iFile_t, loadSub, MC_STR),
    MC_ROW(w3iFile_t, dataset, MC_U32),
    MC_ROW(w3iFile_t, prolModel, MC_STR, I_GE(25)),
    MC_ROW(w3iFile_t, prolText, MC_STR),
    MC_ROW(w3iFile_t, prolTitle, MC_STR),
    MC_ROW(w3iFile_t, prolSub, MC_STR),
    MC_ROW(w3iFile_t, fogStyle, MC_U32, I_GE(25)),
    MC_ROW(w3iFile_t, fogStart, MC_F32, I_GE(25)),
    MC_ROW(w3iFile_t, fogEnd, MC_F32, I_GE(25)),
    MC_ROW(w3iFile_t, fogDense, MC_F32, I_GE(25)),
    MC_ROW(w3iFile_t, fogColor, MC_U8, .count = 4, I_GE(25)),
    MC_ROW(w3iFile_t, weather, MC_U32, I_GE(25)),
    MC_ROW(w3iFile_t, soundEnv, MC_STR, I_GE(25)),
    MC_ROW(w3iFile_t, light, MC_U8, I_GE(25)),
    MC_ROW(w3iFile_t, water, MC_U8, .count = 4, I_GE(25)),
    MC_ROW(w3iFile_t, script, MC_U32, I_GE(28)),
    MC_ROW(w3iFile_t, modes, MC_U32, I_GE(31)),
    MC_ROW(w3iFile_t, dataVer, MC_U32, I_GE(31)),
    MC_ROW(w3iFile_t, zoomDef, MC_U32, I_GE(32)),
    MC_ROW(w3iFile_t, zoomMax, MC_U32, I_GE(32)),
    MC_ROW(w3iFile_t, zoomMin, MC_U32, I_GE(33)),
    MC_ARR(w3iFile_t, playerList, MC_LIST, MC_N_U32, sizeof(w3iPlayer_t), .sub = w3i_player),
    MC_ARR(w3iFile_t, forces, MC_LIST, MC_N_U32, sizeof(w3iForce_t), .sub = w3i_force),
    MC_ROW(w3iFile_t, hasUpg, MC_HAS, .count = 4),
    MC_ARR(w3iFile_t, upgrades, MC_LIST, MC_N_U32, sizeof(w3iUpgrade_t), .sub = w3i_upgrade, I_HAS(hasUpg)),
    MC_ROW(w3iFile_t, hasTech, MC_HAS, .count = 4),
    MC_ARR(w3iFile_t, techs, MC_LIST, MC_N_U32, sizeof(w3iTech_t), .sub = w3i_tech, I_HAS(hasTech)),
    MC_ROW(w3iFile_t, hasUnits, MC_HAS, .count = 4),
    MC_ARR(w3iFile_t, unitTables, MC_LIST, MC_N_U32, sizeof(w3iUnitTable_t), .sub = w3i_unit_table, I_HAS(hasUnits)),
    MC_ROW(w3iFile_t, hasItems, MC_HAS, .count = 4, I_GE(25)),
    MC_ARR(w3iFile_t, itemTables, MC_LIST, MC_N_U32, sizeof(w3iItemTable_t), .sub = w3i_item_table, I_HAS(hasItems)),
    MC_ENDROW,
};

/* ---- war3map.w3e ---- */
#define W3E_V(o, v) MC_IF(MC_ROOT, w3eFile_t, version, o, v)
#define W3E_AREA MC_AREA(w3eFile_t, width, height)

static mcField_t const w3e_file[] = {
    MC_ROW(w3eFile_t, magic, MC_U32),
    MC_ROW(w3eFile_t, magic, MC_CHECK, MC_IF(MC_ROOT, w3eFile_t, magic, MC_EQ, W3E_MAGIC)),
    MC_ROW(w3eFile_t, version, MC_U32),
    MC_ROW(w3eFile_t, version, MC_CHECK, W3E_V(MC_GE, 11)),
    MC_ROW(w3eFile_t, version, MC_CHECK, W3E_V(MC_LT, 13)),
    MC_ROW(w3eFile_t, tileset, MC_U8),
    MC_ROW(w3eFile_t, custom, MC_U32),
    MC_ARR(w3eFile_t, grounds, MC_RAW, MC_N_U32, 4),
    MC_ARR(w3eFile_t, cliffs, MC_RAW, MC_N_U32, 4),
    MC_ROW(w3eFile_t, width, MC_U32),
    MC_ROW(w3eFile_t, height, MC_U32),
    MC_ROW(w3eFile_t, center, MC_F32, .count = 2),
    MC_ARR(w3eFile_t, verts, MC_RAW, MC_N_AREA, sizeof(w3eVertex_t), W3E_AREA, W3E_V(MC_LT, 12)),
    MC_ARR(w3eFile_t, verts12, MC_RAW, MC_N_AREA, sizeof(w3eVertex12_t), W3E_AREA, W3E_V(MC_GE, 12)),
    MC_ENDROW,
};

/* ---- war3map.doo and war3mapUnits.doo ---- */
static mcField_t const doo_drop_set[] = {
    MC_ARR(dooDropSet_t, items, MC_RAW, MC_N_U32, sizeof(dooDrop_t)),
    MC_ENDROW,
};

#define DOO_GE(v) MC_IF(MC_ROOT, dooFile_t, version, MC_GE, v)
#define DOO_SKIN MC_IF(MC_ROOT, dooFile_t, head.layout, MC_BIT, W3L_SKIN)
#define DOO_SPECIAL MC_IF(MC_ROOT, dooFile_t, hasSpecial, MC_SET, 0)

static mcField_t const doo_doodad[] = {
    MC_ROW(dooDoodad_t, id, MC_U32),
    MC_ROW(dooDoodad_t, variation, MC_U32),
    MC_ROW(dooDoodad_t, pos, MC_F32, .count = 3),
    MC_ROW(dooDoodad_t, angle, MC_F32),
    MC_ROW(dooDoodad_t, scale, MC_F32, .count = 3),
    MC_ROW(dooDoodad_t, skin, MC_U32, DOO_SKIN),
    MC_ROW(dooDoodad_t, flags, MC_U8),
    MC_ROW(dooDoodad_t, life, MC_U8),
    MC_ROW(dooDoodad_t, dropTable, MC_U32, DOO_GE(8)),
    MC_ARR(dooDoodad_t, drops, MC_LIST, MC_N_U32, sizeof(dooDropSet_t), .sub = doo_drop_set, DOO_GE(8)),
    MC_ROW(dooDoodad_t, editorId, MC_U32),
    MC_ENDROW,
};

/* Versions 7 (RoC) and 8 (TFT); Reforged's 13 interleaves empty slots and stays a raw file. */
#define DOO_HEADER(T) \
    MC_ROW(T, magic, MC_U32), \
    MC_ROW(T, magic, MC_CHECK, MC_IF(MC_ROOT, T, magic, MC_EQ, DOO_MAGIC)), \
    MC_ROW(T, version, MC_U32), \
    MC_ROW(T, version, MC_CHECK, MC_IF(MC_ROOT, T, version, MC_GE, 7)), \
    MC_ROW(T, version, MC_CHECK, MC_IF(MC_ROOT, T, version, MC_LT, 9)), \
    MC_ROW(T, subver, MC_U32)

static mcField_t const doo_file[] = {
    DOO_HEADER(dooFile_t),
    MC_ARR(dooFile_t, doodads, MC_LIST, MC_N_U32, sizeof(dooDoodad_t), .sub = doo_doodad),
    MC_ROW(dooFile_t, hasSpecial, MC_HAS, .count = 8),
    MC_ROW(dooFile_t, specialVer, MC_U32, DOO_SPECIAL),
    MC_ARR(dooFile_t, specials, MC_RAW, MC_N_U32, sizeof(dooSpecial_t), DOO_SPECIAL),
    MC_ENDROW,
};

#define UNIT_SUB11 MC_IF(MC_ROOT, unitsFile_t, subver, MC_GE, 11)
#define UNIT_RANDOM(v) MC_IF(MC_SELF, dooUnit_t, random, MC_EQ, v)

static mcField_t const doo_unit[] = {
    MC_ROW(dooUnit_t, id, MC_U32),
    MC_ROW(dooUnit_t, variation, MC_U32),
    MC_ROW(dooUnit_t, pos, MC_F32, .count = 3),
    MC_ROW(dooUnit_t, angle, MC_F32),
    MC_ROW(dooUnit_t, scale, MC_F32, .count = 3),
    MC_ROW(dooUnit_t, skin, MC_U32, MC_IF(MC_ROOT, unitsFile_t, head.layout, MC_BIT, W3L_SKIN)),
    MC_ROW(dooUnit_t, flags, MC_U8),
    MC_ROW(dooUnit_t, player, MC_U32),
    MC_ROW(dooUnit_t, unknown, MC_U8, .count = 2),
    MC_ROW(dooUnit_t, life, MC_U32),
    MC_ROW(dooUnit_t, mana, MC_U32),
    MC_ROW(dooUnit_t, dropTable, MC_U32, UNIT_SUB11),
    MC_ARR(dooUnit_t, drops, MC_LIST, MC_N_U32, sizeof(dooDropSet_t), .sub = doo_drop_set),
    MC_ROW(dooUnit_t, gold, MC_U32),
    MC_ROW(dooUnit_t, acquire, MC_F32),
    MC_ROW(dooUnit_t, level, MC_U32),
    MC_ROW(dooUnit_t, stats, MC_U32, .count = 3, UNIT_SUB11),
    MC_ARR(dooUnit_t, items, MC_RAW, MC_N_U32, sizeof(dooInventory_t)),
    MC_ARR(dooUnit_t, abilities, MC_RAW, MC_N_U32, sizeof(dooAbility_t)),
    MC_ROW(dooUnit_t, random, MC_U32),
    MC_ROW(dooUnit_t, randLevel, MC_U32, UNIT_RANDOM(0)),
    MC_ROW(dooUnit_t, randGroup, MC_U32, UNIT_RANDOM(1)),
    MC_ROW(dooUnit_t, randPos, MC_U32, UNIT_RANDOM(1)),
    MC_ARR(dooUnit_t, randTable, MC_RAW, MC_N_U32, sizeof(dooDrop_t), UNIT_RANDOM(2)),
    MC_ROW(dooUnit_t, color, MC_U32),
    MC_ROW(dooUnit_t, waygate, MC_U32),
    MC_ROW(dooUnit_t, editorId, MC_U32),
    MC_ENDROW,
};

static mcField_t const units_file[] = {
    DOO_HEADER(unitsFile_t),
    MC_ARR(unitsFile_t, units, MC_LIST, MC_N_U32, sizeof(dooUnit_t), .sub = doo_unit),
    MC_ENDROW,
};

/* ---- war3map.w3r, w3c, w3s, imp, mmp ---- */
static mcField_t const w3r_region[] = {
    MC_ROW(w3rRegion_t, rect, MC_F32, .count = 4),
    MC_ROW(w3rRegion_t, name, MC_STR),
    MC_ROW(w3rRegion_t, index, MC_U32),
    MC_ROW(w3rRegion_t, weather, MC_U32),
    MC_ROW(w3rRegion_t, sound, MC_STR),
    MC_ROW(w3rRegion_t, color, MC_U8, .count = 4),
    MC_ENDROW,
};

static mcField_t const w3r_file[] = {
    MC_ROW(w3rFile_t, version, MC_U32),
    MC_ROW(w3rFile_t, version, MC_CHECK, MC_IF(MC_ROOT, w3rFile_t, version, MC_EQ, 5)),
    MC_ARR(w3rFile_t, regions, MC_LIST, MC_N_U32, sizeof(w3rRegion_t), .sub = w3r_region),
    MC_ENDROW,
};

static mcField_t const w3c_camera[] = {
    MC_ROW(w3cCamera_t, target, MC_F32, .count = 2),
    MC_ROW(w3cCamera_t, zoffset, MC_F32),
    MC_ROW(w3cCamera_t, rotation, MC_F32),
    MC_ROW(w3cCamera_t, aoa, MC_F32),
    MC_ROW(w3cCamera_t, distance, MC_F32),
    MC_ROW(w3cCamera_t, roll, MC_F32),
    MC_ROW(w3cCamera_t, fov, MC_F32),
    MC_ROW(w3cCamera_t, farz, MC_F32),
    MC_ROW(w3cCamera_t, nearz, MC_F32),
    MC_ROW(w3cCamera_t, local, MC_F32, .count = 3, MC_IF(MC_ROOT, w3cFile_t, head.layout, MC_BIT, W3L_LOCAL)),
    MC_ROW(w3cCamera_t, name, MC_STR),
    MC_ENDROW,
};

static mcField_t const w3c_file[] = {
    MC_ROW(w3cFile_t, version, MC_U32),
    MC_ROW(w3cFile_t, version, MC_CHECK, MC_IF(MC_ROOT, w3cFile_t, version, MC_EQ, 0)),
    MC_ARR(w3cFile_t, cameras, MC_LIST, MC_N_U32, sizeof(w3cCamera_t), .sub = w3c_camera),
    MC_ENDROW,
};

static mcField_t const w3s_sound[] = {
    MC_ROW(w3sSound_t, name, MC_STR),
    MC_ROW(w3sSound_t, path, MC_STR),
    MC_ROW(w3sSound_t, eax, MC_STR),
    MC_ROW(w3sSound_t, flags, MC_U32),
    MC_ROW(w3sSound_t, fadeIn, MC_U32),
    MC_ROW(w3sSound_t, fadeOut, MC_U32),
    MC_ROW(w3sSound_t, volume, MC_U32),
    MC_ROW(w3sSound_t, pitch, MC_F32),
    MC_ROW(w3sSound_t, pitchVar, MC_F32),
    MC_ROW(w3sSound_t, priority, MC_U32),
    MC_ROW(w3sSound_t, channel, MC_U32),
    MC_ROW(w3sSound_t, minDist, MC_F32),
    MC_ROW(w3sSound_t, maxDist, MC_F32),
    MC_ROW(w3sSound_t, cutoff, MC_F32),
    MC_ROW(w3sSound_t, coneIn, MC_F32),
    MC_ROW(w3sSound_t, coneOut, MC_F32),
    MC_ROW(w3sSound_t, coneVol, MC_U32),
    MC_ROW(w3sSound_t, coneDir, MC_F32, .count = 3),
    MC_ENDROW,
};

static mcField_t const w3s_file[] = {
    MC_ROW(w3sFile_t, version, MC_U32),
    MC_ROW(w3sFile_t, version, MC_CHECK, MC_IF(MC_ROOT, w3sFile_t, version, MC_EQ, 1)),
    MC_ARR(w3sFile_t, sounds, MC_LIST, MC_N_U32, sizeof(w3sSound_t), .sub = w3s_sound),
    MC_ENDROW,
};

static mcField_t const imp_entry[] = {
    MC_ROW(impEntry_t, flags, MC_U8),
    MC_ROW(impEntry_t, path, MC_STR),
    MC_ENDROW,
};

static mcField_t const imp_file[] = {
    MC_ROW(impFile_t, version, MC_U32),
    MC_ARR(impFile_t, files, MC_LIST, MC_N_U32, sizeof(impEntry_t), .sub = imp_entry),
    MC_ENDROW,
};

static mcField_t const mmp_file[] = {
    MC_ROW(mmpFile_t, version, MC_U32),
    MC_ARR(mmpFile_t, icons, MC_RAW, MC_N_U32, sizeof(mmpIcon_t)),
    MC_ENDROW,
};

/* ---- war3map.wpm, shd, j, wts ---- */
static mcField_t const wpm_file[] = {
    MC_ROW(wpmFile_t, magic, MC_U32),
    MC_ROW(wpmFile_t, magic, MC_CHECK, MC_IF(MC_ROOT, wpmFile_t, magic, MC_EQ, WPM_MAGIC)),
    MC_ROW(wpmFile_t, version, MC_U32),
    MC_ROW(wpmFile_t, width, MC_U32),
    MC_ROW(wpmFile_t, height, MC_U32),
    MC_ARR(wpmFile_t, cells, MC_RAW, MC_N_AREA, 1, MC_AREA(wpmFile_t, width, height)),
    MC_ENDROW,
};

static mcField_t const blob_file[] = {
    MC_ARR(blobFile_t, bytes, MC_RAW, MC_N_REST, 1),
    MC_ENDROW,
};

/* The byte order marks a war3map.wts may start with: UTF-8's own, and its three bytes re-encoded as UTF-8 through a
 * Windows code page, as localized Blizzard maps carry them (CP1252 in 76 of the 187 German 1.29.2 maps, CP1250 in the
 * Polish ones; menu_map_data.c's UI_MapRemoveBom). The STRING line after the mark is an entry: the maps' war3map.w3i
 * refer to it (RagingStream.w3x's name is TRIGSTR_001). */
static struct { uint8_t len; char const *bytes; } const wts_boms[] = {
    { 3, "\xEF\xBB\xBF" },
    { 6, "\xC3\xAF\xC2\xBB\xC2\xBF" },
    { 6, "\xC4\x8F\xC2\xBB\xC5\xBC" },
};

static mcField_t const wts_file[] = {
    { .name = "strings", .type = MC_CALL, .call = WTS_Strings, .release = WTS_Free },
    MC_ENDROW,
};

/* ---- object data: w3u, w3t, w3b, w3d, w3a, w3h, w3q ---- */
#define OBJ_V3 MC_IF(MC_ROOT, objFile_t, version, MC_GE, 3)
#define OBJ_V12 MC_IF(MC_ROOT, objFile_t, version, MC_LT, 3)

static mcField_t const obj_mod[] = {
    MC_ROW(objMod_t, id, MC_U32),
    MC_ROW(objMod_t, type, MC_U32),
    MC_ROW(objMod_t, level, MC_U32, MC_IF(MC_ROOT, objFile_t, head.layout, MC_BIT, W3L_EXT)),
    MC_ROW(objMod_t, pointer, MC_U32, MC_IF(MC_ROOT, objFile_t, head.layout, MC_BIT, W3L_EXT)),
    { .name = "value", .type = MC_CALL, .call = OBJ_Value, .release = OBJ_FreeValue },
    MC_ROW(objMod_t, end, MC_U32),
    MC_ENDROW,
};

static mcField_t const obj_set[] = {
    MC_ROW(objSet_t, flag, MC_U32, OBJ_V3),
    MC_ARR(objSet_t, mods, MC_LIST, MC_N_U32, sizeof(objMod_t), .sub = obj_mod),
    MC_ENDROW,
};

static mcField_t const obj_record[] = {
    MC_ROW(objRecord_t, base, MC_U32),
    MC_ROW(objRecord_t, id, MC_U32),
    MC_ARR(objRecord_t, sets, MC_LIST, MC_N_U32, sizeof(objSet_t), .sub = obj_set, OBJ_V3),
    MC_ARR(objRecord_t, sets, MC_LIST, MC_N_ONE, sizeof(objSet_t), .sub = obj_set, OBJ_V12),
    MC_ENDROW,
};

static mcField_t const obj_file[] = {
    MC_ROW(objFile_t, version, MC_U32),
    MC_ROW(objFile_t, version, MC_CHECK, MC_IF(MC_ROOT, objFile_t, version, MC_GE, 1)),
    MC_ROW(objFile_t, version, MC_CHECK, MC_IF(MC_ROOT, objFile_t, version, MC_LT, 4)),
    MC_ARR(objFile_t, original, MC_LIST, MC_N_U32, sizeof(objRecord_t), .sub = obj_record),
    MC_ARR(objFile_t, custom, MC_LIST, MC_N_U32, sizeof(objRecord_t), .sub = obj_record),
    MC_ENDROW,
};

/* Layout choices: the one war3map.w3i or the file's own version implies first, then `alt` flipped when the first does
 * not read the file exactly. */
static uint32_t W3_SkinHint(w3MapCtx_t const *ctx, uint8_t const *data, uint32_t size) {
    (void)data, (void)size;
    return ctx->format >= 28 && ctx->game >= W3_SKIN_GAME ? W3L_SKIN : 0;
}

static uint32_t W3_LocalHint(w3MapCtx_t const *ctx, uint8_t const *data, uint32_t size) {
    (void)data, (void)size;
    return ctx->format >= 28 && ctx->game >= W3_LOCAL_GAME ? W3L_LOCAL : 0;
}

static uint32_t W3_ExtHint(w3MapCtx_t const *ctx, uint8_t const *data, uint32_t size) {
    (void)ctx, (void)data, (void)size;
    return W3L_EXT;
}

/* war3map.w3d of version 1 (the retail TFT campaign) has no level and data-pointer words; version 2 (maps saved by
 * later World Editors, e.g. the Scenario maps of the 1.29 install) has them, as world_placements.inc reads it. */
static uint32_t W3_DoodadExtHint(w3MapCtx_t const *ctx, uint8_t const *data, uint32_t size) {
    uint32_t version = 0;
    (void)ctx;
    if (size >= sizeof(version)) memcpy(&version, data, sizeof(version));
    return version >= 2 ? W3L_EXT : 0;
}

/* Every codec: the archive names it reads, its grammar and root struct, and its layout choices. */
static struct {
    w3FileKind_t kind;
    cstring_t name, path, alias;
    mcField_t const *rows;
    uint32_t size;
    uint32_t (*hint)(w3MapCtx_t const *ctx, uint8_t const *data, uint32_t size);
    uint32_t alt;
} const w3_codecs[] = {
    { W3F_W3I, "w3i", "war3map.w3i", NULL, w3i_file, sizeof(w3iFile_t) },
    { W3F_W3E, "w3e", "war3map.w3e", NULL, w3e_file, sizeof(w3eFile_t) },
    { W3F_DOO, "doo", "war3map.doo", NULL, doo_file, sizeof(dooFile_t), W3_SkinHint, W3L_SKIN },
    { W3F_UNITS, "units", "war3mapUnits.doo", NULL, units_file, sizeof(unitsFile_t), W3_SkinHint, W3L_SKIN },
    { W3F_W3R, "w3r", "war3map.w3r", NULL, w3r_file, sizeof(w3rFile_t) },
    { W3F_W3C, "w3c", "war3map.w3c", NULL, w3c_file, sizeof(w3cFile_t), W3_LocalHint, W3L_LOCAL },
    { W3F_W3S, "w3s", "war3map.w3s", NULL, w3s_file, sizeof(w3sFile_t) },
    { W3F_WTS, "wts", "war3map.wts", NULL, wts_file, sizeof(wtsFile_t) },
    { W3F_J, "j", "war3map.j", "scripts\\war3map.j", blob_file, sizeof(blobFile_t) },
    { W3F_WPM, "wpm", "war3map.wpm", NULL, wpm_file, sizeof(wpmFile_t) },
    { W3F_SHD, "shd", "war3map.shd", NULL, blob_file, sizeof(blobFile_t) },
    { W3F_W3U, "w3u", "war3map.w3u", "war3mapSkin.w3u", obj_file, sizeof(objFile_t) },
    { W3F_W3T, "w3t", "war3map.w3t", "war3mapSkin.w3t", obj_file, sizeof(objFile_t) },
    { W3F_W3B, "w3b", "war3map.w3b", "war3mapSkin.w3b", obj_file, sizeof(objFile_t) },
    { W3F_W3D, "w3d", "war3map.w3d", "war3mapSkin.w3d", obj_file, sizeof(objFile_t), W3_DoodadExtHint },
    { W3F_W3A, "w3a", "war3map.w3a", "war3mapSkin.w3a", obj_file, sizeof(objFile_t), W3_ExtHint },
    { W3F_W3H, "w3h", "war3map.w3h", "war3mapSkin.w3h", obj_file, sizeof(objFile_t) },
    { W3F_W3Q, "w3q", "war3map.w3q", "war3mapSkin.w3q", obj_file, sizeof(objFile_t), W3_ExtHint },
    { W3F_IMP, "imp", "war3map.imp", NULL, imp_file, sizeof(impFile_t) },
    { W3F_MMP, "mmp", "war3map.mmp", NULL, mmp_file, sizeof(mmpFile_t) },
    { W3F_WTG, "wtg", "war3map.wtg", NULL, blob_file, sizeof(blobFile_t) },
    { W3F_WCT, "wct", "war3map.wct", NULL, blob_file, sizeof(blobFile_t) },
    { W3F_MISC, "misc", "war3mapMisc.txt", NULL, blob_file, sizeof(blobFile_t) },
    { W3F_SKIN, "skin", "war3mapSkin.txt", NULL, blob_file, sizeof(blobFile_t) },
};

#define W3_NUM_CODECS (sizeof(w3_codecs) / sizeof(w3_codecs[0]))

static int W3_CodecIndex(w3FileKind_t kind) {
    FOR_LOOP(i, W3_NUM_CODECS) if (w3_codecs[i].kind == kind) return (int)i;
    return -1;
}

/* Archive names compare as Storm compares them: case-insensitive, with / and \ alike. */
static bool W3_SamePath(cstring_t a, cstring_t b) {
    if (!a || !b) return false;
    for (; *a && *b; a++, b++) {
        char const x = *a == '/' ? '\\' : (char)tolower((unsigned char)*a);
        char const y = *b == '/' ? '\\' : (char)tolower((unsigned char)*b);
        if (x != y) return false;
    }
    return *a == *b;
}

w3FileKind_t W3_FileKind(cstring_t path) {
    FOR_LOOP(i, W3_NUM_CODECS)
        if (W3_SamePath(path, w3_codecs[i].path) || W3_SamePath(path, w3_codecs[i].alias)) return w3_codecs[i].kind;
    return W3F_RAW;
}

cstring_t W3_FileKindName(w3FileKind_t kind) {
    int const i = W3_CodecIndex(kind);
    return i < 0 ? "raw" : w3_codecs[i].name;
}

w3MapCtx_t W3_MapContext(w3iFile_t const *info) {
    if (!info) return (w3MapCtx_t){ 0 };
    return (w3MapCtx_t){ .format = info->format, .game = info->format >= 28 ? info->game[0] * 100 + info->game[1] : 0 };
}

/* One read of a file with one layout; the bytes past the grammar become the tail. */
static void *W3_DecodeLayout(int c, uint8_t const *data, uint32_t size, uint32_t layout, char *err, size_t errsz) {
    mcIO_t io = { .ok = true, .src = data, .size = size };
    w3FileHead_t *file = calloc(1, w3_codecs[c].size);
    if (!file) return snprintf(err, errsz, "out of memory"), NULL;
    file->layout = layout;
    if (MC_Walk(&io, w3_codecs[c].rows, file) && MC_Remaining(&io)) {
        uint32_t const n = MC_Remaining(&io);
        if ((file->tail = malloc(n))) memcpy(file->tail, data + io.pos, n), ARRAY_COUNT(file->tail) = n;
        else MC_Fail(&io, "out of memory for a %u-byte tail", n);
    }
    if (io.ok) return file;
    snprintf(err, errsz, "%s", io.err);
    W3_FreeFile(w3_codecs[c].kind, file);
    return NULL;
}

void *W3_DecodeFile(w3FileKind_t kind, uint8_t const *data, uint32_t size, w3MapCtx_t const *ctx, char *err,
                    size_t errsz) {
    int const c = W3_CodecIndex(kind);
    w3MapCtx_t const none = { 0 };
    char other[160] = "";
    if (c < 0) return snprintf(err, errsz, "no codec for this file"), NULL;
    uint32_t const layout = w3_codecs[c].hint ? w3_codecs[c].hint(ctx ? ctx : &none, data, size) : 0;
    w3FileHead_t *file = W3_DecodeLayout(c, data, size, layout, err, errsz);
    if (!w3_codecs[c].alt || (file && !ARRAY_COUNT(file->tail))) return file;
    /* The implied layout left bytes over or failed: keep the other one if it reads the file exactly. */
    w3FileHead_t *alt = W3_DecodeLayout(c, data, size, layout ^ w3_codecs[c].alt, other, sizeof(other));
    if (alt && !ARRAY_COUNT(alt->tail)) {
        W3_FreeFile(kind, file);
        if (errsz) err[0] = '\0';
        return alt;
    }
    W3_FreeFile(kind, alt);
    return file;
}

bool W3_EncodeFile(w3FileKind_t kind, void const *file, uint8_t **out, uint32_t *size, char *err, size_t errsz) {
    int const c = W3_CodecIndex(kind);
    mcIO_t io = { .write = true, .ok = true };
    w3FileHead_t const *head = file;
    *out = NULL, *size = 0;
    if (c < 0 || !file) return snprintf(err, errsz, "no codec for this file"), false;
    if (MC_Walk(&io, w3_codecs[c].rows, (void *)file)) MC_Bytes(&io, head->tail, ARRAY_COUNT(head->tail));
    if (!io.ok) {
        snprintf(err, errsz, "%s", io.err);
        free(io.dst);
        return false;
    }
    *out = io.dst, *size = io.pos;
    return true;
}

void W3_FreeFile(w3FileKind_t kind, void *file) {
    int const c = W3_CodecIndex(kind);
    if (!file || c < 0) return;
    MC_Release(w3_codecs[c].rows, file);
    free(((w3FileHead_t *)file)->tail);
    free(file);
}

/* The files whose records the editor's history holds, and each record's grammar. */
static struct {
    w3FileKind_t kind;
    mcField_t const *rows;
} const w3_records[] = {
    { W3F_DOO, doo_doodad },
    { W3F_UNITS, doo_unit },
    { W3F_W3R, w3r_region },
    { W3F_W3C, w3c_camera },
};

/* One record freed as its file's release would free it: the editor's undo history holds deleted and replaced ones
 * (placements, regions, cameras). */
void W3_ReleaseRecord(w3FileKind_t kind, void *rec) {
    FOR_LOOP(i, sizeof(w3_records) / sizeof(*w3_records)) if (w3_records[i].kind == kind) {
        MC_Release(w3_records[i].rows, rec);
        return;
    }
    fprintf(stderr, "W3_ReleaseRecord: %s has no records the editor holds\n", W3_FileKindName(kind));
}

/* A placement file holding only rec, its header as file's: the record schemas read the root's version, subversion
 * and layout, so one record is encoded and decoded through such a file. The list is the caller's record, not owned. */
static int W3_OneRecord(w3FileKind_t kind, void const *file, void const *rec, uint8_t *root) {
    int const c = kind == W3F_DOO || kind == W3F_UNITS ? W3_CodecIndex(kind) : -1;
    if (c < 0) return fprintf(stderr, "W3 records: %s has no placement records\n", W3_FileKindName(kind)), -1;
    memcpy(root, file, w3_codecs[c].size);
    ((w3FileHead_t *)root)->tail = NULL, ARRAY_COUNT(((w3FileHead_t *)root)->tail) = 0;
    if (kind == W3F_DOO) {
        dooFile_t *d = (dooFile_t *)root;
        d->doodads = (dooDoodad_t *)rec, ARRAY_COUNT(d->doodads) = 1, d->hasSpecial = false;
        d->specials = NULL, ARRAY_COUNT(d->specials) = 0;
    } else {
        unitsFile_t *u = (unitsFile_t *)root;
        u->units = (dooUnit_t *)rec, ARRAY_COUNT(u->units) = 1;
    }
    return c;
}

static bool W3_RecordBytes(w3FileKind_t kind, void const *file, void const *rec, uint8_t **out, uint32_t *size) {
    union { dooFile_t doo; unitsFile_t units; } root;
    char err[160];
    int const c = W3_OneRecord(kind, file, rec, (uint8_t *)&root);
    if (c < 0) return false;
    if (W3_EncodeFile(kind, &root, out, size, err, sizeof(err))) return true;
    return fprintf(stderr, "W3 records: a %s record does not encode: %s\n", w3_codecs[c].name, err), false;
}

/* A deep copy of a placement record of file (W3F_DOO: dooDoodad_t, W3F_UNITS: dooUnit_t) into copy, made by writing
 * and reading it through its schema; W3_ReleaseRecord frees it. False, logged, when memory runs out. */
bool W3_CopyRecord(w3FileKind_t kind, void const *file, void const *rec, void *copy) {
    uint8_t *bytes;
    uint32_t size;
    char err[160];
    if (!W3_RecordBytes(kind, file, rec, &bytes, &size)) return false;
    int const c = W3_CodecIndex(kind);
    w3FileHead_t *one = W3_DecodeLayout(c, bytes, size, ((w3FileHead_t const *)file)->layout, err, sizeof(err));
    free(bytes);
    if (!one) return fprintf(stderr, "W3 records: a %s record does not read back: %s\n", w3_codecs[c].name, err), false;
    if (kind == W3F_DOO)
        *(dooDoodad_t *)copy = ((dooFile_t *)one)->doodads[0], ARRAY_COUNT(((dooFile_t *)one)->doodads) = 0;
    else *(dooUnit_t *)copy = ((unitsFile_t *)one)->units[0], ARRAY_COUNT(((unitsFile_t *)one)->units) = 0;
    W3_FreeFile(kind, one);
    return true;
}

/* Whether two placement records of file write the same bytes. */
bool W3_SameRecord(w3FileKind_t kind, void const *file, void const *a, void const *b) {
    uint8_t *x = NULL, *y = NULL;
    uint32_t xs = 0, ys = 0;
    bool const same = W3_RecordBytes(kind, file, a, &x, &xs) && W3_RecordBytes(kind, file, b, &y, &ys) && xs == ys &&
                      !memcmp(x, y, xs);
    free(x), free(y);
    return same;
}


/* An object modification's value: a 4-byte integer or real, or a string, as its type word says. */
static bool OBJ_Value(mcIO_t *io, void *rec) {
    objMod_t *mod = rec;
    if (mod->type == OBJ_STRING) MC_String(io, &mod->value.s);
    else if (mod->type <= OBJ_UNREAL) MC_Bytes(io, &mod->value.i, sizeof(mod->value.i));
    else MC_Fail(io, "modification %.4s has type %u, not 0 to 3", (char const *)&mod->id, mod->type);
    return io->ok;
}

static void OBJ_FreeValue(void *rec) {
    objMod_t *mod = rec;
    if (mod->type == OBJ_STRING) SAFE_DELETE(mod->value.s, free);
}

/* The bytes of a line's newline that ends right before `at`: "\r\n", "\n" or "\r", never reaching back past `start`. */
static uint32_t WTS_EolBefore(uint8_t const *s, uint32_t start, uint32_t at) {
    if (at > start && s[at - 1] == '\n') return at - 1 > start && s[at - 2] == '\r' ? 2 : 1;
    return at > start && s[at - 1] == '\r';
}

static char *WTS_Copy(uint8_t const *s, uint32_t from, uint32_t to) {
    char *out = malloc(to - from + 1);
    if (out) memcpy(out, s + from, to - from), out[to - from] = '\0';
    return out;
}

/* The number after the first "STRING" of an entry's lead; ~0u when there is none. */
static uint32_t WTS_LeadId(uint8_t const *s, uint32_t from, uint32_t to) {
    for (uint32_t i = from; i + 6 <= to; i++) {
        if (memcmp(s + i, "STRING", 6)) continue;
        uint32_t id = 0, j = i + 6;
        while (j < to && (s[j] == ' ' || s[j] == '\t')) j++;
        if (j == to || !isdigit(s[j])) return ~0u;
        for (; j < to && isdigit(s[j]); j++) id = id * 10 + (s[j] - '0');
        return id;
    }
    return ~0u;
}

static bool WTS_Add(wtsFile_t *wts, uint32_t *cap, wtsString_t const *entry) {
    if (ARRAY_COUNT(wts->strings) == *cap) {
        uint32_t const next = MAX(*cap * 2, 64u);
        wtsString_t *grown = realloc(wts->strings, next * sizeof(*grown));
        if (!grown) return false;
        wts->strings = grown, *cap = next;
    }
    wts->strings[ARRAY_COUNT(wts->strings)++] = *entry;
    return true;
}

/* war3map.wts as entries of exact text: each keeps its lead ("STRING n", comment lines, "{" and its newline), its
 * text and its close (the newline and "}"), so the file writes back byte for byte whatever its newlines, comments or
 * blank lines. An entry is recognised as Warcraft III reads it: a line starting with STRING, then a line starting with
 * "{", the text, and the first line starting with "}". Whatever follows the last "}" is the file's tail. */
static bool WTS_Read(mcIO_t *io, wtsFile_t *wts) {
    uint8_t const *s = io->src;
    uint32_t const size = io->size;
    uint32_t lead = io->pos, text = 0, cap = 0;
    enum { WTS_SEEK, WTS_HEAD, WTS_TEXT } state = WTS_SEEK;
    if (memchr(s + io->pos, 0, size - io->pos)) return MC_Fail(io, "trigger strings hold a NUL byte"), false;
    for (uint32_t line = io->pos; line < size;) {
        uint32_t end = line, next, t = line;
        while (end < size && s[end] != '\n' && s[end] != '\r') end++;
        next = end + (end < size && s[end] == '\r');
        next += next < size && s[next] == '\n';
        /* Skips any of wts_boms, not only UTF-8's: a re-encoded one hid the first STRING line, and that entry was read
         * as the lead of the next, which lost the next entry's number (RagingStream.w3x's TRIGSTR_002 resolved to
         * nothing). The mark stays in the first entry's lead, so the file still writes back byte for byte. */
        for (uint32_t b = 0; line == io->pos && b < sizeof(wts_boms) / sizeof(wts_boms[0]); b++)
            if (end - line >= wts_boms[b].len && !memcmp(s + line, wts_boms[b].bytes, wts_boms[b].len))
                t = line + wts_boms[b].len;
        while (t < end && (s[t] == ' ' || s[t] == '\t')) t++;
        if (state == WTS_SEEK && end - t >= 6 && !memcmp(s + t, "STRING", 6)) state = WTS_HEAD;
        else if (state == WTS_HEAD && t < end && s[t] == '{') state = WTS_TEXT, text = next;
        else if (state == WTS_TEXT && t < end && s[t] == '}') {
            uint32_t const stop = line > text ? line - WTS_EolBefore(s, text, line) : text;
            wtsString_t entry = { WTS_Copy(s, lead, text), WTS_Copy(s, text, stop), WTS_Copy(s, stop, t + 1),
                                  WTS_LeadId(s, lead, text) };
            if (!entry.lead || !entry.text || !entry.close || !WTS_Add(wts, &cap, &entry)) {
                free(entry.lead), free(entry.text), free(entry.close);
                return MC_Fail(io, "out of memory for trigger string %u", entry.id), false;
            }
            lead = t + 1, state = WTS_SEEK;
        }
        line = next;
    }
    io->pos = lead;
    return true;
}

static bool WTS_Strings(mcIO_t *io, void *rec) {
    wtsFile_t *wts = rec;
    if (!io->write) return WTS_Read(io, wts);
    FOR_EACH_ARRAY(wtsString_t, entry, wts->strings) {
        if (!entry->lead) return MC_Fail(io, "trigger string %u has no STRING line", entry->id), false;
        uint32_t const id = WTS_LeadId((uint8_t const *)entry->lead, 0, (uint32_t)strlen(entry->lead));
        if (id != entry->id) return MC_Fail(io, "trigger string %u: its lead says STRING %u", entry->id, id), false;
        MC_Bytes(io, entry->lead, (uint32_t)strlen(entry->lead));
        MC_Bytes(io, entry->text, entry->text ? (uint32_t)strlen(entry->text) : 0);
        MC_Bytes(io, entry->close, entry->close ? (uint32_t)strlen(entry->close) : 0);
    }
    return io->ok;
}

static void WTS_Free(void *rec) {
    wtsFile_t *wts = rec;
    FOR_EACH_ARRAY(wtsString_t, entry, wts->strings) free(entry->lead), free(entry->text), free(entry->close);
    SAFE_DELETE(wts->strings, free);
    ARRAY_COUNT(wts->strings) = 0;
}
