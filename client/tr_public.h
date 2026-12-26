#ifndef tr_public_h
#define tr_public_h

/*
 * Public renderer API.
 *
 * This follows Quake 3's tr_public.h shape: callers see the renderer
 * import/export tables and the data structs those tables exchange. The
 * concrete R_* helpers stay in renderer/r_local.h unless they are module
 * entry points.
 */

#include "../common/common.h"
#include "tr_water.h"
#include "../common/weather.h"

KNOWN_AS(modelInfo_s, modelInfo_t);

#define MODELINFO_MAX_TEXTURES 256
#define MAX_RENDER_DECALS 32
#define MAX_RENDER_SPLAT_RECTS 1024

#include "tr_draw.h"
#include "tr_hdr.h"
#include "tr_marks.h"
#include "tr_text.h"
#include "tr_view_blend.h"
#include "tr_voice.h"

#include "common/stb_slk.h"

typedef struct {
    // Quake 3-style file API: renderer is archive-agnostic
    int (*FS_ReadFile)(cstring_t name, void **buf);  // Returns file size, allocates buf
    void (*FS_FreeFile)(void *buf);
    // mmap-backed read for loose files; free with FS_MunmapFile (falls back to heap for MPQ/Windows)
    bool (*FS_IsArchiveMounted)(cstring_t name); /* false when the host does not mount archives (NULL in some tools) */
    void *(*FS_MmapFile)(cstring_t name, uint32_t *out_size);
    void (*FS_MunmapFile)(void *ptr);
    bool (*FileExtract)(cstring_t toExtract, cstring_t extracted);
    
    handle_t (*MemAlloc)(long size);
    void (*MemFree)(handle_t);
    uint32_t (*LoadSlk)(cstring_t filename, slkField_t const *schema, void **dest, uint32_t row_stride);
    cstring_t (*CvarString)(cstring_t name, cstring_t fallback);
    void (*PlaySoundAt)(cstring_t path, vec3_t const *origin, float volume); /* NULL origin: non-positional UI sound */
    void (*error)(cstring_t fmt, ...);
} refImport_t;

typedef struct {
    vec3_t target;
    vec3_t angles;
} viewLight_t;

typedef struct {
    vec3_t origin;
    vec3_t eye;       /* derived rendered eye; camerastate[0] is refreshed from the final orbit view */
    vec3_t viewangles;
    vec3_t viewoffset; /* server-authored transient look-at offset; interpolated like origin */
    vec3_t eyeoffset;  /* server-authored transient eye offset */
    vec3_t viewlocal;  /* playerState_t.viewlocal */
    float distance;
    float fov;      /* vertical field of view in degrees */
    float znear;
    float zfar;
} viewCamera_t;

