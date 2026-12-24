#include "common/common.h"
#include "games/warcraft-3/common/terrain.h"
#include "games/warcraft-3/common/build_grid.h"
#include "games/warcraft-3/common/w3_camera_height.h"
#include "games/warcraft-3/common/w3_flyer_height.h"
#include "war3map_vertices.h"
#include "common/map_load_debug.h"
#include "common/ui_constants.h"
#include <float.h>
#include <math.h>
#include <ctype.h>
#ifndef _WIN32
#include <strings.h>
#endif

#ifdef BZ_CLIENT_WORLD
#define CUSTOM_KEYS_HOME "CustomKeyBindings/CustomKeys.txt" // under <home>, as retail's Documents\Warcraft III\...
#define CUSTOM_KEYS_DATA "CustomKeys.txt" // beside the Warcraft III data, where releases before 1.28 read it
#define WC3_VS_FIXEDFILEINFO_SIGNATURE 0xFEEF04BDu
#define WC3_VS_FIXEDFILEINFO_VERSION   0x00010000u
#define WC3_VS_FIXEDFILEINFO_SIZE      52u

typedef struct {
    uint16_t file[4];
    uint16_t product[4];
} wc3ExecutableVersion_t;

static uint16_t W3_ReadLE16(uint8_t const *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t W3_ReadLE32(uint8_t const *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* The executable version resource begins with a VS_VERSION_INFO block whose
 * key is UTF-16LE and whose binary value is VS_FIXEDFILEINFO.  We deliberately
 * avoid parsing the PE resource tree: the UTF-16 key plus the fixed-info magic,
 * structure version and block bounds are a sufficiently strong opt-in diagnostic
 * fingerprint while keeping this code dependency-free and small. */
static bool W3_ParseExecutableVersion(uint8_t const *data,
                                      size_t size,
                                      wc3ExecutableVersion_t *version) {
    static char const key[] = "VS_VERSION_INFO";
    size_t const key_chars = sizeof(key) - 1;
    size_t const key_bytes = key_chars * 2;

    if (!data || !version || size < 6 + key_bytes + 2 + WC3_VS_FIXEDFILEINFO_SIZE)
        return false;

    for (size_t key_offset = 6; key_offset + key_bytes + 2 <= size; key_offset++) {
        bool matches = true;
        size_t block_offset, block_end, value_offset;
        uint16_t block_length, value_length, type;
        uint8_t const *fixed;

        for (size_t i = 0; i < key_chars; i++) {
            if (data[key_offset + i * 2] != (uint8_t)key[i] ||
                data[key_offset + i * 2 + 1] != 0) {
                matches = false;
                break;
            }
        }
        if (!matches || data[key_offset + key_bytes] != 0 ||
            data[key_offset + key_bytes + 1] != 0)
            continue;

        block_offset = key_offset - 6;
        if (block_offset & 3u)
            continue;
        block_length = W3_ReadLE16(data + block_offset);
        value_length = W3_ReadLE16(data + block_offset + 2);
        type = W3_ReadLE16(data + block_offset + 4);
        if (type != 0 || value_length < WC3_VS_FIXEDFILEINFO_SIZE ||
            block_length > size - block_offset)
            continue;
        block_end = block_offset + block_length;

        value_offset = (key_offset + key_bytes + 2 + 3u) & ~(size_t)3u;
        if (value_offset > block_end ||
            WC3_VS_FIXEDFILEINFO_SIZE > block_end - value_offset)
            continue;

        fixed = data + value_offset;
        if (W3_ReadLE32(fixed) != WC3_VS_FIXEDFILEINFO_SIGNATURE ||
            W3_ReadLE32(fixed + 4) != WC3_VS_FIXEDFILEINFO_VERSION)
            continue;

        {
            uint32_t const file_ms = W3_ReadLE32(fixed + 8);
            uint32_t const file_ls = W3_ReadLE32(fixed + 12);
            uint32_t const product_ms = W3_ReadLE32(fixed + 16);
            uint32_t const product_ls = W3_ReadLE32(fixed + 20);
            version->file[0] = (uint16_t)(file_ms >> 16);
            version->file[1] = (uint16_t)file_ms;
            version->file[2] = (uint16_t)(file_ls >> 16);
            version->file[3] = (uint16_t)file_ls;
            version->product[0] = (uint16_t)(product_ms >> 16);
            version->product[1] = (uint16_t)product_ms;
            version->product[2] = (uint16_t)(product_ls >> 16);
            version->product[3] = (uint16_t)product_ls;
        }
        return true;
    }
    return false;
}

static bool W3_VersionEqual(uint16_t const a[4], uint16_t const b[4]) {
    return !memcmp(a, b, sizeof(uint16_t) * 4);
}

static bool W3_ReportExecutableVersion(cstring_t filename, bool *found_file) {
    uint32_t size = 0;
    uint8_t *data = FS_ReadLooseFile(filename, &size, 0);
    wc3ExecutableVersion_t version;

    if (!data)
        return false;
    if (found_file)
        *found_file = true;
    if (!W3_ParseExecutableVersion(data, size, &version)) {
        FS_FreeFile(data);
        return false;
    }
    FS_FreeFile(data);

    fprintf(stderr, "WC3 data executable: %s\n", filename);
    fprintf(stderr, "WC3 executable version: %u.%u.%u.%u\n",
            version.file[0], version.file[1], version.file[2], version.file[3]);
    if (!W3_VersionEqual(version.file, version.product)) {
        fprintf(stderr, "WC3 product version: %u.%u.%u.%u\n",
                version.product[0], version.product[1], version.product[2], version.product[3]);
    }
    return true;
}

void Game_StartupDiagnostics(void) {
    static cstring_t const executable_names[] = {
        "Warcraft III.exe",
        "war3.exe",
    };
    bool found_file = false;

    Cvar_GetD("wc3_report_data_version", "0", 0,
              "report the Warcraft III executable version resource at startup");
    if (!Cvar_Integer("wc3_report_data_version", 0))
        return;

    FOR_LOOP(i, sizeof(executable_names) / sizeof(executable_names[0])) {
        if (W3_ReportExecutableVersion(executable_names[i], &found_file))
            return;
    }

    if (found_file)
        fprintf(stderr, "WC3 executable version: unavailable (version resource not found)\n");
    else
        fprintf(stderr, "WC3 executable version: unavailable (Warcraft III.exe/war3.exe not found)\n");
}

#endif /* BZ_CLIENT_WORLD */

/* Both world instances need these readers. Keep them in this translation unit so the remote client can
 * load collision before game imports exist and the server uses its own allocator, file hooks and state. */
#include "world_info.inc"
#include "world_placements.inc"
#include "world_strings.inc"
#include "world_objects.inc"

typedef void (*cmW3Read_t)(handle_t archive);

void CM_ReadPathMap(handle_t archive);

static handle_t cm_w3_map_archive;
static handle_t cm_w3_map_data;

static struct {
    cmW3Read_t read;
    cstring_t name;
} const cm_w3_readers[] = {
    { CM_ReadInfo, "info" }, /* first: its game version selects the placement layout */
    { CM_ReadPathMap, "pathing" },
    { CM_ReadHeightmap, "heightmap" },
    { CM_ReadDoodads, "doodads" },
    { CM_ReadUnitDoodads, "unit-doodads" },
    { CM_ReadUnits, "units" },
    { CM_ReadItems, "items" },
    { CM_ReadAbilities, "abilities" },
    { CM_ReadDestructables, "destructables" },
    { CM_ReadBuffs, "buffs" },
    { CM_ReadUpgrades, "upgrades" },
    { CM_ReadDoodadOverrides, "doodad-overrides" },
    { CM_ReadStrings, "strings" },
    { CM_ReadMapScript, "map-script" },
};

#ifdef BZ_CLIENT_WORLD
#include "client/client.h"

/* The engine needs terrain pathing for placement previews, without game-owned routing jobs or imports. */
static struct {
    uint32_t width, height;
    uint8_t *cells;
} cl_path;

/* Keep only client terrain cells; routing work buffers belong to the game module. */
void CM_SetupPathMap(uint32_t width, uint32_t height, uint8_t const *cells) {
    SAFE_DELETE(cl_path.cells, MemFree);
    cl_path.width = width; cl_path.height = height;
    if (!width || !height) return;
    cl_path.cells = MemAlloc(width * height);
    if (cells) memcpy(cl_path.cells, cells, width * height);
    else memset(cl_path.cells, 0, width * height);
}

/* Client collision circles add live blockers; this lookup supplies the map's authored terrain flags. */
bool CM_GetPathingFlagsAt(vec2_t const *pos, uint8_t *flags) {
    if (flags) *flags = 0;
    if (!pos || !flags || !cl_path.cells) return false;
    vec2_t n = CM_GetNormalizedMapPosition(pos->x, pos->y);
    int x = (int)floorf(n.x * cl_path.width), y = (int)floorf(n.y * cl_path.height);
    if (x < 0 || y < 0 || x >= cl_path.width || y >= cl_path.height) return false;
    *flags = cl_path.cells[x + y * cl_path.width];
    return true;
}

cstring_t CL_GameOrderQueueReleaseCommand(void) { return "orderqueuerelease"; }

void CL_GamePositionModel(entityState_t const *state, vec3_t *origin) { WC3_PositionModel(state, origin); }

#include "world_build_cursor.inc"

void CL_GameModifyBuildPathing(vec2_t const *point, uint8_t *flags) {
    if (!point || !flags || !cl.terrain_mask.cells) return;
    /* Fix (#932): the four corners of the point's tile, as the server's IsPointBlighted reads; the cell under the
     * point gave a blighted corner one tile's worth instead of the four round it. */
    *flags = WC3_IsBlightedAt(&cl.terrain_mask, point) ? *flags | WC3_PATH_BLIGHTED : *flags & ~WC3_PATH_BLIGHTED;
}

/* The cursor renderer asks the active game to interpret its authored placement
 * predicates. Keep Warcraft-specific amphibious and shallow-water rules out of
 * the universal client. */
bool CL_GameBuildPathingBlocked(vec2_t const *point, uint8_t pathing, uint8_t prevented, uint8_t required) {
    uint8_t const unamph = 0x80;
    uint8_t const naga_shallow = 0x01;
    uint8_t const unbuildable = 0x08;
    uint8_t simple = prevented & (uint8_t)~(unamph | naga_shallow);
    bool shallow_water = false;

    if ((prevented & naga_shallow) && (pathing & unbuildable) && point &&
        !(pathing & (CM_PATHING_UNSWIMMABLE | CM_PATHING_UNFLYABLE))) {
        shallow_water = CM_GetWaterHeightAtPoint(point->x, point->y) >
                        CM_GetHeightAtPoint(point->x, point->y);
    }
    if (shallow_water) simple &= (uint8_t)~unbuildable;
    if ((pathing & simple) != 0) return true;
    if ((prevented & unamph) && (pathing & CM_PATHING_UNWALKABLE) &&
        (pathing & CM_PATHING_UNSWIMMABLE)) return true;

    simple = required & (uint8_t)~unamph;
    if ((pathing & simple) != simple) return true;
    if ((required & unamph) &&
        !((pathing & CM_PATHING_UNWALKABLE) && (pathing & CM_PATHING_UNSWIMMABLE))) return true;
    return false;
}

bool CL_GameBuildSameTypeSelection(gameSameTypeSelection_t *selection) {
    uint32_t count = 0;
    uint32_t class_id;

    if (!selection || !Cvar_Integer("cl_same_type_select", 0) || !selection->command ||
        selection->command_size < 2) return false;
    class_id = cl.ents[selection->anchor].current.class_id;
    snprintf(selection->command, selection->command_size, "select %u sametype", selection->anchor);
    FOR_LOOP(i, selection->visible_count) {
        uint32_t const number = selection->visible[i];
        size_t used;
        if (!number || number == selection->anchor || number >= MAX_CLIENT_ENTITIES ||
            cl.ents[number].current.class_id != class_id || count >= MIN(selection->limit, 61)) continue;
        used = strlen(selection->command);
        if (used + 12 >= selection->command_size) break;
        snprintf(selection->command + used, selection->command_size - used, " %u", number);
        count++;
    }
    return true;
}
#endif

static float W3_ClampCameraZoom(float value) {
    return MAX(WC3_CAMERA_MIN_DISTANCE, MIN(WC3_CAMERA_MAX_DISTANCE, value));
}

static gameCameraZoomPolicy_t W3_CameraZoomPolicy(float user_default, float user_maximum) {
    gameCameraZoomPolicy_t policy = {
        .minimum = WC3_CAMERA_MIN_DISTANCE,
        .default_distance = W3_ClampCameraZoom(user_default),
        .maximum = W3_ClampCameraZoom(user_maximum),
    };
    mapInfo_t const *info = &world.info;

    /* The options UI prevents max < default.  Keep direct cvar edits sane too. */
    if (policy.maximum < policy.default_distance)
        policy.maximum = policy.default_distance;

    if (info->fileFormat >= 32 && (info->flags & force_default_camera_zoom))
        policy.default_distance = W3_ClampCameraZoom((float)info->defaultZoomOverride);
    if (info->fileFormat >= 32 && (info->flags & force_maximum_camera_zoom))
        policy.maximum = W3_ClampCameraZoom((float)info->maximumZoomOverride);
    if (info->fileFormat >= 33 && (info->flags & force_minimum_camera_zoom))
        policy.minimum = W3_ClampCameraZoom((float)info->minimumZoomOverride);

    /* Individual map force flags can make a player's remaining values invalid;
     * normalize the effective policy without changing the authored W3I data. */
    if (policy.maximum < policy.minimum)
        policy.maximum = policy.minimum;
    policy.default_distance = MAX(policy.minimum, MIN(policy.maximum, policy.default_distance));
    return policy;
}

bool CL_GameCameraZoomPolicy(gameCameraZoomPolicy_t *policy, float user_default, float user_maximum) {
    if (!policy) return false;
    *policy = W3_CameraZoomPolicy(user_default, user_maximum);
    return true;
}

#ifdef BZ_CLIENT_WORLD
bool CL_GameCameraPreferences(float *user_default, float *user_maximum) {
    float default_distance, maximum_distance;
    if (!user_default || !user_maximum) return false;
    bool const own = Cvar_Value("wc3_camera_improved_zoom", 1) != 0; /* off: retail's distances, whatever the sliders say */
    default_distance = own ? Cvar_Value("wc3_camera_default_distance", WC3_CAMERA_DEFAULT_DISTANCE) : WC3_CAMERA_DEFAULT_DISTANCE;
    maximum_distance = own ? Cvar_Value("wc3_camera_max_distance", WC3_CAMERA_MAX_DISTANCE) : WC3_CAMERA_MAX_DISTANCE;
    *user_default = isfinite(default_distance) && default_distance >= 0.0f
        ? default_distance : WC3_CAMERA_DEFAULT_DISTANCE;
    *user_maximum = isfinite(maximum_distance) && maximum_distance >= 0.0f
        ? maximum_distance : WC3_CAMERA_MAX_DISTANCE;
    return true;
}

/* A file of the player's home, NUL-terminated; NULL when it is not there. */
static char *CustomKeysReadHome(cstring_t name, uint32_t *size) {
    PATHSTR path;
    FILE *f;
    long len;
    char *text = NULL;
    FS_UserPath(name, path, sizeof(path));
    if (!(f = fopen(path, "rb"))) return NULL;
    if (!fseek(f, 0, SEEK_END) && (len = ftell(f)) >= 0 && !fseek(f, 0, SEEK_SET) && (text = malloc((size_t)len + 1))) {
        *size = (uint32_t)fread(text, 1, (size_t)len, f), text[*size] = '\0';
        fprintf(stderr, "CustomKeys.txt: reading %s\n", path);
    } else fprintf(stderr, "CustomKeys.txt: cannot read %s\n", path);
    fclose(f);
    return text;
}

/* The player's own CustomKeys.txt (docs/games/warcraft-3/custom-keys.md), which the client sends before begin while
 * Custom Keyboard Shortcuts (cl_custom_keys) is on: 1.29.2 read each machine's own, and here the host's game authors
 * every card (g_custom_keys.c). <home>/CustomKeyBindings/CustomKeys.txt, else CustomKeys.txt beside the data, else ""
 * (the option on without a file). */
char *CL_GameUserText(uint32_t *size) {
    handle_t data;
    char *text;
    *size = 0;
    if (!Cvar_Value("cl_custom_keys", 0)) return NULL;
    if ((text = CustomKeysReadHome(CUSTOM_KEYS_HOME, size))) return text;
    if ((data = FS_ReadFile(CUSTOM_KEYS_DATA, size)) && (text = malloc(*size + 1)))
        memcpy(text, data, *size), text[*size] = '\0';
    if (data) FS_FreeFile(data);
    if (text) return text;
    fprintf(stderr, "CustomKeys.txt: Custom Keyboard Shortcuts is on but neither <home>/%s nor %s beside the data "
                    "is there\n", CUSTOM_KEYS_HOME, CUSTOM_KEYS_DATA);
    *size = 0;
    return calloc(1, 1);
}
#endif

bool CL_GameDefaultCamera(gameCamera_t *camera) {
    gameCameraZoomPolicy_t const zoom = W3_CameraZoomPolicy(WC3_CAMERA_DEFAULT_DISTANCE, WC3_CAMERA_MAX_DISTANCE);
    if (!camera) return false;
    *camera = (gameCamera_t){
        .distance = zoom.default_distance,
        .pitch = WC3_CAMERA_DEFAULT_PITCH,
        .yaw = WC3_CAMERA_DEFAULT_YAW,
        .fov = WC3_CAMERA_DEFAULT_FOV,
        .znear = WC3_CAMERA_DEFAULT_NEAR_Z,
        .zfar = WC3_CAMERA_DEFAULT_FAR_Z,
    };
    return true;
}

bool CL_GameCameraUsesWorldUp(void) { return true; }

/* Every data version centres the 4:3 HUD in a scene as wide as the window: retail 1.29+ fills the sides with its
 * ConsoleTexture05/06 tiles, classic data with sides the game builds from ConsoleTexture01 (hud_console.c). */
UICANVASPOLICY CL_GameCanvasPolicy(void) { return UI_CANVAS_POLICY; }
float CL_GameLerpDegrees(float a, float b, float fraction) {
    float delta = fmodf(b - a, 360.0f);
    if (delta > 180.0f)
        delta -= 360.0f;
    else if (delta < -180.0f)
        delta += 360.0f;
    return a + delta * fraction;
}
float CM_GetCameraHeightOffset(void) {
    /* On flat ground 1.29.2 reports target Z equal to GetLocationZ. The old -48 lowered the whole orbit. */
    return 0.0f;
}

#ifdef BZ_TESTS
static box2_t test_world_bounds;
static bool test_world_bounds_set;

void CM_SetupTestWorldBounds(box2_t const *bounds) {
	test_world_bounds_set = bounds != NULL;
	if (bounds) test_world_bounds = *bounds;
}
#endif

static float CM_GetWar3MapVertexHeight(war3mapVertex_t const *vert) {
	/* Keep W3E quarter-units through interpolation. Integer decoding rounded each corner toward zero. */
	return DECODE_HEIGHT((float)vert->accurate_height) + vert->level * TILE_SIZE - HEIGHT_COR;
}

static float cm_w3_water_height; /* Water.slk height (tiles) for the loaded tileset; set by the game. */

void CM_W3SetWaterHeight(float slk_height) {
    cm_w3_water_height = slk_height;
}

float CM_W3WaterHeight(void) {
    return cm_w3_water_height;
}

static float CM_GetWar3MapVertexWaterHeight(war3mapVertex_t const *vert) {
    return W3_WaterSurfaceHeight(vert->waterlevel, cm_w3_water_height);
}

static void CM_W3FreeUnitOverrides(uint32_t count, unitData_t **units_ptr) {
    unitData_t *units = units_ptr ? *units_ptr : NULL;

    if (!units) return;
    FOR_LOOP(i, count) {
        FOR_LOOP(j, units[i].numbeOfModifications)
            SAFE_DELETE(units[i].modifications[j].data, MemFree);
        SAFE_DELETE(units[i].modifications, MemFree);
    }
    MemFree(units);
    *units_ptr = NULL;
}

static void CM_W3FreeDroppedItemSets(uint32_t num_sets, droppableItemSet_t *sets) {
    if (!sets) return;
    FOR_LOOP(i, num_sets)
        SAFE_DELETE(sets[i].droppableItems, MemFree);
    MemFree(sets);
}

void CM_W3FreeDoodadPlacement(doodad_t *doodad) {
    if (!doodad) return;
    CM_W3FreeDroppedItemSets(doodad->num_droppedItemSets, doodad->droppableItemSets);
    SAFE_DELETE(doodad->inventoryItems, MemFree);
    SAFE_DELETE(doodad->modifiedAbilities, MemFree);
    SAFE_DELETE(doodad->diffAvailUnits, MemFree);
}

static void CM_W3ReleaseMapArchive(void) {
    FS_SetPriorityArchive(NULL);
    if (cm_w3_map_archive) {
        SFileCloseArchive(cm_w3_map_archive);
        cm_w3_map_archive = NULL;
    }
    SAFE_DELETE(cm_w3_map_data, MemFree);
}

static void CM_W3ClearMapData(void) {
    CM_W3ReleaseMapArchive();
    cm_w3_water_height = 0;
    /* Each object file's records, the changed standard objects and the custom ones (mapInfo_t names them alike). */
#define CM_W3_FREE_OBJECTS(kind) \
    CM_W3FreeUnitOverrides(world.info.num_original##kind, &world.info.original##kind), \
    CM_W3FreeUnitOverrides(world.info.num_userCreated##kind, &world.info.userCreated##kind)
    CM_W3_FREE_OBJECTS(Units), CM_W3_FREE_OBJECTS(Items), CM_W3_FREE_OBJECTS(Abilities);
    CM_W3_FREE_OBJECTS(Destructables), CM_W3_FREE_OBJECTS(Doodads), CM_W3_FREE_OBJECTS(Buffs);
    CM_W3_FREE_OBJECTS(Upgrades);
#undef CM_W3_FREE_OBJECTS
    CM_ReleaseModel();
    while (world.doodads) {
        doodad_t *doodad = world.doodads;
        world.doodads = doodad->next;
        CM_W3FreeDoodadPlacement(doodad);
        MemFree(doodad);
    }
    if (world.map) {
        SAFE_DELETE(world.map->grounds, MemFree);
        SAFE_DELETE(world.map->cliffs, MemFree);
        SAFE_DELETE(world.map->vertices, MemFree);
        MemFree(world.map);
    }
    CM_SetupPathMap(0, 0, NULL);
    memset(&world, 0, sizeof(world));
}

/* The game compiles this reader with hidden visibility, so use its imported clock there. */
static double CM_W3LoadTime(void) {
#ifdef BZ_CLIENT_WORLD
    return MAP_LOAD_NOW();
#else
    return GAME_MAP_LOAD_NOW();
#endif
}

/* Every failure clears what it read, then raises ERR_DROP, which never returns in either copy: Com_Error on the
 * client, gi.error in the game module (games/warcraft-3/game/g_world.c). */
void CM_LoadMapFormat(cstring_t mapFilename, cmLoadYield_t yield) {
    uint32_t mapSize = 0;
    double stage_start = CM_W3LoadTime();

    CM_W3ClearMapData();
    cm_w3_map_data = FS_ReadFile(mapFilename, &mapSize);
    MAP_LOAD_LOG("map=%s phase=map-file-read bytes=%u ms=%.3f\n", mapFilename, mapSize,
                     CM_W3LoadTime() - stage_start);
    if (!cm_w3_map_data || mapSize == 0) {
        SAFE_DELETE(cm_w3_map_data, MemFree);
        Com_Error(ERR_DROP, "CM_LoadMap: failed to read map %s\n", mapFilename);
    }
    stage_start = CM_W3LoadTime();
    if (!SFileOpenArchiveFromMemory(cm_w3_map_data, mapSize, 0, &cm_w3_map_archive)) {
        SAFE_DELETE(cm_w3_map_data, MemFree);
        Com_Error(ERR_DROP, "CM_LoadMap: failed to open map archive %s\n", mapFilename);
    }
    MAP_LOAD_LOG("map=%s phase=archive-open bytes=%u ms=%.3f\n", mapFilename, mapSize,
                     CM_W3LoadTime() - stage_start);
    /* Keep the open map as the highest-priority FS source so sheet/INI loaders
     * (G_ReadGameDataFile) see map-imported Units\*.txt and war3mapMisc.txt. */
    FS_SetPriorityArchive(cm_w3_map_archive);
    FOR_LOOP(i, sizeof(cm_w3_readers) / sizeof(*cm_w3_readers)) {
        stage_start = CM_W3LoadTime();
        cm_w3_readers[i].read(cm_w3_map_archive);
        MAP_LOAD_LOG("map=%s phase=map-reader:%s ms=%.3f\n", mapFilename,
                         cm_w3_readers[i].name, CM_W3LoadTime() - stage_start);
        /* No partial W3E map: clear it, then drop. */
        if (cm_w3_readers[i].read == CM_ReadHeightmap && (!world.map || !world.map->vertices)) {
            CM_W3ClearMapData();
            Com_Error(ERR_DROP, "CM_LoadMap: no usable terrain (war3map.w3e) in %s\n", mapFilename);
        }
        yield();
    }
#ifndef DEBUG_MAP_LOAD
    (void)stage_start;
#endif
}

static float CM_W3SampleHeight(float sx, float sy, float (*height)(war3mapVertex_t const *), float missing) {
    war3map_t const *map = world.map;
    if (!map || !map->vertices || !map->width || !map->height) return missing;
    float x = fminf(fmaxf((sx - map->center.x) / TILE_SIZE, 0), map->width - 1);
    float y = fminf(fmaxf((sy - map->center.y) / TILE_SIZE, 0), map->height - 1);
    uint32_t x0 = (uint32_t)x, y0 = (uint32_t)y;
    uint32_t x1 = MIN(x0 + 1, map->width - 1), y1 = MIN(y0 + 1, map->height - 1);
    war3mapVertex_t const *vertices = map->vertices;
    war3mapVertex_t const *top = vertices + (size_t)y0 * map->width;
    war3mapVertex_t const *bottom = vertices + (size_t)y1 * map->width;
    return LerpNumber(LerpNumber(height(top + x0), height(top + x1), x - x0),
                      LerpNumber(height(bottom + x0), height(bottom + x1), x - x0), y - y0);
}

float CM_GetHeightAtPoint(float sx, float sy) {
    return CM_W3SampleHeight(sx, sy, CM_GetWar3MapVertexHeight, 0);
}

/* The camera stands on 1.29.2's smoothed ground (w3_camera_height.h), read from the vertices at each call so a test's
 * or an edit's terrain is never behind. */
float CM_GetCameraHeightAtPoint(float sx, float sy) { return W3_CameraHeight(world.map, sx, sy); }

/* Read the lower W3E corner, clamping to the vertex grid at the edges. */
static war3mapVertex_t const *CM_W3CornerAtPoint(float sx, float sy) {
    war3map_t const *map = world.map;
    if (!map || !map->vertices || !map->width || !map->height) return NULL;
    uint32_t const x = (uint32_t)fminf(fmaxf((sx - map->center.x) / TILE_SIZE, 0), map->width - 1);
    uint32_t const y = (uint32_t)fminf(fmaxf((sy - map->center.y) / TILE_SIZE, 0), map->height - 1);
    return (war3mapVertex_t const *)map->vertices + (size_t)y * map->width + x;
}

int32_t CM_GetCliffLevelAtPoint(float sx, float sy) {
    war3mapVertex_t const *corner = CM_W3CornerAtPoint(sx, sy);
    return corner ? corner->level : 0;
}

/* The ground queries switch at the midpoint on each axis, as the Lost Temple samples establish. */
static war3mapVertex_t const *CM_W3NearestGroundCorner(vec2_t const *point) {
    return CM_W3CornerAtPoint(point->x + TILE_SIZE / 2, point->y + TILE_SIZE / 2);
}

/* 1.29.2 locations switch to the nearest submerged corner's surface at the half tile.
 * Sampling only ground put point art on the bed. Dry banks still interpolate the ground. */
float CM_W3LocationHeight(vec2_t const *point) {
    war3mapVertex_t const *corner = CM_W3NearestGroundCorner(point);
    if (corner && corner->water) {
        float const water = CM_GetWar3MapVertexWaterHeight(corner);
        if (water > CM_GetWar3MapVertexHeight(corner)) return water;
    }
    return CM_GetHeightAtPoint(point->x, point->y);
}

/* A flyer's height counts from 1.29.2's coarse ground over the hills near it (w3_flyer_height.h). */
float CM_W3FlyerHeight(vec2_t const *point) { return W3_FlyerHeight(world.map, cm_w3_water_height, point); }

#include "world_w3_ground.inc"

uint32_t CM_W3GroundTypeAtPoint(vec2_t const *point) {
    war3mapVertex_t const *corner = CM_W3NearestGroundCorner(point);
    return corner && world.map->grounds && corner->ground < world.map->num_grounds
        ? world.map->grounds[corner->ground] : 0;
}

uint8_t CM_W3GroundVariationAtPoint(vec2_t const *point) {
    war3mapVertex_t const *corner = CM_W3NearestGroundCorner(point);
    return corner ? corner->groundVariation : 0;
}

float CM_GetWaterHeightAtPoint(float sx, float sy) {
    return CM_W3SampleHeight(sx, sy, CM_GetWar3MapVertexWaterHeight, -FLT_MAX);
}

vec2_t CM_GetNormalizedMapPosition(float x, float y) {
#ifdef BZ_TESTS
	if (test_world_bounds_set) {
		float width = test_world_bounds.max.x - test_world_bounds.min.x;
		float height = test_world_bounds.max.y - test_world_bounds.min.y;
		return (vec2_t){ width ? (x - test_world_bounds.min.x) / width : 0,
		                  height ? (y - test_world_bounds.min.y) / height : 0 };
	}
#endif
	if (!world.map) return (vec2_t){0, 0};
	float _x = (x - world.map->center.x) / ((world.map->width - 1) * TILE_SIZE);
	float _y = (y - world.map->center.y) / ((world.map->height - 1) * TILE_SIZE);
	return (vec2_t){ _x, _y };
}

vec2_t CM_GetDenormalizedMapPosition(float x, float y) {
#ifdef BZ_TESTS
	if (test_world_bounds_set)
		return (vec2_t){ x * (test_world_bounds.max.x - test_world_bounds.min.x) + test_world_bounds.min.x,
		                  y * (test_world_bounds.max.y - test_world_bounds.min.y) + test_world_bounds.min.y };
#endif
	if (!world.map) return (vec2_t){0, 0};
	float _x = x * (world.map->width - 1) * TILE_SIZE + world.map->center.x;
	float _y = y * (world.map->height - 1) * TILE_SIZE + world.map->center.y;
	return (vec2_t){ _x, _y };
}

box2_t CM_GetWorldBounds(void) {
#ifdef BZ_TESTS
    if (test_world_bounds_set) return test_world_bounds;
#endif
    return MAKE(box2_t,
        .min = world.map->center,
        .max = {
            .x = (world.map->width - 1)  * TILE_SIZE + world.map->center.x,
            .y = (world.map->height - 1) * TILE_SIZE + world.map->center.y,
        });
}

#ifndef TOOL_COMMON_NO_MPQ
/* Both worlds read the same WPM bytes; each module owns its path-data consumer. */
void CM_ReadPathMap(handle_t archive) {
    handle_t file;
    uint32_t header, version;
    uint32_t width, height;
    uint8_t *cells;
    if (!SFileOpenFileEx(archive, "war3map.wpm", SFILE_OPEN_FROM_MPQ, &file)) {
        CM_SetupPathMap(world.map ? world.map->width : 0, world.map ? world.map->height : 0, NULL);
        return;
    }
    SFileReadFile(file, &header, 4, NULL, NULL);
    SFileReadFile(file, &version, 4, NULL, NULL);
    SFileReadFile(file, &width, 4, NULL, NULL);
    SFileReadFile(file, &height, 4, NULL, NULL);
    if (!width || !height) {
        SFileCloseFile(file);
        CM_SetupPathMap(0, 0, NULL);
        return;
    }
    cells = MemAlloc(width * height);
    SFileReadFile(file, cells, width * height, 0, 0);
    SFileCloseFile(file);
    CM_SetupPathMap(width, height, cells);
    MemFree(cells);
}
#endif /* !TOOL_COMMON_NO_MPQ */

#if defined(BZ_CLIENT_WORLD) && defined(BZ_TESTS)
#include "shared/test.h"

static void W3_TestWriteLE16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void W3_TestWriteLE32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

/* Synthetic Reforged v13/subversion 11 placements in the layout of 3.0.1's own maps (docs/nx/formats-3.0.1.md): the
 * first doodad has one point light, the 36 bytes once taken for an uncounted empty slot. Two records make the next
 * rawcode a check on the preceding extension's size. */
TEST(client_world, reads_reforged_doodads_and_units_with_distinct_skin_ids) {
    uint8_t doodads[16 + 36 + 2 * 74 + 8] = { 'W','3','d','o', 13,0,0,0, 11,0,0,0, 2 };
    uint8_t units[16 + 2 * 127] = { 'W','3','d','o', 13,0,0,0, 11,0,0,0, 2 };
    for (unsigned i = 0; i < 2; i++) {
        uint8_t *d = doodads + 16 + i * (74 + 36);
        memcpy(d, "LTlt", 4);
        memcpy(d + 36, "skin", 4);
        W3_TestWriteLE32(d + 40, 0xff887766);
        d[44] = 2;
        d[45] = 85;
        W3_TestWriteLE32(d + 46, UINT32_MAX); /* drop table, zero item sets */
        W3_TestWriteLE32(d + 54, 100 + i); /* editor ID */
        W3_TestWriteLE32(d + 58, 200 + i); /* its number, then the lean about x and y */
        W3_TestWriteLE32(d + 70, 1 - i); /* lights */

        uint8_t *u = units + 16 + i * 127;
        memcpy(u, "hfoo", 4);
        memcpy(u + 36, "skin", 4);
        W3_TestWriteLE32(u + 40, UINT32_MAX); /* tint */
        u[44] = 1;
        W3_TestWriteLE32(u + 45, 5); /* owner */
        W3_TestWriteLE32(u + 51, 350); /* HP */
        W3_TestWriteLE32(u + 59, UINT32_MAX); /* drop table */
        W3_TestWriteLE32(u + 99, UINT32_MAX); /* no random unit data */
        W3_TestWriteLE32(u + 111, 300 + i); /* editor ID, then the lean and no lights */
    }
    for (unsigned truncated = 0; truncated <= 1; truncated++) {
        handle_t archive = NULL;
        cstring_t path = Test_TempPath(truncated ? "short-v13.mpq" : "placements-v13.mpq");
        if (!SFileCreateArchive(path, 0, 16, &archive)) { T_ASSERT(false); return; }
        T_ASSERT(SFileAddFileFromBuffer(archive, "war3map.doo", doodads,
                                       sizeof(doodads) - (truncated ? 9 : 0)));
        T_ASSERT(SFileAddFileFromBuffer(archive, "war3mapUnits.doo", units, sizeof(units) - truncated));
        T_ASSERT(SFileCloseArchive(archive));
        if (!SFileOpenArchive(path, 0, 0, &archive)) { T_ASSERT(false); return; }
        doodad_t *saved = world.doodads;
        world.doodads = NULL;
        CM_ReadDoodads(archive);
        CM_ReadUnitDoodads(archive);
        SFileCloseArchive(archive);
        unsigned nd = 0, nu = 0;
        while (world.doodads) {
            doodad_t *d = world.doodads;
            world.doodads = d->next;
            if (d->doodID == MAKEFOURCC('h','f','o','o')) {
                T_EQ(d->unitID, 301u - truncated - nu);
                nu++;
                T_EQ(d->player, 5);
                T_EQ(d->hitPoints, 350);
            } else {
                T_EQ(d->doodID, MAKEFOURCC('L','T','l','t'));
                T_EQ(d->unitID, 101u - truncated - nd);
                nd++;
                T_EQ(d->color, 0xff887766u);
                T_ASSERT(d->treeLife == 85 && d->flags == 2);
            }
            CM_W3FreeDoodadPlacement(d);
            MemFree(d);
        }
        world.doodads = saved;
        T_EQ(nd, 2u - truncated);
        T_EQ(nu, 2u - truncated);
    }
}

/* Reforged 1.32+ keeps doo version 8 / subversion 11 and adds a skin rawcode after the scale (Footmen Frenzy
 * Solo 1.7, w3i game version 2.0.4). The same header from a 1.31 map has no skin, so the w3i game version decides. */
TEST(client_world, reads_v8_placements_with_skins_only_for_1_32_maps) {
    static uint32_t const versions[][2] = { { 1, 31 }, { 2, 0 } };
    mapInfo_t const saved_info = world.info;
    FOR_LOOP(v, 2) {
        uint32_t const skin = v ? 4 : 0, dsize = 50 + skin, usize = 107 + skin;
        uint8_t doodads[16 + 2 * 54 + 8] = { 'W','3','d','o', 8,0,0,0, 11,0,0,0, 2 };
        uint8_t units[16 + 2 * 111] = { 'W','3','d','o', 8,0,0,0, 11,0,0,0, 2 };
        for (unsigned i = 0; i < 2; i++) {
            uint8_t *d = doodads + 16 + i * dsize, *u = units + 16 + i * usize;
            memcpy(d, "LTlt", 4);
            if (skin) memcpy(d + 36, "LTlt", 4);
            d[36 + skin] = 2, d[37 + skin] = 85; /* flags, life */
            W3_TestWriteLE32(d + 38 + skin, UINT32_MAX); /* drop table, zero item sets */
            W3_TestWriteLE32(d + 46 + skin, 100 + i); /* editor ID */
            memcpy(u, "hfoo", 4), u[36 + skin] = 1;
            if (skin) memcpy(u + 36, "hfoo", 4);
            W3_TestWriteLE32(u + 37 + skin, 27); /* owner: 1.29+ Neutral Passive */
            W3_TestWriteLE32(u + 43 + skin, 350); /* HP */
            W3_TestWriteLE32(u + 51 + skin, UINT32_MAX); /* drop table */
            W3_TestWriteLE32(u + 91 + skin, UINT32_MAX); /* no random unit data */
            W3_TestWriteLE32(u + 103 + skin, 300 + i); /* editor ID */
        }
        handle_t archive = NULL;
        cstring_t path = Test_TempPath(v ? "placements-v8-skins.mpq" : "placements-v8.mpq");
        if (!SFileCreateArchive(path, 0, 16, &archive)) { T_ASSERT(false); return; }
        T_ASSERT(SFileAddFileFromBuffer(archive, "war3map.doo", doodads, 16 + 2 * dsize + 8));
        T_ASSERT(SFileAddFileFromBuffer(archive, "war3mapUnits.doo", units, 16 + 2 * usize));
        T_ASSERT(SFileCloseArchive(archive));
        if (!SFileOpenArchive(path, 0, 0, &archive)) { T_ASSERT(false); return; }
        doodad_t *saved = world.doodads;
        world.doodads = NULL;
        world.info.fileFormat = v ? 33 : 28;
        world.info.gameVersionMajor = versions[v][0], world.info.gameVersionMinor = versions[v][1];
        CM_ReadDoodads(archive);
        CM_ReadUnitDoodads(archive);
        SFileCloseArchive(archive);
        unsigned nd = 0, nu = 0;
        while (world.doodads) {
            doodad_t *d = world.doodads;
            world.doodads = d->next;
            if (d->doodID == MAKEFOURCC('h','f','o','o')) {
                T_EQ(d->unitID, 301u - nu);
                nu++;
                T_ASSERT(d->player == 27 && d->hitPoints == 350);
            } else {
                T_EQ(d->doodID, MAKEFOURCC('L','T','l','t'));
                T_EQ(d->unitID, 101u - nd);
                nd++;
                T_EQ(d->treeLife, 85);
                T_EQ(d->flags, 2);
            }
            CM_W3FreeDoodadPlacement(d);
            MemFree(d);
        }
        world.doodads = saved;
        T_ASSERT(nd == 2 && nu == 2);
    }
    world.info = saved_info;
}

typedef struct { uint8_t data[1024]; size_t size; } w3TestBlob_t;
#define W3_PUT(b, ...) W3_TestPut(b, (uint32_t[]){ __VA_ARGS__ }, sizeof((uint32_t[]){ __VA_ARGS__ }))
static void W3_TestPut(w3TestBlob_t *b, void const *bytes, size_t size) { memcpy(b->data + b->size, bytes, size); b->size += size; }
static void W3_TestPutStr(w3TestBlob_t *b, cstring_t text) { W3_TestPut(b, text, strlen(text) + 1); }

/* A w3i shaped like Footmen Frenzy Solo 1.7's: format 33 (Reforged 2.0), players 0 and 11 plus observer slots 12
 * and 23 of the 24-slot layout, and the optional tables empty. */
static void W3_TestInfoBlob(w3TestBlob_t *b, uint32_t format, uint32_t const *players, uint32_t count) {
    static float const camera[8] = { -2816, -3328, 2816, 2816, -2816, 2816, 2816, -3328 };
    b->size = 0;
    W3_PUT(b, format, 11681, format >= 28 ? 6117 : 6052); /* a classic format is a map saved before 1.29's editor */
    if (format >= 28) W3_PUT(b, 2, 0, 4, 23745);
    FOR_LOOP(i, 4) W3_TestPutStr(b, "TRIGSTR_001");
    W3_TestPut(b, camera, sizeof(camera));
    W3_PUT(b, 6, 6, 6, 6, 52, 52, 0x2fe7a); /* camera complements, playable size, flags */
    W3_TestPut(b, "Y", 1);
    W3_PUT(b, UINT32_MAX);
    FOR_LOOP(i, 4) W3_TestPutStr(b, "");
    W3_PUT(b, 1); /* game data set */
    FOR_LOOP(i, 4) W3_TestPutStr(b, "");
    W3_PUT(b, 0, 0, 0, 0, 0xff000000, 0); /* fog style, start, end, density, color; weather */
    W3_TestPut(b, "\0\0", 2); /* sound environment, light environment */
    W3_PUT(b, UINT32_MAX); /* water color */
    if (format >= 28) W3_PUT(b, 0); /* script type */
    if (format >= 31) W3_PUT(b, 3, 1);
    if (format >= 32) W3_PUT(b, 1250, 3000);
    if (format >= 33) W3_PUT(b, 900);
    W3_PUT(b, count);
    FOR_LOOP(i, count) {
        W3_PUT(b, players[i], 1, 1, 1);
        W3_TestPutStr(b, players[i] < 12 ? "Red" : "Observer");
        W3_PUT(b, 0, 0, 0, 0); /* start position, ally priorities */
        if (format >= 31) W3_PUT(b, 0, 0);
    }
    W3_PUT(b, 1, 0xb, 0xff000801);
    W3_TestPutStr(b, "Force 1");
    W3_PUT(b, 0, 0, 0, 0); /* upgrades, techs, random units, random items */
}

static bool W3_TestReadInfo(w3TestBlob_t const *b, cstring_t name, mapInfo_t *info) {
    handle_t archive = NULL;
    cstring_t path = Test_TempPath(name);
    bool ok;
    memset(info, 0, sizeof(*info));
    if (!SFileCreateArchive(path, 0, 16, &archive)) return false;
    ok = SFileAddFileFromBuffer(archive, "war3map.w3i", b->data, (uint32_t)b->size);
    SFileCloseArchive(archive);
    if (!ok || !SFileOpenArchive(path, 0, 0, &archive)) return false;
    ok = CM_ReadInfoInto(archive, info, false);
    SFileCloseArchive(archive);
    return ok;
}

/* Format 33 adds the minimum zoom after 31's modes and 32's zoom pair. A player past slot 11 is the 1.29+ 24-slot
 * layout: slots 12-23 are players like 0-11, and the neutrals 24-27 stay unused by the w3i. */
TEST(client_world, reads_w3i_format_33_with_24_player_slots) {
    static uint32_t const reforged[] = { 0, 11, 12, 23 }, classic[] = { 0, 1 };
    w3TestBlob_t blob;
    mapInfo_t info;
    W3_TestInfoBlob(&blob, 33, reforged, 4);
    T_ASSERT(W3_TestReadInfo(&blob, "w3i-33.mpq", &info));
    T_ASSERT(info.fileFormat == 33 && info.gameVersionMajor == 2 && info.gameVersionBuild == 23745);
    T_ASSERT(info.supportedModes == 3 && info.defaultZoomOverride == 1250 && info.maximumZoomOverride == 3000);
    T_EQ(info.minimumZoomOverride, 900u);
    T_ASSERT(info.players[0].used && info.players[11].used && info.players[12].used && info.players[23].used);
    T_ASSERT(!info.players[13].used);
    FOR_LOOP(i, MAX_PLAYERS - PLAYER_NEUTRAL_AGGRESSIVE) T_ASSERT(!info.players[PLAYER_NEUTRAL_AGGRESSIVE + i].used);
    T_ASSERT(info.wideSlots);
    T_EQ(MapInfo_NeutralSlot(&info), (uint32_t)MAP_WIDE_PLAYER_SLOTS);
    T_EQ(info.num_teams, 1u);
    if (info.num_teams == 1) T_EQ(info.teams[0].playerMasks, 0xff000801u);
    CM_FreeMapInfo(&info);
    W3_TestInfoBlob(&blob, 25, classic, 2);
    T_ASSERT(W3_TestReadInfo(&blob, "w3i-25.mpq", &info));
    T_ASSERT(info.players[1].used && !info.wideSlots);
    T_EQ(MapInfo_NeutralSlot(&info), (uint32_t)MAP_CLASSIC_PLAYER_SLOTS);
    CM_FreeMapInfo(&info);
}

static size_t W3_TestVersionBlob(uint8_t *blob, size_t size) {
    static char const key[] = "VS_VERSION_INFO";
    size_t const block_offset = 8;
    size_t const key_offset = block_offset + 6;
    size_t const key_bytes = (sizeof(key) - 1) * 2;
    size_t const value_offset = (key_offset + key_bytes + 2 + 3u) & ~(size_t)3u;
    size_t const block_end = value_offset + WC3_VS_FIXEDFILEINFO_SIZE;

    if (size < block_end) return 0;
    memset(blob, 0, size);
    W3_TestWriteLE16(blob + block_offset, (uint16_t)(block_end - block_offset));
    W3_TestWriteLE16(blob + block_offset + 2, WC3_VS_FIXEDFILEINFO_SIZE);
    W3_TestWriteLE16(blob + block_offset + 4, 0);
    for (size_t i = 0; i < sizeof(key) - 1; i++)
        blob[key_offset + i * 2] = (uint8_t)key[i];

    W3_TestWriteLE32(blob + value_offset, WC3_VS_FIXEDFILEINFO_SIGNATURE);
    W3_TestWriteLE32(blob + value_offset + 4, WC3_VS_FIXEDFILEINFO_VERSION);
    W3_TestWriteLE32(blob + value_offset + 8, (1u << 16) | 29u);
    W3_TestWriteLE32(blob + value_offset + 12, (2u << 16) | 9231u);
    W3_TestWriteLE32(blob + value_offset + 16, (1u << 16) | 29u);
    W3_TestWriteLE32(blob + value_offset + 20, (2u << 16) | 9231u);
    return value_offset;
}

TEST(wc3_data_version, parses_version_info_without_pe_headers) {
    uint8_t blob[128];
    wc3ExecutableVersion_t version = { 0 };
    W3_TestVersionBlob(blob, sizeof(blob));

    T_ASSERT(W3_ParseExecutableVersion(blob, sizeof(blob), &version));
    T_EQ(version.file[0], 1); T_EQ(version.file[1], 29);
    T_EQ(version.file[2], 2); T_EQ(version.file[3], 9231);
    T_EQ(version.product[0], 1); T_EQ(version.product[1], 29);
    T_EQ(version.product[2], 2); T_EQ(version.product[3], 9231);
}

TEST(wc3_data_version, rejects_false_or_truncated_version_resources) {
    uint8_t blob[128];
    wc3ExecutableVersion_t version = { 0 };
    size_t value_offset = W3_TestVersionBlob(blob, sizeof(blob));

    W3_TestWriteLE32(blob + value_offset, 0xFEEF04BCu);
    T_ASSERT(!W3_ParseExecutableVersion(blob, sizeof(blob), &version));

    value_offset = W3_TestVersionBlob(blob, sizeof(blob));
    (void)value_offset;
    T_ASSERT(!W3_ParseExecutableVersion(blob, 72, &version));
}

/* Client path queries must use their own cells and replace them cleanly between maps. */
TEST(client_world, terrain_path_flags_survive_load_replace_and_clear) {
    uint8_t cells[] = { 2, 4, 8, 16 }, flags = 0;
    CM_SetupTestWorldBounds(&(box2_t){ .min = { 0, 0 }, .max = { 64, 64 } });
    CM_SetupPathMap(2, 2, cells);
    T_ASSERT(CM_GetPathingFlagsAt(&(vec2_t){ 48, 16 }, &flags)); T_EQ(flags, 4);
    T_ASSERT(CM_GetPathingFlagsAt(&(vec2_t){ 16, 48 }, &flags)); T_EQ(flags, 8);
    T_ASSERT(!CM_GetPathingFlagsAt(&(vec2_t){ 64, 16 }, &flags));
    CM_SetupPathMap(1, 1, cells);
    T_ASSERT(CM_GetPathingFlagsAt(&(vec2_t){ 48, 48 }, &flags)); T_EQ(flags, 2);
    CM_SetupPathMap(0, 0, NULL);
    T_ASSERT(!CM_GetPathingFlagsAt(&(vec2_t){ 16, 16 }, &flags));
    CM_SetupTestWorldBounds(NULL);
}
#endif
