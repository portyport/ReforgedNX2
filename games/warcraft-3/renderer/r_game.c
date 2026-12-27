#include "games/warcraft-3/common/cursor.h"
#include "games/warcraft-3/common/area_preview.h"
#include "renderer/r_game.h"
#include "renderer/r_async.h"
#include "games/warcraft-3/common/wc3_coords.h"
#include "games/warcraft-3/common/effect_rotation.h"
#include "mdx/r_mdx_classic.h"
#include "mdx/r_mdx_popcorn.h"
#include "r_lightning.h"
#include "r_peer_cursor.h"
#include "r_socket.h"
#include "w3m/r_war3map.h"
#include "r_weather.h"
#include "common/stb_slk.h"
#include "games/warcraft-3/common/minimap_render.h"
#include "games/warcraft-3/common/player_colors.h"
#include "games/warcraft-3/common/selection_circle.h"
#include "games/warcraft-3/common/sound_labels.h"
#include "common/map_load_debug.h"
#include <ctype.h>
#include <limits.h>
#include <math.h>

void _W3M_RegisterMap(cstring_t mapFileName);
bool _W3M_UpdateMapFile(cstring_t name, void const *data, uint32_t size);
bool _W3M_UpdateMapFilePart(cstring_t name, mapFilePart_t const *part);
void _W3M_DrawWorld(void);
void _W3M_DrawShadowCasters(void);
void _W3M_DrawAlphaSurfaces(void);
bool _W3M_TraceLine(line3_t const *gline, vec3_t *output);

/* MMP v0 is a fixed little-endian header followed by 16-byte icon records. */
typedef struct { uint32_t kind, x, y; color32_t bgra; } mmpIcon_t;
typedef struct { uint32_t version, count; mmpIcon_t icons[]; } mmp_t;
static struct { PATHSTR map; texture_t const *image, *icons[3]; mmp_t *mmp; } preview;

static texture_t const *minimap_special[WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING + 1];
static stbIniCache_t minimap_theme, minimap_map_skin;

/* war3map.mmp icon kinds 0/1/2. The MiniMapIcon folder (War3.mpq, so RoC too) holds one texture per kind; the start
 * location is the white X retail 1.29.2 tints with the MMP colour. Circle of Power stood in for it before. */
static cstring_t const preview_art[] = {
    "UI\\Minimap\\MiniMapIcon\\MinimapIconGold.blp",
    "UI\\Minimap\\MiniMapIcon\\MinimapIconNeutralBuilding.blp",
    "UI\\Minimap\\MiniMapIcon\\MinimapIconStartLoc.blp",
};
#define BZ_MMP_CANVAS 256.0f // pixels; World Editor MMP coordinates use this square; projects preview markers
#define BZ_MMP_ICON_SIZE 16.0f // pixels; native minimap marker footprint in the 256-pixel preview

static cstring_t selCirclesNames[NUM_SELECTION_CIRCLES] = {
    "ReplaceableTextures\\Selection\\SelectionCircleSmall.blp",
    "ReplaceableTextures\\Selection\\SelectionCircleMed.blp",
    "ReplaceableTextures\\Selection\\SelectionCircleLarge.blp",
};

static slkField_t const terrain_schema[] = {
    { "", offsetof(w3TerrainArt_t, id), STB_SLK_FOURCC },
    { "dir", offsetof(w3TerrainArt_t, dir), STB_SLK_STR },
    { "file", offsetof(w3TerrainArt_t, file), STB_SLK_STR },
    { NULL, 0, 0 },
};

static slkField_t const cliff_schema[] = {
    { "", offsetof(w3CliffType_t, id), STB_SLK_FOURCC },
    { "texDir", offsetof(w3CliffType_t, texDir), STB_SLK_STR },
    { "texFile", offsetof(w3CliffType_t, texFile), STB_SLK_STR },
    { "groundTile", offsetof(w3CliffType_t, groundTile), STB_SLK_FOURCC },
    { "upperTile", offsetof(w3CliffType_t, upperTile), STB_SLK_FOURCC },
    { "rampModelDir", offsetof(w3CliffType_t, rampModelDir), STB_SLK_STR },
    { "cliffModelDir", offsetof(w3CliffType_t, cliffModelDir), STB_SLK_STR },
    { NULL, 0, 0 },
};

typedef struct {
    uint32_t id;
    float height;
    cstring_t texFile;
    uint32_t numTex;
    float texRate;
    uint32_t color[4][4]; /* Smin, Smax, Dmin, Dmax; each R, G, B, A. */
    uint32_t shoreInFog;
    cstring_t shoreDir, shoreFile[W3_SHORE_COUNT];
} w3WaterRow_t;

#define WATER_COLOR_FIELDS(prefix, band) \
    { prefix "_R", offsetof(w3WaterRow_t, color[band][0]), STB_SLK_INT }, \
    { prefix "_G", offsetof(w3WaterRow_t, color[band][1]), STB_SLK_INT }, \
    { prefix "_B", offsetof(w3WaterRow_t, color[band][2]), STB_SLK_INT }, \
    { prefix "_A", offsetof(w3WaterRow_t, color[band][3]), STB_SLK_INT }

static slkField_t const water_schema[] = {
    { "", offsetof(w3WaterRow_t, id), STB_SLK_FOURCC },
    { "height", offsetof(w3WaterRow_t, height), STB_SLK_FLOAT },
    { "texFile", offsetof(w3WaterRow_t, texFile), STB_SLK_STR },
    { "numTex", offsetof(w3WaterRow_t, numTex), STB_SLK_INT },
    { "texRate", offsetof(w3WaterRow_t, texRate), STB_SLK_FLOAT },
    WATER_COLOR_FIELDS("Smin", 0),
    WATER_COLOR_FIELDS("Smax", 1),
    WATER_COLOR_FIELDS("Dmin", 2),
    WATER_COLOR_FIELDS("Dmax", 3),
    { "shoreInFog", offsetof(w3WaterRow_t, shoreInFog), STB_SLK_INT },
    { "shoreDir", offsetof(w3WaterRow_t, shoreDir), STB_SLK_STR },
    { "shoreSFile", offsetof(w3WaterRow_t, shoreFile[W3_SHORE_LINE]), STB_SLK_STR },
    { "shoreOCFile", offsetof(w3WaterRow_t, shoreFile[W3_SHORE_OUTSIDE_CORNER]), STB_SLK_STR },
    { "shoreICFile", offsetof(w3WaterRow_t, shoreFile[W3_SHORE_INSIDE_CORNER]), STB_SLK_STR },
    { NULL, 0, 0 },
};
#undef WATER_COLOR_FIELDS

static cstring_t modelNames[MODEL_COUNT] = {
    "UI\\Feedback\\SelectionCircle\\SelectionCircle.mdx"
};

static PATHSTR cursor_model_name;
static model_t const *cursor_active_model;
static cstring_t cursor_bad_anim;
static model_t *cursor_model;
static bool cursor_load_attempted;
static struct {
    cstring_t anim;
    color32_t tint;
} const cursor_modes[WC3_CURSOR_COUNT] = {
    [WC3_CURSOR_NORMAL] = { "Normal", {255,255,255,255} },
    [WC3_CURSOR_SELECT_YELLOW] = { "Select", {255,255,0,255} },
    [WC3_CURSOR_SELECT_RED] = { "Select", {255,0,0,255} },
    [WC3_CURSOR_SELECT_GREEN] = { "Select", {0,255,0,255} },
    [WC3_CURSOR_TARGET] = { "Target", {255,255,255,255} },
    [WC3_CURSOR_TARGET_SELECT_YELLOW] = { "TargetSelect", {255,255,0,255} },
    [WC3_CURSOR_TARGET_SELECT_RED] = { "TargetSelect", {255,0,0,255} },
    [WC3_CURSOR_TARGET_SELECT_GREEN] = { "TargetSelect", {0,255,0,255} },
    [WC3_CURSOR_SIGNAL] = { "TargetSelect", {0,0,0,0} }, /* Dynamic skin/player color. */
    [WC3_CURSOR_HOLD_ITEM] = { "HoldItem", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_LEFT] = { "Scroll Left", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_RIGHT] = { "Scroll Right", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_UP] = { "Scroll Up", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_DOWN] = { "Scroll Down", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_UP_LEFT] = { "Scroll Up Left", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_UP_RIGHT] = { "Scroll Up Right", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_DOWN_LEFT] = { "Scroll Down Left", {255,255,255,255} },
    [WC3_CURSOR_SCROLL_DOWN_RIGHT] = { "Scroll Down Right", {255,255,255,255} },
};

static wc3CursorMode_t R_ResolveCursorMode(drawCursor_t const *cursor) {
    static wc3CursorMode_t const scroll[3][3] = {
        {WC3_CURSOR_SCROLL_UP_LEFT, WC3_CURSOR_SCROLL_UP, WC3_CURSOR_SCROLL_UP_RIGHT},
        {WC3_CURSOR_SCROLL_LEFT, WC3_CURSOR_NORMAL, WC3_CURSOR_SCROLL_RIGHT},
        {WC3_CURSOR_SCROLL_DOWN_LEFT, WC3_CURSOR_SCROLL_DOWN, WC3_CURSOR_SCROLL_DOWN_RIGHT},
    };
    /* CSignalMode locks the owner until exit; neither hover nor scroll replaces it. */
    if (cursor->interaction == WC3_POINTER_SIGNALING) return WC3_CURSOR_SIGNAL;
    if (cursor->scroll.x || cursor->scroll.y)
        return scroll[1 - (cursor->scroll.y > 0) + (cursor->scroll.y < 0)]
                     [1 + (cursor->scroll.x > 0) - (cursor->scroll.x < 0)];
    if (cursor->interaction == WC3_POINTER_HOLDING) return WC3_CURSOR_HOLD_ITEM;
    bool const target = cursor->interaction == WC3_POINTER_TARGETING;
    if (!cursor->hover) return target ? WC3_CURSOR_TARGET : WC3_CURSOR_NORMAL;
    wc3CursorMode_t const selection = cursor->hostile ? WC3_CURSOR_SELECT_RED :
        cursor->friendly ? WC3_CURSOR_SELECT_GREEN : WC3_CURSOR_SELECT_YELLOW;
    return (wc3CursorMode_t)(selection + (target ? WC3_CURSOR_TARGET : 0));
}
static cstring_t cursor_anim;
static uint32_t cursor_time, cursor_frame;
static bool cursor_restart;

static w3TerrainArt_t *g_terrain_rows; static uint32_t g_terrain_count; static slkIndex_t g_terrain_idx;
static w3CliffType_t *g_cliff_rows;   static uint32_t g_cliff_count;   static slkIndex_t g_cliff_idx;
static texture_t const *g_blight_texture;

typedef struct {
    cstring_t name;
    cstring_t sound_label;
} wc3AnimLookup_t;
typedef struct {
    cstring_t name;
    cstring_t files;
    cstring_t directory;
    cstring_t code, flags; /* 3.0.1's rows name their SND key themselves; before, AnimLookups.slk did */
    float volume, pitch, pitch_variance, min_distance, max_distance, distance_cutoff;
} wc3AnimSound_t;
typedef struct {
    cstring_t name;
    cstring_t model_path;
    model_t *model;
} wc3SpawnData_t;
typedef struct {
    cstring_t name;
    cstring_t dir;
    cstring_t file;
    cstring_t blend_mode;
    int rows, columns;
    float scale, lifespan, decay_time;
    int uv_lifespan_start, uv_lifespan_end, lifespan_repeat;
    int uv_decay_start, uv_decay_end, decay_repeat;
    float start_r, start_g, start_b, start_a;
    float middle_r, middle_g, middle_b, middle_a;
    float end_r, end_g, end_b, end_a;
    cstring_t water, sound;
    texture_t const *texture;
    bool texture_attempted, unsupported_warned, atlas_warned;
} wc3SplatData_t;
typedef struct {
    cstring_t name;
    cstring_t dir;
    cstring_t file;
    cstring_t blend_mode;
    float scale, birth_time, pause_time, decay_time;
    float start_r, start_g, start_b, start_a;
    float middle_r, middle_g, middle_b, middle_a;
    float end_r, end_g, end_b, end_a;
    texture_t const *texture;
    bool texture_attempted;
} wc3UberSplatData_t;

typedef struct {
    cstring_t family, name, dir, file;
    texture_t const **texture;
    bool *attempted;
} wc3SplatTextureParams_t;
typedef struct {
    cstring_t path, family;
    slkField_t const *schema;
    void **rows;
    uint32_t size;
} wc3EventTable_t;

static slkField_t const anim_lookup_schema[] = {
    { "", offsetof(wc3AnimLookup_t, name), STB_SLK_STR },
    { "SoundLabel", offsetof(wc3AnimLookup_t, sound_label), STB_SLK_STR },
    { NULL, 0, 0 },
};
static slkField_t const anim_sound_schema[] = {
    { "", offsetof(wc3AnimSound_t, name), STB_SLK_STR },
    { "FileNames", offsetof(wc3AnimSound_t, files), STB_SLK_STR },
    { "DirectoryBase", offsetof(wc3AnimSound_t, directory), STB_SLK_STR },
    { "AnimationEventCode", offsetof(wc3AnimSound_t, code), STB_SLK_STR },
    { "Flags", offsetof(wc3AnimSound_t, flags), STB_SLK_STR },
    { "Volume", offsetof(wc3AnimSound_t, volume), STB_SLK_FLOAT },
    { "Pitch", offsetof(wc3AnimSound_t, pitch), STB_SLK_FLOAT },
    { "PitchVariance", offsetof(wc3AnimSound_t, pitch_variance), STB_SLK_FLOAT },
    { "MinDistance", offsetof(wc3AnimSound_t, min_distance), STB_SLK_FLOAT },
    { "MaxDistance", offsetof(wc3AnimSound_t, max_distance), STB_SLK_FLOAT },
    { "DistanceCutoff", offsetof(wc3AnimSound_t, distance_cutoff), STB_SLK_FLOAT },
    { NULL, 0, 0 },
};

static wc3AnimLookup_t *anim_lookup_rows; static uint32_t anim_lookup_count;
static wc3AnimSound_t *anim_sound_rows; static uint32_t anim_sound_count;
static slkField_t const spawn_data_schema[] = {
    { "", offsetof(wc3SpawnData_t, name), STB_SLK_STR },
    { "Model", offsetof(wc3SpawnData_t, model_path), STB_SLK_STR },
    { NULL, 0, 0 },
};
static wc3SpawnData_t *spawn_data_rows; static uint32_t spawn_data_count;
static slkField_t const splat_data_schema[] = {
    { "", offsetof(wc3SplatData_t, name), STB_SLK_STR },
    { "Dir", offsetof(wc3SplatData_t, dir), STB_SLK_STR },
    { "file", offsetof(wc3SplatData_t, file), STB_SLK_STR },
    { "BlendMode", offsetof(wc3SplatData_t, blend_mode), STB_SLK_STR },
    { "Rows", offsetof(wc3SplatData_t, rows), STB_SLK_INT },
    { "Columns", offsetof(wc3SplatData_t, columns), STB_SLK_INT },
    { "Scale", offsetof(wc3SplatData_t, scale), STB_SLK_FLOAT },
    { "Lifespan", offsetof(wc3SplatData_t, lifespan), STB_SLK_FLOAT },
    { "Decay", offsetof(wc3SplatData_t, decay_time), STB_SLK_FLOAT },
    { "UVLifespanStart", offsetof(wc3SplatData_t, uv_lifespan_start), STB_SLK_INT },
    { "UVLifespanEnd", offsetof(wc3SplatData_t, uv_lifespan_end), STB_SLK_INT },
    { "LifespanRepeat", offsetof(wc3SplatData_t, lifespan_repeat), STB_SLK_INT },
    { "UVDecayStart", offsetof(wc3SplatData_t, uv_decay_start), STB_SLK_INT },
    { "UVDecayEnd", offsetof(wc3SplatData_t, uv_decay_end), STB_SLK_INT },
    { "DecayRepeat", offsetof(wc3SplatData_t, decay_repeat), STB_SLK_INT },
    { "StartR", offsetof(wc3SplatData_t, start_r), STB_SLK_FLOAT },
    { "StartG", offsetof(wc3SplatData_t, start_g), STB_SLK_FLOAT },
    { "StartB", offsetof(wc3SplatData_t, start_b), STB_SLK_FLOAT },
    { "StartA", offsetof(wc3SplatData_t, start_a), STB_SLK_FLOAT },
    { "MiddleR", offsetof(wc3SplatData_t, middle_r), STB_SLK_FLOAT },
    { "MiddleG", offsetof(wc3SplatData_t, middle_g), STB_SLK_FLOAT },
    { "MiddleB", offsetof(wc3SplatData_t, middle_b), STB_SLK_FLOAT },
    { "MiddleA", offsetof(wc3SplatData_t, middle_a), STB_SLK_FLOAT },
    { "EndR", offsetof(wc3SplatData_t, end_r), STB_SLK_FLOAT },
    { "EndG", offsetof(wc3SplatData_t, end_g), STB_SLK_FLOAT },
    { "EndB", offsetof(wc3SplatData_t, end_b), STB_SLK_FLOAT },
    { "EndA", offsetof(wc3SplatData_t, end_a), STB_SLK_FLOAT },
    { "Water", offsetof(wc3SplatData_t, water), STB_SLK_STR },
    { "Sound", offsetof(wc3SplatData_t, sound), STB_SLK_STR },
    { NULL, 0, 0 },
};
static wc3SplatData_t *splat_data_rows; static uint32_t splat_data_count;
static slkField_t const uber_splat_data_schema[] = {
    { "", offsetof(wc3UberSplatData_t, name), STB_SLK_STR },
    { "Dir", offsetof(wc3UberSplatData_t, dir), STB_SLK_STR },
    { "file", offsetof(wc3UberSplatData_t, file), STB_SLK_STR },
    { "BlendMode", offsetof(wc3UberSplatData_t, blend_mode), STB_SLK_STR },
    { "Scale", offsetof(wc3UberSplatData_t, scale), STB_SLK_FLOAT },
    { "BirthTime", offsetof(wc3UberSplatData_t, birth_time), STB_SLK_FLOAT },
    { "PauseTime", offsetof(wc3UberSplatData_t, pause_time), STB_SLK_FLOAT },
    { "Decay", offsetof(wc3UberSplatData_t, decay_time), STB_SLK_FLOAT },
    { "StartR", offsetof(wc3UberSplatData_t, start_r), STB_SLK_FLOAT },
    { "StartG", offsetof(wc3UberSplatData_t, start_g), STB_SLK_FLOAT },
    { "StartB", offsetof(wc3UberSplatData_t, start_b), STB_SLK_FLOAT },
    { "StartA", offsetof(wc3UberSplatData_t, start_a), STB_SLK_FLOAT },
    { "MiddleR", offsetof(wc3UberSplatData_t, middle_r), STB_SLK_FLOAT },
    { "MiddleG", offsetof(wc3UberSplatData_t, middle_g), STB_SLK_FLOAT },
    { "MiddleB", offsetof(wc3UberSplatData_t, middle_b), STB_SLK_FLOAT },
    { "MiddleA", offsetof(wc3UberSplatData_t, middle_a), STB_SLK_FLOAT },
    { "EndR", offsetof(wc3UberSplatData_t, end_r), STB_SLK_FLOAT },
    { "EndG", offsetof(wc3UberSplatData_t, end_g), STB_SLK_FLOAT },
    { "EndB", offsetof(wc3UberSplatData_t, end_b), STB_SLK_FLOAT },
    { "EndA", offsetof(wc3UberSplatData_t, end_a), STB_SLK_FLOAT },
    { NULL, 0, 0 },
};
static wc3UberSplatData_t *uber_splat_rows; static uint32_t uber_splat_count;
typedef struct { model_t const *model; uint32_t frame, render_time, generation; bool valid; } wc3EventState_t;
typedef struct { uintptr_t instance_id; wc3EventState_t state; } wc3CameraEventState_t;
typedef enum {
    WC3_EVENT_NONE, WC3_EVENT_SOUND, WC3_EVENT_SPAWN, WC3_EVENT_SPLAT, WC3_EVENT_FOOTPRINT, WC3_EVENT_UBER_SPLAT,
} wc3EventKind_t;
typedef struct { cstring_t prefix; wc3EventKind_t kind; } wc3EventFamily_t;
static wc3EventFamily_t const event_families[] = {
    { "SND", WC3_EVENT_SOUND },
    { "SPN", WC3_EVENT_SPAWN },
    { "SPL", WC3_EVENT_SPLAT },
    { "FPT", WC3_EVENT_FOOTPRINT },
    { "UBR", WC3_EVENT_UBER_SPLAT },
};
typedef struct {
    renderEntity_t const *entity;
    mdxModel_t const *model;
    mdxEvent_t const *event;
    mat4_t const *transform;
    wc3EventFamily_t const *family;
    uint32_t depth;
    bool entity_camera;
    bool ui_sprite;
    model_t const *source_model;
    uintptr_t source_instance_id;
} wc3EventParams_t;
typedef struct {
    renderEntity_t const *entity;
    mdxModel_t const *model;
    wc3EventState_t *state;
    mat4_t const *transform;
    uint32_t depth;
    bool entity_camera;
    bool ui_sprite;
    model_t const *source_model;
    uintptr_t source_instance_id;
} wc3EventDispatchParams_t;
static wc3EventState_t event_state[MAX_GAME_ENTITIES];
static wc3CameraEventState_t *camera_event_states;
static size_t camera_event_state_count, camera_event_state_capacity;
#define WC3_EVENT_WARNING_MAX 128
typedef struct { char kind[32], name[80]; } wc3EventWarning_t;
static wc3EventWarning_t event_warnings[WC3_EVENT_WARNING_MAX];
static uint32_t event_warning_count;
static bool event_warning_overflow_logged;
#define WC3_EVENT_SPAWN_MAX 128 // effects; bounds renderer-owned SPN children without heap growth
typedef struct {
    model_t *model; model_t const *source_model; uintptr_t source_instance_id; mat4_t transform;
    uint32_t team, flags, start_time, frame, serial, depth;
    uint32_t event_frame, event_render_time;
    float scale; bool active, event_valid, entity_camera;
} wc3EventSpawn_t;
static wc3EventSpawn_t event_spawns[WC3_EVENT_SPAWN_MAX];
static uint32_t event_spawn_serial;
#define WC3_EVENT_SPLAT_MAX 900 // SPL, FPT and UBR splats at once, the oldest goes first; of 2400 made at once 1.29.2 kept 898 (input-splat-water.j, s18)
#define WC3_SPLAT_LIFT 2.0f // world units a stain lies above its event node: 1.29.2 shows one whose node is 2 under the ground and hides one at 2.5
#define WC3_SPLAT_RAISED 20.0f // world units; a stain higher above the ground is drawn after the models, of which one may carry it; stock nodes reach 18 in a footprint
#define WC3_EVENT_MAX_DEPTH 4 // model levels; caps recursive SPN child-event graphs
typedef enum { WC3_EVENT_SPLAT_SPLAT, WC3_EVENT_SPLAT_UBER } wc3EventSplatKind_t;
typedef struct { float r, g, b, a; } wc3SplatColorValue_t;
typedef struct { vec2_t mins, maxs; } wc3SplatUV_t;
typedef struct {
    wc3EventSplatKind_t kind;
    wc3SplatData_t *splat_row;
    wc3UberSplatData_t *uber_row;
    vec2_t origin;
    float z, angle; /* of a SplatData row: its height and the radians its picture is turned by; an ubersplat has neither */
    uint32_t start_time, serial;
    bool active;
    bool raised; /* on a bridge or in the air, see WC3_SPLAT_RAISED */
} wc3EventSplat_t;
static wc3EventSplat_t event_splats[WC3_EVENT_SPLAT_MAX];
static uint32_t event_splat_serial;
static void R_W3DrawEventSpawns(bool entity_camera, model_t const *source_model, uintptr_t source_instance_id);
static bool event_splat_batch_active;
static void R_W3DrawEventSplats(bool raised);
static bool R_W3RenderEventSplat(wc3EventSplat_t *splat);
static void R_W3DispatchModelEvents(wc3EventDispatchParams_t const *params);
static bool R_W3EventWarningShouldLog(cstring_t kind, cstring_t name);
static void R_W3ClearEventWarnings(void);
static void R_W3ClearCameraSpawns(model_t const *source_model, uintptr_t source_instance_id);
static void R_W3ClearCameraEventStates(void);
static void R_W3LoadMiscColors(void);