typedef struct {
    vec3_t origin;
    model_t const *model;
    struct { model_t const *model; orientation_t angles; } attachment; /* local pose after the parent socket */
    texture_t const *skin;
    uint32_t skin_slot; /* Zero preserves the model-wide override; otherwise one replaceable ID. */
    texture_t const *splat;
    cstring_t name;                      /* server-authored world label (NULL = none) */
    uint32_t number;
    bool pointed; /* the pointer marks it (CL_EntityAllowsWorldHover): picked before scenery that stands in front */
    bool hover_bar; /* the game lets the pointer show its life, so its label hangs over a bar */
    uint32_t attachment_entity; /* parent snapshot entity for a named attachment */
    cstring_t attachment_name;  /* packed server-authored attachment socket name */
    uint32_t generation; /* client-local entity incarnation; not serialized */
    uintptr_t instance_id; /* Stable identity for retained renderer presentation state. */
    uint32_t owner;                     /* authoritative entity owner/player slot when the game assigns one */
    uint32_t team;
    uint32_t frame;
    uint32_t oldframe;
    uint32_t camera_index; /* dedicated model-cinematic scene; zero for ordinary portraits */
    uint32_t flags;
    uint8_t health;        /* compressed 0..255 snapshot health ratio */
    uint16_t effect_flags;
    model_t const *effect_model;
    uint32_t look_at_target; /* what a part of the model points at (entityState_t.look_at), to tell targets apart; 0 = none */
    vec2_t look_at;     /* where that target is this frame, world XY */
    voiceLine_t const *voice; /* what it says now, or NULL; stays there until the frame is drawn */
    float angle;        /* Canonical actor heading in radians, independent of height anchoring. */
    uint32_t hover_value; /* Game-specific passthrough value; 0 = none. */
    float scale;
    float radius;
    float splatsize;
    float ground_offset; /* current altitude above an authored ground/support surface */
    vec2_t ground_origin; /* interpolated XY before model placement, valid with ground_snapshot_valid */
    float ground_snapshot_z; /* authoritative current snapshot Z, before client interpolation */
    bool ground_snapshot_valid;
    texture_t const *shadow;
    rect_t shadow_rect;
    color32_t tint;  /* optional per-instance model RGBA */
    bool tint_valid; /* distinguishes explicit alpha 0 from an unset tint */
    bool fade_shadow; /* EF_FADE_SHADOW: the tint's alpha also weighs the ground shadow; otherwise only the model */
    color32_t indicator; /* optional transient entity ground-ring RGBA; alpha 0 = none */
} renderEntity_t;

typedef struct {
    vec2_t origin;
    texture_t const *texture;
    color32_t color;
    float radius;
    bool recolor; /* the texture in `color`, whatever its own hue, and its white lighter; otherwise the two multiply */
    bool supported; /* set by R_ConformGroundSurfaces when an authored walkable surface overlaps this decal */
} renderDecal_t;

/* Terrain-conforming solid-colour rectangles. The renderer batches these with
 * its built-in white texture, so callers can submit many placement/pathing
 * cells without allocating textures or issuing one draw per cell. */
typedef struct {
    vec2_t mins;
    vec2_t maxs;
    color32_t color;
} renderSplatRect_t;

typedef struct {
    viewCamera_t camerastate[2];
    vec3_t target; /* Rendered camera focus shared by projection, drag-panning, and shadows. */
    rect_t viewport;
    rect_t scissor;
    uint32_t time;
    uint32_t deltaTime;
    /* The clock of the HUD's models (portrait, sprites, minimap markers), which a pause of the scene does not hold:
     * `time` plus hud_ahead, stepping by deltaTime plus hud_step. Zero for a view that has no pauses. */
    uint32_t hud_ahead; /* ms of pauses the HUD ran through so far */
    uint32_t hud_step;  /* ms of them since the last frame */
    float lerpfrac;
    uint32_t num_entities;
    renderEntity_t *entities;
    uint32_t num_marks;
    renderMark_t const *marks; /* other players' selections, on entities above (tr_marks.h) */
    uint32_t num_decals;
    renderDecal_t *decals;
    uint32_t num_splat_rects;
    renderSplatRect_t *splat_rects;
    uint32_t splat_before_entity; /* layer these rectangles over earlier solids, below this entity */
    uint32_t num_weather_effects;
    wc3WeatherEffect_t const *weather_effects;
    uint32_t num_lightning_effects;
    lightningEffect_t const *lightning_effects;
    mat4_t viewProjectionMatrix;
    mat4_t lightMatrix;
    mat4_t textureMatrix;
    model_t const *terrainLightModel; /* optional sampling source; game renderer evaluates into terrainLight */
    model_t const *entityLightModel;  /* optional sampling source; game renderer evaluates into entityLight */
    model_t const *skyModel;          /* optional camera-relative unlit world model */
    float environmentPhase;     /* normalized 0..1 clock used to sample environment light models */
    environLight_t terrainLight;  /* evaluated world/terrain light; valid=0 keeps the renderer fallback */
    environLight_t entityLight;   /* evaluated entity light; valid=0 reuses terrainLight or the fallback */
    uint32_t player;
    uint16_t game_variant;      /* opaque game-owned local presentation variant */
    uint32_t rdflags;
    uint32_t hover_entity;     /* entity under mouse cursor (0 = none) */
    /* Optional local world-space cursor area. The game renderer decides
     * whether and how world objects react; zero radius disables it. */
    vec2_t cursor_area_origin;
    float cursor_area_radius;
    uint32_t fow_width, fow_height, fow_generation;
    uint8_t const *fow_data;
    terrainMask_t terrain_mask;
    frustum3_t frustum;
    /* Generic scene-distance fog: fogEquation picks the curve, linear from fogStart to fogEnd or exponential in
     * fogDensity (per world unit). Game renderers decide which world surfaces consume it. */
    bool fogEnable;
    fogEquation_t fogEquation;
    float fogStart, fogEnd, fogDensity, fogThin; /* fogThin: the part of it that never hides anything, 0 to 1 */
    vec4_t fogHeight; /* FOG_HEIGHT: where it starts and ends in height, and in distance for its even part */
    bool fogOverSky;  /* hides the sky as well */
    vec3_t fogColor;
    /* Generic runtime tint consumed by renderers that draw water surfaces. */
    vec4_t waterBaseColor;
    waterSurface_t water;
    bool trace_scenery; /* TraceEntity takes the nearest entity of all, not what the pointer marks first */
    rect_t minimapWorld; /* world units, zero for the map's own projection */
    viewBlend_t blend;  /* optional overlay over the world, below 2D UI (tr_view_blend.h) */
} viewDef_t;

