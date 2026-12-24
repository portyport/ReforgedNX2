#include "g_local.h"

#include "games/warcraft-3/common/w3_pathing.h"

/* A pathing texture as the game stores it; the decoder is shared with the map editor, which builds
 * war3map.wpm from the same files (w3_pathing.c). */
pathTex_t *LoadTGA(uint8_t const* mem, size_t size) { return W3_ReadPathTex(mem, size, gi.MemAlloc); }

/* Lays one edit over the terrain cell; the caller rebakes static obstacles once for all of them. */
static void apply_terrain_path_edit(terrainPathEdit_t const *edit) {
    CM_SetTerrainPathingFlags(&edit->at, edit->blocked, true);
    CM_SetTerrainPathingFlags(&edit->at, edit->opened, false);
}

/* Where in level.terrain_paths a cell's edit is. An entry counts only while the edit there names the same cell. */
#define BZ_MAX_PATH_CELLS (1u << 22) // cells; 2048 x 2048, four times the largest map. Keeps a damaged save's cell out
static uint32_t *terrain_path_index;
static uint32_t terrain_path_cells;

static terrainPathEdit_t *find_terrain_path_edit(int32_t cell) {
    if ((uint32_t)cell >= terrain_path_cells) return NULL;
    uint32_t const at = terrain_path_index[cell];
    return at < ARRAY_COUNT(level.terrain_paths) && level.terrain_paths[at].cell == cell ? level.terrain_paths + at : NULL;
}

static bool index_terrain_path_edit(int32_t cell, uint32_t at) {
    if ((uint32_t)cell >= BZ_MAX_PATH_CELLS) return false;
    if ((uint32_t)cell >= terrain_path_cells) {
        uint32_t size = MAX(terrain_path_cells, 4096u); // cells; doubled up to the map's size
        while (size <= (uint32_t)cell) size *= 2;
        uint32_t *const grown = gi.MemAlloc((long)(size * sizeof(*grown)));
        if (!grown) return false;
        memset(grown, 0, size * sizeof(*grown));
        if (terrain_path_cells) memcpy(grown, terrain_path_index, terrain_path_cells * sizeof(*grown));
        SAFE_DELETE(terrain_path_index, gi.MemFree);
        terrain_path_index = grown, terrain_path_cells = size;
    }
    terrain_path_index[cell] = at;
    return true;
}

/* SetTerrainPathable changes the map's own pathing, one 32-unit cell per call. The edit is kept per cell because a
 * load reads war3map.wpm again and must redo it, and the cell is rebaked at once so the next order already routes
 * around a new wall. The list has room up to the next power of two. */
bool G_SetTerrainPathable(vec2_t const *at, uint8_t mask, bool blocked) {
    int32_t const cell = CM_SetTerrainPathingFlags(at, mask, blocked);
    uint32_t const count = ARRAY_COUNT(level.terrain_paths);
    if (cell < 0) return false;
    terrainPathEdit_t *edit = find_terrain_path_edit(cell);
    if (!edit) {
        bool const full = !(count & (count - 1)); /* 0, 1, 2, 4, ... edits: the room for them is used up */
        terrainPathEdit_t *const grown = full ? gi.MemAlloc((long)(MAX(1, count * 2) * sizeof(*grown))) : level.terrain_paths;
        if (!grown || !index_terrain_path_edit(cell, count)) {
            fprintf(stderr, "G_SetTerrainPathable: no memory for %u edited cells\n", (unsigned)count + 1);
            if (full && grown) gi.MemFree(grown);
            return false;
        }
        if (full && count) memcpy(grown, level.terrain_paths, count * sizeof(*grown));
        if (full) SAFE_DELETE(level.terrain_paths, gi.MemFree);
        level.terrain_paths = grown;
        edit = grown + ARRAY_COUNT(level.terrain_paths)++;
        *edit = MAKE(terrainPathEdit_t, .at = *at, .cell = cell);
    }
    edit->blocked = blocked ? edit->blocked | mask : edit->blocked & ~mask;
    edit->opened = blocked ? edit->opened & ~mask : edit->opened | mask;
    CM_BakeTerrainCell(cell);
    return true;
}

/* A load replaces the edits with the saved ones and lays them over the terrain it just read; LoadGame rebakes. */
bool G_SetTerrainPathEdits(terrainPathEdit_t const *edits, uint32_t count) {
    G_ClearTerrainPathEdits();
    if (!count) return true;
    uint32_t room = 1; /* G_SetTerrainPathable's: up to the next power of two */
    while (room < count) room *= 2;
    if (!(level.terrain_paths = gi.MemAlloc((long)(room * sizeof(*edits))))) return false;
    memcpy(level.terrain_paths, edits, count * sizeof(*edits));
    ARRAY_COUNT(level.terrain_paths) = count;
    FOR_LOOP(i, count) if (!index_terrain_path_edit(edits[i].cell, i)) return false;
    FOR_EACH_ARRAY(terrainPathEdit_t, it, level.terrain_paths) apply_terrain_path_edit(it);
    return true;
}

/* Map replacement and shutdown free the list; the terrain it changed goes with the map. */
void G_ClearTerrainPathEdits(void) {
    SAFE_DELETE(level.terrain_paths, gi.MemFree);
    ARRAY_COUNT(level.terrain_paths) = 0;
    SAFE_DELETE(terrain_path_index, gi.MemFree);
    terrain_path_cells = 0;
}