_Static_assert(RING_NEUTRAL == (int)WC3_RING_NEUTRAL && RING_HOSTILE == (int)WC3_RING_ENEMY,
               "the renderer's ring palette follows [SelectionCircle]'s relation order");

/* WorldEditData is the authoritative tileset-to-Blight-art mapping.  Keep the
 * lookup data-driven because custom/expansion tilesets can add rows there. */
void R_LoadBlightTexture(uint8_t tileset) {
    uint8_t *data;
    uint32_t size;
    PATHSTR path = { 0 };
    char const *cursor;
    bool in_tilesets = false;

    g_blight_texture = NULL;
    size = (uint32_t)ri.FS_ReadFile("UI\\WorldEditData.txt", (void **)&data);
    if (!data) {
        fprintf(stderr, "WC3 renderer: failed to load UI\\WorldEditData.txt for Blight tileset %c\n", tileset);
        return;
    }
    cursor = (char const *)data;
    while ((uint32_t)(cursor - (char const *)data) < size) {
        char line[sizeof(PATHSTR) + 128];
        char key = 0;
        PATHSTR value = { 0 };
        size_t remaining = size - (uint32_t)(cursor - (char const *)data);
        char const *end = memchr(cursor, '\n', remaining);
        size_t length = end ? (size_t)(end - cursor) : remaining;
        length = MIN(length, sizeof(line) - 1);
        memcpy(line, cursor, length); line[length] = 0;
        if (line[0] == '[') in_tilesets = !strncasecmp(line, "[TileSets]", 10);
        else if (in_tilesets && WC3_ParseBlightTilesetLine(line, &key, value) && key == tileset) {
            snprintf(path, sizeof(path), "%s", value);
            break;
        }
        cursor += end ? length + 1 : length;
    }
    ri.FS_FreeFile(data);
    if (!path[0]) {
        fprintf(stderr, "WC3 renderer: no Blight texture mapping for tileset %c\n", tileset);
        return;
    }
    strlcat(path, ".blp", sizeof(path));
    g_blight_texture = R_LoadTexture(path);
    if (!g_blight_texture || g_blight_texture == tr.texture[TEX_PLACEHOLDER])
        fprintf(stderr, "WC3 renderer: failed to load Blight texture %s for tileset %c\n", path, tileset);
    else BLIGHT_LOG("texture tileset=%c path=%s id=%u size=%ux%u\n", tileset, path,
                 (unsigned)g_blight_texture->texid, (unsigned)g_blight_texture->width,
                 (unsigned)g_blight_texture->height);
}

texture_t const *R_BlightTexture(void) {
    return g_blight_texture;
}

static wc3WaterStyle_t g_water_style;

static color32_t R_WaterRowColor(uint32_t const *rgba) {
    return (color32_t){ .r = (uint8_t)MIN(rgba[0], 255), .g = (uint8_t)MIN(rgba[1], 255),
                        .b = (uint8_t)MIN(rgba[2], 255), .a = (uint8_t)MIN(rgba[3], 255) };
}

/* Water.slk is the authoritative per-tileset water art: Outland's "OSha" row is an opaque black
 * TeamColor surface (the Abyss), not the Lordaeron Water texture. Keyed by "<tileset>Sha". Frames resolve
 * through the tileset archive layer, so Ashenvale's A.mpq water replaces the base frames. */
void R_LoadWaterStyle(uint8_t tileset) {
    w3WaterRow_t *rows = NULL;
    w3WaterRow_t const *row = NULL;
    uint32_t const id = MAKEFOURCC(tileset, 'S', 'h', 'a');
    uint32_t count;

    memset(&g_water_style, 0, sizeof(g_water_style));
    count = ri.LoadSlk("TerrainArt\\Water.slk", water_schema, (void **)&rows, sizeof(w3WaterRow_t));
    FOR_LOOP(i, count) if (rows[i].id == id) { row = &rows[i]; break; }
    if (!row) {
        fprintf(stderr, "WC3 renderer: no TerrainArt\\Water.slk row %cSha for tileset %c; water is not drawn\n",
                tileset, tileset);
        FS_SLKFreeRows(water_schema, rows, count, sizeof(w3WaterRow_t));
        return;
    }
    g_water_style.height = row->height;
    g_water_style.frame_rate = row->texRate;
    g_water_style.shallow_min = R_WaterRowColor(row->color[0]);
    g_water_style.shallow_max = R_WaterRowColor(row->color[1]);
    g_water_style.deep_min = R_WaterRowColor(row->color[2]);
    g_water_style.deep_max = R_WaterRowColor(row->color[3]);
    g_water_style.shore_in_fog = row->shoreInFog != 0;
    /* Each shoreline model lives in a folder of its own name: <shoreDir>\\<file>\\<file>0.mdx. */
    FOR_LOOP(kind, W3_SHORE_COUNT) {
        if (row->shoreDir && row->shoreDir[0] && row->shoreFile[kind] && row->shoreFile[kind][0])
            snprintf(g_water_style.shore_models[kind], sizeof(g_water_style.shore_models[kind]), "%s\\%s\\%s0.mdx",
                     row->shoreDir, row->shoreFile[kind], row->shoreFile[kind]);
    }
    if (!row->texFile || !row->texFile[0] || !row->numTex) {
        fprintf(stderr, "WC3 renderer: Water.slk row %cSha has no texture frames; water is not drawn\n", tileset);
    } else {
        if (row->numTex > WC3_MAX_WATER_FRAMES)
            fprintf(stderr, "WC3 renderer: Water.slk row %cSha has %u frames; animating the first %u\n",
                    tileset, row->numTex, WC3_MAX_WATER_FRAMES);
        g_water_style.num_frames = MIN(row->numTex, WC3_MAX_WATER_FRAMES);
        FOR_LOOP(i, g_water_style.num_frames) {
            PATHSTR path;
            snprintf(path, sizeof(path), "%s%02u.blp", row->texFile, i);
            g_water_style.frames[i] = R_LoadTexture(path);
            if (!g_water_style.frames[i] || g_water_style.frames[i] == tr.texture[TEX_PLACEHOLDER])
                fprintf(stderr, "WC3 renderer: failed to load water frame %s for tileset %c\n", path, tileset);
        }
    }
    FS_SLKFreeRows(water_schema, rows, count, sizeof(w3WaterRow_t));
}

/* Water.slk texRate is frames per second over numTex frames (Warsmash advances index += texRate * dt). */
texture_t const *R_WaterFrame(wc3WaterStyle_t const *style, uint32_t time_ms) {
    uint64_t frame;
    if (!style || !style->num_frames) return NULL;
    frame = style->frame_rate > 0 ? (uint64_t)((double)time_ms * style->frame_rate / 1000.0) : 0;
    return style->frames[frame % style->num_frames];
}

wc3WaterStyle_t const *R_WaterStyle(void) {
    return &g_water_style;
}

typedef struct {
    model_t *model;
    uint32_t count;
    char paths[256][512];
} model_texture_cache_t;

static model_texture_cache_t model_texture_cache = { 0 };

/* The models that other models bring: a building's scaffolding, what an emitter throws. A worker reads them, for in the
 * frame that first shows one it took 130 to 200 ms on the console; until it is there nothing is drawn in its place. */
#define WC3_PART_MODELS 1024u // hashed by name, a power of 2; the game has some 300 of them

typedef struct {
    PATHSTR path;
    model_t *model;      /* one reference, until the next map */
    uint32_t generation; /* of the load it waits for, 0: it is over */
} wc3PartModel_t;

static wc3PartModel_t wc3_part_models[WC3_PART_MODELS];

static void R_W3PartArrived(model_t *model, void *ud) {
    wc3PartModel_t *part = ud;
    part->generation = 0;
    if (model && model->modeltype == ID_MDLX && model->mdx) {
        part->model = model;
        return;
    }
    fprintf(stderr, "WC3 renderer: unable to load MDX attachment model %s\n", part->path);
    if (model) R_ReleaseRegisteredModel(model);
}

void R_W3ForgetPartModels(void) {
    FOR_LOOP(i, WC3_PART_MODELS) if (wc3_part_models[i].model) R_ReleaseRegisteredModel(wc3_part_models[i].model);
    memset(wc3_part_models, 0, sizeof(wc3_part_models));
}

/* NULL while it loads, and for one that cannot be loaded, which is said once. */
model_t *R_W3PartModel(cstring_t path, bool *waits) {
    uint32_t hash = 2166136261u;
    if (waits) *waits = false;
    if (!path || !*path) return NULL;
    for (cstring_t c = path; *c; c++) hash = (hash ^ (uint32_t)tolower((unsigned char)*c)) * 16777619u;
    hash ^= hash >> 15;
    FOR_LOOP(probe, WC3_PART_MODELS) {
        wc3PartModel_t *const part = &wc3_part_models[(hash + probe) & (WC3_PART_MODELS - 1)];
        bool const known = part->path[0] != '\0';
        if (known && strcasecmp(part->path, path)) continue;
        if (known && (!part->generation || part->generation == R_AsyncGeneration())) {
            if (waits) *waits = part->generation != 0;
            return part->model;
        }
        /* new, or its load was dropped with the others of its time */
        strlcpy(part->path, path, sizeof(part->path));
        part->generation = 0;
        model_t *model = R_FindCachedModel(path);
        if (!model && R_QueueModelLoad(path, false, R_W3PartArrived, part)) {
            part->generation = R_AsyncGeneration();
            if (waits) *waits = true;
            return NULL;
        }
        R_W3PartArrived(model ? model : R_LoadRegisteredModel(path), part);
        return part->model;
    }
    return NULL;
}

/* The pointer holds a building to place: its scaffolding is wanted in a moment. */
void R_PrepareModelParts(model_t const *model) {
    if (!model || model->modeltype != ID_MDLX || !model->mdx || !model->mdx->has_render_attachments) return;
    FOR_EACH_LIST(mdxAttachment_t, attachment, model->mdx->attachments) R_W3PartModel(attachment->path, NULL);
}

static mdxSequence_t const *R_W3AttachmentSequence(mdxModel_t const *model, cstring_t name) {
    mdxSequence_t const *seq;
    if (!model || !name || !*name) return NULL;
    seq = MDLX_FindSequenceByName(model, name);
    if (seq) return seq;
    FOR_LOOP(i, model->num_sequences)
        if (!strcasecmp(model->sequences[i].name, name)) return &model->sequences[i];
    return NULL;
}

static bool R_W3SequenceHasPrimary(cstring_t seq_name, cstring_t primary) {
    size_t len;
    unsigned char next;
    if (!seq_name || !primary || !*primary) return false;
    len = strlen(primary);
    if (strncasecmp(seq_name, primary, len)) return false;
    next = (unsigned char)seq_name[len];
    return next == '\0' || !isalnum(next);
}

static mdxSequence_t const *R_W3AttachmentChildSequence(mdxModel_t const *child, cstring_t parent_name) {
    mdxSequence_t const *dst;
    char primary[32];
    size_t len = 0;

    if (!child || !child->num_sequences) return NULL;
    if ((dst = R_W3AttachmentSequence(child, parent_name))) return dst;
    while (parent_name && parent_name[len] && isalnum((unsigned char)parent_name[len]) && len + 1 < sizeof(primary))
        primary[len] = parent_name[len], len++;
    primary[len] = '\0';
    if (len) {
        if ((dst = R_W3AttachmentSequence(child, primary))) return dst;
        FOR_LOOP(i, child->num_sequences)
            if (R_W3SequenceHasPrimary(child->sequences[i].name, primary)) return &child->sequences[i];
    }
    if ((dst = R_W3AttachmentSequence(child, "Stand"))) return dst;
    return &child->sequences[0];
}

/* Map the parent's active sequence frame into the child attachment's matching sequence.
 * Previously this only looked up literal "Birth", leaving Tree of Life's "Birth Alternate" (66667..126667)
 * unmapped against NEBirth.mdx (0..60000) and Entangled Gold Mine's "Stand Work" out of bounds for
 * EntangleWisp.mdx (33..700) (#2784). */
static uint32_t R_W3AttachmentFrame(mdxModel_t const *parent, mdxModel_t const *child, uint32_t frame) {
    mdxSequence_t const *src = parent ? R_FindSequenceAtTime(parent, frame) : NULL;
    mdxSequence_t const *dst;
    uint32_t src_span, dst_span;

    if (!src || !child) return frame;
    dst = R_W3AttachmentChildSequence(child, src->name);
    if (!dst) return frame;
    dst_span = MAX(1u, dst->interval[1] - dst->interval[0]);
    if ((dst->flags & 1u) || R_W3SequenceHasPrimary(dst->name, "birth")) {
        src_span = MAX(1u, src->interval[1] - src->interval[0]);
        float const ratio = MAX(0.0f, MIN(1.0f, (float)(frame - src->interval[0]) / (float)src_span));
        return dst->interval[0] + MIN(dst_span - 1u, (uint32_t)(ratio * (float)dst_span));
    }
    return dst->interval[0] + ((frame - src->interval[0]) % dst_span);
}

static void R_W3RenderAttachmentModels(renderEntity_t const *entity, mat4_t const *transform) {
    mdxAttachmentPosition_t attachments[MDLX_CHILD_MODELS];
    mdxSequence_t const *cur_seq, *old_seq;
    uint32_t count;

    if (!entity || !entity->model || !entity->model->mdx || !transform) return;
    count = MDLX_CollectChildModels(&MAKE(mdxPose_t, .model = entity->model->mdx, .transform = transform,
                                    .frame = entity->frame, .oldframe = entity->oldframe), attachments, MDLX_CHILD_MODELS);
    if (!count) return;
    cur_seq = R_FindSequenceAtTime(entity->model->mdx, entity->frame);
    old_seq = entity->oldframe == entity->frame ? cur_seq : R_FindSequenceAtTime(entity->model->mdx, entity->oldframe);
    FOR_LOOP(i, count) {
        renderEntity_t child = *entity;
        model_t *model;

        model = R_W3PartModel(attachments[i].path, NULL);
        if (!model || !model->mdx) continue;
        child.model = model;
        child.effect_model = NULL;
        child.instance_id = entity->instance_id ^ ((uintptr_t)(attachments[i].index + 1u) << 24);
        child.frame = R_W3AttachmentFrame(entity->model->mdx, model->mdx, entity->frame);
        child.oldframe = old_seq == cur_seq ? R_W3AttachmentFrame(entity->model->mdx, model->mdx, entity->oldframe)
                                            : child.frame;
        child.flags |= RF_NO_SHADOW | RF_NO_FOGOFWAR | RF_NO_UBERSPLAT;
        MDLX_RenderClassicEffects(&child, model->mdx, &attachments[i].transform);
        MDX_RenderModel(&child, model->mdx, &attachments[i].transform);
    }
}

static bool R_W3PathHasExtension(cstring_t path, cstring_t extension) {
    size_t pathLen;
    size_t extLen;

    if (!path || !extension) {
        return false;
    }
    pathLen = strlen(path);
    extLen = strlen(extension);
    if (pathLen < extLen) {
        return false;
    }
    return !strcasecmp(path + pathLen - extLen, extension);
}

static void R_W3ReleaseSpawnModels(void) {
    FOR_LOOP(i, spawn_data_count) {
        if (!spawn_data_rows[i].model) continue;
        R_ReleaseRegisteredModel(spawn_data_rows[i].model);
        spawn_data_rows[i].model = NULL;
    }
}

/* MDX event-object tables (SPN/SPL/FPT/UBR) share one contract: the map archive's copy overrides the retail
 * table, and rows are keyed by the name in their first field. One loader and one lookup serve every family. */
static uint32_t R_W3LoadEventTable(wc3EventTable_t const *table) {
    PATHSTR scoped;
    uint32_t count = 0;

    if (R_MapAssetCandidate(table->path, scoped, sizeof(scoped)))
        count = ri.LoadSlk(scoped, table->schema, table->rows, table->size);
    if (!count) count = ri.LoadSlk(table->path, table->schema, table->rows, table->size);
    if (!count) fprintf(stderr, "WC3 renderer: failed to load %s for MDX %s events\n", table->path, table->family);
    return count;
}

static void *R_W3EventRow(void *rows, uint32_t count, uint32_t size, cstring_t id) {
    if (!id || !*id) return NULL;
    FOR_LOOP(i, count) {
        cstring_t const *name = (cstring_t const *)((uint8_t *)rows + (size_t)i * size);
        if (*name && !strcasecmp(*name, id)) return (void *)name;
    }
    return NULL;
}

static void R_W3FreeSpawnData(bool release_models) {
    if (release_models) R_W3ReleaseSpawnModels();
    FS_SLKFreeRows(spawn_data_schema, spawn_data_rows, spawn_data_count, sizeof(wc3SpawnData_t));
    spawn_data_rows = NULL; spawn_data_count = 0;
}

static void R_W3LoadSpawnData(void) {
    R_W3FreeSpawnData(true);
    spawn_data_count = R_W3LoadEventTable(&MAKE(wc3EventTable_t, .path = "Splats\\SpawnData.slk", .family = "SPN",
        .schema = spawn_data_schema, .rows = (void **)&spawn_data_rows, .size = sizeof(wc3SpawnData_t)));
}

static wc3SpawnData_t *R_W3SpawnData(cstring_t id) {
    return R_W3EventRow(spawn_data_rows, spawn_data_count, sizeof(wc3SpawnData_t), id);
}

static model_t *R_W3SpawnModel(wc3SpawnData_t *row) {
    if (!row || !row->model_path || !row->model_path[0]) return NULL;
    if (!row->model) row->model = R_LoadRegisteredModel(row->model_path);
    return row->model && row->model->modeltype == ID_MDLX && row->model->mdx ? row->model : NULL;
}

static void R_W3FreeSplatData(void) {
    FS_SLKFreeRows(splat_data_schema, splat_data_rows, splat_data_count, sizeof(wc3SplatData_t));
    splat_data_rows = NULL; splat_data_count = 0;
}

static void R_W3LoadSplatData(void) {
    R_W3FreeSplatData();
    splat_data_count = R_W3LoadEventTable(&MAKE(wc3EventTable_t, .path = "Splats\\SplatData.slk", .family = "SPL/FPT",
        .schema = splat_data_schema, .rows = (void **)&splat_data_rows, .size = sizeof(wc3SplatData_t)));
}

static wc3SplatData_t *R_W3SplatData(cstring_t id) {
    return R_W3EventRow(splat_data_rows, splat_data_count, sizeof(wc3SplatData_t), id);
}

static bool R_W3SplatHasArt(cstring_t dir, cstring_t file) { return dir && file && dir[0] && file[0]; }

static void R_W3SplatTextureArrived(texture_t *texture, void *ud) { *(texture_t const **)ud = texture; }

/* Resolve and cache one data-row texture, NULL while a worker reads it; the loads own missing-asset placeholders and
 * logging. The rows outlive the load: a map's registration drops the loads before it reads the tables again. */
static texture_t const *R_W3LoadSplatTexture(wc3SplatTextureParams_t const *params) {
    PATHSTR path;

    if (!params || !params->texture || !params->attempted) return NULL;
    if (*params->texture || *params->attempted) return *params->texture;
    if (R_W3SplatHasArt(params->dir, params->file)) {
        snprintf(path, sizeof(path), "%s\\%s.blp", params->dir, params->file);
        if ((*params->texture = R_FindCachedTexture(path)) ||
            R_QueueTextureLoad(path, R_W3SplatTextureArrived, (void *)params->texture)) {
            *params->attempted = true;
            return *params->texture;
        }
    }
    /* Lazy texture registration may touch GL bindings. Finish previously
     * queued splats before loading, then resume an empty batch so its first
     * actual rectangle always reinstalls the shader, texture and VAO. */
    if (event_splat_batch_active) R_EndSplatBatch();
    *params->attempted = true;
    if (!R_W3SplatHasArt(params->dir, params->file)) {
        fprintf(stderr, "WC3 renderer: %s row '%s' has no splat texture path\n",
                params->family ? params->family : "splat", params->name ? params->name : "(unnamed)");
    } else {
        *params->texture = R_LoadTexture(path);
    }
    if (event_splat_batch_active) R_BeginSplatBatch(R_SPLAT_SHADER(&tr.shader_default));
    return *params->texture;
}

static texture_t const *R_W3SplatTexture(wc3SplatData_t *row) {
    if (!row) return NULL;
    return R_W3LoadSplatTexture(&MAKE(wc3SplatTextureParams_t,
        .family = "SplatData", .name = row->name, .dir = row->dir, .file = row->file,
        .texture = &row->texture, .attempted = &row->texture_attempted));
}

static bool R_W3SplatHasSound(cstring_t sound) {
    return sound && sound[0] && strcasecmp(sound, "NULL") && strcmp(sound, "-") && strcmp(sound, "_");
}

/* BlendMode of SplatData: 0 covers the ground, 1 (demon blood) is added to it. No stock row has another value; 1.29.2
 * knows 2 to 4 as well, see docs/games/warcraft-3/mdx-event-objects.md. Of UberSplatData it does not read the column. */
static bool R_W3SplatAdditive(wc3SplatData_t const *row) { return row->blend_mode && !strcmp(row->blend_mode, "1"); }