struct modelInfo_s {
    uint32_t sequenceCount; /* MDX model-cinematic playback metadata */
    uint32_t cameraCount;
    uint32_t textureCount;
    cstring_t texturePaths[MODELINFO_MAX_TEXTURES];
    rect_t textureUVRect;
    bool hasTextureUVRect;
};

typedef struct {
    model_t const *model;
    cstring_t anim;
    float x, y;
    texture_t const *skin; /* Optional model replacement texture. */
    uint32_t skin_slot;
    uint32_t start_time; /* Animation epoch on the HUD's clock (viewDef_t.hud_ahead); zero keeps it. */
    void const *id, *scope; /* Stable UI owner and layout identities; separate instances sharing one model. */
    color32_t tint; /* Multiplies the model's colour; zero alpha draws it untinted. */
    float scale; /* Multiplies the model's size about its origin; zero keeps it. */
} drawSprite_t;

#include "tr_minimap.h"

typedef struct {
    model_t const *model; /* Server-selected asset; NULL uses the menu default. */
    texture_t const *skin;
    uint16_t interaction; /* Opaque game-owned interaction state, resolved by its renderer. */
    bool hostile; /* Recipient-relative hostility of the hovered entity. */
    bool friendly; /* The game authored neither EF_HOSTILE nor EF_NEUTRAL: the viewer's own or shared-control unit. */
    bool game; /* Active world presentation requires a server-selected model. */
    vec2_t origin, scroll; /* UI hotspot; scroll components are -1/0/1, positive Y up. */
    color32_t tint;
    uint32_t time; /* Presentation milliseconds; continues while simulation is paused. */
    bool hover; /* A live, selectable world target is under the pointer. */
    bool peer; /* Another player's pointer, in its colour (tint), drawn beside this client's own. */
} drawCursor_t;

/* Captured straight-alpha RGBA image (top-to-bottom) of the game's default cursor for a hardware OS cursor
 * (SDL_CreateColorCursor). Caller supplies ref_height (window height in cursor-API units, e.g. 720 * scale),
 * max_size (square canvas side in pixels), and pixels (max_size * max_size * 4 bytes); on true return, width,
 * height, hot_x and hot_y describe the cropped cursor packed row-major into pixels (stride width * 4). */
typedef struct {
    uint32_t ref_height;
    uint32_t max_size;
    uint8_t *pixels;
    uint32_t width, height;
    int32_t hot_x, hot_y;
} cursorImage_t;

