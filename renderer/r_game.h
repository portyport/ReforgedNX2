#ifndef r_game_h
#define r_game_h

#include "r_local.h"

/* Renderer-derived pose; source/wire Euler fields keep their authored layout. */
typedef struct {
    vec3_t origin;
    orientation_t angles;
    float scale;
    mat4_t basis; /* Storage for a per-instance basis returned by R_EntityPose. */
} modelPose_t;

typedef struct {
	uint32_t id;
	cstring_t dir;
	cstring_t file;
} w3TerrainArt_t;

typedef struct {
	uint32_t id;
	cstring_t texDir;
	cstring_t texFile;
	uint32_t groundTile;
	uint32_t upperTile;
	cstring_t rampModelDir;
	cstring_t cliffModelDir;
} w3CliffType_t;

void R_LoadAssets(void);
void R_Init(void);
void R_Shutdown(void);
void R_SetupTextureMatrix(void);

/* A team colour index's RGB in the player's chosen palette; each game owns its palettes and the cvar choosing one. */
color32_t R_TeamColor(uint32_t team);
bool R_DrawMinimapPing(drawMinimapPing_t const *ping);
/* Draw the game's minimap into the given UI-space rect. Each game owns its content. */
void R_DrawMinimap(rect_t const *screen, cstring_t map, texture_t const *terrain);

void R_RegisterMap(cstring_t mapFileName);
/* Set texture_t.kept of every texture a model draws with. */
void R_KeepModelTextures(model_t const *model, uint32_t generation);
/* Textures are about to go: the renderer's own tables of ones it found by name start anew. */
void R_ForgetTextureSets(void);
void R_GameMapReady(void); /* the map is registered and the last one's textures are gone */
/* A file of the registered map changed (the map editor's edit): the game's renderer redraws what it built from it.
 * False, logged, when the change needs the map registered again. */
bool R_UpdateMapFile(cstring_t name, void const *data, uint32_t size);
/* The same when only a rectangle of the file's records changed (a brush stroke): what stands on those is redrawn. */
void R_PaintGround(groundCell_t const *cells, uint32_t count, bool reset);
bool R_UpdateMapFilePart(cstring_t name, mapFilePart_t const *part);
/* Optional archive layer between map imports and base data for the loaded map. Returns the path that
 * resolves `asset` inside that layer, or false when the layer does not contain it. */
bool R_GameAssetCandidate(cstring_t asset, string_t candidate, uint32_t candidate_size);
/* True when the game's data spells "no asset" with this name (Warcraft III: "none.mdx", ".mdx"). A model the server
 * registered under such a name that no archive holds is an empty model, not a missing file to report. */
bool R_GameNamesNoAsset(cstring_t asset);
void R_SetupEnvironmentLighting(void);
/* Advance the frame of each RF_FRAME_CLOCK scene entity from its two server samples to the frame it shows at
 * viewdef->lerpfrac; the game's renderer knows the model's sequences. */
void R_AdvanceFrameClocks(viewDef_t *viewdef);
/* Set RF_HIDDEN on scene entities named to a point of their parent's model that the model does not have. */
void R_HideUnplacedArt(viewDef_t *viewdef);
void R_ConformGroundSurfaces(viewDef_t *viewdef);
/* Update tr.shader_default lighting for a ground splat (e.g. building ubersplat) at origin/radius. */
void R_SetSplatLighting(vec3_t const *origin, float radius);

void R_DrawWorld(void);
/* The view's omni lights nearest its target, at most `max`: they are to cast shadows, each from the map's tile of its
 * place here plus one. Marks them so for whatever they light. */
struct rmodellight_s;
uint32_t R_ShadowPointLights(struct rmodellight_s *out, uint32_t max);
/* Draw retained MDX event children belonging to an isolated entity-camera scene. */
void R_DrawEntityCameraEventSpawns(model_t const *source_model, uintptr_t source_instance_id);
void R_ReleaseGameEntityCameraEvents(uintptr_t instance_id);
void R_DrawAlphaSurfaces(void);
/* Optional, per-view opaque->alpha cull handoff; -1 means no valid result.
 * The Warcraft III renderer owns its lifecycle. */