static bool R_W3SplatBlendKnown(wc3SplatData_t const *row) {
    return !row->blend_mode || !row->blend_mode[0] || !strcmp(row->blend_mode, "0") || R_W3SplatAdditive(row);
}

/* TODO: BlendMode 2 to 4 is not drawn yet, so such a row blends and warns once. */
static void R_W3WarnUnsupportedSplatFields(wc3SplatData_t *row) {
    if (!row || row->unsupported_warned || R_W3SplatBlendKnown(row)) return;
    row->unsupported_warned = true;
    fprintf(stderr, "WC3 renderer: SplatData '%s' has the unsupported BlendMode '%s'\n",
            row->name ? row->name : "(unnamed)", row->blend_mode);
}

static void R_W3FreeUberSplatData(void) {
    FS_SLKFreeRows(uber_splat_data_schema, uber_splat_rows, uber_splat_count, sizeof(wc3UberSplatData_t));
    uber_splat_rows = NULL; uber_splat_count = 0;
}

static void R_W3LoadUberSplatData(void) {
    R_W3FreeUberSplatData();
    uber_splat_count = R_W3LoadEventTable(&MAKE(wc3EventTable_t, .path = "Splats\\UberSplatData.slk", .family = "UBR",
        .schema = uber_splat_data_schema, .rows = (void **)&uber_splat_rows, .size = sizeof(wc3UberSplatData_t)));
}

static wc3UberSplatData_t *R_W3UberSplatData(cstring_t id) {
    return R_W3EventRow(uber_splat_rows, uber_splat_count, sizeof(wc3UberSplatData_t), id);
}

static texture_t const *R_W3UberSplatTexture(wc3UberSplatData_t *row) {
    if (!row) return NULL;
    return R_W3LoadSplatTexture(&MAKE(wc3SplatTextureParams_t,
        .family = "UberSplatData", .name = row->name, .dir = row->dir, .file = row->file,
        .texture = &row->texture, .attempted = &row->texture_attempted));
}

static void R_W3ClearEventSplats(void) {
    memset(event_splats, 0, sizeof(event_splats));
    event_splat_serial = 0;
}

static void R_W3ClearEventSpawns(void) {
    memset(event_spawns, 0, sizeof(event_spawns));
    event_spawn_serial = 0;
    MDLX_ClearModelParticles(); /* PREM particles hold models that the map change may release */
}

static void R_W3ClearCameraSpawns(model_t const *source_model, uintptr_t source_instance_id) {
    FOR_LOOP(i, WC3_EVENT_SPAWN_MAX) {
        wc3EventSpawn_t *spawn = event_spawns + i;
        if (spawn->active && spawn->entity_camera && spawn->source_model == source_model &&
            spawn->source_instance_id == source_instance_id) spawn->active = false;
    }
}

static void R_W3ClearCameraEventStates(void) {
    if (camera_event_states) {
        if (!ri.MemFree) {
            fprintf(stderr, "WC3 renderer: cannot free entity-camera event states without MemFree\n");
            memset(camera_event_states, 0, camera_event_state_capacity * sizeof(*camera_event_states));
            camera_event_state_count = 0;
            return;
        }
        ri.MemFree(camera_event_states);
    }
    camera_event_states = NULL;
    camera_event_state_count = camera_event_state_capacity = 0;
}

static wc3EventState_t *R_W3CameraEventState(renderEntity_t const *entity) {
    wc3CameraEventState_t *state;

    if (!entity || !entity->instance_id) {
        static bool missing_identity_logged;
        if (!missing_identity_logged) {
            fprintf(stderr, "WC3 renderer: entity-camera MDX events require a stable instance_id\n");
            missing_identity_logged = true;
        }
        return NULL;
    }
    FOR_LOOP(i, camera_event_state_count) {
        state = camera_event_states + i;
        if (state->instance_id != entity->instance_id) continue;
        if (state->state.model != entity->model || state->state.generation != entity->generation) {
            R_W3ClearCameraSpawns(state->state.model, state->instance_id);
            state->state = (wc3EventState_t){0};
        }
        return &state->state;
    }
    if (camera_event_state_count == camera_event_state_capacity) {
        size_t capacity = camera_event_state_capacity ? camera_event_state_capacity * 2 : 16;
        if (capacity < camera_event_state_capacity ||
            capacity > (size_t)LONG_MAX / sizeof(*camera_event_states)) {
            fprintf(stderr, "WC3 renderer: entity-camera event-state capacity overflow\n");
            return NULL;
        }
        if (!ri.MemAlloc || !ri.MemFree) {
            fprintf(stderr, "WC3 renderer: entity-camera event states require MemAlloc and MemFree\n");
            return NULL;
        }
        wc3CameraEventState_t *states = ri.MemAlloc((long)(capacity * sizeof(*states)));
        if (!states) {
            fprintf(stderr, "WC3 renderer: failed to grow entity-camera event states to %zu entries\n", capacity);
            return NULL;
        }
        memset(states, 0, capacity * sizeof(*states));
        if (camera_event_state_count)
            memcpy(states, camera_event_states, camera_event_state_count * sizeof(*states));
        if (camera_event_states) ri.MemFree(camera_event_states);
        camera_event_states = states;
        camera_event_state_capacity = capacity;
    }
    state = camera_event_states + camera_event_state_count++;
    /* A compacted table slot owns no clock until this new instance seeds it. */
    *state = (wc3CameraEventState_t){ .instance_id = entity->instance_id, .state = { .model = entity->model, .generation = entity->generation } };
    return &state->state;
}

void R_ReleaseGameEntityCameraEvents(uintptr_t instance_id) {
    FOR_LOOP(i, camera_event_state_count) {
        wc3CameraEventState_t *state = camera_event_states + i;
        if (state->instance_id != instance_id) continue;
        R_W3ClearCameraSpawns(state->state.model, state->instance_id);
        camera_event_state_count--;
        if (i != camera_event_state_count)
            camera_event_states[i] = camera_event_states[camera_event_state_count];
        return;
    }
}

/* Keep repeated authored-event failures visible without printing on every animation loop. */
static bool R_W3EventWarningShouldLog(cstring_t kind, cstring_t name) {
    if (!kind || !name) return false;
    FOR_LOOP(i, event_warning_count)
        if (!strcmp(event_warnings[i].kind, kind) && !strcmp(event_warnings[i].name, name)) return false;
    if (event_warning_count >= WC3_EVENT_WARNING_MAX) {
        if (!event_warning_overflow_logged) {
            fprintf(stderr, "WC3 renderer: MDX event warning cache full; suppressing further event warnings\n");
            event_warning_overflow_logged = true;
        }
        return false;
    }
    strlcpy(event_warnings[event_warning_count].kind, kind, sizeof(event_warnings[0].kind));
    strlcpy(event_warnings[event_warning_count].name, name, sizeof(event_warnings[0].name));
    event_warning_count++;
    return true;
}

static void R_W3ClearEventWarnings(void) {
    memset(event_warnings, 0, sizeof(event_warnings));
    event_warning_count = 0;
    event_warning_overflow_logged = false;
}

/* Which pictures the ground and the cliffs have. Read for each map: the Quenching Mod has its own tables, and it can be
 * turned on or off between maps. */
static void R_LoadGroundTables(void) {
    FS_SLKFreeIndex(&g_terrain_idx);
    FS_SLKFreeRows(terrain_schema, g_terrain_rows, g_terrain_count, sizeof(w3TerrainArt_t));
    g_terrain_rows = NULL;
    g_terrain_count = ri.LoadSlk("TerrainArt\\Terrain.slk", terrain_schema, (void **)&g_terrain_rows, sizeof(w3TerrainArt_t));
    if (!g_terrain_count) fprintf(stderr, "Renderer: failed to load TerrainArt\\Terrain.slk\n");
    FS_SLKBuildIndex(&g_terrain_idx, g_terrain_rows, g_terrain_count, sizeof(w3TerrainArt_t));
    FS_SLKFreeIndex(&g_cliff_idx);
    FS_SLKFreeRows(cliff_schema, g_cliff_rows, g_cliff_count, sizeof(w3CliffType_t));
    g_cliff_rows = NULL;
    g_cliff_count = ri.LoadSlk("TerrainArt\\CliffTypes.slk", cliff_schema, (void **)&g_cliff_rows, sizeof(w3CliffType_t));
    if (!g_cliff_count) fprintf(stderr, "Renderer: failed to load TerrainArt\\CliffTypes.slk\n");
    FS_SLKBuildIndex(&g_cliff_idx, g_cliff_rows, g_cliff_count, sizeof(w3CliffType_t));
}

void R_LoadAssets(void) {
    FOR_LOOP(i, MODEL_COUNT) {
        tr.model[i] = R_LoadModel(modelNames[i]);
    }
    FS_SLKFreeRows(anim_lookup_schema, anim_lookup_rows, anim_lookup_count, sizeof(wc3AnimLookup_t));
    FS_SLKFreeRows(anim_sound_schema, anim_sound_rows, anim_sound_count, sizeof(wc3AnimSound_t));
    anim_lookup_rows = NULL; anim_lookup_count = 0;
    anim_sound_rows = NULL; anim_sound_count = 0;
    anim_lookup_count = ri.LoadSlk("UI\\SoundInfo\\AnimLookups.slk", anim_lookup_schema,
                                   (void **)&anim_lookup_rows, sizeof(wc3AnimLookup_t));
    anim_sound_count = ri.LoadSlk("UI\\SoundInfo\\AnimSounds.slk", anim_sound_schema,
                                  (void **)&anim_sound_rows, sizeof(wc3AnimSound_t));
    w3SoundLines_t lines = { 0 };
    W3_ResolveSoundLabels(&MAKE(w3SoundTable_t, anim_sound_rows, anim_sound_count, sizeof(wc3AnimSound_t),
                                offsetof(wc3AnimSound_t, files), offsetof(wc3AnimSound_t, directory)), &lines, ri.LoadSlk);
    W3_FreeSoundLines(&lines);
    MDLX_ForgetFaceSets();
    R_W3ClearEventSpawns();
    R_W3ClearCameraEventStates();
    R_W3ClearEventSplats();
    R_W3ClearEventWarnings();
    R_W3LoadSpawnData();
    R_W3LoadSplatData();
    R_W3LoadUberSplatData();
    memset(event_state, 0, sizeof(event_state));

    FOR_LOOP(i, NUM_SELECTION_CIRCLES) {
        tr.texture[TEX_SELECTION_CIRCLE+i] = R_LoadTexture(selCirclesNames[i]);
    }
    R_W3LoadMiscColors();
    FOR_LOOP(team, MAX_TEAMS) {
        PATHSTR glowFilename, colorFilename;
        snprintf(glowFilename, sizeof(glowFilename), "ReplaceableTextures\\TeamGlow\\TeamGlow%02d.blp", team);
        snprintf(colorFilename, sizeof(colorFilename), "ReplaceableTextures\\TeamColor\\TeamColor%02d.blp", team);
        tr.texture[TEX_TEAM_GLOW + team] = R_LoadTexture(glowFilename);
        tr.texture[TEX_TEAM_COLOR + team] = R_LoadTexture(colorFilename);
        /* No game archives mounted yet (e.g. launcher startup): stop instead of probing 54 more missing files. */
        if (team == 0 && !tr.texture[TEX_TEAM_GLOW] && !tr.texture[TEX_TEAM_COLOR]) break;
    }
}

void R_Init(void) {
    cursor_model = NULL; cursor_active_model = NULL; cursor_load_attempted = false; cursor_anim = NULL;
    cursor_model_name[0] = 0;
    R_WeatherInit();
    R_LightningInit();
    MDLX_Init();
}

void R_Shutdown(void) {
    _W3M_ClearMap();
    if (preview.mmp) ri.FS_FreeFile(preview.mmp);
    memset(&preview, 0, sizeof(preview));
    Stb_IniCacheFree(&minimap_theme);
    Stb_IniCacheFree(&minimap_map_skin);
    memset(minimap_special, 0, sizeof(minimap_special));
    /* R_ShutdownModels runs first and owns the cached model allocation; only clear our borrowed handle here. */
    cursor_model = NULL; cursor_active_model = NULL; cursor_load_attempted = false; cursor_anim = NULL;
    cursor_model_name[0] = 0;
    memset(wc3_part_models, 0, sizeof(wc3_part_models));
    FS_SLKFreeIndex(&g_terrain_idx);
    FS_SLKFreeRows(terrain_schema, g_terrain_rows, g_terrain_count, sizeof(w3TerrainArt_t));
    g_terrain_rows = NULL; g_terrain_count = 0;
    FS_SLKFreeIndex(&g_cliff_idx);
    FS_SLKFreeRows(cliff_schema, g_cliff_rows, g_cliff_count, sizeof(w3CliffType_t));
    g_cliff_rows = NULL; g_cliff_count = 0;
    FS_SLKFreeRows(anim_lookup_schema, anim_lookup_rows, anim_lookup_count, sizeof(wc3AnimLookup_t));
    FS_SLKFreeRows(anim_sound_schema, anim_sound_rows, anim_sound_count, sizeof(wc3AnimSound_t));
    anim_lookup_rows = NULL; anim_lookup_count = 0;
    anim_sound_rows = NULL; anim_sound_count = 0;
    R_W3ClearEventSpawns();
    R_W3ClearCameraEventStates();
    R_W3ClearEventSplats();
    R_W3ClearEventWarnings();
    R_W3FreeSpawnData(false);
    R_W3FreeSplatData();
    R_W3FreeUberSplatData();
    memset(event_state, 0, sizeof(event_state));
    R_W3ShutdownShadowShader();
    R_WeatherShutdown();
    R_LightningShutdown();
    MDLX_InstanceShutdown();
    MDLX_SceneShutdown();
    PKFX_Shutdown();
    MDLX_Shutdown();
}

w3TerrainArt_t const *R_TerrainArt(uint32_t id) {
    static w3TerrainArt_t zero;
    w3TerrainArt_t *row = FS_SLKLookup(&g_terrain_idx, id);
    return row ? row : &zero;
}

w3CliffType_t const *R_CliffType(uint32_t id) {
    static w3CliffType_t zero;
    w3CliffType_t *row = FS_SLKLookup(&g_cliff_idx, id);
    return row ? row : &zero;
}

void R_SetupTextureMatrix(void) {
    if (tr.world) {
        vec2_t s = GetWar3MapSize(tr.world);
        vec2_t c = tr.world->center;
        Matrix4_ortho(&tr.viewDef.textureMatrix, -s.x+c.x, s.x+c.x, -s.y+c.y, s.y+c.y, 0.0f, 100.0f);
    } else {
        Matrix4_identity(&tr.viewDef.textureMatrix);
    }
}

/* Loading cannot depend on terrain registration; cache only the destination archive's authored preview assets. */
static void load_preview(cstring_t map) {
    PATHSTR path;
    void *blob = NULL;
    int size;
    if (!strcmp(preview.map, map)) return;
    if (preview.mmp) ri.FS_FreeFile(preview.mmp);
    memset(&preview, 0, sizeof(preview));
    strlcpy(preview.map, map, sizeof(preview.map));
    /* No archive handle here: an empty member reads as no file (FS_ReadFile gives NULL) and the next name is tried,
     * as wc3_map_picture does for the game's minimap. */
    for (cstring_t const *image = WC3_MAP_MINIMAP_IMAGES; *image; image++) {
        snprintf(path, sizeof(path), "%s\\%s", map, *image);
        if (ri.FS_ReadFile(path, &blob) < 0 || !blob) continue;
        ri.FS_FreeFile(blob); blob = NULL;
        preview.image = R_LoadTexture(path);
        if (!preview.image) fprintf(stderr, "Minimap preview: failed to load %s\n", path);
        break;
    }
    if (!preview.image) fprintf(stderr, "Minimap preview: %s has no readable war3mapMap image\n", map);
    snprintf(path, sizeof(path), "%s\\war3map.mmp", map);
    size = ri.FS_ReadFile(path, &blob);
    if (size < 0 || !blob) {
        fprintf(stderr, "Minimap preview: %s has no icon data\n", map);
        return;
    }
    mmp_t *mmp = blob;
    if (size < sizeof(mmp_t) || mmp->version != 0 || mmp->count > (size - sizeof(mmp_t)) / sizeof(mmpIcon_t)) {
        fprintf(stderr, "Minimap preview: invalid MMP header/length in %s\n", path);
        ri.FS_FreeFile(blob);
        return;
    }
    preview.mmp = mmp;
    FOR_LOOP(i, mmp->count) {
        uint32_t kind = mmp->icons[i].kind;
        if (kind >= sizeof(preview_art) / sizeof(preview_art[0])) {
            fprintf(stderr, "Minimap preview: unknown icon %u in %s\n", kind, path);
            continue;
        }
        if (!preview.icons[kind]) {
            preview.icons[kind] = R_LoadTexture(preview_art[kind]);
            if (!preview.icons[kind]) fprintf(stderr, "Minimap preview: missing %s\n", preview_art[kind]);
        }
    }
}

/* war3mapMap is a JPEG BLP declaring alphaBits 0 whose fourth band is still ~1 in the letterbox ((2)BootyBay: rows
 * 0-69 and 185-255). Blended, the bars showed the panel through the preview; retail 1.29.2's minimap ignores the band,
 * so they are black and the picture fills its frame. r_blp1.c keeps the band for JPEG BLPs that use it: draw opaque. */
static void draw_minimap_image(texture_t const *image, rect_t const *screen) {
    vertex_t quad[6];
    R_AddQuad(quad, screen, &MAKE(rect_t, 0, 0, 1, 1), COLOR32_WHITE, 0);
    R_DrawImageBatchEx(&MAKE(drawImageBatchParams_t, .texture = image, .shader = SHADER_UI, .vertices = quad, .vertexCount = 6, .opaque = true));
}

/* MMP positions include the thumbnail's letterboxing, so project in image space, without world/fog state. */
static void draw_preview(rect_t const *screen, cstring_t map) {
    load_preview(map);
    if (preview.image) draw_minimap_image(preview.image, screen);
    if (!preview.mmp) return;
    FOR_LOOP(i, preview.mmp->count) {
        mmpIcon_t const *icon = &preview.mmp->icons[i];
        if (icon->kind >= sizeof(preview_art) / sizeof(preview_art[0]) || !preview.icons[icon->kind]) continue;
        rect_t rect = { screen->x + (icon->x - BZ_MMP_ICON_SIZE / 2) / BZ_MMP_CANVAS * screen->w,
                      screen->y + (icon->y - BZ_MMP_ICON_SIZE / 2) / BZ_MMP_CANVAS * screen->h,
                      BZ_MMP_ICON_SIZE / BZ_MMP_CANVAS * screen->w, BZ_MMP_ICON_SIZE / BZ_MMP_CANVAS * screen->h };
        color32_t color = { icon->bgra.b, icon->bgra.g, icon->bgra.r, icon->bgra.a };
        R_DrawImage(preview.icons[icon->kind], &rect, &MAKE(rect_t, 0, 0, 1, 1), color);
    }
}

typedef enum {
    WC3_INI_MISSING = -1,
    WC3_INI_INVALID,
    WC3_INI_LOADED,
} wc3IniLoadResult_t;

static wc3IniLoadResult_t R_LoadIniCachePath(stbIniCache_t *cache, cstring_t path) {
    void *file = NULL;
    string_t text;
    int size;
    bool loaded;

    if (!cache || !path || !*path) return WC3_INI_MISSING;
    size = ri.FS_ReadFile(path, &file);
    if (size < 0 || !file) return WC3_INI_MISSING;
    text = ri.MemAlloc((long)size + 1);
    if (!text) {
        ri.FS_FreeFile(file);
        fprintf(stderr, "WC3 minimap: failed to allocate INI buffer for %s\n", path);
        return WC3_INI_INVALID;
    }
    memcpy(text, file, (size_t)size);
    text[size] = '\0';
    loaded = Stb_IniCacheLoadBuffer(cache, text);
    ri.MemFree(text);
    ri.FS_FreeFile(file);
    if (!loaded) fprintf(stderr, "WC3 minimap: failed to parse %s\n", path);
    return loaded ? WC3_INI_LOADED : WC3_INI_INVALID;
}

/* A map archive replacement wins; missing map data falls back to the base
 * archive. Invalid overrides are diagnosed and returned to the caller so it
 * can apply the field's explicit optional-data policy. */
static wc3IniLoadResult_t R_LoadIniCache(stbIniCache_t *cache, cstring_t path) {
    PATHSTR scoped;
    wc3IniLoadResult_t result;

    if (!cache || !path || !*path) return WC3_INI_MISSING;
    if (R_MapAssetCandidate(path, scoped, sizeof(scoped))) {
        result = R_LoadIniCachePath(cache, scoped);
        if (result != WC3_INI_MISSING) return result;
    }
    return R_LoadIniCachePath(cache, path);
}

/* The selected and hover rings' colours by relation, from UI\MiscData.txt [SelectionCircle]; retail draws the ring
 * under the pointer in the same colour with alpha 0x80 (0x665000), the selected one as the data says (0x6654d0). */
static void R_W3SetRingColors(stbIniCache_t const *misc) {
    FOR_LOOP(i, RING_RELATIONS) {
        tr.ring_color[RING_SELECTED][i] = tr.ring_color[RING_HOVER][i] = WC3_RingColor(misc, (wc3RingRelation_t)i);
        tr.ring_color[RING_HOVER][i].a = WC3_HOVER_RING_ALPHA;
    }
}

/* 1.29.2's minimap contact colours, UI\MiscData.txt [FogOfWar] (#1096): FogColorPlayer the viewer's own contacts,
 * FogColorAlly and FogColorEnemy with ally colours on, FogColorCreepNormal the neutral players' (FogColorCreepAllied is
 * the same in 1.29.2) and FogColorFogMaskAlpha the share of its colour a building remembered in fog keeps; and
 * [Minimap] MinimapColorBorder, the edge of a map that does not fill the minimap. Set at registration with the rings
 * (R_W3LoadMiscColors); read by the minimap's contact colours and R_DrawMinimapLetterbox. */
typedef struct { color32_t self, ally, enemy, creep, border; uint8_t fogged; } minimapMisc_t;
/* RGBA self, ally, enemy, creep and border, then the fogged alpha: 1.29.2's values, for data without them. */
#define R_MINIMAP_STOCK { { 255, 255, 255, 255 }, { 0, 255, 210, 255 }, { 255, 0, 0, 255 }, { 0, 0, 50, 255 }, \
                          { 60, 60, 70, 255 }, 192 }
static minimapMisc_t minimap_misc = R_MINIMAP_STOCK;
/* 1.29.2 drew the lines at 0.9452 and none at 0.9454, at 800x600 and 1920x1080 (#1265, minimap-edge-cutoff.j). */
#define R_MINIMAP_EDGE_SQUARE (121.0f / 128) // area short/long side ratio; at or above it no edge lines; measured