/* How the window sits on the screen (refExport_t.Init, SetWindowSize). The client says it: the game's display from
 * vid_native and vid_fullscreen (Options, Video, Display; client/cl_main.c), VID_WINDOWED for the launcher and the
 * editor, which are desktop programs whatever the game's display is. A hidden window (vid_hidden) is always plain. */
typedef enum {
    VID_WINDOWED = 0,        /* a plain window of the size asked */
    VID_NATIVE = 1 << 0,     /* the desktop's own size; the size asked only when the desktop's cannot be read */
    VID_FULLSCREEN = 1 << 1, /* fullscreen: borderless at the desktop's size with VID_NATIVE, else that display mode */
    VID_HDR = 1 << 2,        /* at creation only, request a colour-managed high-precision game window */
    VID_HIDDEN = 1 << 3,     /* at creation only, not shown until SetWindowState: a launcher that starts minimised */
} videoFlag_t;

/* The window's state, as the editor (maximised on start) and the launcher's own window controls set it
 * (refExport_t.SetWindowState, GetWindowState). */
typedef enum { WINDOW_NORMAL, WINDOW_MAXIMIZED, WINDOW_MINIMIZED } windowState_t;

/* A window without the system's frame draws its own title bar (the launcher, client/cl_launcher.c): where a press
 * moves the window and how wide its edges resize it, in window pixels (refExport_t.SetWindowChrome). */
#define WINDOW_MAX_DRAG 4 // rectangles; a title bar split around its buttons needs three
#define WINDOW_CHROME_MIN_W 800 // pixels at chrome scale 1; a frameless window's least width, clamped to the screen
#define WINDOW_CHROME_MIN_H 450 // pixels at chrome scale 1; its least height: 16:9 at the launcher's smallest layout
typedef struct {
    rect_t drag[WINDOW_MAX_DRAG];
    uint32_t num_drag;
    float border;
} windowChrome_t;

/* A changed file of the registered map that is a grid of records, with the rectangle of records that changed, for
 * refExport_t's UpdateMapFilePart: the map editor fills it after each brush application, the game's renderer reads
 * it. data is the caller's and only read during the call. */
typedef struct {
    void const *data;    /* the whole file as it is now */
    uint32_t size;       /* its bytes */
    uint32_t x, y, w, h; /* the records that differ from the file the renderer has: w by h from column x, row y */
} mapFilePart_t;

#include "client/frame_stats.h"