void R_SolidVisibilityBegin(void);
void R_SolidVisibilityEnd(void);
bool R_SolidVisibilityMatchesView(void);
int R_SolidVisibilityAt(uint32_t scene_index);
/* Return the recorded visibility for an exact scene-entity pointer, or -1 if unknown. */
int R_SolidVisibilityForEntity(renderEntity_t const *entity);
bool R_TraceLocation(viewDef_t const *viewdef, float x, float y, vec3_t *point);
float R_GetHeightAtPoint(float x, float y);
void R_LowestGroundBegin(void); /* a view begins: the ground may have changed since the last */
void R_ShutdownLowestGround(void);
float R_LowestGround(box2_t const *area); /* no ground in it lies lower; may be somewhat below the lowest */
void R_StartTerrainDeformation(terrainDeform_t const *deformation);
void R_StopTerrainDeformation(uint32_t id, uint32_t fade_ms);
void R_StopAllTerrainDeformations(void);
float R_GetCameraHeightAtPoint(float x, float y);
bool R_CameraUsesTerrainHeight(void);
vec2_t R_WorldSize(void);
vec2_t R_WorldOrigin(void);
/* The world rectangle the minimap frame shows (the game's playable area, which may be smaller than the world). */
rect_t R_MinimapWorld(void);
/* The playable area in fog-texture coordinates (min xy, max xy), where the boundary tint begins; zero without a world. */
vec4_t R_FogBoundary(void);

model_t *R_LoadModel(cstring_t modelFilename);
void R_PrepareModelParts(model_t const *model);
void R_ReleaseModel(model_t *model);
void R_UpdateEntityPresentation(renderEntity_t const *entity);
void R_RenderModel(renderEntity_t const *entity);
/* End of R_DrawEntities: draw what the game renderer deferred during the pass (WC3 batches units into
 * instanced draws). Runs before alpha surfaces, so deferred opaque models still sit under water. */
void R_FinishEntities(void);
/* World-ray model hit priority; higher tiers beat lower tiers regardless of distance,
 * so exact visible geometry wins over coarse collision volumes. */
typedef enum {
    R_TRACE_HIT_NONE = 0,
    R_TRACE_HIT_VOLUME = 1,
    R_TRACE_HIT_MESH = 2,
} traceHitTier_t;

typedef struct {
    float distance;
    traceHitTier_t tier;
} traceHit_t;

bool R_TraceModel(renderEntity_t const *entity, line3_t const *line, traceHit_t *hit);
bool R_GetEntityBounds(renderEntity_t const *entity, box3_t *bounds);
/* As above, but return the exact matrix used to select the model bounds.
 * A false result leaves matrix unspecified (the caller uses sphere fallback). */
bool R_GetEntityBoundsAndMatrix(renderEntity_t const *entity, box3_t *bounds, mat4_t *matrix);
bool R_GetModelInfo(model_t *model, modelInfo_t *info);
/* Mandatory for every game, including identity conversions. Returns native-model -> actor basis. */
mat4_t const *R_EntityPose(renderEntity_t const *entity, modelPose_t *pose);
/* Authored source footprint before filtering margins; zero when no texture is supplied.
 * Return true when the game renderer handled the shadow, including custom fallbacks. */
bool R_RenderShadow(renderEntity_t const *entity, vec2_t const *origin, rect_t const *footprint);
/* Draws of tr.shader_default until it is turned off take the shadows that lie in the ground itself, as the ground does.
 * Returns whether the world has such shadows now. */
bool R_ShadeGround(bool on);
/* Draw a ground decal conformed over authored walkable surfaces after entities and water draw. */
void R_RenderSupportedDecal(renderDecal_t const *decal);
/* Selection-circle radius for the shared entity path; the game renderer may tune it. */
float R_SelectionRadius(renderEntity_t const *entity);
float R_EntityHeight(renderEntity_t const *entity);
bool R_EntityOverheadPosition(renderEntity_t const *entity, vec3_t *out);
/* How far above the ground or water under an entity its rings hang, in world units; 0 lays them on the ground. */
float R_EntityRingLift(renderEntity_t const *entity);
bool R_EntityAttachmentPosition(renderEntity_t const *entity, cstring_t prefix, vec3_t *out);

bool R_ExtractEntityCamera(renderEntity_t const *entity, float aspect, viewDef_t *viewdef);
bool R_SetEntityAnimFrame(model_t const *model, cstring_t anim, renderEntity_t *entity);
void R_DrawSprite(drawSprite_t const *sprite);
bool R_DrawCursor(drawCursor_t const *cursor);
w3TerrainArt_t const *R_TerrainArt(uint32_t id);
w3CliffType_t const *R_CliffType(uint32_t id);

#endif