/* HACK: as WC3_MiscColor, data without a key (the test fixtures) gets 1.29.2's value, and the gap is logged. */
static void R_W3SetMinimapColors(stbIniCache_t const *misc) {
    minimapMisc_t const stock = R_MINIMAP_STOCK;
    cstring_t const fogged = Stb_IniCacheFind(misc, "FogOfWar", "FogColorFogMaskAlpha");
    unsigned alpha;
    minimap_misc = (minimapMisc_t){
        .self = WC3_MiscColor(misc, "FogOfWar", "FogColorPlayer", stock.self),
        .ally = WC3_MiscColor(misc, "FogOfWar", "FogColorAlly", stock.ally),
        .enemy = WC3_MiscColor(misc, "FogOfWar", "FogColorEnemy", stock.enemy),
        .creep = WC3_MiscColor(misc, "FogOfWar", "FogColorCreepNormal", stock.creep),
        .border = WC3_MiscColor(misc, "Minimap", "MinimapColorBorder", stock.border),
        .fogged = stock.fogged,
    };
    if (fogged && sscanf(fogged, "%u", &alpha) == 1 && alpha <= 255) minimap_misc.fogged = (uint8_t)alpha;
    else fprintf(stderr, "WC3: invalid or missing FogOfWar.FogColorFogMaskAlpha; using stock %u\n", stock.fogged);
}

/* UI\MiscData.txt's colours the renderer draws itself: the selection rings and the minimap's contacts. */
static void R_W3LoadMiscColors(void) {
    stbIniCache_t misc = {0};
    if (R_LoadIniCache(&misc, "UI\\MiscData.txt") != WC3_INI_LOADED)
        fprintf(stderr, "WC3: UI\\MiscData.txt unreadable; rings and minimap contacts take the stock colours\n");
    R_W3SetRingColors(&misc);
    R_W3SetMinimapColors(&misc);
    Stb_IniCacheFree(&misc);
}

static void R_ClearMinimapSpecialAssets(void) {
    Stb_IniCacheFree(&minimap_theme);
    Stb_IniCacheFree(&minimap_map_skin);
    memset(minimap_special, 0, sizeof(minimap_special));
}

static void *R_LoadMinimapTexturePinned(void *context, cstring_t path) {
    (void)context;
    return R_LoadTexture(path);
}

static void *R_LoadMinimapTextureMapScoped(void *context, cstring_t path) {
    (void)context;
    return R_LoadTextureStreamed(path);
}

/* Resolve map CustomSkin before stock defaults. Map overrides are streamable;
 * stock Game Interface textures stay pinned across map registrations. */
static void R_LoadMinimapSpecialAssets(void) {
    wc3IniLoadResult_t const theme_result = R_LoadIniCache(&minimap_theme, "UI\\war3skins.txt");
    wc3MinimapSpecialAsset_t assets[WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING - WC3_MINIMAP_CONTACT_HERO + 1];

    /* A malformed optional map override is diagnosed by R_LoadIniCachePath;
     * its empty cache lets valid stock defaults supply the missing fields. */
    R_LoadIniCache(&minimap_map_skin, "war3mapSkin.txt");
    if (theme_result == WC3_INI_MISSING)
        fprintf(stderr, "WC3 minimap: missing UI\\war3skins.txt\n");

    uint32_t const count = wc3_minimap_special_assets(&minimap_theme, &minimap_map_skin,
                                                    assets, sizeof(assets) / sizeof(assets[0]));
    FOR_LOOP(i, count) {
        wc3MinimapSpecialAsset_t const *asset = &assets[i];
        cstring_t const path = asset->path;
        if (!path || !*path) {
            fprintf(stderr, "WC3 minimap: missing/empty Game Interface key %s\n", asset->key ? asset->key : "<null>");
            minimap_special[asset->contact] = tr.texture[TEX_PLACEHOLDER];
            continue;
        }
        minimap_special[asset->contact] = wc3_minimap_register_special_asset(
            asset, tr.texture[TEX_PLACEHOLDER], NULL,
            R_LoadMinimapTexturePinned, R_LoadMinimapTextureMapScoped);
    }
}

static uint32_t R_MinimapAllyColorFilter(void) {
    return MIN((uint32_t)tr.viewDef.game_variant, (uint32_t)WC3_MINIMAP_ALLY_COLOR_WORLD);
}

static bool R_MinimapUsesAllianceColors(void) {
    return R_MinimapAllyColorFilter() >= WC3_MINIMAP_ALLY_COLOR_MINIMAP;
}

static wc3MinimapColorKind_t R_MinimapColorKind(renderEntity_t const *entity) {
    wc3MinimapColorParams_t const params = {
        .owner = entity ? entity->owner : 0,
        .viewer = tr.viewDef.player,
        .filter = R_MinimapAllyColorFilter(),
        .hostile = entity && (entity->flags & RF_HOSTILE),
    };
    return wc3_minimap_ordinary_color_kind(&params);
}

/* An opaque colour from 0xRRGGBB, the form of the palettes and the measured minimap colours. */
static color32_t R_ColorRGB(uint32_t rgb) { return MAKE(color32_t, rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, 255); }

/* A team colour index's RGB in the palette the player picked (r_player_colors, docs/games/warcraft-3/team-colors.md),
 * read at every call so a change shows on the next frame: the names the game marks UIFLAG_TEAM_COLOR, the gamepad
 * radial, the editor's player boxes and, with Reforged's, the minimap's ally colours. Each LAN player's own, never sent
 * to the server. An unset or unknown value is the default palette. */
static wc3PlayerColors_t R_PlayerColors(void) {
    cstring_t const name = ri.CvarString("r_player_colors", "");
    uint32_t const palette = *name ? (uint32_t)atoi(name) : WC3_PLAYER_COLORS_DEFAULT;
    return palette < WC3_PLAYER_COLORS_COUNT ? (wc3PlayerColors_t)palette : WC3_PLAYER_COLORS_DEFAULT;
}
color32_t R_TeamColor(uint32_t team) { return R_ColorRGB(WC3_PlayerColorRGB(R_PlayerColors(), team)); }

/* Ally Color Mode's enemy red and ally teal in the palette the player picked, taken once per minimap draw that uses
 * them (R_DrawMinimapEntityMarkers). */
static color32_t minimap_enemy_color, minimap_ally_color;

static color32_t R_MinimapAllianceColor(renderEntity_t const *entity) {
    wc3MinimapColorKind_t const kind = R_MinimapColorKind(entity);
    switch (kind) {
    case WC3_MINIMAP_COLOR_SELF_WHITE: return minimap_misc.self;
    case WC3_MINIMAP_COLOR_ENEMY_RED: return minimap_enemy_color;
    case WC3_MINIMAP_COLOR_NEUTRAL: return minimap_misc.creep; /* black until #824, then a measured 0x000032 */
    case WC3_MINIMAP_COLOR_ALLY_TEAL: return minimap_ally_color;
    case WC3_MINIMAP_COLOR_TEAM:
    default:
        return COLOR32_WHITE;
    }
}

/* The fog quad is already down when contacts draw. A remembered Barracks keeps FogColorFogMaskAlpha (192)/255 of its
 * colour (#1096, minimap-start.j; the 192 was measured before it was found in the data). Sample the authoritative
 * terrain grid at its centre so the whole square has one shade, including where a sight edge crosses it. */
static color32_t R_MinimapBuildingColor(renderEntity_t const *entity, color32_t color) {
    uint32_t const width = tr.viewDef.fow_width, height = tr.viewDef.fow_height;
    if (!(entity->flags & RF_BUILDING) || !tr.world || !tr.viewDef.fow_data || !width || !height ||
        (tr.viewDef.rdflags & (RDF_NOFOG | RDF_NOMINIMAPFOG))) return color;
    vec2_t const uv = GetWar3MapPosition(tr.world, entity->origin.x, entity->origin.y);
    if (uv.x < 0 || uv.y < 0 || uv.x >= 1 || uv.y >= 1) return color;
    uint32_t const cell = (uint32_t)(uv.y * height) * width + (uint32_t)(uv.x * width);
    if (tr.viewDef.fow_data[cell] == 128) {
        color.r = (color.r * minimap_misc.fogged + 127) / 255;
        color.g = (color.g * minimap_misc.fogged + 127) / 255;
        color.b = (color.b * minimap_misc.fogged + 127) / 255;
    }
    return color;
}

static texture_t const *R_MinimapOrdinaryContactTexture(renderEntity_t const *entity, color32_t *color) {
    wc3MinimapColorKind_t const kind = R_MinimapColorKind(entity);
    if (kind == WC3_MINIMAP_COLOR_TEAM) {
        texture_t const *team = tr.texture[TEX_TEAM_COLOR + TEAM_INDEX(entity->team)];
        /* A solid team-colour image (retail's are) draws the same as a white quad of its colour, and white
         * quads of every player share one batch: 2,000 contacts of four players were 2,000 draws. */
        if (team && team->solid && tr.texture[TEX_WHITE]) {
            *color = R_MinimapBuildingColor(entity, team->first_pixel);
            return tr.texture[TEX_WHITE];
        }
        *color = R_MinimapBuildingColor(entity, COLOR32_WHITE);
        return team;
    }
    *color = R_MinimapBuildingColor(entity, R_MinimapAllianceColor(entity));
    return tr.texture[TEX_WHITE];
}

/* Minimap contacts are painter-ordered by the snapshot. Accumulate only
 * adjacent markers with the same texture so the original overlap order is
 * preserved while avoiding one GL upload/draw for every marker. */
#define R_MINIMAP_MARKER_BATCH_SIZE 1024u // markers; one draw for a crowd's contacts (256 made 8 for 2,000)
static texture_t const *minimap_marker_batch_texture;
static vertex_t minimap_marker_batch_vertices[R_MINIMAP_MARKER_BATCH_SIZE * 6u];
static uint32_t minimap_marker_batch_count;

static void R_FlushMinimapMarkerBatch(void) {
    if (minimap_marker_batch_texture && minimap_marker_batch_count) {
        R_DrawImageBatch(minimap_marker_batch_texture, SHADER_UI, BLEND_MODE_NONE,
                         0.0f, false, NULL, minimap_marker_batch_vertices,
                         minimap_marker_batch_count, false);
    }
    minimap_marker_batch_texture = NULL;
    minimap_marker_batch_count = 0;
}

static void R_QueueMinimapMarker(texture_t const *texture, rect_t const *screen, color32_t color) {
    if (!texture || !screen) return;
    if (minimap_marker_batch_texture != texture ||
        minimap_marker_batch_count + 6u >
            sizeof(minimap_marker_batch_vertices) / sizeof(*minimap_marker_batch_vertices)) {
        R_FlushMinimapMarkerBatch();
        minimap_marker_batch_texture = texture;
    }
    R_AddQuad(minimap_marker_batch_vertices + minimap_marker_batch_count, screen,
              &(rect_t){0, 0, 1, 1}, color, 0.0f);
    minimap_marker_batch_count += 6u;
}

/* A creep camp marker is drawn as its model's texture, the skin's MinimapCreepCamp or MinimapCreepCampTough: the
 * models name the art that ships (war3skins.txt's MinimapCreepCampTexture keys name a MinimapIcon folder that has no
 * such files in 1.29.2). */
static texture_t const *R_MinimapModelTexture(model_t const *model) {
    static struct { model_t const *model; texture_t const *texture; } cache[16]; /* the camps' and a script's icons */
    static uint32_t next;
    if (!model || model->modeltype != ID_MDLX || !model->mdx || model->mdx->num_textures < 1) return NULL;
    FOR_LOOP(i, sizeof(cache) / sizeof(cache[0])) if (cache[i].model == model) return cache[i].texture;
    cache[next % 16] = (typeof(cache[0])){ model, R_LoadTexture(model->mdx->textures[0].path) };
    return cache[next++ % 16].texture;
}

/* A camp disc's side in UI units is its model's quad: 1.29.2's MiniMap-CreepLoc-Small.mdx spans +-0.006 (weak and
 * middle camps), -Large.mdx +-0.008 (tough). One 0.0155 for both drew weak camps 1.3 times too wide (#1096). A model
 * without a geoset gives 0 and is not drawn. */
static float R_MinimapModelSize(model_t const *model) {
    mdxGeoset_t const *quad = model->mdx->geosets;
    return quad ? quad->default_bounds.box.max.x - quad->default_bounds.box.min.x : 0.0f;
}

/* A camp disc pulses with its model: MiniMap-CreepLoc-*.mdx blends its one layer with a KMTA of 1, 0.5, 1 over the
 * 2 s Stand loop, and 1.29.2's camps dim and brighten together, so the loop runs on presentation time: the HUD's, as a
 * pause does not hold the minimap (#2108). We drew the disc at full alpha, half again as bright as retail's on average
 * (#1096). */
static float R_MinimapModelAlpha(model_t const *model) {
    mdxModel_t const *mdx = model->mdx;
    if (!mdx->num_sequences || !mdx->materials || mdx->materials->num_layers < 1) return 1.0f;
    uint32_t const *in = mdx->sequences[0].interval, span = in[1] > in[0] ? in[1] - in[0] : 0;
    return MDLX_EvaluateLayerAlpha(mdx, mdx->materials, mdx->materials->layers,
                                   in[0] + (span ? R_HudTime() % span : 0));
}

/* Draw one automatic WC3 contact from recipient-authored snapshot metadata.
 * Shared/client code carries the game variant opaquely; only this WC3 renderer
 * assigns minimap semantics to it. The game publishes no contact for a unit hidden
 * from this player; a contact on a hidden entity is a minimap-only marker. */
static void R_DrawMinimapEntityMarker(renderEntity_t const *entity) {
    wc3MinimapContact_t const contact = wc3_minimap_contact_get(entity ? entity->effect_flags : 0);
    texture_t const *texture = NULL;
    color32_t color = COLOR32_WHITE;
    vec2_t point, world;
    float size;
    rect_t marker;

    if (!entity || !entity->number || contact == WC3_MINIMAP_CONTACT_NONE) return;
    world = R_W3GroundOrigin(entity);
    /* A unit dot stays at the tile's low edge even across the origin (#1187). */
    if (contact == WC3_MINIMAP_CONTACT_UNIT && !(entity->flags & RF_BUILDING)) {
        world.x = floorf(world.x / TILE_SIZE) * TILE_SIZE;
        world.y = floorf(world.y / TILE_SIZE) * TILE_SIZE;
    }
    if (!R_WorldToMinimap(&world, &point)) return;

    size = wc3_minimap_contact_size(contact);
    switch (contact) {
    case WC3_MINIMAP_CONTACT_CREEP_CAMP:
        texture = R_MinimapModelTexture(entity->model);
        if (entity->tint_valid) color = entity->tint;
        size = texture ? R_MinimapModelSize(entity->model) * entity->scale : 0.0f;
        if (texture) color.a = (uint8_t)(color.a * R_MinimapModelAlpha(entity->model) + 0.5f);
        break;
    case WC3_MINIMAP_CONTACT_HERO: {
        vec2_t const span = R_WorldSize(); /* the whole terrain: the probe's playable area did not change the size */
        texture = minimap_special[contact];
        size = wc3_minimap_hero_size(MAX(span.x, span.y) / TILE_SIZE);
        if (R_MinimapUsesAllianceColors()) color = R_MinimapAllianceColor(entity);
        break;
    }
    case WC3_MINIMAP_CONTACT_GOLD_MINE:
    case WC3_MINIMAP_CONTACT_GOLD_ENTANGLED:
    case WC3_MINIMAP_CONTACT_GOLD_HAUNTED:
    case WC3_MINIMAP_CONTACT_NEUTRAL_BUILDING:
        texture = minimap_special[contact];
        break;
    case WC3_MINIMAP_CONTACT_UNIT:
        texture = R_MinimapOrdinaryContactTexture(entity, &color);
        if (entity->flags & RF_BUILDING) size = WC3_MINIMAP_BUILDING_SIZE;
        break;
    default:
        return;
    }

    if (!texture || size <= 0.0f) return;
    marker = wc3_minimap_marker_rect_sized(&point, size);
    R_QueueMinimapMarker(texture, &marker, color);
}

static void R_DrawMinimapEntityMarkers(void) {
    minimap_marker_batch_texture = NULL;
    minimap_marker_batch_count = 0;
    if (R_MinimapUsesAllianceColors()) {
        /* Classic draws 1.29.2's [FogOfWar] colours, Reforged its player colours 0 and 2; both took 0 and 2 (#1096). */
        bool const classic = R_PlayerColors() == WC3_PLAYER_COLORS_CLASSIC;
        minimap_enemy_color = classic ? minimap_misc.enemy : R_TeamColor(0);
        minimap_ally_color = classic ? minimap_misc.ally : R_TeamColor(2);
    }
    if (tr.viewDef.entities) {
        FOR_LOOP(layer, 2) FOR_LOOP(i, tr.viewDef.num_entities) {
            renderEntity_t const *entity = &tr.viewDef.entities[i];
            if (wc3_minimap_contact_layer(wc3_minimap_contact_get(entity->effect_flags)) == (int)layer)
                R_DrawMinimapEntityMarker(entity);
        }
    }
    R_FlushMinimapMarkerBatch();
}

/* 1.29.2 edges a map that does not fill the minimap with MinimapColorBorder, one line on each side of `content` across
 * the frame: a wide map's top and bottom, a tall map's left and right, none for a square or nearly square one (#1205;
 * 1.29.2 shots of 16 maps). 3.0.1's Reforged graphics draw none. The letterbox itself stays at every ratio; only the lines stop (#1265). We drew none;
 * before 2026-12-06 a light grey outline went round the whole frame. */
static void R_DrawMinimapLetterbox(rect_t const *frame, rect_t const *content) {
    if (frame->w <= 0.0f || frame->h <= 0.0f) return;
    float const sx = content->w / frame->w, sy = content->h / frame->h;
    float const x1 = content->x + content->w, y1 = content->y + content->h;
    bool const wide = sy < sx;
    if (MIN(sx, sy) >= R_MINIMAP_EDGE_SQUARE || (ri.CvarString && atoi(ri.CvarString("fs_graphics", "0")))) return;
    FOR_LOOP(i, 2) {
        float const x = i ? x1 : content->x, y = i ? y1 : content->y;
        vertex_t line[2] = { { .color = minimap_misc.border }, { .color = minimap_misc.border } };
        line[0].position = wide ? (vec3_t){ content->x, y, 0 } : (vec3_t){ x, content->y, 0 };
        line[1].position = wide ? (vec3_t){ x1, y, 0 } : (vec3_t){ x, y1, 0 };
        R_DrawUILineStrip(line, 2);
    }
}

void R_DrawMinimap(rect_t const *screen, cstring_t map, texture_t const *terrain) {
    if (map) { draw_preview(screen, map); return; }
    texture_t const *tex = terrain ? terrain : (tr.minimap ? tr.minimap : tr.texture[TEX_WHITE]);
    rect_t const area = R_MinimapWorld();
    vec2_t const map_size = { area.w, area.h };
    rect_t const content = WC3_MinimapContentRect(screen, &map_size);

    /* The authored war3mapMap texture fills the frame. World-space overlays (fog, camera, pings, click projection)
     * use the centred aspect area of the playable area, which the picture shows: a 1.29.2 probe with a one-colour
     * picture put fog over exactly that band, and the letterbox around it unfogged (issue #509). */
    draw_minimap_image(tex, screen);
    tr.minimapRect = content;

    if (tr.world && R_SpriteShader(SHADER_MINIMAP_FOG)->prog.progid) {
        uint32_t const fow_texid = R_GetMinimapFogOfWarTexture();
        if (fow_texid && (!tr.texture[TEX_WHITE] || fow_texid != tr.texture[TEX_WHITE]->texid)) {
            texture_t fog_texture = {
                .texid = fow_texid,
                .width = (tr.world->width - 1) * 4,
                .height = (tr.world->height - 1) * 4,
            };
            tr.shader_minimapFog.state.scene.fogMask = R_FogMaskMode(tr.viewDef.rdflags);
            R_DrawImageEx(&MAKE(drawImage_t,
                                .texture = &fog_texture,
                                .screen = content,
                                /* The fog grid spans the terrain; the margins' never-explored cells painted the
                                 * picture's edges black when this sampled all of it. */
                                .uv = R_W3MinimapFogUV(),
                                /* Black cover; how much of it each fog state takes is the shader's
                                 * (sd_minimap_fog, from the issue #513 probe). */
                                .color = MAKE(color32_t, 0, 0, 0, 255),
                                .shader = SHADER_MINIMAP_FOG,
                                .alphamode = BLEND_MODE_BLEND));
        }
    }

    R_DrawMinimapLetterbox(screen, &content);
    /* Contacts draw over the fog texture after the game/server has already
     * decided which entities this recipient is allowed to know about. */
    R_DrawMinimapEntityMarkers();
    /* No outline around the content: 1.29.2 draws none, and the grey line this drew framed it inside the console's
     * own border. */
    R_DrawMinimapCameraRect(screen);
}