typedef struct {
    void (*Init)(uint32_t width, uint32_t height, uint32_t flags); /* flags: videoFlag_t */
    void (*Shutdown)(void);
    void (*RegisterMap)(cstring_t mapFileName);
    void (*SetAssetScope)(cstring_t scope);
    void (*RenderFrame)(viewDef_t const *viewdef);
    texture_t * (*LoadTexture)(cstring_t fileName);
    /* NULL releases the renderer-owned cinematic texture. */
    void (*DrawCinematicFrame)(drawCinematicFrame_t const *frame);
    model_t * (*LoadModel)(cstring_t filename);
    font_t * (*LoadFont)(cstring_t filename, uint32_t size);
    /* Fonts that draw a glyph a text's own font lacks (Hangul, Han in a Latin face), in order; NULL, 0 clears. */
    void (*SetFontFallbacks)(cstring_t const *files, uint32_t count);
    void (*SetKernPairs)(kernPair_t const *pairs, uint32_t count); /* the game's pairs, every font; NULL, 0 clears */
    void (*SetTextStepReference)(uint32_t size); /* font size a DRAW_REFERENCE_STEPS text scales its steps from; 0 clears */
    size2_t (*GetWindowSize)(void);
    rect_t (*GetUISceneRect)(void);
    /* The client canvas owns the scene (docs/architecture/ui-canvas.md); the renderer only projects it. */
    void (*SetUIScene)(rect_t const *scene);
    frameStats_t (*GetFrameStats)(void);
    int (*HDRPeak)(void); /* active output in nits, zero for SDR */
    void (*CalibrateHDR)(hdrCalibration_t const *preview);
    void (*SetWindowSize)(uint32_t width, uint32_t height, uint32_t flags); /* flags: videoFlag_t */
    /* Minimise, maximise (out of fullscreen first) or restore the window; a hidden window (vid_hidden) keeps its
     * size and state, so scripted shots stay the size they ask for. */
    void (*SetWindowState)(windowState_t state);
    windowState_t (*GetWindowState)(void);
    /* Without the system's frame, with the title bar's drag areas and resize edges; NULL: the system's frame again. */
    void (*SetWindowChrome)(windowChrome_t const *chrome);
    /* Confine the pointer to the window's client area (true) or let it leave (false); SDL applies it only while the
     * window has input focus. The client asks every frame (client/cl_cursor.c). */
    void (*SetMouseGrab)(bool grab);
    void (*WindowChanged)(void);
    size2_t (*GetTextureSize)(texture_t const *texture);
    void (*ReleaseTexture)(texture_t *texture);
    void (*ReleaseModel)(model_t *model);
    void (*BeginFrame)(void);
    void (*EndFrame)(void);
    void (*HoldPicture)(bool hold); /* true: EndFrame draws the pictures and does not show them */
    void (*Screenshot)(void);
    void (*DrawChar)(int x, int y, int c);
    void (*DrawString)(int x, int y, cstring_t text, int scale);
    void (*DrawCharScaled)(float x, float y, int c, float scale);
    void (*DrawFill)(rect_t const *rect, color32_t color);
    void (*DrawSelectionRect)(rect_t const *rect, color32_t color);
    void (*DrawSelectionCircle)(vec2_t center, float radius, color32_t color);
    void (*DrawRadialSpokes)(vec2_t center, float radius, color32_t color);
    void (*DrawRadialSector)(vec2_t center, float radius, int sector, color32_t color);
    void (*DrawPic)(texture_t const *texture, float x, float y);
    void (*DrawImage)(texture_t const *texture, rect_t const *screen, rect_t const *uv, color32_t color);
    void (*DrawImageEx)(drawImage_t const *drawImage);
    void (*DrawBackdrop)(drawBackdrop_t const *drawBackdrop);
    void (*DrawMinimap)(rect_t const *screen, cstring_t map, texture_t const *terrain);
    void (*DrawLoadingIndicator)(rect_t const *rect, uint32_t time, color32_t color);
    void (*DrawSprite)(drawSprite_t const *sprite);
    bool (*DrawCursor)(drawCursor_t const *cursor);
    bool (*SetEntityAnimFrame)(model_t const *model, cstring_t anim, renderEntity_t *entity);
    /* Authored named-sequence duration in milliseconds, when exposed by the model format. */
    bool (*GetModelAnimationDuration)(model_t const *model, cstring_t anim, uint32_t *duration);
    void (*DrawText)(drawText_t const *drawText);
    vec2_t (*GetTextSize)(drawText_t const *drawText);
    bool (*GetModelInfo)(model_t *model, modelInfo_t *info);
    bool (*GetEntityOverheadPosition)(renderEntity_t const *entity, vec3_t *out);
    bool (*GetEntityAttachmentPosition)(renderEntity_t const *entity, cstring_t prefix, vec3_t *out);
    void (*ReleaseEntityCameraEvents)(uintptr_t instance_id);

    void (*DrawBoundingBox)(box3_t const *box, mat4_t const *modelMatrix, mat4_t const *vpMatrix, color32_t color);
    float (*GetHeightAtPoint)(float x, float y);
    void (*StartTerrainDeformation)(terrainDeform_t const *deformation);
    void (*StopTerrainDeformation)(uint32_t id, uint32_t fade_ms);
    void (*StopAllTerrainDeformations)(void);
    float (*GetCameraHeightAtPoint)(float x, float y);
    bool (*CameraUsesTerrainHeight)(void);
    bool (*TraceEntity)(viewDef_t const *viewdef, float x, float y, uint32_t *number);
    bool (*TraceLocation)(viewDef_t const *viewdef, float x, float y, vec3_t *point);
    bool (*TraceCameraPlane)(viewDef_t const *viewdef, float x, float y, vec3_t *point);
    bool (*TraceMinimap)(float x, float y, vec2_t *outWorld);
    bool (*WorldToMinimap)(vec2_t const *world, vec2_t *outScreen);
    uint32_t (*EntitiesInRect)(viewDef_t const *viewdef, rect_t const *rect, uint32_t max, uint32_t *array);
    /* The texture's GL object, for a UI toolkit drawing in the renderer's own context: the map editor's Nuklear shows
     * World Editor's toolbar icons with it (docs/editor.md). Last, so the members before it keep their offsets. */
    uint32_t (*GetTextureGLName)(texture_t const *texture);
    /* A file of the registered map has new bytes: the map editor's edit (docs/editor.md). The game's renderer redraws
     * what it built from that file, such as the terrain from war3map.w3e; false, logged, when the change needs the
     * map registered again. Last, so the members before it keep their offsets. */
    bool (*UpdateMapFile)(cstring_t name, void const *data, uint32_t size);
    /* The same, for a file that is a grid of records, when only the records of part's rectangle differ from the file
     * the renderer has: it reads those and redraws what stands on them, so a brush stroke on a large map costs what
     * it touched. A rectangle off the grid is refused, logged. */
    bool (*UpdateMapFilePart)(cstring_t name, mapFilePart_t const *part);
    /* A team colour index's RGB in the palette the player chose (alpha 255): what a UIFLAG_TEAM_COLOR text, the
     * gamepad radial's sector and the editor's player boxes draw. Last, so the members before it keep their offsets. */
    color32_t (*TeamColor)(uint32_t team);
    /* One minimap ping (tr_minimap.h); answers whether anything of it was left to draw, which past its end_time is
     * the game's fade-out. Last, so the members before it keep their offsets. */
    bool (*DrawMinimapPing)(drawMinimapPing_t const *ping);
    /* A file has new bytes, or is gone (the map editor's import): the models and textures cached under its name are
     * let go, so the next LoadModel or LoadTexture reads it again; a model or texture handed out before stays valid
     * for its holder. Last, so the members before it keep their offsets. */
    void (*ForgetFile)(cstring_t name);
    /* Render the game's default authored cursor offscreen into a cropped straight-alpha RGBA buffer for a hardware OS
     * cursor (SDL_CreateColorCursor). Last, so the members before it keep their offsets. */
    bool (*CaptureCursor)(cursorImage_t *out);
    /* Fast cache-only lookups (no archive I/O or decode); FindCachedModel increments the model's reference count. */
    model_t * (*FindCachedModel)(cstring_t filename);
    texture_t * (*FindCachedTexture)(cstring_t filename);
    /* Queue background file read + CPU decode; PollAsyncLoads uploads completed assets within budget_ms on the main
     * thread and invokes on_done. FlushAsyncLoads drains all in-flight work; CancelAsyncLoads drops pending work and
     * waits for active workers before map/archive teardown. Last, so the members before it keep their offsets. */
    bool (*QueueModelLoad)(cstring_t filename, bool optional, void (*on_done)(model_t *model, void *ud), void *ud);
    bool (*QueueTextureLoad)(cstring_t filename, void (*on_done)(texture_t *texture, void *ud), void *ud);
    uint32_t (*PollAsyncLoads)(double budget_ms);
    void (*FlushAsyncLoads)(void);
    void (*CancelAsyncLoads)(void);
    void (*PaintGround)(groundCell_t const *cells, uint32_t count, bool reset); /* reset: first the map's own again */
} refExport_t;




refExport_t R_GetAPI(refImport_t imp);

#endif