void R_RegisterMap(cstring_t mapFileName) {
    double stage_start = MAP_LOAD_NOW();
    cursor_active_model = NULL; cursor_anim = NULL;
    R_SetMapAssetScope(mapFileName);
    if (mapFileName && *mapFileName) R_LoadGroundTables();
    R_W3ForgetPartModels(); /* another map may bring its own under the same names */
    R_W3ClearEventSpawns();
    R_W3ClearCameraEventStates();
    R_W3ClearEventSplats();
    R_W3ClearEventWarnings();
    stage_start = MAP_LOAD_NOW();
    R_W3LoadSpawnData();
    R_W3LoadSplatData();
    R_W3LoadUberSplatData();
    MAP_LOAD_LOG("map=%s phase=renderer-register-event-data ms=%.3f\n",
                     mapFileName, MAP_LOAD_NOW() - stage_start);
    memset(event_state, 0, sizeof(event_state));
    memset(&model_texture_cache, 0, sizeof(model_texture_cache));
    R_ClearMinimapSpecialAssets();
    stage_start = MAP_LOAD_NOW();
    if (mapFileName && *mapFileName) R_LoadMinimapSpecialAssets();
    MAP_LOAD_LOG("map=%s phase=renderer-register-minimap-assets ms=%.3f\n",
                     mapFileName, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_WeatherRegisterMap();
    MAP_LOAD_LOG("map=%s phase=renderer-register-weather ms=%.3f\n",
                     mapFileName, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    R_LightningRegisterMap();
    MAP_LOAD_LOG("map=%s phase=renderer-register-lightning ms=%.3f\n",
                     mapFileName, MAP_LOAD_NOW() - stage_start);
    stage_start = MAP_LOAD_NOW();
    _W3M_RegisterMap(mapFileName);
    MAP_LOAD_LOG("map=%s phase=renderer-register-world ms=%.3f\n",
                     mapFileName, MAP_LOAD_NOW() - stage_start);
#ifndef DEBUG_MAP_LOAD
    (void)stage_start;
#endif
}

/* 1.29.2 lights a cine filter's colour as flat ground under the terrain DNC light: colour x (sun x intensity x the
 * sun's height + ambient x its intensity), clamped. A white filter read (125, 176, 234) at 21:00 on Lordaeron, the
 * terrain light's value with the sun 0.616 high, and the unit light's 0.3 ambient missed (cinefilter-tint.j, #1005).
 * Without a light the colour stays as authored. */
color32_t R_W3LitColor(environLight_t const *light, color32_t color) {
    uint8_t *rgb[3] = { &color.r, &color.g, &color.b };
    if (!light->valid) return color;
    float const sun = MAX(0.0f, light->dir.z) * light->intensity, amb = light->ambient_intensity;
    float const lit[3] = { light->color.x * sun + light->ambient.x * amb, light->color.y * sun + light->ambient.y * amb,
                           light->color.z * sun + light->ambient.z * amb };
    FOR_LOOP(i, 3) *rgb[i] = (uint8_t)MIN(255.0f, *rgb[i] * lit[i] + 0.5f);
    return color;
}

void R_SetupEnvironmentLighting(void) {
    rModelLight_t light;
    tr.viewDef.terrainLight = (environLight_t){0};
    tr.viewDef.entityLight = (environLight_t){0};
    if (MDLX_SampleFirstLight(tr.viewDef.terrainLightModel, tr.viewDef.environmentPhase, &light))
        tr.viewDef.terrainLight = R_EnvironLightFromModel(&light);
    if (MDLX_SampleFirstLight(tr.viewDef.entityLightModel, tr.viewDef.environmentPhase, &light))
        tr.viewDef.entityLight = R_EnvironLightFromModel(&light);
    /* Fix (#1005): the filter drew at its authored colour, where 1.29.2 darkens and tints it with the time of day.
     * tr.viewDef is this view's own copy, so the colour is lit once a view. */
    tr.viewDef.blend.color = R_W3LitColor(&tr.viewDef.terrainLight, tr.viewDef.blend.color);
}

/* Matrix reuse is independent of MDX pose reuse: opaque-only entities and
 * MDX pose-cache-budget misses can avoid rebuilding a transform three times in
 * the cull, solid and alpha passes. Only real view-array entries qualify.
 * Origin, heading, effect tilt and scale are the
 * complete inputs to R_GetEntityMatrix. Selection of terrain-fitted models
 * is intentionally NOT cached, and must still run for every draw. */
#define WC3_VIEW_MATRIX_ENTRIES 4096

typedef struct {
    vec3_t origin;
    float angle, scale;
    uint32_t tilt;
} wc3MatrixPoseKey_t;

typedef struct {
    wc3MatrixPoseKey_t key;
    mat4_t matrix;
} wc3ViewMatrixEntry_t;

static struct {
    bool active;
    uint16_t epoch;
    uint16_t scene_epoch[MAX_GAME_ENTITIES];
    uint16_t scene_entry[MAX_GAME_ENTITIES];
    renderEntity_t const *scene_entities;
    uint32_t num_entities, count;
    wc3ViewMatrixEntry_t entries[WC3_VIEW_MATRIX_ENTRIES];
} wc3_view_matrices;

static void R_W3ViewMatricesBegin(void) {
    if (++wc3_view_matrices.epoch == 0) {
        memset(wc3_view_matrices.scene_epoch, 0, sizeof(wc3_view_matrices.scene_epoch));
        wc3_view_matrices.epoch = 1;
    }
    wc3_view_matrices.active = true;
    wc3_view_matrices.scene_entities = tr.viewDef.entities;
    wc3_view_matrices.num_entities = tr.viewDef.num_entities;
    wc3_view_matrices.count = 0;
}

static void R_W3ViewMatricesEnd(void) {
    wc3_view_matrices.active = false;
    wc3_view_matrices.scene_entities = NULL;
    wc3_view_matrices.num_entities = wc3_view_matrices.count = 0;
}

/* A local fire/attachment entity can share an entity number with a real
 * scene entity; its pointer must never alias a cache entry. Avoid relational
 * pointer comparisons between unrelated C objects. */
static uint32_t R_W3ViewMatrixSceneIndex(renderEntity_t const *entity) {
    uintptr_t base, address, offset, index;
    if (!wc3_view_matrices.active || !entity || !wc3_view_matrices.scene_entities ||
        wc3_view_matrices.scene_entities != tr.viewDef.entities ||
        wc3_view_matrices.num_entities != tr.viewDef.num_entities)
        return UINT32_MAX;
    base = (uintptr_t)wc3_view_matrices.scene_entities;
    address = (uintptr_t)entity;
    if (address < base) return UINT32_MAX;
    offset = address - base;
    if (offset % sizeof(*entity)) return UINT32_MAX;
    index = offset / sizeof(*entity);
    if (index >= wc3_view_matrices.num_entities || index >= MAX_GAME_ENTITIES)
        return UINT32_MAX;
    return (uint32_t)index;
}

#ifdef BZ_TESTS
static uint32_t test_wc3_view_matrix_builds;
static void R_W3ViewMatricesResetBuildCount(void) { test_wc3_view_matrix_builds = 0; }
static uint32_t R_W3ViewMatricesBuildCount(void) { return test_wc3_view_matrix_builds; }
#endif

static uint32_t R_W3EffectTilt(renderEntity_t const *entity) {
    return (entity->flags & RF_NOT_SELECTABLE) && !entity->attachment_name ? entity->hover_value : 0;
}

static void R_W3GetViewEntityMatrix(renderEntity_t const *entity, mat4_t *matrix) {
    if (R_W3ResolveAttachmentMatrix(entity, matrix)) return;
    uint32_t index = R_W3ViewMatrixSceneIndex(entity);
    wc3MatrixPoseKey_t key = { .origin = entity->origin,
                               .angle = entity->angle, .scale = entity->scale, .tilt = R_W3EffectTilt(entity) };
    wc3ViewMatrixEntry_t *entry = NULL;

    if (index != UINT32_MAX) {
        if (wc3_view_matrices.scene_epoch[index] == wc3_view_matrices.epoch) {
            uint32_t slot = wc3_view_matrices.scene_entry[index];
            if (slot && slot <= wc3_view_matrices.count)
                entry = &wc3_view_matrices.entries[slot - 1];
        }
        if (entry && !memcmp(&entry->key, &key, sizeof(key))) {
            *matrix = entry->matrix;
            return;
        }
    }
    R_GetEntityMatrix(entity, matrix);
#ifdef BZ_TESTS
    test_wc3_view_matrix_builds++;
#endif
    if (index == UINT32_MAX) return;
    if (!entry) {
        if (wc3_view_matrices.count >= WC3_VIEW_MATRIX_ENTRIES) return;
        entry = &wc3_view_matrices.entries[wc3_view_matrices.count++];
        wc3_view_matrices.scene_entry[index] = (uint16_t)wc3_view_matrices.count;
        wc3_view_matrices.scene_epoch[index] = wc3_view_matrices.epoch;
    }
    entry->key = key;
    entry->matrix = *matrix;
}

#define WC3_SCENE_LIGHT_MAX_REACH 2048.0f // world units; caps frustum pad for off-screen omni lights reaching onscreen ground

/* Evaluate a model's active omni lights without running its full skeleton: bind only the light nodes' parent
 * chains and frustum-test each light by its attenuation reach so off-edge towers still light visible ground (#2799). */
static void R_W3CollectModelOmniLights(renderEntity_t const *entity, mdxModel_t const *mdx, mat4_t const *transform, int owner) {
    mdxNode_t const *nodes[BZ_MODEL_LIGHT_MAX];
    uint32_t ncount = 0;
    bool const cull = !(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL);

    FOR_EACH_LIST(mdxLight_t, light, mdx->lights) {
        if (light->type != MODELLIGHTTYPE_OMNI) continue;
        if (light->node.node_id < MDX_MAX_NODES && mdx->nodes[light->node.node_id] && ncount < BZ_MODEL_LIGHT_MAX)
            nodes[ncount++] = mdx->nodes[light->node.node_id];
    }
    if (!ncount) return;
    mdxAnimationTimeScope_t scope;
    MDLX_PushEntityAnimationTime(entity, &scope);
    mdxPose_t const pose = { .model = mdx, .transform = transform, .frame = entity->frame, .oldframe = entity->oldframe };
    MDLX_BindNodeChains(&pose, nodes, ncount);
    FOR_EACH_LIST(mdxLight_t, light, mdx->lights) {
        rModelLight_t eval;
        if (light->type != MODELLIGHTTYPE_OMNI) continue;
        if (!MDLX_EvaluateLight(mdx, light, transform, entity->frame, true, &eval) || eval.intensity <= 0.0f) continue;
        if (cull) {
            float const reach = MIN(MAX(R_OmniLightReachRadius(&eval, MDLX_TERRAIN_LIGHT_SHARE), 128.0f),
                                    WC3_SCENE_LIGHT_MAX_REACH);
            sphere3_t const sphere = { .center = eval.pos, .radius = reach };
            if (!Frustum_ContainsSphere(&tr.viewDef.frustum, &sphere)) continue;
        }
        eval.owner = owner;
        MDLX_SceneLightsAdd(&eval, 1);
    }
    MDLX_PopEntityAnimationTime(&scope);
}

/* Pre-collect active omni lights for the current world view before terrain draws: eliminates the 1-frame lag
 * and prevents ground glow from snapping off when a tower's mesh leaves the frustum while its light still reaches. */
static void R_W3CollectSceneLights(void) {
    MDLX_SceneLightsBeginView();
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *ent = tr.viewDef.entities + i;
        if ((ent->flags & (RF_HIDDEN | RF_PORTRAIT_LIGHTING)) || !ent->model || ent->model->modeltype != ID_MDLX)
            continue;
        mdxModel_t const *mdx = ent->model->mdx;
        if (!mdx || (!mdx->lights && !mdx->has_render_attachments && !mdx->classic)) continue;
        mat4_t transform;
        renderEntity_t companion;
        R_W3GetViewEntityMatrix(ent, &transform);
        if (mdx->lights) R_W3CollectModelOmniLights(ent, mdx, &transform, (int)i);
        else if (mdx->classic && mdx->classic->mdx->lights && MDLX_ClassicEntity(ent, mdx, &companion))
            R_W3CollectModelOmniLights(&companion, mdx->classic->mdx, &transform, (int)i);
        if (mdx->has_render_attachments) {
            mdxAttachmentPosition_t attachments[MDLX_CHILD_MODELS];
            uint32_t const count = MDLX_CollectChildModels(&MAKE(mdxPose_t, .model = mdx, .transform = &transform,
                .frame = ent->frame, .oldframe = ent->oldframe), attachments, MDLX_CHILD_MODELS);
            FOR_LOOP(a, count) {
                model_t *child_model = R_W3PartModel(attachments[a].path, NULL);
                if (!child_model || !child_model->mdx || !child_model->mdx->lights) continue;
                renderEntity_t child = *ent;
                child.model = child_model;
                child.frame = R_W3AttachmentFrame(mdx, child_model->mdx, ent->frame);
                child.oldframe = R_W3AttachmentFrame(mdx, child_model->mdx, ent->oldframe);
                R_W3CollectModelOmniLights(&child, child_model->mdx, &attachments[a].transform, (int)i);
            }
        }
    }
}

void R_SetSplatLighting(vec3_t const *origin, float radius) {
    terrainLighting_t lighting;
    if (!origin || !R_TerrainLightingFromEnviron(&tr.viewDef.terrainLight, &lighting)) return;
    if (MDLX_SceneLightsCount() > 0) {
        float const r = MAX(radius, 64.0f);
        box3_t const box = {
            .min = { origin->x - r, origin->y - r, origin->z - 128.0f },
            .max = { origin->x + r, origin->y + r, origin->z + 128.0f },
        };
        lighting.count += (uint32_t)MDLX_SceneLightsForBox(
            &box, MDLX_TERRAIN_LIGHT_SHARE, &lighting.lights[lighting.count],
            BZ_TERRAIN_LIGHT_MAX - (int)lighting.count);
    }
    R_SetTerrainLighting(&tr.shader_default, &lighting);
}

/* The view's first pass opens its pose, instance and matrix caches: a shadow pass when real-time shadows draw one (its
 * poses are reused by the colour pass), else the solid pass. */
static void R_W3OpenView(void) {
    if (tr.view_open) return;
    MDLX_ViewPoseBegin();
    MDLX_InstanceBegin();
    R_W3ViewMatricesBegin();
    tr.view_open = true;
}

static bool wc3_lights_collected; /* for the view being drawn, by its point shadows */

uint32_t R_ShadowPointLights(rModelLight_t *out, uint32_t max) {
    R_W3OpenView();
    R_W3CollectSceneLights();
    wc3_lights_collected = true;
    return MDLX_SceneLightsShadow(&tr.viewDef.target, out, max);
}

void R_DrawWorld(void) {
    /* Solid visibility is the camera's own and always starts with the solid pass. Of the terrain, only cliffs cast. */
    if (tr.render_phase == RENDER_PHASE_LIGHTS || tr.render_phase == RENDER_PHASE_SOLID) R_W3OpenView();
    if (tr.render_phase == RENDER_PHASE_LIGHTS) {
        _W3M_DrawShadowCasters();
        return;
    }
    if (tr.render_phase == RENDER_PHASE_SOLID) {
        R_SolidVisibilityBegin();
        if (!(tr.viewDef.rdflags & RDF_NOWORLDMODEL) && !wc3_lights_collected) R_W3CollectSceneLights();
        wc3_lights_collected = false;
        R_DrawEarlyDepth();
    }
    _W3M_DrawWorld();
    /* HUD models and cursors render in their own no-world views. Keep the
     * terrain update above, but do not replay world decals or child effects
     * into those views; both belong to the actual scene's solid pass. */
    if (tr.viewDef.rdflags & RDF_NOWORLDMODEL) return;
    R_ProfileStage(RP_FOLIAGE);
    R_DrawFoliage();
    R_ProfileStage(RP_WORLD);
    R_W3DrawEventSplats(false);
    R_W3DrawEventSpawns(false, NULL, 0);
}

/* Units queued for instanced draws during the entity pass draw now, before water and alpha surfaces. */
void R_FinishEntities(void) {
    MDLX_InstanceFlush();
}

void R_DrawEntityCameraEventSpawns(model_t const *source_model, uintptr_t source_instance_id) {
    R_W3DrawEventSpawns(true, source_model, source_instance_id);
}

/* The parent model's alpha contribution is not the whole draw: attached
 * meshes and construction-fire slots can still render, even when the parent
 * itself has only opaque materials. Model events keep their separate update
 * path; conservatively retain their render path as well. Cliffs may receive
 * a terrain-fitted replacement, so never classify those from the source
 * model alone. */
static bool R_W3AlphaEntityNeedsDraw(renderEntity_t const *entity, int solid_visibility) {
    mdxModel_t const *model;
    if (!entity || (entity->flags & RF_HIDDEN) || !entity->model ||
        entity->model->modeltype != ID_MDLX) return false;
    model = entity->model->mdx;
    if (!model) return true; /* preserve the existing model validation path */
    /* Entity-camera views render the source model as their scene. Keep its
     * normal renderer entrypoint for camera-owned attachments and effects. */
    if (tr.viewDef.rdflags & RDF_USE_ENTITY_CAMERA) return true;
    if (model->flags_baked) {
        if (model->has_render_attachments || model->ribbons ||
            ((entity->effect_flags & EFX_MODEL) && entity->effect_model)) return true;
        if (solid_visibility == 0) return false; /* outer pass already culled it */
        if (MDLX_ModelHasAlphaWork(entity, model)) return true;
        if (model->classic && MDLX_ModelHasAlphaWork(entity, model->classic->mdx)) return true;
        return model->has_replaceable_11;
    }
    if (model->attachments || model->events || model->ribbons ||
        ((entity->effect_flags & EFX_MODEL) && entity->effect_model)) return true;
    if (solid_visibility == 0) return false; /* outer pass already culled it */
    if (MDLX_ModelHasAlphaWork(entity, model)) return true;
    if (model->textures) FOR_LOOP(i, model->num_textures)
        if (model->textures[i].replaceableID == 11) return true;
    return false;
}

#ifdef BZ_TESTS
static uint32_t test_wc3_alpha_model_draws;
static uint32_t test_wc3_alpha_model_skips;
#endif

void R_DrawAlphaSurfaces(void) {
    if (!(tr.viewDef.rdflags & RDF_NOWORLDMODEL)) {
        R_W3DrawEventSplats(true);
        R_ProfileStage(RP_WATER);
        _W3M_DrawAlphaSurfaces();
        R_ProfileStage(RP_ALPHA);
        R_LightningDraw();
        R_WeatherEmit();
        MDLX_FinishPopcorn();
    }
    /* MDX blended geosets must composite over water. Opaque geosets were
     * already rendered during the ordinary entity pass; RENDER_PHASE_ALPHA
     * selects only transparent model layers and the alpha of tinted units.
     * The models only add them to the pass's list; MDLX_SceneFlush draws it. */
    bool const cull_results_valid = R_SolidVisibilityMatchesView();
    FOR_LOOP(i, tr.viewDef.num_entities) {
        renderEntity_t const *entity = tr.viewDef.entities + i;
        int const visible = cull_results_valid ? R_SolidVisibilityAt(i) : -1;
        if (!R_W3AlphaEntityNeedsDraw(entity, visible)) {
            /* MDX_RenderModel used to see every MDX entity here, including
             * offscreen ones. Preserve its pause/global-sequence clock update. */
            if (entity->model && entity->model->modeltype == ID_MDLX &&
                !(entity->flags & RF_HIDDEN)) MDLX_UpdateEntityAnimationPause(entity);
#ifdef BZ_TESTS
            test_wc3_alpha_model_skips++;
#endif
            continue;
        }
#ifdef BZ_TESTS
        test_wc3_alpha_model_draws++;
#endif
        R_RenderModel(entity);
    }
    if ((tr.viewDef.rdflags & RDF_USE_ENTITY_CAMERA) && tr.viewDef.num_entities) {
        renderEntity_t const *source = tr.viewDef.entities;
        R_W3DrawEventSpawns(true, source->model, source->instance_id);
    } else if (!(tr.viewDef.rdflags & RDF_NOWORLDMODEL)) {
        R_W3DrawEventSpawns(false, NULL, 0);
    }
    /* A ribbon's owner updates its stamp during the alpha draw. Only now can an old stamp mean
     * the owner disappeared. A portrait has its own camera and says nothing about world trails. */
    if (!(tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_USE_ENTITY_CAMERA)))
        MDLX_TickDetachedRibbons();
    MDLX_SceneFlush(); /* every model's blended layers, trails and particles, far to near (#2942) */
    MDLX_ViewPoseEnd(); /* no entries can outlive this view or a model reload */
    MDLX_InstanceEnd();
    R_W3ViewMatricesEnd();
    R_SolidVisibilityEnd();
}

/* Intersect both terrain heightmap and visible walkable surface meshes (bridges, elevators,
 * walkable doodads), returning the closest hit along the camera ray (1.29.2, #2797).
 * Previously only heightmap terrain was traced, offsetting angled clicks on elevated decks. */
bool R_TraceLocation(viewDef_t const *viewdef, float x, float y, vec3_t *point) {
    vec3_t best = { 0 };
    float best_dist = FLT_MAX;
    bool have_hit = false;

    if (!viewdef || !point) return false;
    line3_t const line = R_LineForScreenPoint(viewdef, x, y);
    if (_W3M_TraceLine(&line, &best)) {
        best_dist = Vector3_distance(&line.a, &best);
        have_hit = true;
    }
    if (!(viewdef->rdflags & RDF_NOWORLDMODEL) && viewdef->entities && viewdef->num_entities > 0) {
        viewDef_t const saved_view = tr.viewDef;
        tr.viewDef = *viewdef;
        FOR_LOOP(i, viewdef->num_entities) {
            renderEntity_t const *ent = &viewdef->entities[i];
            vec3_t hit;
            if (!(ent->flags & RF_GROUND_SURFACE) || (ent->flags & RF_HIDDEN) || !ent->model)
                continue;
            if (!MDLX_TraceWalkableSurface(ent, &line, &hit)) continue;
            float const dist = Vector3_distance(&line.a, &hit);
            if (!have_hit || dist < best_dist) {
                best = hit;
                best_dist = dist;
                have_hit = true;
            }
        }
        tr.viewDef = saved_view;
    }
    if (!have_hit) return false;
    *point = best;
    return true;
}

float R_GetHeightAtPoint(float x, float y) {
    return R_W3TerrainHeightAtPoint(x, y);
}

float R_GetCameraHeightAtPoint(float x, float y) {
    return R_W3CameraHeightAtPoint(x, y);
}
void R_StartTerrainDeformation(terrainDeform_t const *deformation) { R_W3StartTerrainDeformation(deformation); }
bool R_UpdateMapFile(cstring_t name, void const *data, uint32_t size) { return _W3M_UpdateMapFile(name, data, size); }
void R_PaintGround(groundCell_t const *cells, uint32_t count, bool reset) { R_W3PaintGround(cells, count, reset); }
bool R_UpdateMapFilePart(cstring_t name, mapFilePart_t const *part) { return _W3M_UpdateMapFilePart(name, part); }
void R_StopTerrainDeformation(uint32_t id, uint32_t fade_ms) { R_W3StopTerrainDeformation(id, fade_ms); }
void R_StopAllTerrainDeformations(void) { R_W3StopAllTerrainDeformations(); }
bool R_CameraUsesTerrainHeight(void) { return true; }


/* Most snapshots contain only a handful of bridges or elevators. Keep the
 * candidate list on the stack rather than allocate every frame. If a scripted
 * map exceeds this bound, use the original full scan so no surface is lost. */
#define W3_GROUND_SURFACE_INDEX_CAPACITY 128

#ifdef WC3_GROUND_CONFORM_TESTS
/* Test-only counters measure candidate classification work and real mesh
 * traces without adding per-frame instrumentation to release builds. */
static uint32_t w3_ground_surface_visits;
static uint32_t w3_ground_surface_traces;
#define W3_GROUND_VISIT() (++w3_ground_surface_visits)
#define W3_GROUND_TRACE() (++w3_ground_surface_traces)
#else
#define W3_GROUND_VISIT() ((void)0)
#define W3_GROUND_TRACE() ((void)0)
#endif


static bool R_W3WalkableSurfaceHit(renderEntity_t const *surface, float x, float y, float *z) {
    line3_t line;
    vec3_t hit;

    if (!surface || !z || !(surface->flags & RF_GROUND_SURFACE) ||
        (surface->flags & RF_HIDDEN) || !surface->model) {
        return false;
    }

    line = (line3_t){
        .a = { x, y, surface->origin.z + 4096.0f },
        .b = { x, y, surface->origin.z - 4096.0f },
    };
    W3_GROUND_TRACE();
    if (!MDLX_TraceWalkableSurface(surface, &line, &hit)) {
        return false;
    }
    *z = hit.z;
    return true;
}

/* Warsmash keeps walkable destructable height as presentation state: the
 * simulation decides whether a unit may traverse the bridge, while the model
 * collision/geoset geometry supplies the exact visual support Z. Preserve the
 * explicit server-authored altitude offset (WC3 FlyHeight) and replace only the
 * coarse destructable-origin support height with the highest authored MDX hit. */

#define W3_DECAL_GRID_STEPS 12 // cells per axis for bridge-conformed AoE decals (13x13 height samples, 144 quads)
#define W3_DECAL_SURFACE_LIFT 4.0f // world units; clears curved bridge decks between samples while staying below standing units

static uint32_t R_W3CollectGroundSurfaces(viewDef_t const *viewdef, uint32_t *indices, bool *overflow) {
    uint32_t count = 0;
    *overflow = false;
    FOR_LOOP(i, viewdef->num_entities) {
        if (!(viewdef->entities[i].flags & RF_GROUND_SURFACE)) continue;
        if (count == W3_GROUND_SURFACE_INDEX_CAPACITY) { *overflow = true; break; }
        indices[count++] = i;
    }
    return count;
}

static bool R_W3DecalHitsSurface(viewDef_t const *viewdef, renderDecal_t const *decal,
                                 uint32_t const *indices, uint32_t surface_count, bool overflow) {
    static float const offsets[3] = { 0.0f, -1.0f, 1.0f };
    uint32_t const candidates = overflow ? viewdef->num_entities : surface_count;
    FOR_LOOP(iy, 3) FOR_LOOP(ix, 3) {
        float const sx = decal->origin.x + offsets[ix] * decal->radius;
        float const sy = decal->origin.y + offsets[iy] * decal->radius;
        FOR_LOOP(j, candidates) {
            renderEntity_t const *surface = &viewdef->entities[overflow ? j : indices[j]];
            float hit_z;
            if (!(surface->flags & RF_GROUND_SURFACE)) continue;
            if (R_W3WalkableSurfaceHit(surface, sx, sy, &hit_z)) return true;
        }
    }
    return false;
}

void R_RenderSupportedDecal(renderDecal_t const *decal) {
    uint32_t surface_indices[W3_GROUND_SURFACE_INDEX_CAPACITY];
    bool overflow = false;
    float grid_z[W3_DECAL_GRID_STEPS + 1][W3_DECAL_GRID_STEPS + 1];
    vertex_t vertices[W3_DECAL_GRID_STEPS * W3_DECAL_GRID_STEPS * 6];
    uint32_t vcount = 0;

    if (!decal || !decal->texture || decal->radius <= 0.0f) return;
    if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL)) {
        box3_t const bounds = {
            .min = { decal->origin.x - decal->radius, decal->origin.y - decal->radius, -4096.0f },
            .max = { decal->origin.x + decal->radius, decal->origin.y + decal->radius, 4096.0f },
        };
        if (!Frustum_ContainsAABox(&tr.viewDef.frustum, &bounds)) return;
    }
    uint32_t const surface_count = R_W3CollectGroundSurfaces(&tr.viewDef, surface_indices, &overflow);
    uint32_t const candidates = overflow ? tr.viewDef.num_entities : surface_count;
    float const min_x = decal->origin.x - decal->radius, min_y = decal->origin.y - decal->radius;
    float const span = decal->radius * 2.0f;

    FOR_LOOP(iy, W3_DECAL_GRID_STEPS + 1) {
        float const v = (float)iy / (float)W3_DECAL_GRID_STEPS;
        float const gy = min_y + v * span;
        FOR_LOOP(ix, W3_DECAL_GRID_STEPS + 1) {
            float const u = (float)ix / (float)W3_DECAL_GRID_STEPS;
            float const gx = min_x + u * span;
            float z = R_W3TerrainHeightAtPoint(gx, gy);
            FOR_LOOP(j, candidates) {
                renderEntity_t const *surface = &tr.viewDef.entities[overflow ? j : surface_indices[j]];
                float hit_z;
                if (!(surface->flags & RF_GROUND_SURFACE)) continue;
                if (R_W3WalkableSurfaceHit(surface, gx, gy, &hit_z) && hit_z > z) z = hit_z;
            }
            grid_z[iy][ix] = z + W3_DECAL_SURFACE_LIFT;
        }
    }
    FOR_LOOP(iy, W3_DECAL_GRID_STEPS) {
        float const v0 = (float)iy / (float)W3_DECAL_GRID_STEPS;
        float const v1 = (float)(iy + 1) / (float)W3_DECAL_GRID_STEPS;
        float const y0 = min_y + v0 * span, y1 = min_y + v1 * span;
        FOR_LOOP(ix, W3_DECAL_GRID_STEPS) {
            float const u0 = (float)ix / (float)W3_DECAL_GRID_STEPS;
            float const u1 = (float)(ix + 1) / (float)W3_DECAL_GRID_STEPS;
            float const x0 = min_x + u0 * span, x1 = min_x + u1 * span;
            vertex_t const bl = { .position = { x0, y0, grid_z[iy][ix] }, .texcoord = { u0, 1.0f - v0 }, .normal = { 0, 0, 1 }, .color = decal->color };
            vertex_t const br = { .position = { x1, y0, grid_z[iy][ix + 1] }, .texcoord = { u1, 1.0f - v0 }, .normal = { 0, 0, 1 }, .color = decal->color };
            vertex_t const trv = { .position = { x1, y1, grid_z[iy + 1][ix + 1] }, .texcoord = { u1, 1.0f - v1 }, .normal = { 0, 0, 1 }, .color = decal->color };
            vertex_t const tl = { .position = { x0, y1, grid_z[iy + 1][ix] }, .texcoord = { u0, 1.0f - v1 }, .normal = { 0, 0, 1 }, .color = decal->color };
            vertices[vcount++] = bl; vertices[vcount++] = br; vertices[vcount++] = trv;
            vertices[vcount++] = bl; vertices[vcount++] = trv; vertices[vcount++] = tl;
        }
    }
    R_RenderSplatVertices(vertices, vcount, decal->texture, R_DecalShader(decal));
}

void R_ConformGroundSurfaces(viewDef_t *viewdef) {
    uint32_t surface_indices[W3_GROUND_SURFACE_INDEX_CAPACITY];
    uint32_t surface_count = 0;
    bool overflow = false;

    if (!viewdef || (viewdef->rdflags & RDF_NOWORLDMODEL)) return;
    FOR_LOOP(i, viewdef->num_decals) viewdef->decals[i].supported = false;

    /* Build a per-call index, not a persistent cache: visibility, model and
     * animation state may all change between consecutive render frames. Clear
     * stale support flags in the same pass so views without surfaces exit in
     * one scan without leaving old RF_GROUND_SURFACE_SUPPORT bits behind. */
    FOR_LOOP(i, viewdef->num_entities) {
        W3_GROUND_VISIT();
        viewdef->entities[i].flags &= ~RF_GROUND_SURFACE_SUPPORT;
        if (!(viewdef->entities[i].flags & RF_GROUND_SURFACE)) continue;
        if (surface_count == W3_GROUND_SURFACE_INDEX_CAPACITY) {
            overflow = true;
            break;
        }
        surface_indices[surface_count++] = i;
    }
    if (!surface_count && !overflow) return;

    FOR_LOOP(i, viewdef->num_decals) {
        renderDecal_t *decal = &viewdef->decals[i];
        if (!decal->texture || decal->radius <= 0.0f) continue;
        decal->supported = R_W3DecalHitsSurface(viewdef, decal, surface_indices, surface_count, overflow);
    }

    FOR_LOOP(i, viewdef->num_entities) {
        renderEntity_t *ent = &viewdef->entities[i];
        float authored_support = 0.0f;
        bool found_surface = false;

        ent->flags &= ~RF_GROUND_SURFACE_SUPPORT;

        if (!(ent->flags & RF_GROUND_CONFORM) || (ent->flags & RF_HIDDEN) ||
            (ent->flags & RF_GROUND_SURFACE) || !ent->model) {
            continue;
        }

        /* Overflow deliberately falls back to the original exhaustive
         * iteration, including any surfaces beyond the bounded index. */
        vec2_t const at = R_W3GroundOrigin(ent);
        uint32_t const candidates = overflow ? viewdef->num_entities : surface_count;
        FOR_LOOP(j, candidates) {
            uint32_t const surface_index = overflow ? j : surface_indices[j];
            renderEntity_t const *surface = &viewdef->entities[surface_index];
            float hit_z;

            W3_GROUND_VISIT();
            if (!(surface->flags & RF_GROUND_SURFACE)) continue;
            if (!R_W3WalkableSurfaceHit(surface, at.x, at.y, &hit_z)) continue;
            if (!found_surface || hit_z > authored_support) {
                authored_support = hit_z;
                found_surface = true;
            }
        }

        if (found_surface) {
            /* Preserve the game-authored elevator altitude when its animated
             * walkable mesh traces below the requested logical deck level. */
            float support_z = authored_support + ent->ground_offset;
            if (ent->ground_snapshot_valid)
                support_z = MAX(support_z, ent->ground_snapshot_z);
            ent->origin.z = MAX(ent->origin.z, support_z);
            ent->flags |= RF_GROUND_SURFACE_SUPPORT;
        }
    }
}
#undef W3_GROUND_VISIT
#undef W3_GROUND_TRACE

vec2_t R_WorldOrigin(void) {
    return tr.world ? tr.world->center : (vec2_t){0};
}

vec2_t R_WorldSize(void) {
    return tr.world ? GetWar3MapSize(tr.world) : (vec2_t){ 0 };
}

model_t *R_LoadModel(cstring_t modelFilename) {
    void *buffer = NULL;
    int fileSize = ri.FS_ReadFile(modelFilename, &buffer);
    model_t *model = NULL;

    /* WC3 data files reference models with any extension (.MDL, .MDX, variant
     * digits, etc.).  Strip to the stem via the last dot, optionally remove a
     * trailing digit (WC3 convention: HeroArcher1.mdl → HeroArcher.mdx), then
     * retry with .mdx.  Using strrchr avoids the strcasestr case-sensitivity
     * issue and handles extensions of any length. */
    if (fileSize < 0) {
        PATHSTR tempFileName = { 0 };
        cstring_t dot = strrchr(modelFilename, '.');
        cstring_t stem_end = dot ? dot : modelFilename + strlen(modelFilename);
        size_t stemLen;

        if (stem_end > modelFilename && isdigit((unsigned char)*(stem_end - 1))) {
            stem_end--;
        }
        stemLen = (size_t)(stem_end - modelFilename);
        if (stemLen > sizeof(tempFileName) - 5) {
            stemLen = sizeof(tempFileName) - 5;
        }
        memcpy(tempFileName, modelFilename, stemLen);
        memcpy(tempFileName + stemLen, ".mdx", 5);
        fileSize = ri.FS_ReadFile(tempFileName, &buffer);
    }
    if (fileSize < 0 || !buffer) {
        return NULL;
    }
    if (*(uint32_t *)buffer == ID_MDLX) {
        mdxModel_t *mdx = R_LoadModelMDLX(buffer, fileSize);
        if (mdx) {
            model = ri.MemAlloc(sizeof(model_t));
            model->mdx = mdx;
            model->modeltype = ID_MDLX;
            R_LoadClassicEffects(mdx, modelFilename);
        }
    } else if (R_W3PathHasExtension(modelFilename, ".mdl")) {
        /* Same case-insensitive issue: use stem length, not strstr. */
        PATHSTR tempFileName = { 0 };
        size_t stemLen = strlen(modelFilename) - 4;

        if (stemLen > sizeof(tempFileName) - 5) {
            stemLen = sizeof(tempFileName) - 5;
        }
        memcpy(tempFileName, modelFilename, stemLen);
        memcpy(tempFileName + stemLen, ".mdx", 5);
        ri.FS_FreeFile(buffer);
        return R_LoadModel(tempFileName);
    } else {
        fprintf(stderr, "Unknown model format %.4s in file %s\n", (string_t)buffer, modelFilename);
    }
    ri.FS_FreeFile(buffer);
    return model;
}

void R_ReleaseModel(model_t *model) {
    if (!model) return;
    if (model->modeltype == ID_MDLX && model->mdx) {
        MDLX_Release(model->mdx);
        ri.MemFree(model->mdx);
    }
    ri.MemFree(model);
}

static cstring_t R_W3AnimLookupLabel(cstring_t id) {
    if (!id || !*id) return NULL;
    FOR_LOOP(i, anim_lookup_count)
        if (anim_lookup_rows[i].name && !strcmp(anim_lookup_rows[i].name, id))
            return anim_lookup_rows[i].sound_label;
    return NULL;
}

/* A row by its label, else by the SND key it is for. */
static wc3AnimSound_t const *R_W3AnimSound(cstring_t label) {
    if (!label || !*label) return NULL;
    FOR_LOOP(i, anim_sound_count)
        if (anim_sound_rows[i].name && !strcasecmp(anim_sound_rows[i].name, label))
            return anim_sound_rows + i;
    FOR_LOOP(i, anim_sound_count)
        if (anim_sound_rows[i].code && !strcmp(anim_sound_rows[i].code, label))
            return anim_sound_rows + i;
    return NULL;
}

static uint32_t R_W3PresentationPick(uint32_t entity, uint32_t key, uint32_t time, uint32_t count) {
    uint32_t x = entity * 0x9e3779b9u ^ key * 0x85ebca6bu ^ time;
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15;
    return count ? x % count : 0;
}

static bool R_W3SoundPath(wc3AnimSound_t const *row, uint32_t variant, string_t path, size_t path_size) {
    cstring_t chosen;
    cstring_t comma;
    uint32_t count = 1;
    if (!row || !row->files || !row->files[0] || !path || !path_size) return false;
    for (cstring_t p = row->files; (p = strchr(p, ',')) != NULL; p++) count++;
    if (variant >= count) return false;
    chosen = row->files;
    while (variant--) { chosen = strchr(chosen, ','); if (!chosen) return false; chosen++; }
    comma = strchr(chosen, ',');
    if (row->directory && row->directory[0]) {
        size_t n = strlen(row->directory);
        snprintf(path, path_size, "%s%s%.*s", row->directory,
                 row->directory[n - 1] == '\\' || row->directory[n - 1] == '/' ? "" : "\\",
                 comma ? (int)(comma - chosen) : (int)strlen(chosen), chosen);
    } else {
        snprintf(path, path_size, "%.*s", comma ? (int)(comma - chosen) : (int)strlen(chosen), chosen);
    }
    return true;
}

static uint32_t R_W3SoundVariantCount(wc3AnimSound_t const *row) {
    uint32_t count = 0;
    if (!row || !row->files || !row->files[0]) return 0;
    count = 1;
    for (cstring_t p = row->files; (p = strchr(p, ',')) != NULL; p++) count++;
    return count;
}

/* Map the fixed three-byte MDX event prefix through one table shared by all consumers. */
static wc3EventFamily_t const *R_W3EventFamily(mdxEvent_t const *event) {
    if (!event) return NULL;
    FOR_LOOP(i, sizeof(event_families) / sizeof(*event_families))
        if (!strncmp(event->node.name, event_families[i].prefix, 3))
            return event_families + i;
    return NULL;
}

/* Play a name of AnimLookups, from an SND key or from the Sound of a splat's row, at a place; without one it is a sound of
 * the interface. */
static void R_W3PlayAnimSound(wc3EventParams_t const *params, cstring_t id, uint32_t key, vec3_t const *origin) {
    cstring_t const label = R_W3AnimLookupLabel(id);
    wc3AnimSound_t const *row = R_W3AnimSound(label ? label : id);
    uint32_t count;
    char path[512];

    if (!row) {
        if (R_W3EventWarningShouldLog("missing-animation-sound", id))
            fprintf(stderr, "WC3 renderer: MDX %s event's sound '%s' has no AnimSounds row\n", params->family->prefix, id);
        return;
    }
    if (row->flags && strstr(row->flags, "CINEMATICSONLY") && !(tr.viewDef.rdflags & RDF_CINEMATIC)) return; /* a hero's steps */
    if (!(count = R_W3SoundVariantCount(row))) {
        if (R_W3EventWarningShouldLog("empty-animation-sound", id))
            fprintf(stderr, "WC3 renderer: MDX %s event's sound '%s' has no variants\n", params->family->prefix, id);
        return;
    }
    if (!R_W3SoundPath(row, R_W3PresentationPick(params->entity->number, key, tr.viewDef.time, count), path, sizeof(path))) {
        if (R_W3EventWarningShouldLog("invalid-animation-sound-path", id))
            fprintf(stderr, "WC3 renderer: MDX %s event's sound '%s' has an invalid AnimSounds path\n", params->family->prefix, id);
        return;
    }
    ri.PlaySoundAt(path, origin, MAX(0.0f, MIN(1.0f, row->volume / 127.0f)));
}

/* Resolve one crossed SND key through AnimLookups/AnimSounds and play it at the event-node world position. */
static void R_W3EmitSoundEvent(wc3EventParams_t const *params, uint32_t key) {
    char id[sizeof(params->event->node.name) + 1];
    mat4_t event_transform;

    if (!params || !params->entity || !params->model || !params->event || !params->transform ||
        !params->family ||
        !MDLX_EventObjectId(params->event, params->family->prefix, id, sizeof(id))) return;
    /* Glue panels and other UI sprites live in screen space, so their SND keys are interface sounds. */
    if (params->ui_sprite) R_W3PlayAnimSound(params, id, key, NULL);
    else if (MDLX_EventWorldTransform(params->model, params->event, params->entity, params->transform, &event_transform))
        R_W3PlayAnimSound(params, id, key, &MAKE(vec3_t, event_transform.v[12], event_transform.v[13], event_transform.v[14]));
}

/* Reuse an inactive SPN slot, or the oldest transient when the bounded pool is full. */
static wc3EventSpawn_t *R_W3AllocEventSpawn(void) {
    wc3EventSpawn_t *oldest = event_spawns;

    FOR_LOOP(i, WC3_EVENT_SPAWN_MAX) {
        if (!event_spawns[i].active) return event_spawns + i;
        if (event_spawns[i].serial < oldest->serial) oldest = event_spawns + i;
    }
    return oldest;
}

/* Advance one renderer-owned SPN child and preserve its independent nested-event clock. */
static bool R_W3RenderEventSpawn(wc3EventSpawn_t *spawn, uint32_t slot) {
    renderEntity_t child = { 0 };
    mdxSequence_t const *seq;
    uint32_t elapsed, span, frame;

    if (!spawn || !spawn->active || !spawn->model || !spawn->model->mdx ||
        !spawn->model->mdx->sequences || spawn->model->mdx->num_sequences < 1) {
        if (spawn) spawn->active = false;
        return false;
    }
    seq = spawn->model->mdx->sequences;
    span = seq->interval[1] - seq->interval[0];
    if (!span) { spawn->active = false; return false; }
    elapsed = tr.viewDef.time - spawn->start_time;
    if (elapsed >= span) { spawn->active = false; return false; }
    frame = seq->interval[0] + elapsed;

    child.model = spawn->model;
    child.number = MAX_GAME_ENTITIES + slot + 1;
    child.generation = spawn->serial;
    child.instance_id = spawn->source_instance_id;
    child.team = spawn->team;
    child.flags = spawn->flags | RF_NO_SHADOW | RF_NO_UBERSPLAT;
    child.scale = spawn->scale;
    child.frame = frame;
    child.oldframe = spawn->frame;
    child.tint = COLOR32_WHITE;
    if (tr.render_phase == RENDER_PHASE_SOLID) {
        uint32_t serial = spawn->serial;
        wc3EventState_t state = {
            .model = spawn->model, .frame = spawn->event_frame,
            .render_time = spawn->event_render_time, .generation = spawn->serial, .valid = spawn->event_valid,
        };
        R_W3DispatchModelEvents(&MAKE(wc3EventDispatchParams_t, .entity = &child,
            .model = spawn->model->mdx, .state = &state, .transform = &spawn->transform,
            .depth = spawn->depth, .entity_camera = spawn->entity_camera,
            .source_model = spawn->source_model, .source_instance_id = spawn->source_instance_id));
        /* A nested SPN may recycle this slot when the bounded transient pool is full.
         * Do not write the parent's event state into the replacement instance. */
        if (spawn->serial != serial) return true;
        spawn->event_frame = state.frame;
        spawn->event_render_time = state.render_time;
        spawn->event_valid = state.valid;
    }
    MDLX_RenderClassicEffects(&child, spawn->model->mdx, &spawn->transform);
    MDX_RenderModel(&child, spawn->model->mdx, &spawn->transform);
    R_W3RenderAttachmentModels(&child, &spawn->transform);
    spawn->frame = frame;
    return true;
}

/* Snapshot an SPN event transform into a bounded, entity-less child-model presentation. */
static void R_W3EmitSpawnEvent(wc3EventParams_t const *params) {
    char id[sizeof(params->event->node.name) + 1];
    wc3SpawnData_t *row;
    wc3EventSpawn_t *spawn;
    model_t *child_model;
    mdxSequence_t const *seq;
    uint32_t slot;

    if (!params || !params->entity || !params->model || !params->event || !params->transform ||
        !params->family ||
        !MDLX_EventObjectId(params->event, params->family->prefix, id, sizeof(id))) return;
    row = R_W3SpawnData(id);
    if (!row) {
        if (R_W3EventWarningShouldLog("missing-spawn-row", id))
            fprintf(stderr, "WC3 renderer: MDX SPN event '%s' has no SpawnData row\n", id);
        return;
    }
    child_model = R_W3SpawnModel(row);
    if (!child_model) {
        if (R_W3EventWarningShouldLog("unresolved-spawn-model", id))
            fprintf(stderr, "WC3 renderer: MDX SPN '%s' model '%s' did not resolve to MDLX\n",
                    id, row->model_path ? row->model_path : "(empty)");
        return;
    }
    if (!child_model->mdx->sequences || child_model->mdx->num_sequences < 1) {
        if (R_W3EventWarningShouldLog("spawn-model-no-sequence", id))
            fprintf(stderr, "WC3 renderer: MDX SPN '%s' model '%s' has no sequences\n", id, row->model_path);
        return;
    }
    spawn = R_W3AllocEventSpawn();
    slot = (uint32_t)(spawn - event_spawns);
    seq = child_model->mdx->sequences;
    *spawn = (wc3EventSpawn_t){
        .model = child_model, .team = params->entity->team,
        .source_model = params->source_model,
        .source_instance_id = params->source_instance_id,
        .entity_camera = params->entity_camera,
        .flags = params->entity->flags & (RF_NO_FOGOFWAR | RF_NO_LIGHTING | RF_PORTRAIT_LIGHTING),
        .start_time = tr.viewDef.time, .frame = seq->interval[0], .depth = params->depth,
        .serial = ++event_spawn_serial,
        .scale = params->entity->scale > 0.0f ? params->entity->scale : 1.0f,
        .active = true,
    };
    if (!MDLX_EventWorldTransform(params->model, params->event, params->entity,
                                  params->transform, &spawn->transform)) {
        spawn->active = false;
        if (R_W3EventWarningShouldLog("spawn-transform", id))
            fprintf(stderr, "WC3 renderer: failed to transform MDX SPN event '%s'\n", id);
        return;
    }
    /* Render the event on the crossing frame; the retained slot continues from
     * the same sequence on later frames after the parent entity is gone. */
    R_W3RenderEventSpawn(spawn, slot);
}

/* Reuse an inactive decal slot, or the oldest transient when the bounded pool is full. */
static wc3EventSplat_t *R_W3AllocEventSplat(void) {
    wc3EventSplat_t *oldest = event_splats;

    FOR_LOOP(i, WC3_EVENT_SPLAT_MAX) {
        if (!event_splats[i].active) return event_splats + i;
        if (event_splats[i].serial < oldest->serial) oldest = event_splats + i;
    }
    return oldest;
}

/* 1.29.2 keeps the low byte of the number: the alpha of 256 of UberSplatData HFS1, the first of Flame Strike's two marks,
 * hides it, 300 is as faint as 44 and 1 is 1 of 255 (#3111). */
static uint8_t R_W3SplatChannel(float value) {
    return isfinite(value) && fabsf(value) < INT_MAX ? (uint8_t)((int)value & 0xff) : 0;
}

static color32_t R_W3SplatColor(wc3SplatColorValue_t const *value) {
    return MAKE(color32_t, R_W3SplatChannel(value->r), R_W3SplatChannel(value->g),
                R_W3SplatChannel(value->b), R_W3SplatChannel(value->a));
}

static color32_t R_W3LerpSplatColor(color32_t a, color32_t b, float t) {
    t = MAX(0.0f, MIN(1.0f, t));
    return MAKE(color32_t,
                (uint8_t)LerpNumber(a.r, b.r, t),
                (uint8_t)LerpNumber(a.g, b.g, t),
                (uint8_t)LerpNumber(a.b, b.b, t),
                (uint8_t)LerpNumber(a.a, b.a, t));
}

/* Convert normalized phase progress into the authored inclusive atlas-frame range, including reverse ranges. */
static int R_W3SplatAtlasFrame(int start, int end, float progress) {
    int64_t lo = MIN(start, end), hi = MAX(start, end);
    int64_t count = hi - lo + 1;
    int64_t step;
    if (count <= 1) return start;
    progress = MAX(0.0f, MIN(1.0f, progress));
    step = MIN(count - 1, (int64_t)floor((double)progress * (double)count));
    return (int)(start <= end ? (int64_t)start + step : (int64_t)start - step);
}

/* The pictures of a phase run `repeat` times through it while its colour goes once: the water rows of blood go 60 times
 * through theirs in 30 seconds. With 0 times 1.29.2 shows the decay's last picture all along (#3152). */
static int R_W3SplatFrame(wc3SplatData_t const *row, bool decays, float progress) {
    int const repeat = decays ? row->decay_repeat : row->lifespan_repeat;
    float const at = progress * repeat;
    if (repeat <= 0) return row->uv_decay_end;
    progress = progress < 1 ? at - floorf(at) : 1;
    return decays ? R_W3SplatAtlasFrame(row->uv_decay_start, row->uv_decay_end, progress)
                  : R_W3SplatAtlasFrame(row->uv_lifespan_start, row->uv_lifespan_end, progress);
}

static bool R_W3SplatAtlasValid(wc3SplatData_t *row) {
    int64_t frame_count;

    if (!row || row->rows <= 0 || row->columns <= 0) goto invalid;
    frame_count = (int64_t)row->rows * row->columns;
    if (frame_count <= INT_MAX) return true;

invalid:
    if (row && !row->atlas_warned) {
        row->atlas_warned = true;
        fprintf(stderr, "WC3 renderer: SplatData '%s' has invalid atlas dimensions %d x %d\n",
                row->name ? row->name : "(unnamed)", row->rows, row->columns);
    }
    return false;
}

/* Map one clamped atlas frame to the UV rectangle consumed by the terrain splat renderer. */
static wc3SplatUV_t R_W3SplatAtlasUV(wc3SplatData_t const *row, int frame) {
    int rows = row->rows, columns = row->columns;
    int64_t total = (int64_t)rows * columns;
    int64_t index = MAX(0, MIN(total - 1, frame));
    int column = (int)(index % columns), atlas_row = (int)(index / columns);
    float inv_columns = 1.0f / (float)columns, inv_rows = 1.0f / (float)rows;
    return MAKE(wc3SplatUV_t,
        .mins = MAKE(vec2_t, column * inv_columns, atlas_row * inv_rows),
        .maxs = MAKE(vec2_t, (column + 1) * inv_columns, (atlas_row + 1) * inv_rows));
}

/* The upper side of a SplatData picture points the way its model faces, so footprints follow the walker. An effect that
 * hangs on a unit counts as facing east, whatever way the unit faces (#3111). */
static float R_W3SplatAngle(wc3EventParams_t const *params) {
    mat4_t const *m = params->transform;
    bool const worn = params->entity->attachment_entity && params->entity->attachment_name && *params->entity->attachment_name;
    return (worn ? 0 : atan2f(m->v[1], m->v[0])) - (float)M_PI / 2;
}

/* Fix (#3152): a stain always used its own row and lay on the ground. In 1.29.2 an event node below the surface of the
 * water leaves the row that Water names instead, on the surface: splashes for footprints, pools for blood. Water that
 * names no row leaves nothing. The art a script makes at a point stands on the surface, so its stains stay dry. */
static wc3SplatData_t *R_W3SplatInWater(wc3SplatData_t *row, vec3_t *at) {
    float surface;
    if (!R_W3WaterAtPoint(&MAKE(vec2_t, at->x, at->y), &surface) || at->z >= surface) return row;
    wc3SplatData_t *wet = row->water ? R_W3SplatData(row->water) : NULL;
    if (!wet && R_W3EventWarningShouldLog("missing-splat-water-row", row->name))
        fprintf(stderr, "WC3 renderer: SplatData '%s' names the missing row '%s' as its Water\n", row->name,
                row->water ? row->water : "");
    at->z = surface;
    return wet;
}

/* Snapshot an SPL/FPT event into a level, renderer-owned SplatData transient at its node's height, and play its row's Sound. */
static void R_W3EmitSplatEvent(wc3EventParams_t const *params, uint32_t key) {
    char id[sizeof(params->event->node.name) + 1];
    wc3SplatData_t *row;
    wc3EventSplat_t *splat;
    mat4_t event_transform;

    if (!params || !params->entity || !params->model || !params->event || !params->transform ||
        !params->family ||
        !MDLX_EventObjectId(params->event, params->family->prefix, id, sizeof(id))) return;
    row = R_W3SplatData(id);
    if (!row) {
        if (R_W3EventWarningShouldLog("missing-splat-row", id))
            fprintf(stderr, "WC3 renderer: MDX %s event '%s' has no SplatData row\n",
                    params->family->prefix, id);
        return;
    }
    if (!MDLX_EventWorldTransform(params->model, params->event, params->entity,
                                  params->transform, &event_transform)) {
        if (R_W3EventWarningShouldLog("splat-transform", id))
            fprintf(stderr, "WC3 renderer: failed to transform MDX %s event '%s'\n",
                    params->family->prefix, id);
        return;
    }
    vec3_t at = { event_transform.v[12], event_transform.v[13], event_transform.v[14] };
    if (!(row = R_W3SplatInWater(row, &at))) return;
    if (R_W3SplatHasSound(row->sound)) R_W3PlayAnimSound(params, row->sound, key, &at);
    if (!R_W3SplatAtlasValid(row)) return;
    if (row->scale <= 0.0f) {
        if (R_W3EventWarningShouldLog("invalid-splat-scale", row->name))
            fprintf(stderr, "WC3 renderer: SplatData '%s' has invalid scale %.3f\n", row->name, row->scale);
        return;
    }
    R_W3WarnUnsupportedSplatFields(row);
    if (!R_W3SplatTexture(row) && !R_W3SplatHasArt(row->dir, row->file)) return;
    splat = R_W3AllocEventSplat();
    *splat = (wc3EventSplat_t){
        .kind = WC3_EVENT_SPLAT_SPLAT,
        .splat_row = row,
        .origin = MAKE(vec2_t, at.x, at.y),
        .z = at.z + WC3_SPLAT_LIFT,
        .angle = R_W3SplatAngle(params),
        .start_time = tr.viewDef.time,
        .serial = ++event_splat_serial,
        .active = true,
        .raised = at.z > R_W3TerrainHeightAtPoint(at.x, at.y) + WC3_SPLAT_RAISED,
    };
    if (!splat->raised) R_W3RenderEventSplat(splat); /* its pass is over; the one of the raised ones comes */
}

/* Snapshot a UBR event into a renderer-owned UberSplatData lifetime transient. */
static void R_W3EmitUberSplatEvent(wc3EventParams_t const *params) {
    char id[sizeof(params->event->node.name) + 1];
    wc3UberSplatData_t *row;
    wc3EventSplat_t *splat;
    mat4_t event_transform;

    if (!params || !params->entity || !params->model || !params->event || !params->transform ||
        !params->family ||
        !MDLX_EventObjectId(params->event, params->family->prefix, id, sizeof(id))) return;
    row = R_W3UberSplatData(id);
    if (!row) {
        if (R_W3EventWarningShouldLog("missing-uber-splat-row", id))
            fprintf(stderr, "WC3 renderer: MDX UBR event '%s' has no UberSplatData row\n", id);
        return;
    }
    if (row->scale <= 0.0f) {
        if (R_W3EventWarningShouldLog("invalid-uber-splat-scale", id))
            fprintf(stderr, "WC3 renderer: UberSplatData '%s' has invalid scale %.3f\n", id, row->scale);
        return;
    }
    if (!R_W3UberSplatTexture(row) && !R_W3SplatHasArt(row->dir, row->file)) return;
    if (!MDLX_EventWorldTransform(params->model, params->event, params->entity,
                                  params->transform, &event_transform)) {
        if (R_W3EventWarningShouldLog("uber-splat-transform", id))
            fprintf(stderr, "WC3 renderer: failed to transform MDX UBR event '%s'\n", id);
        return;
    }
    splat = R_W3AllocEventSplat();
    *splat = (wc3EventSplat_t){
        .kind = WC3_EVENT_SPLAT_UBER,
        .uber_row = row,
        .origin = MAKE(vec2_t, event_transform.v[12], event_transform.v[13]),
        .start_time = tr.viewDef.time,
        .serial = ++event_splat_serial,
        .active = true,
    };
    R_W3RenderEventSplat(splat);
}

/* Render one retained SPL/FPT/UBR transient from its authored timing and captured position. One without a Lifespan or a
 * Decay, and an ubersplat without any time, stays in 1.29.2; here until the pool needs its slot (#3152). */
static bool R_W3RenderEventSplat(wc3EventSplat_t *splat) {
    uint32_t elapsed;

    if (!splat || !splat->active) return false;
    elapsed = tr.viewDef.time - splat->start_time;

    if (splat->kind == WC3_EVENT_SPLAT_SPLAT) {
        wc3SplatData_t *row = splat->splat_row;
        texture_t const *texture;
        float life_ms, decay_ms, total_ms, phase_progress;
        color32_t start_color, middle_color, end_color, color;
        int frame;
        wc3SplatUV_t uv;
        vec2_t mins, maxs;

        if (!row) { splat->active = false; return false; }
        life_ms = MAX(0.0f, row->lifespan) * 1000.0f;
        decay_ms = MAX(0.0f, row->decay_time) * 1000.0f;
        total_ms = life_ms + decay_ms;
        if (life_ms > 0.0f && decay_ms > 0.0f && (float)elapsed >= total_ms) { splat->active = false; return false; }
        if (!(texture = R_W3SplatTexture(row))) return false; /* it is still being read */

        start_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->start_r, .g = row->start_g,
            .b = row->start_b, .a = row->start_a));
        middle_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->middle_r, .g = row->middle_g,
            .b = row->middle_b, .a = row->middle_a));
        end_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->end_r, .g = row->end_g,
            .b = row->end_b, .a = row->end_a));
        if (life_ms > 0.0f && (float)elapsed < life_ms) {
            phase_progress = (float)elapsed / life_ms;
            color = R_W3LerpSplatColor(start_color, middle_color, phase_progress);
            frame = R_W3SplatFrame(row, false, phase_progress);
        } else {
            phase_progress = life_ms > 0.0f && decay_ms > 0.0f ? ((float)elapsed - life_ms) / decay_ms : 0.0f;
            color = R_W3LerpSplatColor(middle_color, end_color, phase_progress);
            frame = R_W3SplatFrame(row, true, phase_progress);
        }
        uv = R_W3SplatAtlasUV(row, frame);
        mins = MAKE(vec2_t, splat->origin.x - row->scale, splat->origin.y - row->scale);
        maxs = MAKE(vec2_t, splat->origin.x + row->scale, splat->origin.y + row->scale);
        rectSplatParams_t params = { .mins = &mins, .maxs = &maxs, .uv_mins = &uv.mins,
            .uv_maxs = &uv.maxs, .texture = texture, .shader = R_SPLAT_SHADER(&tr.shader_default), .color = color,
            .additive = R_W3SplatAdditive(row), .level = true, .z = splat->z, .angle = splat->angle };
        if (event_splat_batch_active) R_AddRectSplatUV(&params);
        else R_RenderRectSplatUV(&params);
        return true;
    } else {
        wc3UberSplatData_t *row = splat->uber_row;
        texture_t const *texture;
        float birth_ms, pause_ms, decay_ms, total_ms;
        color32_t start_color, middle_color, end_color, color;

        if (!row) { splat->active = false; return false; }
        birth_ms = MAX(0.0f, row->birth_time) * 1000.0f;
        pause_ms = MAX(0.0f, row->pause_time) * 1000.0f;
        decay_ms = MAX(0.0f, row->decay_time) * 1000.0f;
        total_ms = birth_ms + pause_ms + decay_ms;
        if (total_ms > 0.0f && (float)elapsed >= total_ms) { splat->active = false; return false; }
        if (!(texture = R_W3UberSplatTexture(row))) return false;
        start_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->start_r, .g = row->start_g,
            .b = row->start_b, .a = row->start_a));
        middle_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->middle_r, .g = row->middle_g,
            .b = row->middle_b, .a = row->middle_a));
        end_color = R_W3SplatColor(&MAKE(wc3SplatColorValue_t, .r = row->end_r, .g = row->end_g,
            .b = row->end_b, .a = row->end_a));
        if (birth_ms > 0.0f && (float)elapsed < birth_ms)
            color = R_W3LerpSplatColor(start_color, middle_color, (float)elapsed / birth_ms);
        else if ((float)elapsed < birth_ms + pause_ms || decay_ms <= 0.0f)
            color = middle_color;
        else
            color = R_W3LerpSplatColor(middle_color, end_color, ((float)elapsed - birth_ms - pause_ms) / decay_ms);
        if (event_splat_batch_active) {
            vec2_t mins = { splat->origin.x - row->scale, splat->origin.y - row->scale };
            vec2_t maxs = { splat->origin.x + row->scale, splat->origin.y + row->scale };
            R_AddRectSplat(&mins, &maxs, texture, color);
        } else {
            R_RenderSplat(&splat->origin, row->scale, texture, R_SPLAT_SHADER(&tr.shader_default), color);
        }
        return true;
    }
}

/* Stains on the ground lie under the shadows, so they come before the models. One on a bridge comes after them, because
 * the bridge would cover it, and before the water. */
static void R_W3DrawEventSplats(bool raised) {
    if (tr.render_phase != (raised ? RENDER_PHASE_ALPHA : RENDER_PHASE_SOLID)) return;
    if (tr.viewDef.rdflags & RDF_NOWORLDMODEL) return;
    /* This pass contains only splats: preserve slot order but merge adjacent
     * matching textures. Event emissions outside this pass stay immediate. */
    R_BeginSplatBatch(R_SPLAT_SHADER(&tr.shader_default));
    event_splat_batch_active = true;
    FOR_LOOP(i, WC3_EVENT_SPLAT_MAX) if (event_splats[i].raised == raised) R_W3RenderEventSplat(event_splats + i);
    event_splat_batch_active = false;
    R_EndSplatBatch();
}

static void R_W3DrawEventSpawns(bool entity_camera, model_t const *source_model, uintptr_t source_instance_id) {
    if (tr.render_phase != RENDER_PHASE_SOLID && tr.render_phase != RENDER_PHASE_ALPHA) return;
    if (!entity_camera) MDLX_DrawModelParticles(); /* PREM model particles live in the world, as SPN children */
    FOR_LOOP(i, WC3_EVENT_SPAWN_MAX) {
        wc3EventSpawn_t *spawn = event_spawns + i;
        if (!spawn->active || spawn->entity_camera != entity_camera) continue;
        if (entity_camera && spawn->source_model != source_model) continue;
        if (entity_camera && spawn->source_instance_id != source_instance_id) continue;
        R_W3RenderEventSpawn(spawn, i);
    }
}

/* Dispatch event-key crossings for normal entities and renderer-owned child model instances. */
static void R_W3DispatchModelEvents(wc3EventDispatchParams_t const *params) {
    if (!params || !params->entity || !params->model || !params->state ||
        !params->model->events) return;
    if (!params->state->valid || params->state->model != params->entity->model ||
        params->state->generation != params->entity->generation) {
        *params->state = (wc3EventState_t){ .model = params->entity->model, .frame = params->entity->frame,
            .render_time = tr.viewDef.time, .generation = params->entity->generation, .valid = true };
        /* A glue panel appears on the first frame of its Birth/Morph sequence, where its slide sound is keyed.
         * Treat the first sighting as entering the sequence (no previous sequence) instead of skipping it. */
        if (!params->ui_sprite) return;
        params->state->frame = UINT32_MAX;
    }
    if (params->state->frame == params->entity->frame &&
        (params->state->render_time == tr.viewDef.time ||
         (params->model->flags_baked && !params->model->has_global_events))) {
        params->state->render_time = tr.viewDef.time;
        return;
    }

    mat4_t resolved_transform;
    bool have_transform = params->transform != NULL;
    if (have_transform) resolved_transform = *params->transform;

    mdxEventSpan_t const span = MDLX_EventSpan(params->model,
        (uint32_t[2]){ params->state->frame, params->entity->frame },
        (uint32_t[2]){ params->state->render_time, tr.viewDef.time });
    FOR_EACH_LIST(mdxEvent_t, event, params->model->events) {
        wc3EventFamily_t const *family = R_W3EventFamily(event);
        wc3EventParams_t event_params;

        if (!event->num_keys) continue;
        if (!family) {
            char prefix[4] = { event->node.name[0], event->node.name[1], event->node.name[2], '\0' };
            if (R_W3EventWarningShouldLog("unsupported-event-family", prefix))
                fprintf(stderr, "WC3 renderer: unsupported MDX event family '%s' in '%s'\n",
                        prefix, event->node.name);
            continue;
        }
        /* UI sprites have no world to spawn into or splat onto; only their sounds are presentation. */
        if (params->ui_sprite && family->kind != WC3_EVENT_SOUND) continue;
        FOR_LOOP(i, event->num_keys) {
            uint32_t key = event->keys[i];
            if (!MDLX_EventKeyCrossedSpan(&span, event, key)) continue;
            if (!have_transform) {
                R_W3GetViewEntityMatrix(params->entity, &resolved_transform);
                have_transform = true;
            }
            event_params = MAKE(wc3EventParams_t, .entity = params->entity, .model = params->model,
                .event = event, .transform = &resolved_transform, .family = family, .depth = params->depth,
                .entity_camera = params->entity_camera, .ui_sprite = params->ui_sprite,
                .source_model = params->source_model, .source_instance_id = params->source_instance_id);
            switch (family->kind) {
            case WC3_EVENT_SOUND:
                R_W3EmitSoundEvent(&event_params, key);
                break;
            case WC3_EVENT_UBER_SPLAT:
            case WC3_EVENT_SPLAT:
            case WC3_EVENT_FOOTPRINT:
                if (params->entity_camera) {
                    if (R_W3EventWarningShouldLog("camera-splat-event", event->node.name))
                        fprintf(stderr, "WC3 renderer: entity-camera event '%s' cannot emit a world terrain splat\n",
                                event->node.name);
                } else if (family->kind == WC3_EVENT_UBER_SPLAT) {
                    R_W3EmitUberSplatEvent(&event_params);
                } else {
                    R_W3EmitSplatEvent(&event_params, key);
                }
                break;
            case WC3_EVENT_SPAWN:
                if (params->depth < WC3_EVENT_MAX_DEPTH) {
                    event_params.depth = params->depth + 1;
                    R_W3EmitSpawnEvent(&event_params);
                } else {
                    if (R_W3EventWarningShouldLog("spawn-depth-limit", event->node.name))
                        fprintf(stderr, "WC3 renderer: MDX SPN nesting exceeded %u presentation levels at event '%s'\n",
                                WC3_EVENT_MAX_DEPTH, event->node.name);
                }
                break;
            default:
                break;
            }
        }
    }
    params->state->frame = params->entity->frame;
    params->state->render_time = tr.viewDef.time;
}

static void R_W3UpdateModelEvents(renderEntity_t const *entity) {
    mdxModel_t const *model;

    /* Presentation events belong to the color pass, not the shadow-map pass. */
    if (tr.render_phase == RENDER_PHASE_LIGHTS) return;
    bool entity_camera = (tr.viewDef.rdflags & RDF_USE_ENTITY_CAMERA) != 0;
    bool ui_sprite = (tr.viewDef.rdflags & RDF_UI_SPRITE) != 0;
    /* Sprites share entity number 0, so like entity-camera views they need per-instance event state. */
    bool instanced = entity_camera || ui_sprite;

    if (!entity) return;
    /* Look the instance state up first: that lookup is what invalidates it when the model changes. */
    wc3EventState_t *state = instanced ? R_W3CameraEventState(entity) : NULL;
    if (instanced && !state) return;
    if ((entity->flags & RF_HIDDEN) || !entity->model || entity->model->modeltype != ID_MDLX ||
        !entity->model->mdx || (!instanced && entity->number >= MAX_GAME_ENTITIES)) return;
    model = entity->model->mdx;
    if (!model->events) return;
    if (!instanced) {
        state = event_state + entity->number;
        /* Fast path for steady world entities: when no global-sequence event exists and the
         * frame did not advance, no event key can cross. */
        if (state->valid && state->model == entity->model && state->generation == entity->generation &&
            state->frame == entity->frame && model->flags_baked && !model->has_global_events) {
            state->render_time = tr.viewDef.time;
            return;
        }
    }
    /* Defer R_W3GetViewEntityMatrix until an event key actually crosses: most frames cross none. */
    R_W3DispatchModelEvents(&MAKE(wc3EventDispatchParams_t, .entity = entity, .model = model,
        .state = state, .transform = NULL, .depth = 0, .entity_camera = entity_camera,
        .ui_sprite = ui_sprite,
        .source_model = entity_camera ? entity->model : NULL,
        .source_instance_id = entity_camera ? entity->instance_id : 0));
}

void R_UpdateEntityPresentation(renderEntity_t const *entity) {
    R_W3UpdateModelEvents(entity);
}

/* Keep this in the WC3 renderer: the shared client transports only a
 * traced local input area. The simulation's hit/target checks are untouched. */
static bool R_W3InCursorArea(renderEntity_t const *entity) {
    float footprint;
    if (!entity || !entity->number || !entity->model ||
        (entity->flags & (RF_HIDDEN | RF_GROUND_SURFACE)) ||
        (tr.viewDef.rdflags & RDF_NOWORLDMODEL) ||
        !isfinite(entity->radius) || entity->radius <= 0.0f ||
        tr.viewDef.cursor_area_radius <= 0.0f) return false;
    /* Unit and destructable snapshots carry their authored selection radius.
     * It remains positive for pathing-texture trees whose gameplay collision
     * is zero. No spell targets-allowed or invulnerability test belongs here. */
    footprint = MAX(entity->radius, 0.0f) * MAX(entity->scale, 0.0f);
    vec2_t const at = R_W3GroundOrigin(entity);
    return WC3_AreaPreviewIntersects(&tr.viewDef.cursor_area_origin, tr.viewDef.cursor_area_radius, &at, footprint);
}

void R_RenderModel(renderEntity_t const *entity) {
    mat4_t transform;
    renderEntity_t colored;

    if (!entity || !entity->model || entity->model->modeltype != ID_MDLX) {
        return;
    }
    /* The alpha pass uses the exact solid model matrix and pose when the
     * scene entity and view are unchanged. Terrain-fitted special models are
     * re-resolved normally since map-owned meshes can be replaced. */
    mdxModel_t const *model = NULL;
    if (tr.render_phase != RENDER_PHASE_ALPHA ||
        !MDLX_ViewPoseCachedDraw(entity, &model, &transform)) {
        R_W3GetViewEntityMatrix(entity, &transform);
        model = R_W3SpecialModel(entity, &transform);
    }
    /* Colour only the current draw, including its MDX geosets and attached
     * children. Never write to the retained snapshot or JASS vertex colour. */
    if (R_W3InCursorArea(entity)) {
        colored = *entity;
        colored.tint = WC3_AreaPreviewGreen(
            (entity->tint_valid || entity->tint.a) ? entity->tint : COLOR32_WHITE);
        colored.tint_valid = true;
        entity = &colored;
    }
    MDLX_RenderClassicEffects(entity, model, &transform); /* before its model: whose pose is bound is asked after */
    uint64_t const pose_before = MDLX_BoundBonePoseGeneration();
    MDX_RenderModel(entity, model, &transform);
    uint64_t const pose_after = MDLX_BoundBonePoseGeneration();
    R_W3RenderAttachmentModels(entity, &transform);

    if ((entity->effect_flags & EFX_MODEL) && (entity->effect_flags & EFX_ATTACH_SLOTS) &&
        entity->effect_model && tr.render_phase != RENDER_PHASE_LIGHTS) {
        mdxAttachmentPosition_t attachments[16];
        uint32_t attachment_count;
        uint32_t slot_mask;
        model_t const *fire_model = entity->effect_model;

        if (!fire_model || fire_model->modeltype != ID_MDLX || !fire_model->mdx) {
            return;
        }

        slot_mask = (entity->effect_flags & EFX_SLOT_MASK) >> EFX_SLOT_SHIFT;

        /* If the normal attachment pass drew a child its bind generation no
         * longer matches, and the collector safely rebuilds the parent pose.
         * Without a child, reuse the parent bind for building-fire sprites. */
        attachment_count = MDLX_CollectAttachmentPositionsWithPose(entity->model->mdx, &transform,
                                                            entity->frame, entity->oldframe,
                                                            "Sprite ", attachments,
                                                            sizeof(attachments) / sizeof(*attachments),
                                                            pose_after != pose_before ? pose_after : 0);
        FOR_LOOP(i, attachment_count) {
            static cstring_t const names[5] = {
                "Sprite First", "Sprite Second", "Sprite Third", "Sprite Fourth", "Sprite Fifth",
            };
            int slot = -1;
            renderEntity_t fire = { 0 };

            FOR_LOOP(j, 5) {
                if (!strncasecmp(attachments[i].name, names[j], strlen(names[j]))) {
                    slot = (int)j;
                    break;
                }
            }
            if (slot < 0 || !(slot_mask & (1u << slot))) {
                continue;
            }

            fire.origin = attachments[i].origin;
            fire.model = fire_model;
            fire.number = entity->number;
            fire.generation = entity->generation;
            fire.instance_id = ((uintptr_t)(slot + 1) << 20) ^ entity->instance_id;
            fire.team = entity->team;
            fire.scale = entity->scale;
            fire.angle = entity->angle;
            fire.tint = COLOR32_WHITE;
            fire.flags = RF_NO_SHADOW | RF_NO_UBERSPLAT;
            MDLX_SetEntityAnimationFrame(fire_model, "Stand", &fire);
            R_RenderModel(&fire);
        }
    }
}

bool R_TraceModel(renderEntity_t const *entity, line3_t const *line, traceHit_t *hit) {
    vec3_t intersection;
    traceHitTier_t tier = R_TRACE_HIT_NONE;

    if (!entity || !entity->model || entity->model->modeltype != ID_MDLX) {
        return false;
    }
    if (!MDLX_TraceModel(entity, line, &intersection, &tier)) {
        return false;
    }
    if (hit) {
        hit->distance = Vector3_distance(&line->a, &intersection);
        hit->tier = tier;
    }
    return true;
}

/* Share the drawn MDX bounds with the outer culler, including terrain-fitted
 * doodads whose roof extends beyond the registered model's authored Z range. */
bool R_GetEntityBoundsAndMatrix(renderEntity_t const *entity, box3_t *bounds, mat4_t *matrix) {
    if (!entity || !bounds || !matrix || !entity->model ||
        entity->model->modeltype != ID_MDLX || !entity->model->mdx)
        return false;
    R_W3GetViewEntityMatrix(entity, matrix);
    *bounds = R_W3SpecialModel(entity, matrix)->bounds.box;
    return true;
}

bool R_GetEntityBounds(renderEntity_t const *entity, box3_t *bounds) {
    mat4_t matrix;
    return R_GetEntityBoundsAndMatrix(entity, bounds, &matrix);
}

mat4_t const *R_EntityPose(renderEntity_t const *entity, modelPose_t *pose) {
    uint32_t const tilt = R_W3EffectTilt(entity);
    if (tilt) {
        vec3_t const angles = W3_EffectDegrees(tilt, entity->angle);
        pose->angles.yaw = 0;
        Matrix4_identity(&pose->basis);
        Matrix4_rotate(&pose->basis, &angles, ROTATE_ZYX);
        return &pose->basis;
    }
    return &wc3_model_basis;
}

bool R_RenderShadow(renderEntity_t const *entity, vec2_t const *origin, rect_t const *footprint) {
    texture_t const *texture = entity->shadow;
    (void)origin;
    if (!texture || !tr.world || R_ShadeTakes(entity)) return true;
    vec2_t uv0 = {-0.5f / texture->width, -0.5f / texture->height};
    vec2_t uv1 = {1 - uv0.x, 1 - uv0.y};
    /* Sample the original rectangle unchanged and add only the half-texel
     * receiver outside it. The old 0..1 crop cut opaque tower-border texels. */
    vec2_t mins = {footprint->x + footprint->w * uv0.x, footprint->y + footprint->h * uv0.y};
    vec2_t maxs = {footprint->x + footprint->w * uv1.x, footprint->y + footprint->h * uv1.y};
    box3_t bounds = { .min = {mins.x, mins.y, entity->origin.z - 32},
        .max = {maxs.x, maxs.y, entity->origin.z + 32} };
    if (!(tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) && !Frustum_ContainsAABox(&tr.viewDef.frustum, &bounds)) return true;
    rectSplatParams_t const shadow = { .mins = &mins, .maxs = &maxs, .uv_mins = &uv0, .uv_maxs = &uv1,
        .texture = texture, .shader = R_W3ShadowShader(texture), .color = R_ShadowColor(entity) };
    R_AddRectSplatUV(&shadow);
    /* TODO: UnitUI shadowOnWater 0 keeps a custom unit's shadow off the surface; every stock unit has 1 and the
     * snapshot does not carry it. */
    R_LaySplatOnWater(&shadow);
    return true;
}

float R_SelectionRadius(renderEntity_t const *entity) {
    return entity->radius;
}

float R_EntityHeight(renderEntity_t const *entity) {
    mdxModel_t const *mdx;
    mdxSequence_t const *seq;
    if (!entity || !entity->model || entity->model->modeltype != ID_MDLX || !entity->model->mdx) return 0.0f;
    mdx = entity->model->mdx;
    /* Retail reads the authored per-sequence bounds, not a transform of the whole model;
     * a single static extent spans every animation and misplaces mines/heroes' overhead UI. */
    seq = R_FindSequenceAtTime(mdx, entity->frame);
    return (seq ? seq->bounds.box.max.z : mdx->info.bounds.box.max.z) * entity->scale;
}

/* The point that the label and the bars under the cursor hang on. 1.29.2 takes it a little above a unit's model, but at
 * one height over every item (a chest, a rune and a tome alike) and at one over every breakable object, whatever its
 * model or scale (docs/games/warcraft-3/hover-label.md#height-and-size). Of the two only the breakable object has a
 * life bar. All in world units above the thing's origin. */
#define UNIT_LABEL_CLEARANCE 16.0f // added to the top of the model
#define ITEM_LABEL_HEIGHT 100.0f
#define BREAKABLE_LABEL_HEIGHT 200.0f
bool R_EntityOverheadPosition(renderEntity_t const *entity, vec3_t *out) {
    if (!entity || !out) return false;
    *out = entity->origin;
    if (!entity->pointed) out->z += R_EntityHeight(entity); /* a caller that wants the model, such as the editor */
    else if (entity->flags & RF_UNIT) out->z += R_EntityHeight(entity) + UNIT_LABEL_CLEARANCE;
    else out->z += entity->hover_bar ? BREAKABLE_LABEL_HEIGHT : ITEM_LABEL_HEIGHT;
    return true;
}

/* 1.29.2 hangs a flyer's ring at unitUI.slk's selZ above the surface the flyer itself stands over, brings it down with a
 * flyer lowered below its own height (moveHeight) and leaves it behind when a script lifts the flyer higher (#3118).
 * TODO: the snapshot carries neither number. 57 of the 58 flyers with a ring have selZ 230 (nws1 170), and 36 of them
 * moveHeight 240, so a lowered Flying Machine (280) keeps its ring 40 too high. */
#define FLYER_RING_HEIGHT 230.0f // world units; selZ
#define FLYER_RING_GAP 10.0f // world units; a Gryphon Rider's moveHeight less its selZ
float R_EntityRingLift(renderEntity_t const *entity) {
    if (!(entity->flags & RF_RING_ALOFT)) return 0.0f;
    return MAX(0.0f, MIN(FLYER_RING_HEIGHT, entity->ground_offset - FLYER_RING_GAP));
}

bool R_EntityAttachmentPosition(renderEntity_t const *entity, cstring_t prefix, vec3_t *out) {
    mat4_t transform;
    mdxAttachmentPosition_t attachment;

    if (!entity || !entity->model || entity->model->modeltype != ID_MDLX ||
        !entity->model->mdx || !prefix || !prefix[0] || !out) {
        return false;
    }
    R_W3GetViewEntityMatrix(entity, &transform);
    if (!MDLX_CollectAttachmentPositions(entity->model->mdx, &transform,
                                         entity->frame, entity->oldframe,
                                         prefix, &attachment, 1)) {
        return false;
    }
    *out = attachment.origin;
    return true;
}

static void R_W3TextureCacheAdd(cstring_t path) {
    if (!path || !*path || model_texture_cache.count >= 256) {
        return;
    }
    FOR_LOOP(i, model_texture_cache.count) {
        if (!strcmp(model_texture_cache.paths[i], path)) {
            return;
        }
    }
    strncpy(model_texture_cache.paths[model_texture_cache.count], path, sizeof(model_texture_cache.paths[0]) - 1);
    model_texture_cache.paths[model_texture_cache.count][sizeof(model_texture_cache.paths[0]) - 1] = 0;
    model_texture_cache.count++;
}

static void R_W3BuildModelTextureCache(model_t *model) {
    if (model_texture_cache.model == model) {
        return;
    }
    model_texture_cache.model = model;
    model_texture_cache.count = 0;
    if (!model || model->modeltype != ID_MDLX || !model->mdx || !model->mdx->textures) {
        return;
    }
    FOR_LOOP(i, model->mdx->num_textures) {
        R_W3TextureCacheAdd(model->mdx->textures[i].path);
    }
}

bool R_GetModelInfo(model_t *model, modelInfo_t *info) {
    bool found = false;
    float min_u = 1.0f, min_v = 1.0f, max_u = 0.0f, max_v = 0.0f;

    if (!model || !info || model->modeltype != ID_MDLX || !model->mdx) {
        return false;
    }
    memset(info, 0, sizeof(*info));
    info->sequenceCount = (uint32_t)MAX(0, model->mdx->num_sequences);
    FOR_EACH_LIST(mdxCamera_t, camera, model->mdx->cameras) info->cameraCount++;

    R_W3BuildModelTextureCache(model);
    if (model_texture_cache.model == model) {
        info->textureCount = MIN(model_texture_cache.count, MODELINFO_MAX_TEXTURES);
        FOR_LOOP(i, info->textureCount) {
            info->texturePaths[i] = model_texture_cache.paths[i];
        }
    }

    FOR_EACH_LIST(mdxGeoset_t, geoset, model->mdx->geosets) {
        if (!geoset->texcoord || geoset->num_texcoord <= 0) {
            continue;
        }
        FOR_LOOP(i, geoset->num_texcoord) {
            float u = geoset->texcoord[i].x;
            float v = geoset->texcoord[i].y;

            if (!found) {
                min_u = max_u = u;
                min_v = max_v = v;
                found = true;
            } else {
                if (u < min_u) min_u = u;
                if (u > max_u) max_u = u;
                if (v < min_v) min_v = v;
                if (v > max_v) max_v = v;
            }
        }
    }
    if (found) {
        info->textureUVRect.x = min_u;
        info->textureUVRect.y = min_v;
        info->textureUVRect.w = max_u - min_u;
        info->textureUVRect.h = max_v - min_v;
        info->hasTextureUVRect = true;
    }
    return true;
}

bool R_ExtractEntityCamera(renderEntity_t const *entity, float aspect, viewDef_t *viewdef) {
    if (!entity || !entity->model || !entity->model->mdx || !viewdef) {
        return false;
    }
    mdxCameraView_t const view = {
        .model = entity->model->mdx,
        .frame = entity->frame,
        .camera_index = entity->camera_index,
        .aspect = aspect,
        .output = &viewdef->viewProjectionMatrix,
        .light = &viewdef->lightMatrix,
        .portrait = (viewdef->rdflags & RDF_PORTRAIT) && ri.CvarString && atoi(ri.CvarString("fs_graphics", "0")),
    };
    bool ok = MDLX_ExtractCamera(&view);
    Matrix4_identity(&viewdef->textureMatrix);
    return ok;
}

bool R_SetEntityAnimFrame(model_t const *model, cstring_t anim, renderEntity_t *entity) {
    return MDLX_SetEntityAnimationFrame(model, anim, entity);
}

bool R_GetModelAnimationDuration(model_t const *model, cstring_t anim, uint32_t *duration) {
    mdxSequence_t const *seq;

    if (!model || model->modeltype != ID_MDLX || !model->mdx || !anim || !*anim || !duration)
        return false;
    if (anim[0] == '#') {
        char *end;
        unsigned long index = strtoul(anim + 1, &end, 10);
        if (end == anim + 1 || *end || index >= (unsigned long)model->mdx->num_sequences) return false;
        seq = model->mdx->sequences + index;
    } else {
        seq = MDLX_FindSequenceByName(model->mdx, anim);
    }
    if (!seq || seq->interval[1] < seq->interval[0]) return false;
    *duration = seq->interval[1] - seq->interval[0];
    return true;
}

void R_DrawSprite(drawSprite_t const *sprite) {
    MDLX_DrawSpriteInstance(sprite, sprite->tint); /* zero alpha draws untinted */
}

/* A ping plays its birth once from its start, then loops its stand from the birth's end, then plays its death once
 * from its end (wc3_minimap_ping_anims, as 1.29.2 plays Minimap-Ping.mdl, #749). Answers whether anything of the
 * ping was left to draw: false once its death has played, at once for a model without one. The client dropped every
 * ping at its duration, so the death never showed. It ages on the HUD's clock: on the scene's a script dialog held a
 * signal on the minimap until it closed (#2108). */
bool R_DrawMinimapPing(drawMinimapPing_t const *ping) {
    wc3MinimapPingAnims_t const anims = wc3_minimap_ping_anims(ping->flags);
    uint32_t const now = R_HudTime();
    uint32_t length = 0, start;
    cstring_t anim;
    if ((int32_t)(now - ping->end_time) >= 0) {
        if (!R_GetModelAnimationDuration(ping->model, anims.death, &length) || now - ping->end_time >= length)
            return false;
        anim = anims.death, start = ping->end_time;
    } else {
        bool const born = !anims.birth || !R_GetModelAnimationDuration(ping->model, anims.birth, &length) ||
            now - ping->start_time >= length;
        anim = born ? anims.stand : anims.birth, start = ping->start_time + (born ? length : 0);
    }
    R_DrawSprite(&MAKE(drawSprite_t, .model = ping->model, .anim = anim, .x = ping->x, .y = ping->y, .start_time = start, .id = ping->id, .tint = ping->tint));
    return true;
}

/* D3D9 places pixel centers on integer coordinates. GL's half-integer
 * centers require this physical-pixel offset for the retail hotspot. */
vec2_t R_CursorHotspot(vec2_t origin) {
    rect_t const scene = R_UISceneRect();
    if (tr.drawableSize.width && tr.drawableSize.height) {
        origin.x += scene.w / (2.0f * tr.drawableSize.width);
        origin.y += scene.h / (2.0f * tr.drawableSize.height);
    }
    return origin;
}

/* Warcraft III can replace the platform cursor with its authored animated MDX cursor. */
bool R_DrawCursor(drawCursor_t const *cursor) {
    if (cursor->peer) return R_DrawPeerCursor(cursor, cursor_modes[R_ResolveCursorMode(cursor)].anim);
    if (cursor->game && !cursor->model) return false;
    if (!cursor->model && !cursor_model && !cursor_load_attempted) {
        stbIniCache_t theme = {0};
        cursor_load_attempted = true;
        R_LoadIniCachePath(&theme, "UI\\war3skins.txt");
        cstring_t path = Stb_IniCacheFind(&theme, "Default", "Cursor");
        if (path && *path) snprintf(cursor_model_name, sizeof(cursor_model_name), "%s", path);
        else fprintf(stderr, "WC3 menu cursor: missing Default/Cursor in UI\\war3skins.txt\n");
        Stb_IniCacheFree(&theme);
        if (cursor_model_name[0]) cursor_model = R_LoadModel(cursor_model_name);
        if (!cursor_model || cursor_model->modeltype != ID_MDLX || !cursor_model->mdx) {
            fprintf(stderr, "WC3 menu cursor unavailable: %s\n", cursor_model_name);
            if (cursor_model) R_ReleaseModel(cursor_model);
            cursor_model = NULL;
        }
    }
    model_t const *model = cursor->model ? cursor->model : cursor_model;
    if (!model) return false;
    if (model != cursor_active_model) {
        cursor_active_model = model;
        cursor_anim = cursor_bad_anim = NULL;
    }
    if (model->modeltype != ID_MDLX || !model->mdx) {
        if (!cursor_bad_anim) fprintf(stderr, "WC3 cursor: selected model has no MDX data\n");
        cursor_bad_anim = "invalid model";
        return false;
    }
    wc3CursorMode_t const mode = R_ResolveCursorMode(cursor);
    cstring_t anim = cursor_modes[mode].anim;
    if (mode == WC3_CURSOR_SIGNAL && (!cursor->skin || !cursor->skin->has_first_pixel)) {
        if (cursor_bad_anim != anim) fprintf(stderr, "WC3 signal cursor: missing decoded player-color image\n");
        cursor_bad_anim = anim;
        return false;
    }
    mdxSequence_t const *sequence = MDLX_FindSequenceByName(model->mdx, anim);
    if (!sequence || sequence->interval[1] <= sequence->interval[0]) {
        if (cursor_bad_anim != anim) fprintf(stderr, "WC3 cursor: missing or invalid sequence %s\n", anim);
        cursor_bad_anim = anim;
        return false;
    }
    cursor_bad_anim = NULL;
    uint32_t const step = cursor_anim ? cursor->time - cursor_time : 0;
    uint32_t const duration = sequence->interval[1] - sequence->interval[0];
    if (anim != cursor_anim || cursor_restart) cursor_frame = 0;
    cursor_anim = anim;
    cursor_time = cursor->time;
    /* CSpriteUber's end callback marks -2. The next update restarts before
     * consuming its step, dropping the preceding loop's wrapped remainder. */
    uint64_t const frame = (uint64_t)cursor_frame + step;
    cursor_restart = !(sequence->flags & 1) && frame >= duration;
    cursor_frame = sequence->flags & 1 ? MIN(frame, duration) : frame % duration;
    /* Retail substitutes the cursor at its hotspot, with untinted authored scroll art. */
    color32_t tint = mode == WC3_CURSOR_SIGNAL ? cursor->skin->first_pixel : cursor_modes[mode].tint;
    vec2_t const tip = R_CursorHotspot(cursor->origin);
    drawSprite_t const sprite = { .model = model, .anim = anim, .x = tip.x, .y = tip.y,
        .skin = mode == WC3_CURSOR_HOLD_ITEM ? cursor->skin : NULL,
        .skin_slot = 21, /* Retail HoldItem replaces ID 21; other authored slots remain intact. */
        .start_time = R_HudTime() - cursor_frame, .id = &cursor_model };
    MDLX_DrawSpriteInstance(&sprite, tint);
    return true;
}
