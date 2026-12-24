#include "client.h"
#include "cl_voice.h"
#include "cl_hud_scale.h"
#include "cl_peers.h"
#include "cl_replay.h"
#include "menu_text_input.h"
#include "ui_layout.h"
#include "common/ui_command_grid.h"
#include <ctype.h>
#include <stdlib.h>
#include <SDL2/SDL.h>

bool scr_initialized;
static void SCR_GamepadDrawOverlay(void);
static void SCR_DrawApm(void); // cl_hud_options.inc

#define SCR_ALERT_PULSE_HALF_MS 250 // milliseconds; triangle-wave half period for transient command-button alert tint
#define SCR_ALERT_PULSE_MIN_GB 80 // color channel value; preserves portrait detail at the red peak of a transient alert
#define UI_CLIP_FIT_EPS 0.0005f // UI units; a third of a 0.015 message line: float slack when 16 lines exactly fill the box

float SCR_UICanvasWidth(void) { return CL_Canvas()->scene.w; }

/*
 * SDL mouse positions are window pixels, while UI/layout coordinates use the
 * engine's virtual canvas.  Cursor drawing and FDF hit-testing must share this
 * mapping, including each game's authored widescreen scene.  The canvas keeps
 * the window it was resolved from, so a frame never mixes an old scene with a
 * new window size.
 */
vec2_t SCR_ScreenToUI(int x, int y) {
    uiCanvas_t const *canvas = CL_Canvas();
    float nx = 0.0f, ny = 0.0f;

    if (canvas->window.width > 0 && canvas->window.height > 0) {
        nx = (float)x / (float)canvas->window.width;
        ny = (float)y / (float)canvas->window.height;
    }

    return MAKE(vec2_t, nx * canvas->scene.w, ny * canvas->scene.h);
}

/* Pair with com_profile's stage timings so bounded gameplay runs emit usable
 * rendered-FPS samples without screen scraping. Keep menu, loading, and
 * cinematic frames out of the gameplay measurement. */
static void SCR_ProfileFPS(void) {
    static bool active;
    static Uint64 start;
    static Uint64 drawcalls;
    static uint32_t frames;
    if (!Cvar_Integer("com_profile", 0) || cls.state != ca_active ||
        cl.playerstate.client_ui_state != CLIENT_UI_GAME) {
        active = false;
        start = drawcalls = 0;
        frames = 0;
        return;
    }

    Uint64 const now = SDL_GetPerformanceCounter();
    if (!active) {
        active = true;
        start = now;
        drawcalls = 0;
        frames = 0;
    }
    frames++;
    drawcalls += re.GetFrameStats().draws;
    Uint64 const frequency = SDL_GetPerformanceFrequency();
    Uint64 const elapsed = now - start;
    if (frequency && elapsed >= frequency) {
        double const elapsed_ms = 1000.0 * (double)elapsed / (double)frequency;
        fprintf(stderr, "[SCR_FPS] frames=%u elapsed_ms=%.3f fps=%.2f avg_drawcalls=%.1f\n",
                (unsigned)frames, elapsed_ms, (double)frames * 1000.0 / elapsed_ms,
                frames ? (double)drawcalls / frames : 0.0);
        start = now;
        drawcalls = 0;
        frames = 0;
    }
}

/*
 * Preserve the SDL cursor selected by the input module while the game renderer
 * temporarily replaces it with authored cursor content.
 */
static void SCR_UpdateSystemCursor(bool game_cursor_active) {
    static int previous_visibility = -2;

    if (game_cursor_active) {
        if (previous_visibility == -2) {
            previous_visibility = SDL_ShowCursor(SDL_QUERY);
            if (previous_visibility < 0) previous_visibility = SDL_ENABLE;
            SDL_ShowCursor(SDL_DISABLE);
        }
        return;
    }

    if (previous_visibility != -2) {
        SDL_ShowCursor(previous_visibility ? SDL_ENABLE : SDL_DISABLE);
        previous_visibility = -2;
    }
}

static color32_t SCR_CursorTint(void) {
    uint32_t const entnum = cl.hover_entity;

    if (entnum && entnum < MAX_CLIENT_ENTITIES) {
        entityState_t const *state = &cl.ents[entnum].current;
        if (CL_EntityAllowsWorldHover(state)) {
            if (state->flags & EF_HOSTILE) {
                return MAKE(color32_t, 255, 0, 0, 255);
            }
            /* The game's relation decides; an owner check here made shared-control allies yellow. */
            if (state->flags & EF_NEUTRAL) {
                return MAKE(color32_t, 255, 255, 0, 255);
            }
            return MAKE(color32_t, 0, 255, 0, 255);
        }
    }
    return COLOR32_WHITE;
}

static void SCR_DrawCursor(void) {
    int const x = (int)mouse.origin.x, y = (int)mouse.origin.y;
    bool drawn = false;

    /* Loading plaques are non-interactive. Hide both the authored cursor and
     * the native SDL cursor until normal menu/game presentation resumes. */
    if (cl.playerstate.client_ui_state == CLIENT_UI_LOADING) {
        SCR_UpdateSystemCursor(true);
        return;
    }

    if (cls.state == ca_active && (cl.playerstate.rdflags & RDF_NOCURSOR) && CL_GameplayInputReady()) {
        SCR_UpdateSystemCursor(true);
        return;
    }

    /* 1.29.2 shows the building alone while it is placed (docs/games/warcraft-3/cursor-rendering.md). */
    if (CL_PlacementPointer(&(vec2_t){ 0 })) {
        SCR_UpdateSystemCursor(true);
        return;
    }

    if (Cvar_Integer("r_cursor", 0) == 1) {
        drawCursor_t cursor = { .origin = SCR_ScreenToUI(x, y), .scroll = CL_MouseScroll(), .tint = SCR_CursorTint(), .time = CL_RealTime() };
        cursor.hover = cl.hover_entity && cl.hover_entity < MAX_CLIENT_ENTITIES &&
            CL_EntityAllowsWorldHover(&cl.ents[cl.hover_entity].current);
        cursor.hostile = cursor.hover && (cl.ents[cl.hover_entity].current.flags & EF_HOSTILE);
        cursor.friendly = cursor.hover && !(cl.ents[cl.hover_entity].current.flags & (EF_HOSTILE | EF_NEUTRAL));
        cursor.game = cls.state == ca_active;
        uint16_t const model = cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_INTERACTIONL];
        uint16_t const image = cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_IMAGE];
        cursor.model = cursor.game && model ? CL_Model(model) : NULL;
        cursor.skin = cursor.game && image ? CL_Pic(image) : NULL;
        cursor.interaction = cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_INTERACTION];
        if (!CL_GameplayInputReady() || CL_MouseCaptured()) {
            cursor.interaction = 0;
            cursor.hover = false;
            cursor.skin = NULL;
        }
        drawn = re.DrawCursor(&cursor);
    }
    SCR_UpdateSystemCursor(drawn);
}

void SCR_BeginLoadingPlaque(void) {
    if (cls.disable_screen)
        return;
    if (cls.state == ca_disconnected)
        return;
    if (cls.key_dest == key_console)
        return;
    SCR_UpdateScreen(0);
    cls.disable_screen = SDL_GetTicks();
    cls.disable_servercount = -1;
}

void SCR_EndLoadingPlaque(void) {
    Sys_UpdateLoadingPresentation(false, 1.0f, true);
    cls.disable_screen = 0;
}

/* The overlay covers the scene's width between the game's view-blend edges. Fix (#949): it covered the whole
 * window, so a picture's lower part lay behind the console, where 1.29.2 fits it above it. */
rect_t SCR_ViewBlendRect(rect_t const *scene) {
    float const k = scene->h / UI_BASE_HEIGHT, top = UI_VIEW_BLEND_TOP * k;
    return MAKE(rect_t, scene->x, scene->y + top, scene->w, UI_VIEW_BLEND_BOTTOM * k - top);
}

/* Server-authored screen overlay: the textured filter wins; cinefade is the
 * untextured black overlay for games that only publish a fade alpha.
 * Fix (#1349): the quad covered the picture's band only, so on a window wider than the HUD root the world beside the
 * console and the upper bar stayed lit under a dialog's dim or a fade. It now covers the whole scene, and the texture
 * coordinates run on past the band's edges, so the picture still spans the band and its edge rows clamp (or repeat,
 * as the filter's wrap says) where the world shows above and below it. Inside the root the HUD and the world mask
 * still cover those rows. */
void SCR_SetupViewBlend(viewDef_t *view, player_t const *ps, texture_t const *const *pics) {
    uint32_t const image = ps->cinefilter_image;
    rect_t const scene = CL_Canvas()->scene, band = SCR_ViewBlendRect(&scene);
    box2_t const uv = ps->cinefilter_color.a > 0 ? ps->cinefilter_uv : MAKE(box2_t, .max = { 1, 1 });
    float const dv = (uv.max.y - uv.min.y) / band.h;

    view->blend.texture = NULL;
    view->blend.color = MAKE(color32_t, 0, 0, 0, 0);
    view->blend.mode = BLEND_MODE_BLEND;
    view->blend.uv = MAKE(rect_t, uv.min.x, uv.min.y - (band.y - scene.y) * dv, uv.max.x - uv.min.x, scene.h * dv);
    view->blend.wrap = TEXMAP_FLAG_NONE;
    view->blend.rect = scene;
    if (ps->cinefilter_color.a > 0) {
        view->blend.texture = image > 0 && image < MAX_IMAGES ? pics[image] : NULL;
        view->blend.color = ps->cinefilter_color;
        view->blend.mode = (BLEND_MODE)ps->cinefilter_blendmode;
        view->blend.wrap = (TEXMAP_FLAGS)(ps->cinefilter_texmapflags & TEXMAP_FLAG_WRAP_UV);
    } else if (ps->cinefade > 0) {
        view->blend.color.a = (uint8_t)(MIN(ps->cinefade, 1.0f) * 255);
    }
}

static bool SCR_LayoutLayerVisible(uint32_t layer);

/* A RDF_FILL_SCISSOR world covers the whole window so the map shows beside a centred HUD root, but inside the root
 * only the camera image shows, as before: the bands above and below it stay black, so the console's transparent
 * holes never show terrain.  At 4:3 the root is the whole scene and the window looks as it always did.
 * Fix (#2978): the letterbox layer's bars are see-through as well and reach both window sides, and they stand on black
 * too. The bands went with the console that layer replaces, so the map showed through the bars and lit them up. */
void SCR_DrawWorldMask(void) {
    bool const letterbox = SCR_LayoutLayerVisible(LAYER_CINEMATIC);
    rect_t const root = letterbox ? CL_Canvas()->scene : SCR_LayoutSceneRect(), view = cl.viewDef.viewport;
    float const k = letterbox ? 1.0f : SCR_HudScale(); /* the backing is as large as the console in front of it */
    float const top = (1.0f - view.y - view.h) * UI_BASE_HEIGHT * k, bottom = UI_BASE_HEIGHT * (1.0f - view.y * k);
    float const width = root.w * k, left = root.x + (root.w - width) * 0.5f;
    if (!(cl.viewDef.rdflags & RDF_FILL_SCISSOR) || (CL_Canvas()->full_width && !letterbox)) return;
    if (letterbox && Cvar_Integer("fs_graphics", 0)) return; /* the Reforged letterbox has no bars (hud/cinematic_look.c) */
    /* The backing belongs to the console it fills in. Fix (#1344): it was kept unless the background layer was
     * hidden, so a view with no console authored at all (a replay through a computer's perspective) or one hidden
     * (an observer's full-screen camera hides both) left black rectangles across an otherwise full-screen world. */
    if (!letterbox && (!SCR_LayoutLayerVisible(LAYER_CONSOLE) || cl.playerstate.uiflags & (1u << LAYER_BACKGROUND))) return;
    re.DrawFill(&MAKE(rect_t, left, 0.0f, width, top), COLOR32_BLACK);
    re.DrawFill(&MAKE(rect_t, left, bottom, width, UI_BASE_HEIGHT - bottom), COLOR32_BLACK);
}

void SCR_DrawScreenField(uint32_t msec) {
    SCR_GamepadBeginUIFrame();
    re.BeginFrame();
    if (CL_MovieActive()) {
        SCR_UpdateSystemCursor(true);
        CL_MovieDraw();
#ifndef BZ_TESTS
        if (CL_ScreenshotReady()) re.Screenshot();
#endif
        re.EndFrame();
        return;
    }
    switch (cls.state) {
    default:
        Com_Error(ERR_FATAL, "SCR_DrawScreenField: bad cls.state");
        break;
    case ca_disconnected:
        if (CL_MenuActive()) menu.Refresh(cl.time);
        break;
    case ca_connecting:
    case ca_connected:
        if (cl.playerstate.client_ui_state == CLIENT_UI_LOADING) SCR_DrawLoadingLayout();
        else if (CL_MenuActive()) menu.Refresh(cl.time);
        break;
    case ca_active:
        if (CL_WindowPresentationActive()) {
            /* Presentation replaces the world view instead of drawing over
             * the last terrain frame. Keep mandatory navigation visible even
             * when the user has disabled the normal HUD with r_hud 0. */
            size2_t const size = re.GetWindowSize();
            rect_t const screen = { 0, 0, size.width, size.height };
            re.DrawFill(&screen, MAKE(color32_t, 0, 0, 0, 255));
            CL_WindowDraw();
        } else {
            V_RenderView();
            CL_DrawPeers(); /* part of the world: the console's see-through places are black over it */
            SCR_DrawWorldMask();
            if (Cvar_Integer("r_hud", 1)) SCR_DrawLayout();
            CL_ReplayDraw();
#ifndef BZ_TESTS
            /* Games without an authored editor layout retain the generic fallback. */
            if (CL_ChatActive() && !cl.layout[LAYER_CLIENT_MESSAGE]) {
                char line[256];
                size2_t const size = re.GetWindowSize();
                snprintf(line, sizeof(line), "> %s_", CL_ChatText());
                re.DrawString(10, (int)(size.height * 0.68f), line, 1);
            }
#endif
        }
        break;
    }

    CON_DrawConsole();
    SCR_ProfileFPS();
    SCR_DrawFPS(msec);
    SCR_DrawApm();

    SCR_GamepadDrawOverlay();

    /* Cursor is deliberately last so it stays above world, HUD, menus and debug text. */
    SCR_DrawCursor();
#ifndef BZ_TESTS
    if (CL_ScreenshotReady()) {
        re.Screenshot();
    }
#endif
    re.EndFrame();
}

void SCR_UpdateLoadingPlaque(void) {
    if (!scr_initialized) return;
    if (!cls.disable_screen) return;
    if (Cvar_Integer("r_norefresh", 0)) return;
    if (cl.playerstate.client_ui_state != CLIENT_UI_LOADING) return;
    SCR_DrawScreenField(0);
    Sys_UpdateLoadingPresentation(true, cl.loading_progress, cl.layout[LAYER_LOADING] != NULL);
}

void SCR_UpdateScreen(uint32_t msec) {
    static int recursive;
    static uint32_t no_refresh_elapsed, no_refresh_frames;

    if (!scr_initialized) {
        return;
    }

    /* Quake-style no-refresh mode preserves input, snapshots, and server work while submitting no screen frame. */
    if (Cvar_Integer("r_norefresh", 0)) {
        if (Cvar_Integer("r_stats", 0)) {
            no_refresh_elapsed += msec; no_refresh_frames++;
            if (no_refresh_elapsed >= 1000) {
                fprintf(stderr, "[R_NOREFRESH] loops=%u\n", (unsigned)((uint64_t)no_refresh_frames * 1000 / no_refresh_elapsed));
                no_refresh_elapsed = 0; no_refresh_frames = 0;
            }
        } else no_refresh_elapsed = no_refresh_frames = 0;
        return;
    }
    no_refresh_elapsed = 0; no_refresh_frames = 0;

    if (cls.disable_screen) {
        static uint32_t waiting_repaint;
        uint32_t const now = SDL_GetTicks();
        /* Finished loading and waiting for the others (or a key): the plaque must show it, and must not give up
         * on the 2-minute guard while a slow player is still loading. Repaint it twice a second. */
        cl.loading_alternate = CL_LoadingShowsAlternateText(now);
        if (cl.loading_alternate) {
            if (now - waiting_repaint >= 500) {
                waiting_repaint = now;
                SCR_UpdateLoadingPlaque();
            }
            return;
        }
        if (now - cls.disable_screen > 120000) {
            cls.disable_screen = 0;
            fprintf(stderr, "Loading plaque timed out.\n");
        }
        return;
    }

    if (++recursive > 2) {
        Com_Error(ERR_FATAL, "SCR_UpdateScreen: recursively called");
    }
    recursive = 1;

    SCR_DrawScreenField(msec);

    recursive = 0;
}

/* --------------------------------------------------------------------------
 * Layout system — server-authored UI frame rendering and hit testing.
 * Previously in cl_unit_layout.c; merged here because the "unit_" prefix
 * was misleading — this is general-purpose layout, not unit-specific.
 * -------------------------------------------------------------------------- */


static void SCR_GamepadDrawOverlay(void);
static cstring_t active_tooltip = NULL;
static rect_t active_tooltip_source; /* the hovered frame that owns active_tooltip, where a brief tooltip goes */

#define GAMEPAD_RADIAL_SLOTS 10
#define GAMEPAD_RADIAL_PAGES 6
#define GAMEPAD_NAV_MAX 512
#define GAMEPAD_QUEUE_MAX 16
#define GAMEPAD_NAV_MIN_STEP 0.005f // virtual-canvas units; ignores pixel-rounding jitter at the focused button
static bool layout_current_window;
static void SCR_GamepadCaptureFrame(uiFrame_t const *frame);
static void SCR_PadCardBegin(void);
/* Presentation caches are rebuilt from the game's real clickable frames each
 * draw. The client does not invent abilities, prices, or enabled state. */
typedef struct {
    uiFrame_t frame;
    uiFrame_t autocast_sparkle;
    char command[CMDARG_LEN * 2];
    uiCommandButton_t command_state;
    float authored_icon_px;
    uint32_t sparkle_layer;
    bool lit, present, sparkle_present;
} gamepadRadialItem_t;
/* Keep the exact WC3 tooltip presenter (backdrop, font, wrapping) associated
 * with the command bar so radial focus can render the same authored tooltip. */
typedef struct {
    uiFrame_t frame;
    uiTooltip_t payload;
    rect_t rect;
    bool present;
} gamepadRadialTooltip_t;
static gamepadRadialTooltip_t gamepad_radial_tooltip;
/* A HUD layer's tooltip frame, copied (SCR_Frame decodes into scratch the next layer reuses) and drawn after every
 * layer, so a script panel drawn over that layer cannot cover it. */
static gamepadRadialTooltip_t layer_tooltip;
static uint32_t layer_tooltip_layer;
static gamepadRadialItem_t gamepad_radial[GAMEPAD_RADIAL_PAGES][GAMEPAD_RADIAL_SLOTS];
static struct { vec2_t center; bool modal; } gamepad_nav[GAMEPAD_NAV_MAX];
static uint32_t gamepad_nav_count;
static struct {
    vec2_t center;
    uint32_t entity, row, column, columns;
    bool focused;
} gamepad_status_cells[MAX_SELECTED_ENTITIES];
static uint32_t gamepad_status_cell_count, gamepad_status_entity;
static struct { vec2_t center; uint32_t row; } gamepad_hero_cells[MAX_LAYOUT_OBJECTS];
static uint32_t gamepad_hero_cell_count, gamepad_hero_index;
static vec2_t gamepad_queue_cells[GAMEPAD_QUEUE_MAX];
static uint32_t gamepad_queue_cell_count, gamepad_queue_index;
void SCR_SetGamepadBuildQueueTargets(vec2_t const *targets, uint32_t count) {
    gamepad_queue_cell_count = MIN(count, GAMEPAD_QUEUE_MAX);
    if (targets && gamepad_queue_cell_count)
        memcpy(gamepad_queue_cells, targets, gamepad_queue_cell_count * sizeof(*targets));
}
static bool gamepad_panel_cursor_hero;
static struct {
    uint32_t clickable, command_buttons, missing_art, unsupported, invalid_position;
    uint32_t duplicate, captured;
    uint32_t last_report_ms;
} gamepad_radial_diag;
static bool gamepad_radial_open, gamepad_selection_visible;
static int gamepad_radial_page, gamepad_radial_sector = -1;
static vec2_t gamepad_selection_center;
static float gamepad_selection_radius;
static char local_notification[128];
static uint32_t local_notification_end_ms;

static font_t const *SCR_LocalNotificationFont(void) {
    font_t const *fallback = NULL;
    FOR_LOOP(i, MAX_FONTSTYLES) {
        font_t const *font = CL_Font(i);
        cstring_t spec = cl.configstrings[CS_FONTS + i];
        cstring_t size = spec ? strchr(spec, ',') : NULL;
        if (!font) continue;
        if (!fallback) fallback = font;
        if (size && !strcmp(size + 1, "10")) return font;
    }
    return fallback;
}

void SCR_ShowLocalNotification(cstring_t text) {
    if (!text || !*text) {
        local_notification[0] = '\0';
        local_notification_end_ms = 0;
        return;
    }
    strlcpy(local_notification, text, sizeof(local_notification));
    local_notification_end_ms = SDL_GetTicks() + 2000;
}

void SCR_GamepadBeginUIFrame(void) {
    gamepad_nav_count = 0;
    gamepad_status_cell_count = 0;
    gamepad_hero_cell_count = 0;
    gamepad_queue_cell_count = 0;
    SCR_PadCardBegin();
    memset(gamepad_radial, 0, sizeof(gamepad_radial));
    memset(&gamepad_radial_tooltip, 0, sizeof(gamepad_radial_tooltip));
    memset(&gamepad_radial_diag, 0, offsetof(typeof(gamepad_radial_diag), last_report_ms));
}

static bool SCR_GamepadStatusCellScreenPosition(uint32_t index, vec2_t *position) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (!position || index >= gamepad_status_cell_count || canvas->scene.w <= 0.0f ||
        canvas->scene.h <= 0.0f || canvas->window.width <= 0.0f || canvas->window.height <= 0.0f)
        return false;
    position->x = gamepad_status_cells[index].center.x * canvas->window.width / canvas->scene.w;
    position->y = gamepad_status_cells[index].center.y * canvas->window.height / canvas->scene.h;
    return true;
}

static bool SCR_GamepadHeroCellScreenPosition(uint32_t index, vec2_t *position) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (!position || index >= gamepad_hero_cell_count || canvas->scene.w <= 0.0f ||
        canvas->scene.h <= 0.0f || canvas->window.width <= 0.0f || canvas->window.height <= 0.0f)
        return false;
    position->x = gamepad_hero_cells[index].center.x * canvas->window.width / canvas->scene.w;
    position->y = gamepad_hero_cells[index].center.y * canvas->window.height / canvas->scene.h;
    return true;
}

bool SCR_GamepadStatusPanelCursor(vec2_t *position) {
    if (!gamepad_status_cell_count) return false;
    uint32_t index = 0;
    FOR_LOOP(i, gamepad_status_cell_count) {
        if (gamepad_status_cells[i].focused) { index = i; break; }
    }
    gamepad_status_entity = gamepad_status_cells[index].entity;
    gamepad_panel_cursor_hero = false;
    return SCR_GamepadStatusCellScreenPosition(index, position);
}

bool SCR_GamepadBuildQueueCursor(vec2_t *position) {
    if (!position || !gamepad_queue_cell_count) return false;
    gamepad_queue_index = 0;
    uiCanvas_t const *canvas = CL_Canvas();
    if (canvas->scene.w <= 0.0f || canvas->scene.h <= 0.0f ||
        canvas->window.width <= 0.0f || canvas->window.height <= 0.0f) return false;
    position->x = gamepad_queue_cells[0].x * canvas->window.width / canvas->scene.w;
    position->y = gamepad_queue_cells[0].y * canvas->window.height / canvas->scene.h;
    return true;
}

bool SCR_GamepadBuildQueueMove(int direction, vec2_t *position) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (!position || !gamepad_queue_cell_count || direction < 0 || direction > 3 ||
        canvas->scene.w <= 0.0f || canvas->scene.h <= 0.0f ||
        canvas->window.width <= 0.0f || canvas->window.height <= 0.0f) return false;
    float best = 1e30f;
    uint32_t next = gamepad_queue_index;
    FOR_LOOP(i, gamepad_queue_cell_count) {
        if (i == gamepad_queue_index) continue;
        float const dx = gamepad_queue_cells[i].x - gamepad_queue_cells[gamepad_queue_index].x;
        float const dy = gamepad_queue_cells[i].y - gamepad_queue_cells[gamepad_queue_index].y;
        float const parallel = direction == 0 ? -dy : direction == 1 ? dx :
                               direction == 2 ? dy : -dx;
        if (parallel <= 0.001f) continue;
        float const orthogonal = (direction & 1) ? dy : dx;
        /* Prefer targets on the same visual row/column, but allow crossing
         * between the raised active slot and the waiting row. */
        float const score = parallel + 2.5f * fabsf(orthogonal);
        if (score < best) { best = score; next = i; }
    }
    gamepad_queue_index = next;
    position->x = gamepad_queue_cells[gamepad_queue_index].x * canvas->window.width / canvas->scene.w;
    position->y = gamepad_queue_cells[gamepad_queue_index].y * canvas->window.height / canvas->scene.h;
    return true;
}

bool SCR_GamepadStatusPanelMove(int direction, vec2_t *position) {
    if (direction < 0 || direction > 3) return false;
    if (gamepad_panel_cursor_hero) {
        uint32_t index = gamepad_hero_index;
        if (!gamepad_hero_cell_count) gamepad_panel_cursor_hero = false;
        else {
            index = MIN(index, gamepad_hero_cell_count - 1);
        }
        if (gamepad_panel_cursor_hero && (direction == 0 || direction == 2)) {
            if (direction == 0 && index > 0) index--;
            else if (direction == 2 && index + 1 < gamepad_hero_cell_count) index++;
            else if (gamepad_status_cell_count) {
                uint32_t row = direction == 0
                    ? (gamepad_status_cell_count - 1) / gamepad_status_cells[0].columns : 0;
                uint32_t first = row * gamepad_status_cells[0].columns;
                uint32_t last = MIN(first + gamepad_status_cells[0].columns, gamepad_status_cell_count);
                uint32_t next = first;
                float best = 1e30f;
                FOR_LOOP(i, last - first) {
                    float dx = gamepad_status_cells[first + i].center.x - gamepad_hero_cells[index].center.x;
                    if (dx * dx < best) { best = dx * dx; next = first + i; }
                }
                gamepad_status_entity = gamepad_status_cells[next].entity;
                gamepad_panel_cursor_hero = false;
                return SCR_GamepadStatusCellScreenPosition(next, position);
            }
        }
        if (gamepad_panel_cursor_hero) {
            gamepad_hero_index = index;
            return SCR_GamepadHeroCellScreenPosition(index, position);
        }
    }
    if (!gamepad_status_cell_count) return false;
    uint32_t index = 0;
    bool found = false;
    FOR_LOOP(i, gamepad_status_cell_count) {
        if (gamepad_status_cells[i].entity == gamepad_status_entity) {
            index = i;
            found = true;
            break;
        }
    }
    if (!found) FOR_LOOP(i, gamepad_status_cell_count) {
        if (gamepad_status_cells[i].focused) { index = i; found = true; break; }
    }
    uint32_t columns = 1;
    /* numcolumns is retained with each captured cell row via the same panel's
     * row/column indices, so vertical moves preserve the current column. */
    uint32_t row = gamepad_status_cells[index].row;
    uint32_t column = gamepad_status_cells[index].column;
    uint32_t next = index;
    if (direction == 1) {
        uint32_t row_start = row * gamepad_status_cells[index].columns;
        uint32_t row_end = MIN(row_start + gamepad_status_cells[index].columns,
                               gamepad_status_cell_count);
        if (index + 1 < row_end) next = index + 1;
    } else if (direction == 3) {
        uint32_t row_start = row * gamepad_status_cells[index].columns;
        if (index > row_start) next = index - 1;
    }
    else {
        columns = gamepad_status_cells[index].columns;
        uint32_t last_row = (gamepad_status_cell_count - 1) / columns;
        if (direction == 0 && row == 0 && gamepad_hero_cell_count) {
            uint32_t hero = gamepad_hero_cell_count - 1;
            gamepad_hero_index = hero;
            gamepad_panel_cursor_hero = true;
            return SCR_GamepadHeroCellScreenPosition(hero, position);
        }
        if (direction == 2 && row == last_row && gamepad_hero_cell_count) {
            gamepad_hero_index = 0;
            gamepad_panel_cursor_hero = true;
            return SCR_GamepadHeroCellScreenPosition(0, position);
        }
        uint32_t target_row = direction == 0 ? (row ? row - 1 : row) : row + 1;
        uint32_t target_index = target_row * columns + column;
        if (target_index < gamepad_status_cell_count) next = target_index;
        else if (direction == 2 && target_row * columns < gamepad_status_cell_count)
            next = gamepad_status_cell_count - 1;
    }
    gamepad_status_entity = gamepad_status_cells[next].entity;
    return SCR_GamepadStatusCellScreenPosition(next, position);
}

void SCR_GamepadRadialOpen(void) {
    gamepad_radial_open = true;
    gamepad_radial_page = 0;
    gamepad_radial_sector = -1;
}
void SCR_GamepadRadialCancel(void) { gamepad_radial_open = false; gamepad_radial_sector = -1; }
bool SCR_GamepadRadialActive(void) { return gamepad_radial_open; }
void SCR_GamepadRadialNextPage(void) {
    if (!gamepad_radial_open) return;
    int pages = 1;
    FOR_LOOP(i, GAMEPAD_RADIAL_PAGES) FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS)
        if (gamepad_radial[i][slot].present) pages = MAX(pages, (int)i + 1);
    gamepad_radial_page = (gamepad_radial_page + 1) % pages;
}
void SCR_GamepadRadialSetAxis(float x, float y) {
    if (!gamepad_radial_open) return;
    float magnitude = x * x + y * y;
    if (magnitude < 0.09f) { gamepad_radial_sector = -1; return; }
    /* Cardinal directions select sector centers: up=0 (12 o'clock), down=5
     * (6 o'clock), right=2/3 and left=7/8. Diagonals choose nearest center. */
    float angle = atan2f(x, -y);
    if (angle < 0) angle += 2.0f * (float)M_PI;
    gamepad_radial_sector = ((int)floorf(angle * GAMEPAD_RADIAL_SLOTS /
                         (2.0f * (float)M_PI) + 0.5f)) % GAMEPAD_RADIAL_SLOTS;
}

static bool SCR_GamepadRadialOwnsSparkle(uint32_t frame_number) {
    FOR_LOOP(page, GAMEPAD_RADIAL_PAGES) FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS) {
        gamepadRadialItem_t const *item = &gamepad_radial[page][slot];
        if (item->sparkle_present && item->autocast_sparkle.number == frame_number) return true;
    }
    return false;
}
void SCR_GamepadSelectionCircle(vec2_t center, float radius, bool visible) {
    gamepad_selection_center = center;
    gamepad_selection_radius = radius;
    gamepad_selection_visible = visible;
}

bool SCR_GamepadNavigate(int direction, vec2_t from, vec2_t *to) {
    bool found = false;
    bool wrapped = false;
    float best = 1e30f;
    float wrap_best = 1e30f;
    uint32_t wrap_index = 0;
    bool modal = CL_WindowModalActive() || SCR_LayoutModalActive();
    if (layout_current_window) {
        gamepad_nav_count = 0;
        for (uint32_t i = 0; i < SCR_NumFrames(); ++i) {
            uiFrame_t const *frame = SCR_Frame(i);
            if (!frame || !SCR_LayoutFrameHasClickCommand(frame)) continue;
            rect_t const *rect = SCR_LayoutRect(frame);
            /* A frame of no size is there for its hotkey alone (a window's own key): the stick stopped on it. */
            if (!rect || rect->w <= 0.001f || rect->h <= 0.001f) continue;
            if (gamepad_nav_count < GAMEPAD_NAV_MAX) {
                gamepad_nav[gamepad_nav_count++] = (typeof(*gamepad_nav)) {
                    { rect->x + rect->w * 0.5f, rect->y + rect->h * 0.5f }, true };
            }
        }
    }
    FOR_LOOP(i, gamepad_nav_count) {
        float dx = gamepad_nav[i].center.x - from.x;
        float dy = gamepad_nav[i].center.y - from.y;
        float parallel = direction == 0 ? -dy : direction == 1 ? dx :
                         direction == 2 ? dy : -dx;
        float orthogonal = (direction & 1) ? dy : dx;
        if (modal && !gamepad_nav[i].modal) continue;
        if (parallel < -GAMEPAD_NAV_MIN_STEP) {
            float const score = -parallel + 2.5f * fabsf(orthogonal);
            if (score < wrap_best) { wrap_best = score; wrap_index = i; }
            continue;
        }
        if (parallel <= GAMEPAD_NAV_MIN_STEP) continue;
        float score = parallel + 2.5f * fabsf(orthogonal);
        if (score < best) {
            best = score; *to = gamepad_nav[i].center; found = true;
        }
    }
    if (!found && wrap_best < 1e30f) {
        *to = gamepad_nav[wrap_index].center;
        found = wrapped = true;
    }
    return found;
}

static handle_t layout_layers[MAX_LAYOUT_LAYERS];
static texture_t *layout_dynamic_pics[MAX_DYNAMIC_IMAGES];
static char layout_dynamic_pic_names[MAX_DYNAMIC_IMAGES][512];
static uint32_t layout_dynamic_pic_cursor;
static bool layout_left_down;
/* Captured identity is layer+frame, since frame numbers repeat across layers. */
static uint32_t layout_press_frame, layout_press_layer;
static uint32_t layout_right_press_frame, layout_right_press_layer;
static char layout_held_command[CMDARG_LEN * 2];
static uint32_t layout_hovered_number;
static uint32_t layout_hovered_layer;
static bool layout_hover_dirty;
static uint32_t layout_current_layer;
static handle_t layout_hovered;
static handle_t layout_current;
static uintptr_t layout_current_window_camera_namespace;

/* Project a world point through the active camera into the virtual UI canvas.
 * The world scissor is authoritative: callers should not turn an off-screen
 * world event into a HUD notification pinned to the nearest edge. */
bool SCR_ProjectWorldPoint(vec3_t const *point, vec2_t *screen) {
    float const *m;
    float cx, cy, cw, vx, vy;

    if (!point || !screen) return false;
    m = cl.viewDef.viewProjectionMatrix.v;
    cx = m[0] * point->x + m[4] * point->y + m[8] * point->z + m[12];
    cy = m[1] * point->x + m[5] * point->y + m[9] * point->z + m[13];
    cw = m[3] * point->x + m[7] * point->y + m[11] * point->z + m[15];
    if (cw <= 0.0001f) return false;
    vx = cl.viewDef.viewport.x + (cx / cw * 0.5f + 0.5f) * cl.viewDef.viewport.w;
    vy = cl.viewDef.viewport.y + (cy / cw * 0.5f + 0.5f) * cl.viewDef.viewport.h;
    if (vx < cl.viewDef.scissor.x || vx > cl.viewDef.scissor.x + cl.viewDef.scissor.w ||
        vy < cl.viewDef.scissor.y || vy > cl.viewDef.scissor.y + cl.viewDef.scissor.h) return false;
    *screen = MAKE(vec2_t, vx * SCR_UICanvasWidth(), (1.0f - vy) * UI_BASE_HEIGHT);
    return true;
}

/* Entity-context layouts use a server-authored tree rooted at the client-projected model top. */
bool SCR_LayoutWorldHoverRoot(rect_t *root) {
    entityState_t const *ent = SCR_LayoutContextEntity();
    vec3_t top;
    vec2_t screen;

    if (!root || !ent) return false;
    FOR_LOOP(i, cl.viewDef.num_entities) {
        if (cl.viewDef.entities[i].number != cl.hover_entity) continue;
        if (!re.GetEntityOverheadPosition(&cl.viewDef.entities[i], &top)) return false;
        if (!SCR_ProjectWorldPoint(&top, &screen)) return false;
        *root = MAKE(rect_t, screen.x, screen.y, 0, 0);
        return true;
    }
    return false;
}

static rect_t get_uvrect(uint8_t const *tc) {
    return (rect_t){ tc[0], tc[2], tc[1]-tc[0], tc[3]-tc[2] };
}

static texture_t const *SCR_LayoutGetDynamicTexture(cstring_t resource) {
    if (!resource || !*resource || !strcmp(resource, " ")) return NULL;

    uint32_t slot = MAX_DYNAMIC_IMAGES;
    FOR_LOOP(i, MAX_DYNAMIC_IMAGES) {
        if (layout_dynamic_pics[i] && !strcmp(layout_dynamic_pic_names[i], resource))
            return layout_dynamic_pics[i];
        if (!layout_dynamic_pics[i] && slot == MAX_DYNAMIC_IMAGES)
            slot = i;
    }
    if (slot == MAX_DYNAMIC_IMAGES) {
        slot = layout_dynamic_pic_cursor++ % MAX_DYNAMIC_IMAGES;
        SAFE_DELETE(layout_dynamic_pics[slot], re.ReleaseTexture);
        layout_dynamic_pic_names[slot][0] = '\0';
    }
    layout_dynamic_pics[slot] = re.LoadTexture(resource);
    if (!layout_dynamic_pics[slot]) return NULL;
    snprintf(layout_dynamic_pic_names[slot], sizeof(layout_dynamic_pic_names[slot]), "%s", resource);
    return layout_dynamic_pics[slot];
}

static rect_t scale_rect(rect_t const *r, float f) {
    float dx = r->w * (1-f), dy = r->h * (1-f);
    return (rect_t){ r->x + dx/2, r->y + dy/2, r->w - dx, r->h - dy };
}

/* A HUD draw can emit several command buttons (and nested window overlays).
 * Resolve its first selected entity once. The cache is deliberately scoped to
 * drawing, not cl.time: an unrelated draw or a new snapshot must never inherit
 * a stale selection, including a cached NULL result. */
static struct {
    uint32_t depth;
    bool resolved;
    entityState_t const *entity;
} layout_selected_cache;

static void SCR_BeginSelectedEntityDraw(void) {
    if (!layout_selected_cache.depth++) {
        layout_selected_cache.resolved = false;
        layout_selected_cache.entity = NULL;
    }
}

static void SCR_EndSelectedEntityDraw(void) {
    if (!--layout_selected_cache.depth) {
        layout_selected_cache.resolved = false;
        layout_selected_cache.entity = NULL;
    }
}

static entityState_t const *SCR_LayoutSelectedEntity(void) {
    entityState_t const *selected = NULL;
    if (layout_selected_cache.depth && layout_selected_cache.resolved)
        return layout_selected_cache.entity;

    if (cl.snapshot_selection_valid && cl.num_entities == MAX_CLIENT_ENTITIES) {
        if (cl.first_selected < cl.num_entities && (cl.ents[cl.first_selected].current.renderfx & RF_SELECTED))
            selected = &cl.ents[cl.first_selected].current;
    } else {
        FOR_LOOP(i, cl.num_entities) {
            entityState_t const *ent = &cl.ents[i].current;
            if (ent->renderfx & RF_SELECTED) {
                selected = ent;
                break;
            }
        }
    }
    if (layout_selected_cache.depth) {
        layout_selected_cache.entity = selected;
        layout_selected_cache.resolved = true;
    }
    return selected;
}

void SCR_LayoutDrawSegmentedStatusbar(uiFrame_t const *frame, rect_t const *screen) {
    entityState_t const *ent;
    uint32_t count, capacity;
    float gap, width;
    rect_t const uv = { 0, 0, 1, 1 };

    if (!frame || !screen || !SCR_LayoutEntityContextActive()) return;
    ent = SCR_LayoutContextEntity();
    if (!ent || frame->stat >= ENT_STAT_COUNT || !frame->tex.index) return;
    count = EntityCargoCount(ent->stats[frame->stat]);
    capacity = EntityCargoCapacity(ent->stats[frame->stat]);
    if (!capacity) return;
    count = MIN(count, capacity);

    /* Segmented status bars use the primary art for filled slots and optional
     * secondary art for empty slots, in the colour that tex.coord holds (RGBA;
     * all zero is white). Capacity owns the slot geometry even when the current
     * count is zero. */
    uint8_t const *tint = frame->tex.coord;
    color32_t const empty = tint[0] | tint[1] | tint[2] | tint[3]
        ? MAKE(color32_t, tint[0], tint[1], tint[2], tint[3]) : COLOR32_WHITE;
    gap = MAX(0.0f, frame->value);
    width = (screen->w - gap * (float)(capacity - 1)) / (float)capacity;
    if (width <= 0.0f) return;

    FOR_LOOP(i, capacity) {
        bool const occupied = i < count;
        RESOURCE const image = occupied ? frame->tex.index : frame->tex.index2;
        rect_t segment = *screen;
        if (!image) continue;
        segment.x += (float)i * (width + gap);
        segment.w = width;
        re.DrawImage(CL_Pic(image), &segment, &uv, occupied ? frame->color : empty);
    }
}

/* The game sends compact, authorized HUD vitals independently of world
 * snapshots. A controlled Hero can be out of sight without disappearing from
 * the shortcut HUD or revealing its world coordinates. */
static bool SCR_LayoutStatusbarValue(uiFrame_t const *frame, float *value) {
    if (!(frame->flagsvalue & UIFLAG_ENTITY_STATUSBAR)) {
        *value = frame->value;
        SCR_LayoutContextValue(frame->stat, value);
        return true;
    }
    if (frame->stat != ENT_HEALTH && frame->stat != ENT_MANA) return false;
    if (frame->value < 1.0f || frame->value >= MAX_CLIENT_ENTITIES) return false;
    uint32_t const number = (uint32_t)frame->value;
    if ((float)number != frame->value) return false;
    if (!cl.ui_entity_stats[number].valid) return false;
    if (frame->stat == ENT_MANA && !cl.ui_entity_stats[number].has_mana) return false;
    *value = BYTE2FLOAT(frame->stat == ENT_HEALTH ? cl.ui_entity_stats[number].hp : cl.ui_entity_stats[number].mana);
    return true;
}

/* Common health tint used by Warcraft III's percentage-driven life displays.
 * 0% red, 50% yellow, 100% green; interpolate in both halves. */
static color32_t SCR_HealthFractionColor(float fraction) {
    float const ratio = MAX(0.0f, MIN(1.0f, fraction));
    float const red = MIN(1.0f, (1.0f - ratio) * 2.0f);
    float const green = MIN(1.0f, ratio * 2.0f);
    return MAKE(color32_t, (uint8_t)(red * 255.0f + 0.5f),
                (uint8_t)(green * 255.0f + 0.5f), 0, 255);
}
#include "cl_hud_scale.inc"
#include "cl_hud_options.inc"

void SCR_LayoutDrawStatusbar(uiFrame_t const *frame, rect_t const *screen) {
    rect_t const uv = { 0, 0, 255, 255 };
    rect_t screen2 = *screen, uv2 = uv;
    float value;
    if (!SCR_LayoutStatusbarValue(frame, &value)) return;
    color32_t tint = (frame->flagsvalue & UIFLAG_HEALTH_GRADIENT)
        ? SCR_HealthFractionColor(value) : frame->color;
    SCR_LifeBarTeamColor(frame, &tint);
    if (frame->stat == UI_STAT_SELECTION_TIMED_STATUS && Cvar_Integer("ui_layout_debug", 0) >= 3) {
        static int last_bucket = -1;
        int const bucket = (int)(MAX(0.0f, MIN(1.0f, value)) * 20.0f);
        if (bucket != last_bucket || Cvar_Integer("ui_layout_debug", 0) >= 4) {
            fprintf(stderr,
                    "UI_TIMED_STATUS draw frame=%u layer=%u value=%.4f raw=%u rect=(%.4f,%.4f %.4fx%.4f) tex=%u border=%u\n",
                    (unsigned)frame->number, (unsigned)layout_current_layer, value,
                    (unsigned)cl.playerstate.stats[UI_PLAYERSTAT_SELECTION_TIMED_STATUS],
                    screen->x, screen->y, screen->w, screen->h,
                    (unsigned)frame->tex.index, (unsigned)frame->tex.index2);
            last_bucket = bucket;
        }
    }
    screen2.w *= value;
    uv2.w    *= value;
    rect_t const suv2 = Rect_div(&uv2, 0xff);
    re.DrawImage(CL_Pic(frame->tex.index), &screen2, &suv2, tint);
    if (frame->tex.index2 > 0) {
        rect_t const suv = Rect_div(&uv, 0xff);
        re.DrawImage(CL_Pic(frame->tex.index2), screen, &suv, COLOR32_WHITE);
    }
}

void SCR_LayoutDrawTexture(uiFrame_t const *frame, rect_t const *screen) {
    float value = 0;
    bool const has = SCR_LayoutContextValue(frame->stat, &value);
    bool const ctx = SCR_LayoutEntityContextActive() &&
                     (frame->stat == UI_STAT_CONTEXT_HEALTH || frame->stat == UI_STAT_CONTEXT_MANA);
    /* Mana hides by flag so an empty pool still draws the bar; health still
     * drops at value 0 because that snapshot means the unit is dead. */
    if (has ? (value <= 0.0f && frame->stat != UI_STAT_CONTEXT_MANA) : ctx) return;
    if (!frame->tex.index) return;  /* unresolved texture — skip to avoid drawing cl.pics[0] */
    texture_t const *tex = CL_Pic(frame->tex.index);
    if (frame->stat >= MAX_STATS && frame->stat - MAX_STATS < PLAYERTEXT_COUNT) {
        cstring_t resource = cl.playerstate.texts[frame->stat - MAX_STATS];
        texture_t const *dyn = SCR_LayoutGetDynamicTexture(resource);
        if (dyn) tex = dyn;
    }
    if (frame->buffer.data && frame->buffer.size >= sizeof(uiTextureUV_t)) {
        uiTextureUV_t const *uv = frame->buffer.data;
        color32_t color = uv->color.a ? uv->color : frame->color;
        re.DrawImageEx(&MAKE(drawImage_t,
                             .texture = tex,
                             .shader = SHADER_UI,
                             .alphamode = uv->alphamode,
                             .screen = *screen,
                             .uv = MAKE(rect_t, uv->l, uv->t, uv->r - uv->l, uv->b - uv->t),
                             .color = color));
    } else {
        rect_t const uv = get_uvrect(frame->tex.coord);
        rect_t const suv = Rect_div(&uv, 0xff);
        re.DrawImage(tex, screen, &suv, frame->color);
    }
}

static void SCR_LayoutDrawHighlightData(uiHighlight_t const *h, rect_t const *screen) {
    texture_t const *texture;
    if (!h || !screen || !(texture = CL_Pic(h->alphaFile))) return;
    re.DrawImageEx(&MAKE(drawImage_t,
        .texture   = texture,
        .alphamode = h->alphaMode,
        .screen    = *screen,
        .uv        = MAKE(rect_t,0,0,1,1),
        .color     = COLOR32_WHITE,
        .shader    = SHADER_UI));
}

void SCR_LayoutDrawHighlight(uiFrame_t const *frame, rect_t const *screen) {
    SCR_LayoutDrawHighlightData(frame->buffer.data, screen);
}

static bool SCR_LayoutFrameIsHovered(uiFrame_t const *frame);

void SCR_LayoutSimpleButton(uiFrame_t const *frame, rect_t const *screen) {
    uiSimpleButton_t const *b = frame->buffer.data;
    bool const enabled = SCR_LayoutFrameHasClickCommand(frame);
    bool const hovered = SCR_LayoutFrameIsHovered(frame);
    bool const pushed = enabled && hovered && layout_left_down;
    uiSimpleButtonState_t const *state = !enabled ? &b->disabled : pushed ? &b->pushed : &b->normal;
    texture_t const *texture = CL_Pic(state->texture);
    if (!texture) {
        state = &b->normal;
        texture = CL_Pic(state->texture);
    }
    if (texture) {
        rect_t const uv = get_uvrect((uint8_t *)&state->texcoord);
        rect_t const suv = Rect_div(&uv, 0xff);
        re.DrawImage(texture, screen, &suv, COLOR32_WHITE);
    }
    /* An empty label arrives as no text (a map's skin may blank one); the renderer was handed NULL and the game
     * crashed on its first frame. The other text drawers skip it the same way. */
    if (!frame->text) return;
    re.DrawText(&MAKE(drawText_t,
        .rect      = *screen,
        .font      = CL_Font(state->font),
        .text      = frame->text,
        .color     = state->fontcolor,
        .textWidth = screen->w));
}

/* `span`: the width whose repeats are counted, 0 for the rectangle's own (drawBackdrop_t.span). */
static void SCR_LayoutDrawBackdropSpan(color32_t tint, rect_t const *screen, uiBackdrop_t const *bd, float span) {
    texture_t const *background, *edge;
    if (!bd || !screen || screen->w <= 0 || screen->h <= 0) return;
    background = CL_Pic(bd->Background);
    edge = CL_Pic(bd->EdgeFile);
    if (!background && !edge) return;
    re.DrawBackdrop(&MAKE(drawBackdrop_t,
        .screen        = *screen,
        .bg.texture    = background,
        .bg.color      = tint,
        .backgroundSize = bd->BackgroundSize,
        .edge.texture  = edge,
        .edge.color    = tint,
        .corner.flags  = bd->CornerFlags,
        .corner.size   = bd->CornerSize,
        .insets.right  = bd->BackgroundInsets[0],
        .insets.top    = bd->BackgroundInsets[1],
        .insets.bottom = bd->BackgroundInsets[2],
        .insets.left   = bd->BackgroundInsets[3],
        .span          = span,
        .flags = (bd->TileBackground ? DRAW_TILE     : 0)
               | (bd->Mirrored       ? DRAW_MIRRORED : 0)
               | (bd->Opaque         ? DRAW_BG_OPAQUE : 0)));
}

static void SCR_LayoutDrawBackdrop2(color32_t tint, rect_t const *screen, uiBackdrop_t const *bd) {
    SCR_LayoutDrawBackdropSpan(tint, screen, bd, 0);
}

/* A frame that reaches both window sides goes past them by its corner size, so no corner shows, and counts its repeats
 * from the centred HUD root's left side: 1.29.2's two letterbox bars (Warcraft III.exe 0x87ace6, #2978). */
void SCR_LayoutDrawBackdrop(uiFrame_t const *frame, rect_t const *screen) {
    uiBackdrop_t const *bd = frame->buffer.data;
    if (!bd || !(frame->flagsvalue & UIFLAG_EXTEND_WIDESCREEN_X)) {
        SCR_LayoutDrawBackdrop2(frame->color, screen, bd);
        return;
    }
    rect_t const wide = { screen->x - bd->CornerSize, screen->y, screen->w + 2 * bd->CornerSize, screen->h };
    SCR_LayoutDrawBackdropSpan(frame->color, &wide, bd, (screen->w + UI_BASE_WIDTH) / 2 + bd->CornerSize);
}

static bool SCR_LayoutBackdropHasArt(uiBackdrop_t const *bd) {
    return bd && (bd->Background || bd->EdgeFile);
}

static void SCR_LayoutDrawBackdropPart(uiFrame_t const *frame, rect_t const *screen, uiBackdrop_t const *bd) {
    if (SCR_LayoutBackdropHasArt(bd) && screen->w > 0 && screen->h > 0)
        SCR_LayoutDrawBackdrop2(frame->color, screen, bd);
}

/* Sliders with compact cropped textures skip backdrop drawing; FDF scrollbars keep it. */
static bool SCR_LayoutDrawScrollImage(RESOURCE texture, uint8_t const *texcoord, rect_t const *screen) {
    rect_t uv, suv;
    texture_t const *image = CL_Pic(texture);
    if (!image) return false;
    uv = get_uvrect(texcoord); suv = Rect_div(&uv, 0xff);
    re.DrawImage(image, screen, &suv, COLOR32_WHITE);
    return true;
}


static uiFrame_t const *SCR_LayoutTextAreaScrollBar(uiFrame_t const *frame) {
    if (!frame || !frame->number || frame->flags.type != FT_TEXTAREA) return NULL;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *child = SCR_Frame(i);
        if (child && child->parent == frame->number && child->flags.type == FT_SCROLLBAR)
            return child;
    }
    return NULL;
}

/* How a TEXTAREA's text is drawn and measured: its font, top-left, lines its lineheight apart (#965). */
#define SCR_TextAreaLabel(ta) (uiLabel_t){ .font = (ta)->font, .lineheight = (ta)->lineheight, \
    .textalignx = FONT_JUSTIFYLEFT, .textaligny = FONT_JUSTIFYTOP }

static rect_t SCR_LayoutTextAreaView(uiFrame_t const *frame, rect_t const *screen) {
    uiTextArea_t const *ta = frame && frame->buffer.data ? frame->buffer.data : NULL;
    float inset = ta ? ta->inset : 0.0f;
    rect_t view = { screen->x + inset, screen->y + inset,
                  MAX(0.0f, screen->w - inset * 2), MAX(0.0f, screen->h - inset * 2) };
    uiFrame_t const *scrollbar = SCR_LayoutTextAreaScrollBar(frame);
    if (scrollbar) {
        float sw = SCR_LayoutRect(scrollbar)->w;
        if (sw > 0.0f && sw < view.w) view.w = MAX(0.0f, view.w - sw);
    }
    return view;
}

float SCR_LayoutTextAreaMaxScroll(uiFrame_t const *frame) {
    uiTextArea_t const *ta;
    rect_t view;
    drawText_t measure;
    cstring_t value;

    if (!frame || frame->flags.type != FT_TEXTAREA || frame->buffer.size < sizeof(*ta) || !re.GetTextSize)
        return 0.0f;
    ta = frame->buffer.data;
    view = SCR_LayoutTextAreaView(frame, SCR_LayoutRect(frame));
    if (view.w <= 0.0f || view.h <= 0.0f) return 0.0f;
    value = SCR_GetStringValue(frame);
    measure = SCR_GetDrawText(frame, view.w, value ? value : "", &SCR_TextAreaLabel(ta));
    measure.flags |= DRAW_WORD_WRAP;
    return MAX(0.0f, re.GetTextSize(&measure).y - view.h);
}

static int SCR_LayoutListBoxVisibleRows(uiFrame_t const *frame, rect_t const *view) {
    uiListBox_t const *lb;
    float item_height;

    if (!frame || !view || (frame->flags.type != FT_LISTBOX && frame->flags.type != FT_MENU) ||
        !frame->buffer.data || frame->buffer.size < sizeof(uiListBox_t) || view->h <= 0.0f) return 0;
    lb = frame->buffer.data;
    item_height = lb->itemHeight > 0.0f ? lb->itemHeight : 0.018f;
    /* A view authored to hold exactly N rows must not lose the last one to float rounding. */
    return MAX((int)floorf(view->h / item_height + 0.0001f), 1);
}

static int SCR_LayoutListBoxMaxScroll(uiFrame_t const *frame) {
    uiListBox_t const *lb;
    rect_t view;
    int count = 0, visible;

    if (!frame || (frame->flags.type != FT_LISTBOX && frame->flags.type != FT_MENU) || !frame->buffer.data ||
        frame->buffer.size < sizeof(uiListBox_t)) return 0;
    lb = frame->buffer.data;
    view = Rect_inset(SCR_LayoutRect(frame), lb->border);
    if (!strcmp(lb->fetchCommand, "FRAME_ROWS")) {
        FOR_LOOP(i, SCR_NumFrames()) {
            uiFrame_t const *child = SCR_Frame(i);
            if (child && child->parent == frame->number && child->flags.type != FT_SCROLLBAR) count++;
        }
    } else if (frame->text && *frame->text) {
        count = 1;
        for (cstring_t p = frame->text; *p; p++) if (*p == '\n') count++;
    }
    visible = SCR_LayoutListBoxVisibleRows(frame, &view);
    return MAX(count - visible, 0);
}

void SCR_LayoutDrawScrollBar(uiFrame_t const *frame, rect_t const *screen) {
    uiScrollBarImage_t const *art = frame->buffer.size == sizeof(*art) ? frame->buffer.data : NULL;
    uiScrollBar_t const *sb = !art && frame->buffer.size >= sizeof(*sb) ? frame->buffer.data : NULL;
    uiFrame_t const *parent = frame->parent < SCR_NumFrames() ? SCR_Frame(frame->parent) : NULL;
    if ((!art && !sb) || screen->w <= 0 || screen->h <= 0) return;

    if (frame->flags.type == FT_SLIDER) {
        float const fraction = MIN(MAX(frame->value, 0.0f), 1.0f);
        float const thumb_w = MIN(screen->w, MAX(screen->h * UI_PIXEL_ASPECT, 0.010f));
        rect_t thumb = {
            screen->x + (screen->w - thumb_w) * fraction,
            screen->y,
            thumb_w,
            screen->h,
        };
        if (sb) {
            SCR_LayoutDrawBackdropPart(frame, screen, &sb->background);
            SCR_LayoutDrawBackdropPart(frame, &thumb, &sb->thumbButton);
        } else {
            SCR_LayoutDrawScrollImage(art->image[2], art->texcoord, &thumb);
        }
        return;
    }

    if (parent && parent->flags.type == FT_TEXTAREA) {
        if (SCR_LayoutTextAreaMaxScroll(parent) <= 0.0f) return;
        ((uiFrame_t *)frame)->value = parent->value;
    } else if (parent && parent->flags.type == FT_LISTBOX) {
        if (SCR_LayoutListBoxMaxScroll(parent) <= 0) return;
        ((uiFrame_t *)frame)->value = parent->value;
    }

    if (sb) SCR_LayoutDrawBackdropPart(frame, screen, &sb->background);

    /* Equal authored pixel dimensions need a taller Y span in a normalized square UI scene. */
    float bh = MIN(screen->w * UI_PIXEL_ASPECT, screen->h * 0.5f);
    rect_t inc   = MAKE(rect_t, screen->x, screen->y + screen->h - bh, screen->w, bh);
    rect_t dec   = MAKE(rect_t, screen->x, screen->y, screen->w, bh);
    rect_t track = MAKE(rect_t, screen->x, dec.y + dec.h, screen->w, inc.y - (dec.y + dec.h));
    if (art) {
        SCR_LayoutDrawScrollImage(art->image[0], art->texcoord, &inc);
        SCR_LayoutDrawScrollImage(art->image[1], art->texcoord, &dec);
    } else {
        SCR_LayoutDrawBackdropPart(frame, &inc, &sb->incButton);
        SCR_LayoutDrawBackdropPart(frame, &dec, &sb->decButton);
    }
    if (track.h <= 0) return;

#ifdef UI_STRETCHED_SCROLLBAR_THUMB
    float th = MIN(MAX(bh, track.h * 0.25f), track.h);
#else
    float th = MIN(art ? bh : MIN(bh, 0.010f), track.h);
#endif
    float tw = art ? screen->w : MIN(screen->w, 0.010f);
    rect_t thumb = {
        screen->x + (screen->w - tw) * 0.5f,
        /* Slider value zero is the top of a top-origin UI; the old formula inverted it. */
        track.y + (track.h - th) * MIN(MAX(frame->value, 0.0f), 1.0f),
        tw, th
    };
    if (art) SCR_LayoutDrawScrollImage(art->image[2], art->texcoord, &thumb);
    else SCR_LayoutDrawBackdropPart(frame, &thumb, &sb->thumbButton);
}

bool SCR_LayoutFrameHasClickCommand(uiFrame_t const *frame) {
    return frame && !(frame->flagsvalue & UIFRAME_DISABLED) && frame->onclick && *frame->onclick;
}
static bool SCR_LayoutGlueTextButtonIsPushed(uiFrame_t const *frame) {
    /* The left button is global, but the pushed state belongs only to the hovered layout frame. */
    return layout_left_down && SCR_LayoutFrameHasClickCommand(frame) && SCR_LayoutFrameIsHovered(frame);
}
static bool SCR_LayoutFrameIsHovered(uiFrame_t const *frame) {
    if (!frame || frame->number != layout_hovered_number) return false;
    /* Transient windows identify the hovered layout by handle. Persistent HUD
     * layers identify it by layer number; layout_current is also used while
     * drawing those layers, so it must not make ordinary HUD hover look like a
     * window hover. */
    if (layout_hovered)
        return layout_current_window && layout_current == layout_hovered;
    return !layout_current_window && layout_current_layer == layout_hovered_layer;
}

static void SCR_LayoutFormatOnClickCommand(cstring_t src, string_t dst, uint32_t dsz) {
    if (!dst || dsz == 0) return;
    dst[0] = '\0';
    if (!src) return;

    uint32_t out = 0;
    for (uint32_t i = 0; src[i] && out + 1 < dsz; i++) {
        if (src[i] == '{') {
            char name[80]; uint32_t nlen = 0;
            uint32_t j = i + 1;
            while (src[j] && src[j] != '}' && nlen + 1 < sizeof(name))
                name[nlen++] = src[j++];
            if (src[j] == '}') {
                char val[16];
                name[nlen] = '\0';
                snprintf(val, sizeof(val), "%d", 0);
                for (uint32_t k = 0; val[k] && out + 1 < dsz; k++)
                    dst[out++] = val[k];
                i = j;
                continue;
            }
        }
        dst[out++] = src[i];
    }
    dst[out] = '\0';
}

void SCR_LayoutSendFrameCommand(uiFrame_t const *frame) {
    char command[CMDARG_LEN * 2];
    if (!SCR_LayoutFrameHasClickCommand(frame)) return;
    SCR_LayoutFormatOnClickCommand(frame->onclick, command, sizeof(command));
    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
    SZ_Printf(&cls.netchan.message, "%s", command);
}

void SCR_LayoutSetPointer(handle_t layout, uint32_t number, bool down) {
    layout_hovered = layout;
    layout_hovered_number = number;
    layout_left_down = down;
}

void SCR_WindowPrepare(handle_t layout, rect_t const *root) {
    layout_current_window = true;
    layout_current = layout;
    layout_current_window_camera_namespace = 0;
    SCR_ClearWindow(layout);
    if (root) SCR_SetLayoutRoot(root);
}

void SCR_WindowSetCameraNamespace(uintptr_t window_namespace) {
    layout_current_window_camera_namespace = window_namespace;
}

bool SCR_WindowLayoutIsCurrent(handle_t layout) {
    return layout && layout_current_window && layout_current == layout;
}

static void SCR_LayoutCheckBox(uiFrame_t const *frame, rect_t const *screen) {
    uiCheckBox_t const *cb = frame->buffer.data;
    bool const enabled = SCR_LayoutFrameHasClickCommand(frame);
    bool const pushed = enabled && SCR_LayoutFrameIsHovered(frame) && layout_left_down;
    uiBackdrop_t const *bd = enabled
        ? (pushed ? &cb->pushed : &cb->normal)
        : (pushed ? &cb->disabledPushed : &cb->disabled);

    SCR_LayoutDrawBackdrop2(frame->color, screen, bd);
    if (frame->value >= 0.5f)
        SCR_LayoutDrawHighlightData(enabled ? &cb->checked : &cb->disabledChecked, screen);
    if (enabled && SCR_LayoutFrameIsHovered(frame))
        SCR_LayoutDrawHighlightData(&cb->mouseOver, screen);
}

void SCR_LayoutGlueTextButton(uiFrame_t const *frame, rect_t const *screen) {
    uiGlueTextButton_t const *gb = frame->buffer.data;
    bool const enabled = SCR_LayoutFrameHasClickCommand(frame);
    bool const pushed  = SCR_LayoutGlueTextButtonIsPushed(frame);
    uiBackdrop_t const *bd = enabled
        ? (pushed ? &gb->pushed : &gb->normal)
        : (pushed ? &gb->disabledPushed : &gb->disabled);
    SCR_LayoutDrawBackdrop2(frame->color, screen, bd);
}

static void SCR_LayoutDrawGlueTextButtonHighlight(uiFrame_t const *frame, rect_t const *screen) {
    uiGlueTextButton_t const *gb = frame->buffer.data;
    if (frame->buffer.size < sizeof(*gb)) return;
    if (SCR_LayoutFrameHasClickCommand(frame) && SCR_LayoutFrameIsHovered(frame))
        SCR_LayoutDrawHighlightData(&gb->highlight, screen);
}

bool SCR_LayoutScrollTextAreaAt(handle_t layout, vec2_t const *point, int wheel_y) {
    (void)layout;
    if (!point || !wheel_y) return false;
    for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
        uiFrame_t *frame = SCR_Frame(i - 1);
        if (!frame || frame->flags.type != FT_TEXTAREA ||
            !Rect_contains(SCR_LayoutRect(frame), point)) continue;
        if (SCR_LayoutTextAreaMaxScroll(frame) > 0.0f)
            frame->value = MIN(1.0f, MAX(0.0f, frame->value - wheel_y * 0.1f));
        return true;
    }
    return false;
}

static bool SCR_ReadBuildQueueHeader(uiFrame_t const *frame, uiBuildQueue_t *out, uint32_t *count) {
    if (!frame || !frame->buffer.data || frame->buffer.size < sizeof(*out)) return false;
    memcpy(out, frame->buffer.data, sizeof(*out));
    uint32_t const max_items = (frame->buffer.size - (uint32_t)sizeof(*out)) / (uint32_t)sizeof(uiBuildQueueItem_t);
    *count = MIN((uint32_t)out->numitems, max_items);
    return true;
}

static uiBuildQueueItem_t SCR_ReadBuildQueueItem(uiFrame_t const *frame, uint32_t index) {
    uiBuildQueueItem_t item;
    memcpy(&item, (uint8_t const *)frame->buffer.data + sizeof(uiBuildQueue_t) + index * sizeof(item), sizeof(item));
    return item;
}

void SCR_LayoutDrawBuildQueue(uiFrame_t const *frame, rect_t const *scrn) {
    rect_t screen = *scrn;
    rect_t const uv = { 0, 0, 1, 1 };
    uiBuildQueue_t queue;
    uint32_t numitems = 0;
    if (!SCR_ReadBuildQueueHeader(frame, &queue, &numitems) || !numitems) return;
    uiBuildQueueItem_t const head = SCR_ReadBuildQueueItem(frame, 0);
    bool const food_blocked = head.starttime == 0 && head.endtime == 0;
    uint32_t active = food_blocked ? 0 : numitems;
    bool active_paused = false;

    if (!food_blocked) {
        FOR_LOOP(i, numitems) {
            uiBuildQueueItem_t const item = SCR_ReadBuildQueueItem(frame, i);
            if ((item.flags & UI_BUILDQUEUE_ITEM_PAUSED) || cl.time < item.endtime) {
                active = i;
                active_paused = (item.flags & UI_BUILDQUEUE_ITEM_PAUSED) != 0;
                break;
            }
        }
    }
    for (uint32_t i = active + 1; i < numitems; i++) {
        uiBuildQueueItem_t const item = SCR_ReadBuildQueueItem(frame, i);
        if (food_blocked || active_paused || cl.time < item.endtime) {
            re.DrawImage(CL_Pic(item.image), &screen, &uv, frame->color);
            screen.x += queue.itemoffset;
        }
    }
}

static void SCR_LayoutDrawMessageQueue(uiFrame_t const *frame, rect_t const *screen) {
    uiMessageQueue_t const *message = frame->buffer.data;
    rect_t uv = MAKE(rect_t, 0, 0, 0.53125f, 0.6875f);
    if (!message || frame->buffer.size < sizeof(*message)) {
        fprintf(stderr, "SCR_LayoutDrawMessageQueue: invalid payload size %u\n", (unsigned)frame->buffer.size);
        return;
    }
    if (message->flags & UI_MESSAGE_UNREAD) {
        texture_t const *icon = CL_Pic(message->image);
        if (icon) re.DrawImage(icon, screen, &uv, COLOR32_WHITE);
    }
    if (message->flags & UI_MESSAGE_OPEN) {
        rect_t title = MAKE(rect_t, screen->x + 0.04f, screen->y + 0.02f, screen->w - 0.08f, 0.04f);
        rect_t body = MAKE(rect_t, screen->x + 0.06f, screen->y + 0.07f, screen->w - 0.12f, screen->h - 0.09f);
        re.DrawFill(screen, MAKE(color32_t, 10, 8, 5, 245));
        re.DrawText(&MAKE(drawText_t, .font = CL_Font(message->title_font), .text = frame->text,
                          .rect = title, .color = MAKE(color32_t, 255, 215, 120, 255),
                          .textWidth = title.w, .halign = FONT_JUSTIFYCENTER, .valign = FONT_JUSTIFYMIDDLE));
        re.DrawText(&MAKE(drawText_t, .font = CL_Font(message->body_font), .text = frame->tooltip,
                          .rect = body, .color = MAKE(color32_t, 240, 230, 205, 255),
                          .textWidth = body.w, .lineHeight = body.h, .flags = DRAW_WORD_WRAP,
                          .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYTOP));
    }
}

void SCR_LayoutUpdateBuildQueue(uiFrame_t const *frame, rect_t const *screen) {
    uiBuildQueue_t queue;
    uint32_t numitems = 0;
    if (!SCR_ReadBuildQueueHeader(frame, &queue, &numitems)) return;
    uiFrame_t *buildtimer = SCR_Frame(queue.buildtimer);
    uiFrame_t *firstitem  = SCR_Frame(queue.firstitem);

    if (numitems) {
        uiBuildQueueItem_t const head = SCR_ReadBuildQueueItem(frame, 0);
        if (head.starttime == 0 && head.endtime == 0) {
            if (buildtimer) buildtimer->value = 0;
            if (firstitem) firstitem->tex.index = head.image;
            return;
        }
    }
    bool updated = false;
    FOR_LOOP(i, numitems) {
        uiBuildQueueItem_t const item = SCR_ReadBuildQueueItem(frame, i);
        if (item.flags & UI_BUILDQUEUE_ITEM_PAUSED) {
            if (buildtimer) buildtimer->value = MAX(0, MIN(item.progress, 1));
            if (firstitem) firstitem->tex.index = item.image;
            updated = true;
            break;
        }
        if (cl.time < item.endtime) {
            float dur  = item.endtime - item.starttime;
            float elap = cl.time > item.starttime ? (float)(cl.time - item.starttime) : 0;
            float prog = MAX(0, MIN(dur > 0 ? elap / dur : 1, 1));
            if (buildtimer) buildtimer->value  = prog;
            if (firstitem)  firstitem->tex.index = item.image;
            updated = true;
            break;
        }
    }
    /* When cl.time reaches or passes the final item's endtime before the server's completion layout
     * arrives, hold the bar full on that item instead of leaving a freshly decoded bar at 0 (#2785). */
    if (numitems && !updated) {
        uiBuildQueueItem_t const last = SCR_ReadBuildQueueItem(frame, numitems - 1);
        if (buildtimer) buildtimer->value = 1.0f;
        if (firstitem) firstitem->tex.index = last.image;
    }
    (void)screen;
}

#define HP_BAR_HEIGHT_RATIO  0.175f
#define HP_BAR_SPACING_RATIO 0.02f

/* The tiles a selection panel really holds: it says how many, and its payload ends where the host ended it. The drawer
 * took the panel's word and read up to 65535 tiles from behind the payload. */
static uint32_t SCR_MultiselectCount(uiFrame_t const *frame) {
    uiMultiselect_t const *ms = frame->buffer.data;
    if (!ms || frame->buffer.size < sizeof(*ms)) return 0;
    return MIN((uint32_t)ms->numitems, (uint32_t)((frame->buffer.size - sizeof(*ms)) / sizeof(*ms->items)));
}

static uint32_t SCR_LayoutMultiselectEntityAt(uiFrame_t const *frame, vec2_t const *point) {
    if (!frame || frame->flags.type != FT_MULTISELECT || !point) return 0;
    uiMultiselect_t const *ms = frame->buffer.data;
    uint32_t const count = SCR_MultiselectCount(frame);
    if (!count || !ms->numcolumns) return 0;
    FOR_LOOP(i, count) {
        rect_t cell = *SCR_LayoutRect(frame);
        uint32_t column = i % ms->numcolumns;
        uint32_t row = i / ms->numcolumns;

        cell.x += ms->offset.x * column;
        cell.y += ms->offset.y * row;
        if (Rect_contains(&cell, point)) return ms->items[i].entity;
    }
    return 0;
}

/* A selection tile can use the layout's texture slots for portrait and bar frames. */
static void SCR_DrawMultiselectBar(rect_t const *bar, uint16_t texture, uint16_t border,
                                  float fraction, color32_t tint) {
    rect_t const uv = { 0, 0, 1, 1 };
    float const inset = bar->h * 0.14f;
    rect_t const fill = { bar->x + inset, bar->y + inset, (bar->w - inset * 2) * fraction, bar->h - inset * 2 };
    rect_t const progress_uv = { 0, 0, fraction, 1 };
    re.DrawImage(CL_Pic(texture), bar, &uv, COLOR32_BLACK);
    if (fraction > 0) re.DrawImage(CL_Pic(texture), &fill, &progress_uv, tint);
    if (border) re.DrawImage(CL_Pic(border), bar, &uv, COLOR32_WHITE);
}

static void SCR_DrawFramedMultiselectCell(uiFrame_t const *frame, rect_t const *cell,
                                         uiMultiselect_t const *ms, uiMultiselectItem_t const *item) {
    entityState_t const *ent = CL_EntityState(item->entity);
    rect_t const uv = { 0, 0, 1, 1 };
    float const gap = frame->value * 0.28f;
    bool const has_mana = (ent->flags & EF_OVERLAY_MANA) != 0;
    bool const focused = (item->flags & UI_MULTISELECT_ITEM_FOCUSED) != 0;
    rect_t const bounds = { cell->x, cell->y, cell->w, cell->h + (frame->value + gap) * (has_mana ? 2 : 1) };
    rect_t bar = { cell->x, cell->y + cell->h + gap, cell->w, frame->value };
    if (focused && ms->focus_highlight) {
        float const edge = frame->value * 0.56f;
        rect_t const glow = { bounds.x - edge, bounds.y - edge, bounds.w + edge * 2, bounds.h + edge * 2 };
        re.DrawImage(CL_Pic(ms->focus_highlight), &glow, &uv, MAKE(color32_t, 255, 255, 0, 255));
    }
    re.DrawImage(CL_Pic(ms->hp_bar), &bounds, &uv, COLOR32_BLACK);
    re.DrawImage(CL_Pic(item->image), cell, &uv, frame->color);
    re.DrawImage(CL_Pic(frame->tex.index), cell, &uv, COLOR32_WHITE);
    float const hp = BYTE2FLOAT(ent->stats[ENT_HEALTH]);
    SCR_DrawMultiselectBar(&bar, ms->hp_bar, frame->tex.index2, hp, SCR_HealthFractionColor(hp));
    if (has_mana) {
        bar.y += bar.h + gap;
        SCR_DrawMultiselectBar(&bar, ms->mana_bar, frame->tex.index2,
                               BYTE2FLOAT(ent->stats[ENT_MANA]), MAKE(color32_t, 0, 255, 255, 255));
    }
    if (focused) re.DrawImage(CL_Pic(frame->tex.index), &bounds, &uv, COLOR32_WHITE);
}

static void SCR_DrawUnframedMultiselectCell(uiFrame_t const *frame, rect_t const *screen,
                                           uiMultiselect_t const *ms, uiMultiselectItem_t const *item) {
    rect_t uv = { 0, 0, 1, 1 };
    if ((item->flags & UI_MULTISELECT_ITEM_FOCUSED) && ms->focus_highlight) {
        rect_t const highlight = {
            screen->x - screen->w * 0.185f,
            screen->y - screen->h * 0.10f,
            screen->w * 1.37f,
            screen->h * 1.75f
        };
        re.DrawImage(CL_Pic(ms->focus_highlight), &highlight, &uv, MAKE(color32_t, 255, 255, 0, 255));
    }
    re.DrawImage(CL_Pic(item->image), screen, &uv, frame->color);
    entityState_t const *ent = CL_EntityState(item->entity);
    float const hp = BYTE2FLOAT(ent->stats[ENT_HEALTH]);
    float const mana = BYTE2FLOAT(ent->stats[ENT_MANA]);
    rect_t bar = { screen->x, screen->y + screen->h * (1 + HP_BAR_SPACING_RATIO),
                   screen->w * hp, screen->h * HP_BAR_HEIGHT_RATIO };
    uv.w = hp;
    re.DrawImage(CL_Pic(ms->hp_bar), &bar, &uv, SCR_HealthFractionColor(hp));
    uv.w = mana;
    bar.w = screen->w * mana;
    bar.y += screen->h * (HP_BAR_HEIGHT_RATIO + HP_BAR_SPACING_RATIO);
    re.DrawImage(CL_Pic(ms->mana_bar), &bar, &uv, MAKE(color32_t, 0, 255, 255, 255));
}

void SCR_LayoutDrawMultiSelect(uiFrame_t const *frame, rect_t const *scrn) {
    rect_t screen = *scrn;
    uiMultiselect_t const *ms = frame->buffer.data;
    uint32_t column = 0;
    FOR_LOOP(i, SCR_MultiselectCount(frame)) {
        uiMultiselectItem_t const *item = &ms->items[i];
        if (frame->tex.index && frame->value > 0) SCR_DrawFramedMultiselectCell(frame, &screen, ms, item);
        else SCR_DrawUnframedMultiselectCell(frame, &screen, ms, item);
        if (++column >= ms->numcolumns) {
            column   = 0;
            screen.x = SCR_LayoutRect(frame)->x;
            screen.y += ms->offset.y;
        } else {
            screen.x += ms->offset.x;
        }
    }
}

void SCR_LayoutDrawPortrait(uiFrame_t const *frame, rect_t const *at) {
    /* A model's viewport is a share of the window, not of the canvas, so it takes HUD Scale here. */
    rect_t const shown = layout_current_window ? *at : SCR_HudRect(layout_current_layer, at), *screen = &shown;
    float const canvas_w = SCR_UICanvasWidth();
    rect_t const viewport = {
        screen->x / canvas_w,
        (UI_BASE_HEIGHT - screen->y - screen->h) / UI_BASE_HEIGHT,
        screen->w / canvas_w,
        screen->h / UI_BASE_HEIGHT
    };
    model_t const *port = CL_Portrait(frame->tex.index);
    model_t const *draw = port ? port : CL_Model(frame->tex.index);
    char anim[128];
    if (!draw) return;

    renderEntity_t entity = {0};
    entity.model = draw; entity.scale = 1.0f;
    entity.instance_id = layout_current_window
        ? (layout_current_window_camera_namespace
            ? (((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1)) |
               (layout_current_window_camera_namespace << 10) | frame->number)
            : 0)
        : (((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1)) |
           ((uintptr_t)layout_current_layer << 10) | frame->number);
    entity.team = frame->stat;
    entity.flags = RF_NO_SHADOW | RF_NO_FOGOFWAR | RF_PORTRAIT_LIGHTING;
    if (frame->color.a) {
        entity.tint = frame->color;
        entity.tint_valid = true;
    }
    voiceLine_t voice;
    if (CL_PortraitVoice(frame->text, SDL_GetTicks(), anim, sizeof(anim), &voice)) entity.voice = &voice;
    re.SetEntityAnimFrame(draw, anim, &entity);

    viewDef_t vd = {0};
    vd.viewport     = viewport;
    vd.scissor      = viewport;
    vd.rdflags      = RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_NOFOG |
                      RDF_USE_ENTITY_CAMERA | RDF_ISOLATED_PARTICLES | RDF_PORTRAIT;
    vd.num_entities = 1;
    vd.entities     = &entity;
    if (frame->buffer.size == sizeof(uiModel_t)) {
        size2_t size = re.GetWindowSize();
        float aspect = viewport.w * size.width / (viewport.h * size.height);
        /* The layout camera replaces the old radius guess and Stand-name mode switch. */
        M_ModelMatrix(frame->buffer.data, aspect, &vd.viewProjectionMatrix);
        Matrix4_identity(&vd.textureMatrix);
        Matrix4_identity(&vd.lightMatrix);
        vd.rdflags = RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL | RDF_NOFOG | RDF_NOPARTICLES;
    }
    re.RenderFrame(&vd);
}

/* Loading bars are the one client-owned layout value; their art remains server-authored. */
void SCR_LayoutDrawLoadingBar(uiFrame_t const *frame, rect_t const *screen) {
    rect_t fill = *screen, uv = { 0, 0, 255, 255 };
    fill.w *= cl.loading_progress;
    uv.w *= cl.loading_progress;
    rect_t suv = Rect_div(&uv, 0xff);
    /* This frame declares an image. Model and image indices are independent namespaces. */
    re.DrawImage(CL_Pic(frame->tex.index), &fill, &suv, frame->color);
}

static void SCR_LayoutDrawSpriteWithScope(uiFrame_t const *frame, rect_t const *screen,
                                         void const *scope) {
    model_t const *model = CL_Model(frame->tex.index);
    cstring_t anim = (frame->text && *frame->text) ? frame->text : "Stand";
    char sequence_anim[96];
    char phased_anim[96];
    float phase = 0.0f;

    /* Some server-authored sprites need one replicated stat for their
     * normalized animation phase and another for the authored sequence.  The
     * latter is opt-in because frame.value has unrelated meanings for other
     * frame types.  Only explicit #N selectors are rewritten. */
    if ((frame->flagsvalue & UIFLAG_SPRITE_STAT_SEQUENCE) &&
        frame->value > 0.0f && frame->value < (float)MAX_STATS && anim[0] == '#')
    {
        uint32_t const sequence_stat = (uint32_t)frame->value;
        cstring_t marker = strchr(anim, '@');
        if (marker) {
            snprintf(sequence_anim, sizeof(sequence_anim), "#%u%s",
                     (unsigned)cl.playerstate.stats[sequence_stat], marker);
        } else {
            snprintf(sequence_anim, sizeof(sequence_anim), "#%u",
                     (unsigned)cl.playerstate.stats[sequence_stat]);
        }
        anim = sequence_anim;
    }

    /* Sprite phase uses either a normalized snapshot stat or a generic local binding.
     * Loading sprites previously lost their geometry when converted into portrait bars. */
    if (SCR_LayoutContextValue(frame->stat, &phase) || (frame->stat > 0 && frame->stat < MAX_STATS)) {
        cstring_t marker = strchr(anim, '@');
        size_t base_len = marker ? (size_t)(marker - anim) : strlen(anim);
        if (frame->stat > 0 && frame->stat < MAX_STATS)
            phase = (float)cl.playerstate.stats[frame->stat] / (float)UINT16_MAX;

        if (base_len > sizeof(phased_anim) - 16) base_len = sizeof(phased_anim) - 16;
        snprintf(phased_anim, sizeof(phased_anim), "%.*s@%.6f", (int)base_len, anim, phase);
        anim = phased_anim;
    }
    re.DrawSprite(&MAKE(drawSprite_t, .model = model, .anim = anim, .x = screen->x, .y = screen->y,
        .id = frame, .scope = scope));
}

void SCR_LayoutDrawSprite(uiFrame_t const *frame, rect_t const *screen) {
    if (gamepad_radial_open && frame && SCR_GamepadRadialOwnsSparkle(frame->number)) return;
    SCR_LayoutDrawSpriteWithScope(frame, screen,
        layout_current_window ? layout_current : (void *)(uintptr_t)(layout_current_layer + 1));
}

/* Resolve the generic transient command-button alert tint from an absolute client/server clock deadline. */
static color32_t SCR_CommandButtonColor(uiFrame_t const *frame) {
    color32_t color = frame ? frame->color : COLOR32_WHITE;
    uint32_t deadline;
    float phase, pulse;

    if (!frame || !(frame->flagsvalue & UIFLAG_ALERT_RED_PULSE) || frame->value <= 0.0f) return color;
    deadline = (uint32_t)frame->value;
    if ((int32_t)(cl.time - deadline) >= 0) return color;

    phase = (float)(cl.time % (SCR_ALERT_PULSE_HALF_MS * 2)) / (float)SCR_ALERT_PULSE_HALF_MS;
    pulse = 1.0f - fabsf(phase - 1.0f);
    color.g = color.b = (uint8_t)(255.0f - pulse * (255.0f - SCR_ALERT_PULSE_MIN_GB));
    return color;
}

static float SCR_CommandButtonRadialShade(uiFrame_t const *frame) {
    uiCommandButton_t const *state;
    uint32_t duration;

    if (!frame || !(frame->flagsvalue & UIFLAG_RADIAL_SHADE) ||
        frame->buffer.size != sizeof(uiCommandButton_t) || !frame->buffer.data) return 0.0f;
    state = frame->buffer.data;
    duration = (uint32_t)(state->radialEndTime - state->radialStartTime);
    if (!duration || (int32_t)(cl.time - state->radialEndTime) >= 0) return 0.0f;
    if ((int32_t)(cl.time - state->radialStartTime) <= 0) return 1.0f;
    return MIN(1.0f, (float)(uint32_t)(state->radialEndTime - cl.time) / (float)duration);
}

/* The green frame: what the server says the unit does, or the button whose ability runs the unit's move. An autocast that
 * is on has its sprite alone, as in 1.29.2; ours framed it too (#3310). */
static bool SCR_CommandButtonIsLit(uiFrame_t const *frame) {
    if (frame->flagsvalue & UIFLAG_ABILITY_ENGAGED) return true;
    entityState_t const *sel = frame->stat != UINT8_MAX ? SCR_LayoutSelectedEntity() : NULL;
    return sel && sel->ability == frame->stat;
}

#include "cl_gamepad_badge.inc"
#include "cl_gamepad_card.inc"
#include "cl_gamepad_hints.inc"

/* A button's icon and, while it is lit, the picture the game names for that in tex.index2, added over the whole icon.
 * Fix (#3316): the frame was an effect of the button's shader, a pale green that covered the icon's own border, where
 * 1.29.2 adds a texture of its skin and lets the border shine through. A cooldown sweeps over both. */
static void SCR_DrawCommandButtonArt(uiFrame_t const *frame, rect_t const *screen, bool lit) {
    rect_t const uv = get_uvrect(frame->tex.coord);
    float const shade = SCR_CommandButtonRadialShade(frame);
    re.DrawImageEx(&MAKE(drawImage_t,
        .texture      = CL_Pic(frame->tex.index),
        .screen       = *screen,
        .uv           = Rect_div(&uv, 0xff),
        .color        = SCR_CommandButtonColor(frame),
        .shader       = SHADER_COMMANDBUTTON,
        .uRadialShade = shade));
    if (!lit || !frame->tex.index2 || frame->tex.index2 >= MAX_IMAGES) return;
    re.DrawImageEx(&MAKE(drawImage_t,
        .texture      = CL_Pic(frame->tex.index2),
        .screen       = *screen,
        .uv           = { 0, 0, 1, 1 },
        .color        = COLOR32_WHITE,
        .shader       = SHADER_COMMANDBUTTON,
        .alphamode    = BLEND_MODE_ADD,
        .uRadialShade = shade));
}

void SCR_LayoutDrawCommandButton(uiFrame_t const *frame, rect_t const *screen) {
    /* The radial overlay replaces the square command-card grid while open. */
    if (gamepad_radial_open && !(frame->flagsvalue & UIFLAG_GAMEPAD_HUD_SHORTCUT)) return;
    rect_t const scrn = scale_rect(screen, SCR_LayoutFrameIsHovered(frame) && layout_left_down ? 0.875f : 0.925f);
    SCR_DrawCommandButtonArt(frame, &scrn, SCR_CommandButtonIsLit(frame));
    SCR_CommandButtonOptions(frame, &scrn);
    SCR_GamepadBadge(frame, screen);
}

void layout_text(uiFrame_t const *frame, rect_t const *screen, cstring_t text) {
    uiLabel_t const label = SCR_FrameLabel(frame);
    drawText_t dt = SCR_GetDrawText(frame, screen->w, text, &label);
    uiFrame_t const *parent = frame->parent < SCR_NumFrames() ? SCR_Frame(frame->parent) : NULL;
    dt.rect   = *screen;
    dt.flags |= DRAW_WORD_WRAP;
    /* A UILABEL_CLIP text ends at its frame's left and right edges, a letter across them drawn in part (#1345); the
     * clip spans the canvas's height, so it never cuts a line's top, descenders or shadow. */
    if (label.flags & UILABEL_CLIP) {
        dt.flags |= DRAW_CLIP;
        dt.clip = MAKE(rect_t, screen->x, 0.0f, screen->w, UI_BASE_HEIGHT);
    }
    /* A box with UIFLAG_CLIP_CHILDREN draws only the children that fit in it whole: retail 1.29.2's message box drops
     * a message once newer ones push any of its lines out (13 + 4 lines show only the 4). The clip used to cut just the
     * lines outside and keep the rest. */
    if (parent && (parent->flagsvalue & UIFLAG_CLIP_CHILDREN)) {
        rect_t const *box = SCR_LayoutRect(parent), *own = SCR_LayoutRect(frame);
        /* TODO: retail top-aligns a message taller than the box and lets it run on under the console (a 20-line one
         * shows its first lines); here it stays on the box's bottom, cut to the box. */
        if (own->h <= box->h + UI_CLIP_FIT_EPS &&
            (own->y < box->y - UI_CLIP_FIT_EPS || own->y + own->h > box->y + box->h + UI_CLIP_FIT_EPS))
            return;
        dt.flags |= DRAW_CLIP;
        dt.clip = *box;
        /* A tight line advance left the clip at the baseline, cutting off descenders (#1045).
         * Allow the last line its full font height and shadow without changing how many lines fit. */
        if (dt.lineAdvance > 0) {
            float const height = re.GetTextSize(&MAKE(drawText_t, .font = dt.font, .text = "")).y;
            float const shadow = dt.shadowColor.a ? MAX(0.0f, dt.shadowOffset.y) : 0.0f;
            dt.clip.h += MAX(0.0f, height + shadow - dt.lineAdvance);
        }
    }
    re.DrawText(&dt);
}

static void SCR_LayoutApplyPushedTextOffset(uiFrame_t const *frame, rect_t *screen) {
    if (frame->parent >= SCR_NumFrames()) return;
    uiFrame_t const *parent = SCR_Frame(frame->parent);
    if (!parent) return;
    if (parent->flags.type != FT_GLUETEXTBUTTON && parent->flags.type != FT_GLUEBUTTON) return;
    if (!SCR_LayoutFrameHasClickCommand(parent) || !SCR_LayoutGlueTextButtonIsPushed(parent)) return;
    uiGlueTextButton_t const *b = parent->buffer.data;
    if (parent->buffer.size < sizeof(*b)) return;
    screen->x += b->pushedTextOffset.x;
    screen->y -= b->pushedTextOffset.y;
}

void SCR_LayoutDrawString(uiFrame_t const *frame, rect_t const *screen) {
    uiLabel_t const label = SCR_FrameLabel(frame);
    cstring_t value = SCR_GetStringValue(frame);
    uint32_t cursor = 0;

    /* Transient edit boxes draw their live value from the parent control.
     * Keeping the child STRING/TEXT only as the authored geometry carrier
     * avoids relying on generic label rendering for edit-control text. */
    if (frame->parent < SCR_NumFrames()) {
        uiFrame_t const *parent = SCR_Frame(frame->parent);
        if (parent && (parent->flags.type == FT_EDITBOX ||
                       parent->flags.type == FT_GLUEEDITBOX ||
                       parent->flags.type == FT_SLASHCHATBOX))
            return;
    }
    /* A UILABEL_HIDE_OVERFLOW text wider than its frame is not drawn: 1.29.2 drops a portrait's "150000 / 150000"
     * whole. It was drawn centred and cut at both ends (#732). */
    if (label.flags & UILABEL_HIDE_OVERFLOW) {
        drawText_t const line = SCR_GetDrawText(frame, screen->w, value, &label);
        if (re.GetTextSize(&line).x > screen->w) return;
    }
    /* A UILABEL_ELLIPSIS text wider than its frame ends in "...": 1.29.2's timer dialog title before its time. */
    if (label.flags & UILABEL_ELLIPSIS) value = SCR_EllipsisText(frame, screen->w, value, &label);
    /* Label offsets share the fixed-point wire scale used by anchors; FDF Y points up while screen Y points down. */
    rect_t scr = { screen->x + label.offsetx / UI_FRAMEPOINT_SCALE,
                 screen->y - label.offsety / UI_FRAMEPOINT_SCALE, screen->w, screen->h };
    SCR_LayoutApplyPushedTextOffset(frame, &scr);
    layout_text(frame, &scr, value);
    if (CL_WindowEditCursor(frame->number, &cursor) && re.GetTextSize) {
        drawText_t dt = SCR_GetDrawText(frame, scr.w, value, &label);
        dt.rect = scr;
        M_DrawTextInputCursor(&re, &dt, value, cursor, COLOR32_WHITE);
    }
}

/* Draw a nameplate whose backdrop and text share the measured content rect. */
void SCR_LayoutDrawNameTag(uiFrame_t const *frame, rect_t const *screen) {
    uiNameTag_t const *tag = frame->buffer.data;
    rect_t text = { screen->x + tag->padding_x, screen->y + tag->padding_y,
                  screen->w - tag->padding_x * 2, screen->h - tag->padding_y * 2 };
    drawText_t dt = SCR_GetDrawText(frame, text.w, SCR_GetStringValue(frame), &tag->text);
    SCR_LayoutDrawBackdrop2(frame->color, screen, &tag->background);
    dt.rect = text; dt.flags |= DRAW_WORD_WRAP; re.DrawText(&dt);
}

void SCR_LayoutDrawTextArea(uiFrame_t const *frame, rect_t const *screen) {
    uiTextArea_t const *ta = frame->buffer.data;
    cstring_t value = SCR_GetStringValue(frame);
    rect_t view = SCR_LayoutTextAreaView(frame, screen);
    drawText_t dt = SCR_GetDrawText(frame, view.w, value ? value : "", &SCR_TextAreaLabel(ta));
    float full_height = view.h;
    float max_scroll = 0.0f;

    SCR_LayoutDrawBackdropPart(frame, screen, &ta->background);
    dt.flags |= DRAW_WORD_WRAP;
    if (re.GetTextSize && view.w > 0.0f && view.h > 0.0f) {
        full_height = MAX(view.h, re.GetTextSize(&dt).y);
        max_scroll = MAX(0.0f, full_height - view.h);
    }
    dt.rect = MAKE(rect_t, view.x,
                   view.y - max_scroll * MIN(MAX(frame->value, 0.0f), 1.0f),
                   view.w, full_height);
    dt.flags |= DRAW_CLIP;
    dt.clip = view;
    re.DrawText(&dt);
}

/* Use the same font and inset as SCR_LayoutDrawEditBox for pointer selection. */
uint32_t SCR_LayoutEditCaretAt(uiFrame_t const *frame, cstring_t value, float x) {
    uiEditBox_t const *edit = frame && frame->buffer.size >= sizeof(uiEditBox_t) ? frame->buffer.data : NULL;
    uiFrame_t const *text_frame = NULL;
    uiLabel_t label = { 0 };
    drawText_t dt;
    rect_t inner, rect;
    char prefix[256];
    float previous = 0.0f, target;
    size_t len;
    if (!edit || !value) return 0;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *child = SCR_Frame(i);
        if (child && child->parent == frame->number &&
            (child->flags.type == FT_STRING || child->flags.type == FT_TEXT)) {
            text_frame = child;
            break;
        }
    }
    if (!text_frame) return 0;
    inner = Rect_inset(SCR_LayoutRect(frame), MAX(edit->borderSize, 0.0f));
    rect = MAKE(rect_t, .x = inner.x, .y = SCR_LayoutRect(text_frame)->y,
                       .w = inner.w, .h = SCR_LayoutRect(text_frame)->h);
    label = SCR_FrameLabel(text_frame);
    if (edit->font) label.font = edit->font;
    dt = SCR_GetDrawText(text_frame, rect.w, value, &label);
    dt.rect = rect;
    dt.font = edit->font ? CL_Font(edit->font) : dt.font;
    dt.halign = FONT_JUSTIFYLEFT;
    target = MAX(0.0f, x - rect.x);
    len = MIN(strlen(value), sizeof(prefix) - 1);
    for (size_t n = 1; n <= len; n++) {
        float width;
        memcpy(prefix, value, n);
        prefix[n] = '\0';
        dt.text = prefix;
        width = re.GetTextSize(&dt).x;
        if (target < (previous + width) * 0.5f) return (uint32_t)(n - 1);
        previous = width;
    }
    return (uint32_t)len;
}

void SCR_LayoutDrawEditBox(uiFrame_t const *frame, rect_t const *screen) {
    uiEditBox_t const *edit = frame->buffer.data;
    uiFrame_t const *text_frame = NULL;
    cstring_t value = NULL;
    uint32_t cursor = 0;
    uiLabel_t label = { 0 };
    drawText_t dt;
    rect_t text_rect;

    if (!edit || frame->buffer.size < sizeof(*edit)) return;
    /* The edit's colour is its selection highlight. An unset highlight made the entire box transparent. */
    SCR_LayoutDrawBackdrop2(COLOR32_WHITE, screen, &edit->background);

    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *child = SCR_Frame(i);
        if (!child || child->parent != frame->number) continue;
        if (child->flags.type == FT_STRING || child->flags.type == FT_TEXT) {
            text_frame = child;
            break;
        }
    }
    if (!text_frame) return;

    value = CL_WindowEditTextValue(text_frame->number);
    if (!value) value = SCR_GetStringValue(text_frame);
    if (!value) value = "";

    label = SCR_FrameLabel(text_frame);
    if (edit->font) label.font = edit->font;

    /* The retail edit box text child is frequently authored as a narrow,
     * centred STRING.  That is suitable when the native edit-box renderer
     * owns clipping, but it is not the editable viewport itself.  Use the
     * parent control's inner rectangle horizontally so rendered text, cursor,
     * and clipping match the complete edit-box background.  Preserve the
     * authored child Y/height for vertical placement. */
    rect_t inner = Rect_inset(screen, MAX(edit->borderSize, 0.0f));
    rect_t authored = *SCR_LayoutRect(text_frame);
    text_rect = MAKE(rect_t,
        .x = inner.x,
        .y = authored.y,
        .w = inner.w,
        .h = authored.h > 0.0f ? authored.h : inner.h);

    dt = SCR_GetDrawText(text_frame, text_rect.w, value, &label);
    dt.rect = text_rect;
    dt.font = edit->font ? CL_Font(edit->font) : dt.font;
    dt.color = edit->textColor.a ? edit->textColor : COLOR32_WHITE;
    dt.halign = FONT_JUSTIFYLEFT;
    dt.flags |= DRAW_CLIP;
    dt.clip = text_rect;

    if (Cvar_Integer("ui_window_debug", 0) >= 2)
        fprintf(stderr,
                "UI_WINDOW_DEBUG edit-draw frame=%u textFrame=%u rect=(%.4f,%.4f %.4fx%.4f) "
                "editRect=(%.4f,%.4f %.4fx%.4f) border=%.4f "
                "font=%u color=(%u,%u,%u,%u) text=\"%s\"\n",
                (unsigned)frame->number, (unsigned)text_frame->number,
                text_rect.x, text_rect.y, text_rect.w, text_rect.h,
                screen->x, screen->y, screen->w, screen->h, edit->borderSize,
                (unsigned)label.font, (unsigned)dt.color.r, (unsigned)dt.color.g,
                (unsigned)dt.color.b, (unsigned)dt.color.a, value);

    /* Draw the selected default save name behind the glyphs. */
    {
        uint32_t start, end;
        size_t len = strlen(value);
        if (CL_WindowEditSelection(text_frame->number, &start, &end) &&
            start < end && end <= len && len < 256) {
            char before[256], selected[256];
            drawText_t measure = dt;
            vec2_t prefix_size, selected_size;
            rect_t highlight = text_rect;
            memcpy(before, value, start); before[start] = 0;
            memcpy(selected, value + start, end - start); selected[end - start] = 0;
            measure.text = before;
            prefix_size = re.GetTextSize(&measure);
            measure.text = selected;
            selected_size = re.GetTextSize(&measure);
            highlight.x += prefix_size.x;
            highlight.w = MIN(selected_size.x, MAX(0.0f, text_rect.w - prefix_size.x));
            if (highlight.w > 0.0f)
                re.DrawImageEx(&MAKE(drawImage_t,
                    .texture = NULL, .shader = SHADER_UI, .alphamode = BLEND_MODE_BLEND,
                    .screen = highlight, .uv = MAKE(rect_t, 0, 0, 1, 1),
                    .color = frame->color.a ? frame->color : MAKE(color32_t, 120, 120, 120, 255),
                    .flags = DRAW_CLIP, .clip = text_rect));
        }
    }
    re.DrawText(&dt);
    if (CL_WindowEditCursor(text_frame->number, &cursor))
        M_DrawTextInputCursor(&re, &dt, value, cursor, COLOR32_WHITE);
}

void SCR_LayoutDrawListBox(uiFrame_t const *frame, rect_t const *screen) {
    uiListBox_t const *lb = frame->buffer.data;
    rect_t list_rect = Rect_inset(screen, lb->border);
    float item_height = lb->itemHeight > 0 ? lb->itemHeight : 0.018f;
    int16_t selectedIndex = lb->selectedIndex;
    uint32_t scrollOffset = 0;
    char items[MAX_LIST_FETCH_TEXT];

    SCR_LayoutDrawBackdrop2(frame->color, screen, &lb->background);

    uiFrame_t const *scrollbar = NULL;
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *child = SCR_Frame(i);
        if (child && child->parent == frame->number && child->flags.type == FT_SCROLLBAR) {
            scrollbar = child; break;
        }
    }
    if (scrollbar) {
        float sw = MAX(SCR_LayoutRect(scrollbar)->w, 0.0f);
        if (sw > 0 && sw < list_rect.w) list_rect.w -= sw;
    }
    uint32_t maxScroll = (uint32_t)SCR_LayoutListBoxMaxScroll(frame);
    scrollOffset = maxScroll
        ? (uint32_t)lroundf(MIN(MAX(frame->value, 0.0f), 1.0f) * maxScroll)
        : 0;
    if (scrollbar) ((uiFrame_t *)scrollbar)->value = maxScroll ? scrollOffset / (float)maxScroll : 0.0f;
    if (!frame->text || !*frame->text) return;

    snprintf(items, sizeof(items), "%s", frame->text);
    char *save = NULL;
    char *line = strtok_r(items, "\n", &save);
    int index  = 0;
    while (line && index < (int)scrollOffset) { line = strtok_r(NULL, "\n", &save); index++; }

    /* Warsmash creates floor(viewHeight / itemHeight) row frames.  Keep the
     * renderer on the same whole-row count used by scrolling and hit-testing;
     * drawing a partial extra row makes the visual list disagree with both. */
    uint32_t const visible_rows = (uint32_t)SCR_LayoutListBoxVisibleRows(frame, &list_rect);
    uint32_t drawn_rows = 0;
    float item_y = list_rect.y;
    while (line && drawn_rows < visible_rows) {
        char *hidden = strchr(line, '\t');
        if (hidden) *hidden = '\0';
        rect_t row = { list_rect.x, item_y, list_rect.w, item_height };
        if (index == selectedIndex) {
            rect_t selection = row;
            selection.x += 0.0025f;
            selection.y += 0.0020f;
            selection.w = MAX(0.0f, selection.w - 0.0050f);
            selection.h = MAX(0.0f, selection.h - 0.0040f);
            re.DrawImage(cl.pics[0], &selection, &MAKE(rect_t,0,0,1,1),
                         MAKE(color32_t,32,64,180,128));
        }
        re.DrawText(&MAKE(drawText_t,
            .font       = CL_Font(lb->text.font),
            .text       = line,
            .color      = frame->color.a ? frame->color : COLOR32_WHITE,
            .halign     = FONT_JUSTIFYLEFT,
            .valign     = FONT_JUSTIFYMIDDLE,
            .icons      = lb->text.flags & UILABEL_ICONS ? cl.pics : NULL,
            .lineHeight = 1.33,
            .textWidth  = row.w,
            /* A list row owns only its row rectangle.  Row-local clipping is
             * stricter than clipping the batch to the entire chooser and also
             * prevents glyph overhang from leaking into neighbouring UI. */
            .flags      = DRAW_CLIP,
            .clip       = row,
            .rect       = row));
        item_y += item_height;
        drawn_rows++;
        line = strtok_r(NULL, "\n", &save);
        index++;
    }
}

/* The tooltip as the player shows it: without its detail (UI_TOOLTIP_DETAIL_BEGIN to _END) unless `details`, and
 * without the marker bytes either way. NULL when nothing but blanks is left, so no empty box is drawn. */
cstring_t CL_TooltipText(cstring_t text, bool details) {
    static char out[2048];
    uint32_t n = 0, depth = 0;
    for (; text && *text && n + 1 < sizeof(out); text++) {
        if (*text == UI_TOOLTIP_DETAIL_BEGIN) depth++;
        else if (*text == UI_TOOLTIP_DETAIL_END) depth -= depth > 0;
        else if (details || !depth) out[n++] = *text;
    }
    out[n] = '\0';
    return strspn(out, " \n") == n ? NULL : out;
}

/* A text marked with the viewer's option (UI_TEXT_OPTION): the text after the marker while that cvar is on, NULL while
 * it is off, unset or the marker is malformed. An unmarked text is itself. */
cstring_t CL_OptionText(cstring_t text) {
    char cvar[64];
    cstring_t end = text && *text == UI_TEXT_OPTION ? strchr(text + 1, UI_TEXT_OPTION) : NULL;
    if (!text || *text != UI_TEXT_OPTION) return text;
    if (!end || end - text - 1 >= (ptrdiff_t)sizeof(cvar)) {
        fprintf(stderr, "CL_OptionText: a text with an unclosed or overlong option marker: %.32s\n", text + 1);
        return NULL;
    }
    snprintf(cvar, sizeof(cvar), "%.*s", (int)(end - text - 1), text + 1);
    return Cvar_Integer(cvar, 0) ? end + 1 : NULL;
}

/* Where a brief tooltip goes: with Enhanced Tooltips off 1.29.2 puts its box's bottom-left on the hovered frame's
 * top-right, and moves it left or down only as far as it must to stay on the screen (issue #778). */
rect_t CL_BriefTooltipRect(rect_t const *source, vec2_t size, vec2_t canvas) {
    return (rect_t){ .x = MIN(source->x + source->w, canvas.x - size.x), .y = MAX(0.0f, source->y - size.y),
                     .w = size.x, .h = size.y };
}

/* Use the authored box as a width limit. Brief tooltips and sources marked UI_TOOLTIP_NEAR_SOURCE get a
 * compact box beside the source. Without a mouse source, the radial tooltip stays in its own box. */
static void SCR_DrawAuthoredTooltip(uiFrame_t const *frame, rect_t const *scrn, rect_t const *source,
                                    cstring_t tooltip) {
    bool const details = Cvar_Integer("cl_enhanced_tooltips", 1); /* registered in Cvar_InitOptions */
    bool const near_source = tooltip && *tooltip == UI_TOOLTIP_NEAR_SOURCE;
    tooltip = CL_TooltipText(near_source ? tooltip + 1 : tooltip, details);
    if (!tooltip || !frame || !frame->buffer.data || frame->buffer.size < sizeof(uiTooltip_t)) return;
    uiTooltip_t const *tt = frame->buffer.data;
    float const PAD = 0.005f;
    rect_t screen = *scrn;
    drawText_t dt = SCR_GetDrawText(frame, screen.w - PAD*2, tooltip, &tt->text);
    dt.flags |= DRAW_WORD_WRAP;
    vec2_t tsz = re.GetTextSize(&dt);
    tsz.y    += PAD * 2;
    if (source && (near_source || !details)) {
        screen = CL_BriefTooltipRect(source, MAKE(vec2_t, tsz.x + PAD * 2, tsz.y),
                                     MAKE(vec2_t, SCR_UICanvasWidth(), UI_BASE_HEIGHT));
    } else {
        screen.y += screen.h - tsz.y;
        screen.h  = tsz.y;
    }
    rect_t text = Rect_inset(&screen, PAD);
    SCR_LayoutDrawBackdrop(frame, &screen);
    dt = SCR_GetDrawText(frame, text.w, tooltip, &tt->text);
    dt.rect = text;
    dt.flags |= DRAW_WORD_WRAP;
    re.DrawText(&dt);
}

void SCR_LayoutDrawTooltip(uiFrame_t const *frame, rect_t const *scrn) {
    if (!active_tooltip || gamepad_radial_open) return;
    /* Several HUD layers may carry the shared tooltip presentation frame.
     * Draw it only in the layer/window that owns the hovered source frame so a
     * passive resource tooltip is not overdrawn again by command-card layers. */
    bool const card = SCR_PadCardOwnsTooltip();
    if (layout_hovered && !card) {
        if (!layout_current_window || layout_current != layout_hovered) return;
    } else if (layout_current_window || layout_current_layer != (card ? LAYER_COMMANDBAR : layout_hovered_layer)) {
        return;
    } else {
        if (!frame->buffer.data || frame->buffer.size < sizeof(uiTooltip_t)) return;
        layer_tooltip = (gamepadRadialTooltip_t){ .frame = *frame, .rect = *scrn, .present = true };
        memcpy(&layer_tooltip.payload, frame->buffer.data, sizeof(uiTooltip_t));
        layer_tooltip.frame.buffer.data = &layer_tooltip.payload; /* SCR_DrawLayout draws it last */
        layer_tooltip_layer = layout_current_layer;
        return;
    }
    SCR_DrawAuthoredTooltip(frame, scrn, &active_tooltip_source, active_tooltip);
}

/* What draws a frame of a type. */
typedef struct {
    FRAMETYPE type;
    void (*func)(uiFrame_t const *, rect_t const *);
    uint32_t payload; /* what `func` reads of the frame's payload without a look at its size; 0: it looks, or needs none */
    bool told;        /* a frame with a shorter payload was reported */
} drawer_t;

static drawer_t updaters[] = {
    { FT_BUILDQUEUE, SCR_LayoutUpdateBuildQueue },
};

static drawer_t drawers[] = {
    { FT_TEXTURE,        SCR_LayoutDrawTexture },
    { FT_HIGHLIGHT,      SCR_LayoutDrawHighlight, sizeof(uiHighlight_t) },
    { FT_BACKDROP,       SCR_LayoutDrawBackdrop, sizeof(uiBackdrop_t) },
    { FT_SIMPLESTATUSBAR,SCR_LayoutDrawStatusbar },
    { FT_SEGMENTED_STATUSBAR, SCR_LayoutDrawSegmentedStatusbar },
    { FT_LOADING_BAR,    SCR_LayoutDrawLoadingBar },
    { FT_COMMANDBUTTON,  SCR_LayoutDrawCommandButton },
    { FT_STRING,         SCR_LayoutDrawString },
    { FT_NAMETAG,        SCR_LayoutDrawNameTag, sizeof(uiNameTag_t) },
    { FT_TEXT,           SCR_LayoutDrawString },
    { FT_TEXTAREA,       SCR_LayoutDrawTextArea, sizeof(uiTextArea_t) },
    { FT_EDITBOX,        SCR_LayoutDrawEditBox },
    { FT_GLUEEDITBOX,    SCR_LayoutDrawEditBox },
    { FT_SLASHCHATBOX,   SCR_LayoutDrawEditBox },
    { FT_LISTBOX,        SCR_LayoutDrawListBox, sizeof(uiListBox_t) },
    { FT_MENU,           SCR_LayoutDrawListBox, sizeof(uiListBox_t) }, /* popup rows; cl_window.c places and opens it */
    { FT_SCROLLBAR,      SCR_LayoutDrawScrollBar },
    { FT_SLIDER,         SCR_LayoutDrawScrollBar },
    { FT_TOOLTIPTEXT,    SCR_LayoutDrawTooltip },
    { FT_MODEL,          SCR_LayoutDrawPortrait },
    { FT_SPRITE,         SCR_LayoutDrawSprite },
    { FT_PORTRAIT,       SCR_LayoutDrawPortrait },
    { FT_MINIMAP,        CL_LayoutDrawMinimap },
    { FT_BUILDQUEUE,     SCR_LayoutDrawBuildQueue },
    { FT_MESSAGE_QUEUE,  SCR_LayoutDrawMessageQueue },
    { FT_MULTISELECT,    SCR_LayoutDrawMultiSelect },
    { FT_CHECKBOX,       SCR_LayoutCheckBox, sizeof(uiCheckBox_t) },
    { FT_GLUECHECKBOX,   SCR_LayoutCheckBox, sizeof(uiCheckBox_t) },
    { FT_SIMPLECHECKBOX, SCR_LayoutCheckBox, sizeof(uiCheckBox_t) },
    { FT_SIMPLEBUTTON,   SCR_LayoutSimpleButton, sizeof(uiSimpleButton_t) },
    { FT_BUTTON,         SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
    { FT_TEXTBUTTON,     SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
    { FT_POPUPMENU,      SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
    { FT_GLUEPOPUPMENU,  SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
    { FT_GLUETEXTBUTTON, SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
    { FT_GLUEBUTTON,     SCR_LayoutGlueTextButton, sizeof(uiGlueTextButton_t) },
};

/* A frame whose payload ends before its type's does cannot be drawn. The drawers read the missing part from the next
 * frame's bytes, and the last frame's from behind the layout: art and texts of any address, from a tampered host. */
static void SCR_LayoutRunDrawer(drawer_t *drawer, uiFrame_t const *frame, rect_t const *screen) {
    if (frame->buffer.size >= drawer->payload) {
        drawer->func(frame, screen);
        return;
    }
    if (!drawer->told)
        fprintf(stderr, "SCR_LayoutDrawFrame: frame %u of type %u has %u bytes of its %u, so it is not drawn\n",
                (unsigned)frame->number, (unsigned)drawer->type, (unsigned)frame->buffer.size, (unsigned)drawer->payload);
    drawer->told = true;
}

void SCR_DrawKeptFrame(uiFrame_t const *frame, rect_t const *screen, bool hovered, bool held) {
    handle_t const saved_layout = layout_hovered;
    uint32_t const saved_number = layout_hovered_number, saved_hover = layout_hovered_layer, saved_layer = layout_current_layer;
    bool const saved_window = layout_current_window, saved_down = layout_left_down;
    layout_hovered = NULL, layout_current_window = false;
    layout_hovered_layer = layout_current_layer = MAX_LAYOUT_LAYERS;
    layout_hovered_number = hovered ? frame->number : 0, layout_left_down = held;
    FOR_LOOP(j, sizeof(drawers)/sizeof(*drawers))
        if (drawers[j].type == frame->flags.type) SCR_LayoutRunDrawer(&drawers[j], frame, screen);
    if (frame->flags.type == FT_GLUETEXTBUTTON || frame->flags.type == FT_GLUEBUTTON || frame->flags.type == FT_BUTTON)
        SCR_LayoutDrawGlueTextButtonHighlight(frame, screen);
    layout_hovered = saved_layout, layout_current_window = saved_window;
    layout_hovered_number = saved_number, layout_hovered_layer = saved_hover, layout_current_layer = saved_layer;
    layout_left_down = saved_down;
}

void SCR_LayoutDrawFrame(uiFrame_t const *frame) {
    rect_t const *screen = SCR_LayoutRect(frame);
    /* Model sprites and dynamic drawers legitimately have no authored size.
     * Only absent context bindings suppress drawing, just as they collapse layout. */
    if (!SCR_LayoutContextFrameVisible(frame) || !SCR_LayoutFrameRowsVisible(frame)) return;
    if (!layout_current_window) {
        if (SCR_HudSidepanel(frame, layout_current_layer)) return;
        SCR_HudCanvas(layout_current_layer, screen);
    }
    FOR_LOOP(j, sizeof(drawers)/sizeof(*drawers)) {
        if (drawers[j].type == frame->flags.type) {
            SCR_LayoutRunDrawer(&drawers[j], frame, screen);
            break;
        }
    }
}

void SCR_LayoutUpdateFrame(uiFrame_t const *frame) {
    rect_t const *screen = SCR_LayoutRect(frame);
    if (!SCR_LayoutFrameRowsVisible(frame)) return;

    /* Tooltip ownership is a generic frame contract, not a command-button
     * behavior. Resource-bar labels/icons and other passive HUD frames may
     * carry tooltip text without becoming clickable controls. */
    bool const pointed = SCR_PadCardOwnsTooltip() ? SCR_PadCardFocused(frame) : SCR_LayoutFrameIsHovered(frame);
    if (pointed && frame->tooltip && *frame->tooltip) {
        active_tooltip = SCR_GetTooltipText(frame);
        active_tooltip_source = *screen;
    }

    FOR_LOOP(j, sizeof(updaters)/sizeof(*updaters)) {
        if (updaters[j].type == frame->flags.type) {
            updaters[j].func(frame, screen);
            break;
        }
    }
}

static void SCR_GamepadRadialDraw(void);
static void SCR_GamepadDrawOverlay(void) {
    SCR_PadCardDraw();
    SCR_GamepadRadialDraw();
    SCR_GamepadHintsDraw();
    if (local_notification[0]) {
        uint32_t const now = SDL_GetTicks();
        if ((int32_t)(now - local_notification_end_ms) >= 0) {
            local_notification[0] = '\0';
        } else if (re.DrawText) {
            uiCanvas_t const *canvas = CL_Canvas();
            font_t const *font = SCR_LocalNotificationFont();
            if (font && canvas->scene.w > 0.0f && canvas->scene.h > 0.0f) {
                rect_t const rect = {
                    canvas->scene.x + canvas->scene.w * (0.211f / 0.8f),
                    canvas->scene.y + canvas->scene.h * (0.4145f / 0.6f),
                    canvas->scene.w * (0.62f / 0.8f),
                    canvas->scene.h * (0.035f / 0.6f),
                };
                drawText_t text = {
                    .font = font, .text = local_notification, .rect = rect,
                    .color = COLOR32_BLACK, .textWidth = rect.w,
                    .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYTOP,
                };
                text.rect.x += 0.001f;
                text.rect.y += 0.001f;
                re.DrawText(&text);
                text.rect = rect;
                text.color = MAKE(color32_t, 255, 204, 0, 255);
                re.DrawText(&text);
            }
        }
    }
    if (gamepad_selection_visible && re.DrawSelectionCircle)
        re.DrawSelectionCircle(gamepad_selection_center, gamepad_selection_radius,
                               MAKE(color32_t, 255, 255, 255, 245));
}

/* Only actionable server-owned frames are eligible. The game's authored
 * 4x3 command grid is mapped to the requested ten-clock layout, while build
 * submenu buttons use ordinary clockwise order and overflow onto RT pages. */
static void SCR_GamepadCaptureFrame(uiFrame_t const *frame) {
    if (!frame) return;
    SCR_PadCardCapture(frame);
    if (!layout_current_window && layout_current_layer == LAYER_INFOPANEL &&
        frame->flags.type == FT_SIMPLEFRAME && (frame->flagsvalue & UIFLAG_GAMEPAD_QUEUE_ITEM) &&
        gamepad_queue_cell_count < GAMEPAD_QUEUE_MAX) {
        rect_t const *rect = SCR_LayoutRect(frame);
        if (rect && rect->w > 0.001f && rect->h > 0.001f &&
            gamepad_queue_cell_count < GAMEPAD_QUEUE_MAX) {
            rect_t const at = SCR_HudRect(layout_current_layer, rect);
            gamepad_queue_cells[gamepad_queue_cell_count++] = (vec2_t){ at.x + at.w * 0.5f, at.y + at.h * 0.5f };
        }
    }
    if ((frame->flagsvalue & UIFLAG_GAMEPAD_STATUS_ICON) &&
        frame->flags.type == FT_COMMANDBUTTON && gamepad_hero_cell_count < MAX_LAYOUT_OBJECTS) {
        rect_t const *rect = SCR_LayoutRect(frame);
        if (rect) {
            uint32_t index = gamepad_hero_cell_count++;
            rect_t const at = SCR_HudRect(layout_current_window ? MAX_LAYOUT_LAYERS : layout_current_layer, rect);
            gamepad_hero_cells[index] = (typeof(*gamepad_hero_cells)) {
                .center = { at.x + at.w * 0.5f, at.y + at.h * 0.5f },
                .row = index,
            };
        }
    }
    if (layout_current_layer == LAYER_INFOPANEL && frame->flags.type == FT_MULTISELECT && SCR_MultiselectCount(frame)) {
        uiMultiselect_t const *multi = frame->buffer.data;
        rect_t const *rect = SCR_LayoutRect(frame);
        if (rect && multi->numcolumns) FOR_LOOP(i, SCR_MultiselectCount(frame)) {
            uiMultiselectItem_t const *item = &multi->items[i];
            if (!item->entity || gamepad_status_cell_count >= MAX_SELECTED_ENTITIES) break;
            uint32_t index = gamepad_status_cell_count++;
            rect_t const cell = { rect->x + multi->offset.x * (i % multi->numcolumns),
                                  rect->y + multi->offset.y * (i / multi->numcolumns), rect->w, rect->h };
            rect_t const at = SCR_HudRect(layout_current_layer, &cell);
            gamepad_status_cells[index] = (typeof(*gamepad_status_cells)) {
                .center = { at.x + at.w * 0.5f, at.y + at.h * 0.5f },
                .entity = item->entity,
                .row = i / multi->numcolumns,
                .column = i % multi->numcolumns,
                .columns = multi->numcolumns,
                .focused = (item->flags & UI_MULTISELECT_ITEM_FOCUSED) != 0,
            };
        }
    }
    if (frame->flags.type == FT_TOOLTIPTEXT && !layout_current_window &&
        layout_current_layer == LAYER_COMMANDBAR && frame->buffer.data &&
        frame->buffer.size >= sizeof(uiTooltip_t) && SCR_LayoutRect(frame)) {
        gamepad_radial_tooltip.frame = *frame;
        memcpy(&gamepad_radial_tooltip.payload, frame->buffer.data, sizeof(uiTooltip_t));
        gamepad_radial_tooltip.frame.buffer.data = &gamepad_radial_tooltip.payload;
        gamepad_radial_tooltip.frame.buffer.size = sizeof(uiTooltip_t);
        gamepad_radial_tooltip.rect = SCR_HudRect(layout_current_layer, SCR_LayoutRect(frame));
        gamepad_radial_tooltip.present = true;
    }
    if (!SCR_LayoutFrameHasClickCommand(frame)) return;
    gamepad_radial_diag.clickable++;
    rect_t const *rect = SCR_LayoutRect(frame);
    if (!rect || rect->w <= 0.001f || rect->h <= 0.001f) {
        gamepad_radial_diag.invalid_position++;
        return;
    }
    if (gamepad_nav_count < GAMEPAD_NAV_MAX) {
        gamepad_nav[gamepad_nav_count++] = (typeof(*gamepad_nav)) {
            { rect->x + rect->w * 0.5f, rect->y + rect->h * 0.5f },
            layout_current_window || layout_current_layer == LAYER_QUESTDIALOG ||
                layout_current_layer == LAYER_GAME_RESULT };
    }
    if (frame->flags.type != FT_COMMANDBUTTON) return;
    gamepad_radial_diag.command_buttons++;
    if (!frame->tex.index || !CL_Pic(frame->tex.index)) {
        gamepad_radial_diag.missing_art++;
        return;
    }
    cstring_t command = frame->onclick;
    bool inventory = !strncmp(command, "inventory ", 10);
    bool action = !strncmp(command, "button ", 7) ||
                  !strncmp(command, "research ", 9) || !strncmp(command, "upgrade ", 8);
    if (!inventory && !action) {
        gamepad_radial_diag.unsupported++;
        return;
    }
    int page = 0, sector = 0;
    if (inventory) {
        char *end = NULL;
        long slot = strtol(command + 10, &end, 10);
        static int const item_sectors[6] = {8, 9, 1, 2, 7, 4};
        if (!end || end == command + 10 || *end || slot < 0 || slot >= 6) {
            gamepad_radial_diag.unsupported++;
            return;
        }
        page = 1; sector = item_sectors[slot];
    } else {
        int const cell = UI_CommandSlot(frame) - 1;
        int const col = cell % COMMAND_CARD_COLUMNS, row = cell / COMMAND_CARD_COLUMNS;
        static int const standard_page[3][4] = { {0,0,0,0}, {1,1,0,0}, {0,0,0,0} };
        static int const standard_sector[3][4] = { {8,9,1,2}, {0,5,5,0}, {7,6,4,3} };
        if (cell < 0) {
            gamepad_radial_diag.invalid_position++;
            return;
        }
        if (frame->flagsvalue & UIFLAG_GAMEPAD_RADIAL_ORDERED) {
            page = cell / GAMEPAD_RADIAL_SLOTS;
            sector = cell % GAMEPAD_RADIAL_SLOTS;
        } else {
            page = standard_page[row][col];
            sector = standard_sector[row][col];
        }
    }
    if (page >= GAMEPAD_RADIAL_PAGES) {
        gamepad_radial_diag.unsupported++;
        return;
    }
    if (gamepad_radial[page][sector].present) {
        gamepad_radial_diag.duplicate++;
        return;
    }
    gamepadRadialItem_t *item = &gamepad_radial[page][sector];
    item->frame = *frame;
    uiCanvas_t const *canvas = CL_Canvas();
    size2_t const window = re.GetWindowSize();
    float const k = SCR_HudFactor(LAYER_COMMANDBAR);
    float const pixels_per_ui_x = canvas->scene.w > 0.0f ? window.width / canvas->scene.w * k : 0.0f;
    float const pixels_per_ui_y = canvas->scene.h > 0.0f ? window.height / canvas->scene.h * k : 0.0f;
    item->authored_icon_px = MIN(rect->w * pixels_per_ui_x, rect->h * pixels_per_ui_y);
    item->lit = SCR_CommandButtonIsLit(frame);
    strlcpy(item->command, command, sizeof(item->command));
    item->frame.onclick = item->command;
    item->frame.buffer.data = NULL;
    item->frame.buffer.size = 0;
    /* The click command serializer consumes the command-button proxy for its
     * cooldown payload. Capture it into the radial-owned copy. */
    if ((item->frame.flagsvalue & UIFLAG_RADIAL_SHADE) && frame->buffer.data &&
        frame->buffer.size >= sizeof(uiCommandButton_t)) {
        item->frame.buffer.data = &item->command_state;
        memcpy(&item->command_state, frame->buffer.data, sizeof(item->command_state));
        item->frame.buffer.size = sizeof(item->command_state);
    }
    /* Preserve the real command button's cooldown and highlight data. */
    item->present = true;
    gamepad_radial_diag.captured++;
}

/* Read the live layout like a keyboard hotkey. A selection change can replace it between draws. */
void SCR_GamepadPressSlot(int slot) {
    if (slot <= 0 || !SCR_LayoutLayerVisible(LAYER_COMMANDBAR) || !Cvar_Integer("r_hud", 1)) return;
    SCR_ClearLayer(layout_layers[LAYER_COMMANDBAR], LAYER_COMMANDBAR);
    for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
        uiFrame_t const *frame = SCR_Frame(i - 1);
        if (!SCR_LayoutFrameHasClickCommand(frame) || frame->flags.type != FT_COMMANDBUTTON) continue;
        if (UI_CommandSlot(frame) != slot || !SCR_LayoutContextFrameVisible(frame) || !SCR_LayoutFrameRowsVisible(frame))
            continue;
        SCR_LayoutSendFrameCommand(frame);
        return;
    }
}

void SCR_GamepadPressCommand(cstring_t name) {
    char click[64];
    if (!SCR_LayoutLayerVisible(LAYER_COMMANDBAR) || !Cvar_Integer("r_hud", 1)) return;
    snprintf(click, sizeof(click), "button %s", name);
    SCR_ClearLayer(layout_layers[LAYER_COMMANDBAR], LAYER_COMMANDBAR);
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *frame = SCR_Frame(i);
        if (!SCR_LayoutFrameHasClickCommand(frame) || strcasecmp(frame->onclick, click)) continue;
        SCR_LayoutSendFrameCommand(frame);
        return;
    }
}

void SCR_GamepadRadialRelease(void) {
    if (!gamepad_radial_open) return;
    if (gamepad_radial_sector >= 0 && gamepad_radial_page < GAMEPAD_RADIAL_PAGES) {
        gamepadRadialItem_t *item = &gamepad_radial[gamepad_radial_page][gamepad_radial_sector];
        if (item->present) {
            /* The copied command remains the same one authored by the game,
             * and uses the ordinary command-button execution path. */
            item->frame.onclick = item->command;
            SCR_LayoutSendFrameCommand(&item->frame);
        }
    }
    SCR_GamepadRadialCancel();
}

bool SCR_GamepadRadialSecondaryClick(void) {
    if (!gamepad_radial_open) return false;
    if (gamepad_radial_sector < 0 || gamepad_radial_page >= GAMEPAD_RADIAL_PAGES) return true;
    gamepadRadialItem_t const *item = &gamepad_radial[gamepad_radial_page][gamepad_radial_sector];
    /* Match right-clicking the ordinary command button. Inventory proxies use
     * their secondary text command (for example itemdrag <slot>) to start the
     * server-owned item drop/transfer interaction; autocast buttons use the
     * same channel to toggle their mode. */
    if (item->present && item->frame.flags.type == FT_COMMANDBUTTON &&
        item->frame.text && *item->frame.text) {
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "%s", item->frame.text);
    }
    return true;
}

/* Fit a complete command-button texture inside each 36-degree sector. The
 * circumference between adjacent icon centres must exceed the icon width;
 * unlike the old 118px ring, this menu is sized from the authored HUD icons. */
static void SCR_GamepadRadialDraw(void) {
    if (!gamepad_radial_open || !re.DrawImageEx) return;
    size2_t const window = re.GetWindowSize();
    uiCanvas_t const *canvas = CL_Canvas();
    int const page = gamepad_radial_page;
    if (window.width <= 0 || window.height <= 0 || page >= GAMEPAD_RADIAL_PAGES) return;

    float const ui_scale_x = canvas->scene.w / (float)window.width;
    float const ui_scale_y = canvas->scene.h / (float)window.height;

    uint32_t const now = SDL_GetTicks();
    bool const report_draws = now - gamepad_radial_diag.last_report_ms >= 1000;
    uint32_t drawn = 0, missing_texture = 0;

    float const scale = MIN(window.width / 1280.0f, window.height / 800.0f);
    float icon = 56.0f * scale;
    FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS) {
        gamepadRadialItem_t const *entry = &gamepad_radial[page][slot];
        if (entry->present) icon = MAX(icon, entry->authored_icon_px);
    }
    icon = MAX(22.0f, MIN(icon, MIN(window.width * 0.11f, window.height * 0.13f)));
    //icon *= 0.9f;
    float const padding = MAX(4.0f, 8.0f * scale) * 0.6f;
    float radius = 2.76f * icon;
    radius = MIN(radius, MIN(window.width * 0.5f - padding * 2.0f,
                             window.height * 0.5f - padding * 2.0f));
    if (radius <= 0) return;
    /* Keep authored icon dimensions and fit the radial ring within the screen. */
    /* Put icon centers at the outer edge of their sectors. The square's outer
     * edge aligns with the circle, so sectors remain separated tangentially. */
    float const orbit = radius - icon * 0.5f;
    vec2_t const center = { window.width - radius - padding,
                            window.height - radius - padding };
    /* Separate translucent black wedges replace the command-card square and
     * leave the scene visible through both the sectors and their gaps. */
    if (re.DrawRadialSector) {
        color32_t const shade = MAKE(color32_t, 0, 0, 0, 135);
        FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS)
            re.DrawRadialSector(center, radius, slot, shade);
    }
    if (gamepad_radial_sector >= 0 && re.DrawRadialSector) {
        color32_t team = re.TeamColor(cl.playerstate.color);
        team.a = 145;
        re.DrawRadialSector(center, radius, gamepad_radial_sector, team);
    }
    if (re.DrawSelectionCircle)
        re.DrawSelectionCircle(center, radius, MAKE(color32_t, 255, 235, 155, 210));
    if (re.DrawRadialSpokes)
        re.DrawRadialSpokes(center, radius, MAKE(color32_t, 255, 235, 155, 125));

    FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS) {
        float const angle = (float)slot * (2.0f * (float)M_PI / GAMEPAD_RADIAL_SLOTS);
        vec2_t const p = { center.x + orbit * sinf(angle), center.y - orbit * cosf(angle) };
        rect_t const image = { p.x - icon * 0.5f, p.y - icon * 0.5f, icon, icon };
        gamepadRadialItem_t const *entry = &gamepad_radial[page][slot];
        if (!entry->present) continue;
        if (!CL_Pic(entry->frame.tex.index)) {
            missing_texture++;
            continue;
        }
        /* Match the command card's real texture coordinates, tint, lit picture,
         * and cooldown shader, instead of drawing a generic full-UV picture. */
        rect_t const authored_uv = get_uvrect(entry->frame.tex.coord);
        rect_t const uv = Rect_div(&authored_uv, 0xff);
        rect_t const ui_image = {
            canvas->scene.x + image.x * ui_scale_x,
            canvas->scene.y + image.y * ui_scale_y,
            image.w * ui_scale_x,
            image.h * ui_scale_y,
        };
        SCR_DrawCommandButtonArt(&entry->frame, &ui_image, entry->lit);
        if (entry->sparkle_present) {
            rect_t sparkle_screen = ui_image;
            /* The authored sprite is anchored to the command button's top
             * edge; the radial icon needs the same anchor one icon lower. */
            sparkle_screen.y += ui_image.h;
            SCR_LayoutDrawSpriteWithScope(&entry->autocast_sparkle, &sparkle_screen,
                (void const *)(uintptr_t)(entry->sparkle_layer + 1));
        }
        drawn++;
        if (report_draws)
            fprintf(stderr, "[GAMEPAD_RADIAL] draw page=%u sector=%u frame=%u image=%u texture=%p pixel_rect=%.1f,%.1f,%.1f,%.1f ui_rect=%.4f,%.4f,%.4f,%.4f uv=%.3f,%.3f,%.3f,%.3f glow=%d command=\"%s\"\n",
                    page + 1, slot, entry->frame.number, entry->frame.tex.index,
                    (void *)CL_Pic(entry->frame.tex.index), image.x, image.y, image.w, image.h,
                    ui_image.x, ui_image.y, ui_image.w, ui_image.h,
                    uv.x, uv.y, uv.w, uv.h, entry->lit, entry->command);
    }
    if (report_draws) {
        gamepad_radial_diag.last_report_ms = now;
        fprintf(stderr, "[GAMEPAD_RADIAL] page=%d sector=%d clickable=%u buttons=%u captured=%u drawn=%u missing_art=%u missing_texture=%u unsupported=%u invalid_position=%u duplicate=%u\n",
                page + 1, gamepad_radial_sector, gamepad_radial_diag.clickable,
                gamepad_radial_diag.command_buttons, gamepad_radial_diag.captured, drawn,
                gamepad_radial_diag.missing_art, missing_texture,
                gamepad_radial_diag.unsupported, gamepad_radial_diag.invalid_position,
                gamepad_radial_diag.duplicate);
    }
    if (re.DrawCharScaled) {
        float const page_scale = 2.0f * scale;
        int const digit = '1' + page;
        re.DrawCharScaled(center.x - 4.0f * page_scale,
                          center.y - 4.0f * page_scale, digit, page_scale);
    }

    /* Left-stick sector focus is equivalent to hovering the underlying WC3
     * command button. Resolve its real authored tooltip (including dynamic
     * substitutions), and paint it with the same tooltip frame/font/backdrop
     * as mouse hovering. Keep it outside the black command surface. */
    if (gamepad_radial_sector >= 0 && gamepad_radial_sector < GAMEPAD_RADIAL_SLOTS &&
        gamepad_radial_tooltip.present) {
        gamepadRadialItem_t const *entry = &gamepad_radial[page][gamepad_radial_sector];
        cstring_t tooltip = entry->present ? SCR_GetTooltipText(&entry->frame) : NULL;
        if (tooltip && *tooltip) {
            rect_t tip = gamepad_radial_tooltip.rect;
            float const left = canvas->scene.x + (center.x - radius - padding) * ui_scale_x;
            float const gap = 12.0f * ui_scale_x;
            float const margin_x = 8.0f * ui_scale_x;
            float const margin_y = 8.0f * ui_scale_y;
            tip.w = MIN(tip.w, MAX(0.08f, left - canvas->scene.x - gap - margin_x));
            tip.x = MAX(canvas->scene.x + margin_x, left - gap - tip.w);
            tip.y = canvas->scene.y + center.y * ui_scale_y - tip.h * 0.5f;
            tip.y = MAX(canvas->scene.y + margin_y,
                        MIN(canvas->scene.y + canvas->scene.h - tip.h - margin_y, tip.y));
            SCR_DrawAuthoredTooltip(&gamepad_radial_tooltip.frame, &tip, NULL, tooltip);
        }
    }
}

static void SCR_LayoutRunFrames(handle_t layout, void (*fn)(uiFrame_t const *)) {
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *frame = SCR_Frame(i);
        if (frame) fn(frame);
    }
}

void SCR_LayoutUpdateTooltip(handle_t layout) {
    SCR_LayoutRunFrames(layout, SCR_LayoutUpdateFrame);
}

void SCR_LayoutDrawOverlay(handle_t layout) {
    SCR_BeginSelectedEntityDraw();
    layout_current = layout;
    if (!layout_current_window && layout_current_layer == LAYER_LOADING)
        layout_current_layer = LAYER_INFOPANEL;
    if (layout_current_window) {
        gamepad_nav_count = 0;
    }
    FOR_LOOP(i, SCR_NumFrames()) SCR_GamepadCaptureFrame(SCR_Frame(i));
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *frame = SCR_Frame(i);
        if (!frame || frame->flags.type != FT_SPRITE || !(frame->flagsvalue & UIFLAG_SPRITE_OVERLAY))
            continue;
        FOR_LOOP(page, GAMEPAD_RADIAL_PAGES) FOR_LOOP(slot, GAMEPAD_RADIAL_SLOTS) {
            gamepadRadialItem_t *item = &gamepad_radial[page][slot];
            if (!item->present || item->frame.number != frame->parent) continue;
            item->autocast_sparkle = *frame;
            item->sparkle_layer = layout_current_layer;
            item->sparkle_present = true;
        }
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type == FT_SPRITE && !(f->flagsvalue & UIFLAG_SPRITE_OVERLAY)) SCR_LayoutDrawFrame(f);
    }
    /* Paint the common sibling stack as texture background -> status bar ->
     * remaining frames/text. Frame numbers can reflect FDF parse order rather
     * than paint order: the Hero level label belongs above its XP bar, while
     * hover-bar fills belong above their FT_TEXTURE backings. */
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type == FT_TEXTURE && !(f->flagsvalue & UIFLAG_TEXTURE_OVERLAY))
            SCR_LayoutDrawFrame(f);
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type == FT_SIMPLESTATUSBAR) SCR_LayoutDrawFrame(f);
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type != FT_SPRITE && f->flags.type != FT_TEXTURE &&
            f->flags.type != FT_SIMPLESTATUSBAR &&
            !(f->flags.type == FT_TEXT && (f->flagsvalue & UIFLAG_TEXT_OVERLAY)))
            SCR_LayoutDrawFrame(f);
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && (f->flags.type == FT_GLUETEXTBUTTON || f->flags.type == FT_GLUEBUTTON))
            SCR_LayoutDrawGlueTextButtonHighlight(f, SCR_LayoutRect(f));
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type == FT_TEXTURE && (f->flagsvalue & UIFLAG_TEXTURE_OVERLAY))
            SCR_LayoutDrawFrame(f);
    }
    FOR_LOOP(i, SCR_NumFrames()) {
        uiFrame_t const *f = SCR_Frame(i);
        if (f && f->flags.type == FT_SPRITE && (f->flagsvalue & UIFLAG_SPRITE_OVERLAY)) SCR_LayoutDrawFrame(f);
    }
    /* Paint captions after the sprite, rightmost first. The rank belongs to
     * high flag bits, never frame.stat (which changes the label's text). */
    for (int rank = 3; rank >= 0; --rank) {
        FOR_LOOP(i, SCR_NumFrames()) {
            uiFrame_t const *f = SCR_Frame(i);
            if (f && f->flags.type == FT_TEXT && (f->flagsvalue & UIFLAG_TEXT_OVERLAY) &&
                (int)((f->flagsvalue & UIFLAG_TEXT_RANK_MASK) >> UIFLAG_TEXT_RANK_SHIFT) == rank)
                SCR_LayoutDrawFrame(f);
        }
    }
    SCR_EndSelectedEntityDraw();
}

/* The server marks the focused subgroup in the multiselect HUD payload. Reuse
 * that authored identity for the gamepad chord instead of duplicating WC3's
 * subgroup rules in the universal client. */
uint32_t SCR_GamepadFocusedSubgroup(uint32_t *entities, uint32_t capacity) {
    uint32_t count = 0;
    if (!entities || !capacity) return 0;
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        if (!layout || layer == LAYER_WORLD_HOVER ||
            ((1u << layer) & cl.playerstate.uiflags)) continue;
        SCR_Clear(layout);
        FOR_LOOP(i, SCR_NumFrames()) {
            uiFrame_t const *frame = SCR_Frame(i);
            if (!frame || frame->flags.type != FT_MULTISELECT) continue;
            uiMultiselect_t const *multi = frame->buffer.data;
            FOR_LOOP(j, SCR_MultiselectCount(frame)) {
                uiMultiselectItem_t const *item = &multi->items[j];
                if (!(item->flags & UI_MULTISELECT_ITEM_FOCUSED) || !item->entity) continue;
                bool duplicate = false;
                FOR_LOOP(k, count) if (entities[k] == item->entity) { duplicate = true; break; }
                if (!duplicate && count < capacity) entities[count++] = item->entity;
            }
        }
    }
    return count;
}
/* Draw the game-authored entity-context layout for its selected categories. */
static void SCR_DrawEntityOverlays(void) {
    uint32_t const mask = CL_EntityOverlayMask();
    uint32_t const saved_hover = cl.hover_entity;
    bool const all_held = CL_EntityOverlayAllHeld(), damaged_only = CL_EntityOverlayDamagedOnly();
    handle_t layout = layout_layers[LAYER_WORLD_HOVER];
    if (!layout || ((1u << LAYER_WORLD_HOVER) & cl.playerstate.uiflags)) return;
    SCR_SetEntityOverlayContext(true);
    FOR_LOOP(i, cl.viewDef.num_entities) {
        renderEntity_t const *render = &cl.viewDef.entities[i];
        rect_t root;
        vec3_t top;
        vec2_t screen;
        if (!render->number || render->number >= MAX_CLIENT_ENTITIES ||
            (!all_held && render->number == saved_hover)) continue;
        entityState_t const *state = &cl.ents[render->number].current;
        bool const full = damaged_only && state->stats[ENT_HEALTH] == 255;
        bool const vitals = (state->flags & mask) != 0 && !full;
        /* Occupied segments persist independently of the optional vitals overlay (#2433). */
        if (!vitals && (state->player != cl.playerstate.number || !EntityCargoCount(state->stats[ENT_CARGO]))) continue;
        cl.hover_entity = render->number;
        if (!SCR_LayoutContextEntity() || !re.GetEntityOverheadPosition(render, &top) ||
            !SCR_ProjectWorldPoint(&top, &screen)) continue;
        root = MAKE(rect_t, screen.x, screen.y, 0, 0);
        layout_current_window = false;
        layout_current_layer = LAYER_WORLD_HOVER;
        SCR_ClearLayer(layout, LAYER_WORLD_HOVER);
        SCR_SetLayoutRoot(&root);
        if (vitals) SCR_LayoutDrawOverlay(layout), SCR_DrawHeroLevel(state, false);
        else FOR_LOOP(j, SCR_NumFrames()) {
            uiFrame_t const *frame = SCR_Frame(j);
            if (frame->flags.type == FT_SEGMENTED_STATUSBAR) SCR_LayoutDrawFrame(frame);
        }
    }
    cl.hover_entity = saved_hover;
    SCR_SetEntityOverlayContext(false);
}

/* Which pass draws a layer: the HUD's frames, then the script panels (LAYER_GAME_*: multiboard, leaderboard,
 * timers) over them, then messages, dialogs and the rest. 1.29.2 drew a multiboard's title over the top bar's day
 * clock (kern-pairs.j, #1409); ours drew every panel under every HUD layer, to keep the command card's tooltip
 * above a multiboard, which layer_tooltip now does for every HUD tooltip. */
static uint32_t SCR_LayerPass(uint32_t layer) {
    return layer >= LAYER_GAME_0 && layer <= LAYER_GAME_3 ? 1 : layer < LAYER_MESSAGE ? 0 : 2;
}

void SCR_DrawLayout(void) {
    active_tooltip = NULL;
    layer_tooltip.present = false;
    SCR_BeginSelectedEntityDraw();
    SCR_DrawEntityOverlays();

    FOR_LOOP(pass, 3) FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        uint32_t flags = cl.playerstate.uiflags;
        if (pass == 2 && !layer) CL_DrawFrames();
        if (SCR_LayerPass(layer) != pass) continue;
        if (layer == LAYER_LOADING) continue;
        if (layer == LAYER_WORLD_HOVER && CL_EntityOverlayAllHeld()) continue;
        if (layer == LAYER_CLIENT_MESSAGE && !CL_ChatActive()) continue;
        if ((1 << layer) & flags) continue;
        handle_t layout = layout_layers[layer];
        if (layout) {
            rect_t root;
            layout_current_window = false;
            layout_current_layer = layer;
            SCR_ClearLayer(layout, layer);
            if (layer == LAYER_WORLD_HOVER) {
                if (!SCR_LayoutWorldHoverRoot(&root)) continue;
                SCR_SetLayoutRoot(&root);
            }
            SCR_LayoutUpdateTooltip(layout);
            SCR_LayoutDrawOverlay(layout);
            if (layer == LAYER_WORLD_HOVER && SCR_LayoutContextEntity()) SCR_DrawHeroLevel(SCR_LayoutContextEntity(), true);
        }
    }
    if (layer_tooltip.present) { /* grown with the part that asked for it */
        SCR_HudCanvas(layer_tooltip_layer, &active_tooltip_source);
        SCR_DrawAuthoredTooltip(&layer_tooltip.frame, &layer_tooltip.rect, &active_tooltip_source, active_tooltip);
    }
    SCR_HudCanvas(MAX_LAYOUT_LAYERS, NULL);
    /* Transient windows are frontmost gameplay UI. The window manager already
     * preserves server-authored z-order, but previously had no screen caller. */
    CL_WindowDraw();
    SCR_EndSelectedEntityDraw();
}

/* The initial layout is a loading-only packet, not a gameplay HUD layer. */
void SCR_DrawLoadingLayout(void) {
    handle_t layout = layout_layers[LAYER_LOADING];
    rect_t root;

    if (!layout) return;
    layout_current_window = false;
    layout_current_layer = LAYER_LOADING;
    SCR_ClearLayer(layout, LAYER_LOADING);
    root = SCR_LayoutSceneRect();
    SCR_SetLayoutRoot(&root);
    SCR_LayoutDrawOverlay(layout);
}

void SCR_SetLayoutLayer(uint32_t layer, handle_t data) {
    if (layer >= MAX_LAYOUT_LAYERS) return;
    layout_layers[layer] = data;
    if (layer != LAYER_WORLD_HOVER) layout_hover_dirty = true;
}

void SCR_ClearLayoutLayer(uint32_t layer) { SCR_SetLayoutLayer(layer, NULL); }

void SCR_ReleaseLayoutCameraEvents(uint32_t layer) {
    if (layer >= MAX_LAYOUT_LAYERS || !re.ReleaseEntityCameraEvents) return;
    uintptr_t const prefix = ((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1)) | ((uintptr_t)layer << 10);
    FOR_LOOP(number, MAX_LAYOUT_OBJECTS)
        re.ReleaseEntityCameraEvents(prefix | number);
}

void SCR_ReleaseWindowCameraEvents(uintptr_t window_namespace) {
    if (!window_namespace || !re.ReleaseEntityCameraEvents) return;
    uintptr_t const prefix = ((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1)) |
                            (window_namespace << 10);
    FOR_LOOP(number, MAX_LAYOUT_OBJECTS)
        re.ReleaseEntityCameraEvents(prefix | number);
}

void SCR_ClearLayoutResources(void) {
    FOR_LOOP(i, MAX_DYNAMIC_IMAGES) {
        SAFE_DELETE(layout_dynamic_pics[i], re.ReleaseTexture);
        layout_dynamic_pic_names[i][0] = '\0';
    }
    layout_dynamic_pic_cursor = 0;
    CL_ClearFrames();
}

static bool SCR_LayoutLayerVisible(uint32_t layer) { return layer < MAX_LAYOUT_LAYERS && layout_layers[layer] && !((1u << layer) & cl.playerstate.uiflags); }

/* Result screens outrank Quest when malformed/server-overlapping modal layers coexist. */
static int SCR_LayoutModalLayer(void) {
    if (SCR_LayoutLayerVisible(LAYER_GAME_RESULT)) return LAYER_GAME_RESULT;
    if (SCR_LayoutLayerVisible(LAYER_QUESTDIALOG)) return LAYER_QUESTDIALOG;
    return -1;
}

bool SCR_LayoutModalActive(void) { return SCR_LayoutModalLayer() >= 0; }

/* The words held modifiers (KEY_MOD_*) add to an order: Shift queues it, " queue"; Alt flips formation movement for
 * it, " formation", when the player's Formation toggle option is on (cl_formation_toggle); Ctrl narrows it to the
 * selection's Tab subgroup, " subgroup", always last, when the player turned Subgroup order modifier key on
 * (cl_subgroup_order), as 1.29.2 does (docs/games/warcraft-3/selection-rules.md#subgroup-orders,
 * docs/games/warcraft-3/formation-movement.md). The game decides what the words mean. */
cstring_t CL_OrderModifierWords(uint32_t mods) {
    static char words[32];
    bool const flip = (mods & KEY_MOD_ALT) && Cvar_Integer("cl_formation_toggle", 1);
    bool const sub = (mods & KEY_MOD_CTRL) && Cvar_Integer("cl_subgroup_order", 0);
    snprintf(words, sizeof(words), "%s%s%s", mods & KEY_MOD_SHIFT ? " queue" : "", flip ? " formation" : "",
             sub ? " subgroup" : "");
    return words;
}

/* A command button's order takes the held modifiers' words (CL_OrderModifierWords): Shift only where the game marked
 * the button queueable, Ctrl's subgroup on any, as a 1.29.2 Ctrl-click on Stop stops only the Tab subgroup. */
static void SCR_LayoutApplyOrderModifiers(uiFrame_t const *frame, char *command, size_t size, uint32_t mods) {
    if (!frame || frame->flags.type != FT_COMMANDBUTTON) return;
    strlcat(command, CL_OrderModifierWords(frame->flagsvalue & UIFLAG_ORDER_QUEUEABLE ? mods : mods & ~KEY_MOD_SHIFT), size);
}

/* Resolve hover in the persistent layers using the same frame order as mouse input. */
static uiFrame_t const *SCR_FindLayoutHover(vec2_t const *point, int modal_layer) {
    layout_current_window = false;
    layout_hovered_number = 0;
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        if (modal_layer >= 0 && (int)layer != modal_layer) continue;
        uint32_t flags = cl.playerstate.uiflags;
        if (!layout || layer == LAYER_WORLD_HOVER || (1 << layer) & flags) continue;
        SCR_Clear(layout);
        for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
            uiFrame_t const *frame = SCR_Frame(i - 1);
            vec2_t const at = SCR_HudPoint(layer, SCR_LayoutRect(frame), point);
            bool hit;

            if (!frame || !SCR_LayoutFrameRowsVisible(frame)) continue;
            if (frame->flags.type == FT_MULTISELECT)
                hit = SCR_LayoutMultiselectEntityAt(frame, &at) != 0;
            else
                hit = (SCR_LayoutFrameHasClickCommand(frame) ||
                       (frame->tooltip && *frame->tooltip)) &&
                      !SCR_HudSidepanel(frame, layer) && Rect_contains(SCR_LayoutRect(frame), &at);
            if (hit) {
                layout_hovered_number = frame->number;
                layout_hovered_layer = layer;
                return frame;
            }
        }
    }
    return NULL;
}

/* A replacement can give the hovered frame number to a different cell. Resolve the pointer after the packet. */
void SCR_RefreshLayoutHover(void) {
    if (!layout_hover_dirty) return;
    layout_hover_dirty = false;
    if (layout_hovered || cls.state != ca_active) return;
    vec2_t const point = SCR_ScreenToUI((int)mouse.origin.x, (int)mouse.origin.y);
    SCR_FindLayoutHover(&point, SCR_LayoutModalLayer());
}

bool SCR_LayoutMouseEvent(layoutMouseEvent_t const *mouse_event) {
    menuMouseEvent_t const event = mouse_event->event;
    int32_t const param = mouse_event->param;
    uint32_t const mods = mouse_event->mods;
    vec2_t const point = SCR_ScreenToUI(mouse_event->x, mouse_event->y);
    int const modal_layer = SCR_LayoutModalLayer();
    layout_hovered = NULL;
    if (CL_FramesMouseEvent(event, param, &point)) {
        layout_hovered_number = 0;
        return true;
    }
    uiFrame_t const *hovered_frame = SCR_FindLayoutHover(&point, modal_layer);

    /* Proxy command buttons may carry a secondary command in text. Warcraft
     * uses this for right-click autocast toggles while preserving left-click
     * targeting on the same icon. Consume both right-button edges so the click
     * cannot also become a world Smart order. */
    if (param == SDL_BUTTON_RIGHT) {
        bool const valid = hovered_frame && hovered_frame->flags.type == FT_COMMANDBUTTON &&
                           hovered_frame->text && *hovered_frame->text;
        if (event == MENU_MOUSE_DOWN) {
            layout_right_press_frame = valid ? hovered_frame->number : 0;
            layout_right_press_layer = valid ? layout_hovered_layer : 0;
            return valid;
        }
        if (event != MENU_MOUSE_UP) return false;
        bool const matched = valid && layout_right_press_frame == hovered_frame->number &&
                             layout_right_press_layer == layout_hovered_layer;
        layout_right_press_frame = 0;
        if (!matched) return false;
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "%s", hovered_frame->text);
        return true;
    }

    if (param != SDL_BUTTON_LEFT) return false;
    if (event == MENU_MOUSE_DOWN) {
        char command[CMDARG_LEN * 2];
        layout_left_down = true;
        layout_press_frame = hovered_frame ? hovered_frame->number : 0;
        layout_press_layer = hovered_frame ? layout_hovered_layer : 0;
        /* Multiselect icons are server-authored gameplay controls. They do not
         * have an onclick string, so consume the press here and resolve the
         * concrete entity on release below. */
        if (hovered_frame && hovered_frame->flags.type == FT_MULTISELECT) return true;
        if (!hovered_frame || layout_held_command[0]) return false;
        SCR_LayoutFormatOnClickCommand(hovered_frame->onclick, command, sizeof(command));
        if (command[0] != '+') return false;
        strlcpy(layout_held_command, command, sizeof(layout_held_command));
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "%s", layout_held_command);
        return false;
    }
    if (event != MENU_MOUSE_UP) return false;
    layout_left_down = false;
    bool const matched = hovered_frame && layout_press_frame == hovered_frame->number &&
                         layout_press_layer == layout_hovered_layer;
    layout_press_frame = 0;
    if (layout_held_command[0]) {
        char command[sizeof(layout_held_command)];
        strlcpy(command, layout_held_command, sizeof(command));
        command[0] = '-';
        layout_held_command[0] = '\0';
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "%s", command);
        return false;
    }

    if (!matched) return false;
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        uint32_t flags = cl.playerstate.uiflags;
        if (modal_layer >= 0 && (int)layer != modal_layer) continue;
        if (!layout || layer != layout_hovered_layer || layer == LAYER_WORLD_HOVER || (1 << layer) & flags) continue;
        SCR_Clear(layout);
        for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
            uiFrame_t const *frame = SCR_Frame(i - 1);

            if (!frame || frame->number != hovered_frame->number) continue;
            vec2_t const at = SCR_HudPoint(layer, SCR_LayoutRect(frame), &point);
            if (frame->flags.type == FT_MULTISELECT) {
                uint32_t entity = SCR_LayoutMultiselectEntityAt(frame, &at);
                if (entity) {
                    MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                    SZ_Printf(&cls.netchan.message, "focus %u", (unsigned)entity);
                    return true;
                }
                continue;
            }
            if (!SCR_LayoutFrameHasClickCommand(frame)) continue;
            if (Rect_contains(SCR_LayoutRect(frame), &at)) {
                char command[CMDARG_LEN * 2];
                SCR_LayoutFormatOnClickCommand(frame->onclick, command, sizeof(command));
                SCR_LayoutApplyOrderModifiers(frame, command, sizeof(command), mods);
                MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                SZ_Printf(&cls.netchan.message, "%s", command);
                return false;
            }
        }
    }
    return false;
}

/* Dispatch a command-button hotkey the same way a mouse click on that */
bool SCR_LayoutKeyEvent(int key, uint32_t mods) {
    if (key <= 0 || key >= 128) return false;
    int const upper = toupper((unsigned char)key);
    int const modal_layer = SCR_LayoutModalLayer();

    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        if (modal_layer >= 0 && (int)layer != modal_layer) continue;
        uint32_t flags = cl.playerstate.uiflags;
        if (!layout || layer == LAYER_WORLD_HOVER || (1 << layer) & flags) continue;
        SCR_Clear(layout);
        for (uint32_t i = SCR_NumFrames(); i > 0; i--) {
            uiFrame_t const *frame = SCR_Frame(i - 1);
            if (!frame || !SCR_LayoutFrameHasClickCommand(frame)) continue;
            /* Match any Escape-bound button via frame->hotkey == K_ESCAPE (CmdCancelBuild, CmdCancel, etc.)
             * unwrapped; keep the CmdCancel onclick fallback for frames without a hotkey byte. */
            bool const is_escape = key == K_ESCAPE &&
                (frame->hotkey == K_ESCAPE || !strcmp(frame->onclick, "button CmdCancel"));
            if (is_escape || (frame->hotkey && toupper((unsigned char)frame->hotkey) == upper)) {
                char command[CMDARG_LEN * 2];
                SCR_LayoutFormatOnClickCommand(frame->onclick, command, sizeof(command));
                SCR_LayoutApplyOrderModifiers(frame, command, sizeof(command), mods);
                MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
                SZ_Printf(&cls.netchan.message, "%s%s",
                          is_escape || frame->flags.type != FT_COMMANDBUTTON ? "" : CL_QuickCastPrefix(key), command);
                return true;
            }
        }
    }
    return false;
}

static bool SCR_LayoutSelectionBlockerType(FRAMETYPE type) {
    switch (type) {
        case FT_TEXTURE:
        case FT_BACKDROP:
        case FT_SIMPLESTATUSBAR:
        case FT_SEGMENTED_STATUSBAR:
        case FT_COMMANDBUTTON:
        case FT_MODEL:
        case FT_PORTRAIT:
        case FT_MINIMAP:
        case FT_BUILDQUEUE:
        case FT_MESSAGE_QUEUE:
        case FT_MULTISELECT:
        case FT_CHECKBOX:
        case FT_GLUECHECKBOX:
        case FT_SIMPLECHECKBOX:
        case FT_SIMPLEBUTTON:
        case FT_BUTTON:
        case FT_TEXTBUTTON:
        case FT_GLUETEXTBUTTON:
        case FT_GLUEBUTTON:
            return true;
        default:
            return false;
    }
}

static bool SCR_RangesOverlap(float a0, float a1, float b0, float b1) {
    return MAX(a0, b0) < MIN(a1, b1);
}

/* The WC3 command console is not a flat rectangle: the info/status and command
 * panels protrude above the world viewport's bottom edge.  Selection starts in
 * the world, so constrain its moving corner against visible bottom-console
 * frames before the renderer sees the marquee.  This keeps selection geometry
 * and selection hit-testing out of authored HUD regions instead of relying on
 * transparent console art to hide the line.  The camera image's bottom (the
 * viewport, not the scissor RDF_FILL_SCISSOR widens) is the line; full-screen
 * world games have it at UI_BASE_HEIGHT, making this a no-op.  Only frames in
 * the marquee's columns clamp, so beside a centred console it runs freely. */
void SCR_LayoutClampSelectionRect(rect_t *rect) {
    vec2_t start, finish, clamped;
    float world_bottom;
    float xmin, xmax;
    size2_t window;

    if (!rect) {
        return;
    }
    window = re.GetWindowSize();
    if (window.width <= 0 || window.height <= 0 || cl.viewDef.viewport.y <= 0.0f) {
        return;
    }

    start = SCR_ScreenToUI((int)rect->x, (int)rect->y);
    finish = SCR_ScreenToUI((int)(rect->x + rect->w), (int)(rect->y + rect->h));
    clamped = finish;
    world_bottom = (1.0f - cl.viewDef.viewport.y * SCR_HudScale()) * UI_BASE_HEIGHT;
    xmin = MIN(start.x, finish.x);
    xmax = MAX(start.x, finish.x);

    /* Clamp vertical travel first.  Only frames that extend into the bottom
     * console count; upper resource/command strips are not part of this mask. */
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        uint32_t flags = cl.playerstate.uiflags;
        if (!layout || layer == LAYER_WORLD_HOVER || ((1 << layer) & flags)) continue;
        SCR_Clear(layout);
        FOR_LOOP(i, SCR_NumFrames()) {
            uiFrame_t const *frame = SCR_Frame(i);
            rect_t const *r;
            float bottom;
            if (!frame || !SCR_LayoutSelectionBlockerType(frame->flags.type)) continue;
            rect_t const shown = SCR_HudRect(layer, SCR_LayoutRect(frame));
            r = &shown;
            if (!r || r->w <= 0.0f || r->h <= 0.0f) continue;
            bottom = r->y + r->h;
            if (bottom < world_bottom || !SCR_RangesOverlap(xmin, xmax, r->x, r->x + r->w)) continue;

            if (finish.y > start.y && r->y > start.y && r->y < clamped.y) {
                clamped.y = r->y;
            } else if (finish.y < start.y && bottom < start.y && bottom > clamped.y) {
                clamped.y = bottom;
            }
        }
    }

    rect->w = (clamped.x / SCR_UICanvasWidth()) * window.width - rect->x;
    rect->h = (clamped.y / UI_BASE_HEIGHT) * window.height - rect->y;
}

bool SCR_LayoutHitTest(int x, int y) {
    vec2_t const point = SCR_ScreenToUI(x, y);
    if (SCR_LayoutModalActive() || CL_FramesBlock(&point)) return true;
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) {
        handle_t layout = layout_layers[layer];
        uint32_t flags = cl.playerstate.uiflags;
        if (!layout || layer == LAYER_WORLD_HOVER || (1 << layer) & flags) continue;
        SCR_Clear(layout);
        FOR_LOOP(i, SCR_NumFrames()) {
            uiFrame_t const *frame = SCR_Frame(i);
            if (!frame) continue;
            vec2_t const at = SCR_HudPoint(layer, SCR_LayoutRect(frame), &point);
            if (SCR_HudSidepanel(frame, layer)) continue;
            /* Persistent controls may intentionally sit over the world instead
             * of over a console texture. Any clickable server-authored frame
             * is gameplay UI and must suppress world selection underneath it. */
            if (frame->flags.type == FT_MULTISELECT) {
                if (SCR_LayoutMultiselectEntityAt(frame, &at)) return true;
                continue;
            }
            /* Texture tiles mask console input even without a command or
             * tooltip; making all textures pass through leaks clicks to the world. */
            if (frame->flags.type != FT_TEXTURE &&
                !SCR_LayoutFrameHasClickCommand(frame) &&
                !(frame->tooltip && *frame->tooltip)) continue;
            if (Rect_contains(SCR_LayoutRect(frame), &at)) return true;
        }
    }
    return false;
}

/* Consume the old wire shape to preserve packet alignment; current games author svc_layout. */
void CL_ParseUnitUI(sizeBuf_t *msg) {
    int count = MSG_ReadByte(msg);
    if (count) fprintf(stderr, "CL_ParseUnitUI: obsolete HUD packet; server must author svc_layout\n");
    for (int i = 0; i < count && msg->readcount < msg->cursize; i++) {
        MSG_ReadShort(msg);
        for (int kind = 0; kind < 3; kind++) {
            int items = MSG_ReadByte(msg), strings = kind == 0 ? 4 : kind == 1 ? 3 : 1;
            for (int j = 0; j < items && msg->readcount < msg->cursize; j++) {
                for (int k = 0; k < strings; k++) MSG_ReadString2(msg);
                if (kind == 2) MSG_ReadShort(msg);
                else MSG_ReadByte(msg);
            }
        }
    }
}

#ifdef BZ_TESTS
#include "shared/test.h"
#include "cl_tooltip_anchor_test.inc"
#include "cl_gamepad_card_test.inc"
#include "cl_gamepad_hints_test.inc"

TEST(client_layout, health_fraction_gradient_follows_portrait_colour) {
    color32_t color;
    color = SCR_HealthFractionColor(0.0f);
    T_EQ(color.r, 255); T_EQ(color.g, 0); T_EQ(color.b, 0);
    color = SCR_HealthFractionColor(0.25f);
    T_EQ(color.r, 255); T_EQ(color.g, 128); T_EQ(color.b, 0);
    color = SCR_HealthFractionColor(0.5f);
    T_EQ(color.r, 255); T_EQ(color.g, 255); T_EQ(color.b, 0);
    color = SCR_HealthFractionColor(0.75f);
    T_EQ(color.r, 128); T_EQ(color.g, 255); T_EQ(color.b, 0);
    color = SCR_HealthFractionColor(1.0f);
    T_EQ(color.r, 0); T_EQ(color.g, 255); T_EQ(color.b, 0);
    color = SCR_HealthFractionColor(-1.0f);
    T_EQ(color.r, 255); T_EQ(color.g, 0);
    color = SCR_HealthFractionColor(2.0f);
    T_EQ(color.r, 0); T_EQ(color.g, 255);
}

/* Exercise transport decoding and actual renderer fraction binding together.
 * Deliberately leave the world snapshot missing: these are HUD-only values. */
TEST(client_layout, loading_rows_read_each_players_progress) {
    PATHSTR saved;
    float value = -1.0f;
    strlcpy(saved, cl.configstrings[CS_LOADING_PROGRESS], sizeof(saved));
    strlcpy(cl.configstrings[CS_LOADING_PROGRESS], "0:100 3:40 23:70", sizeof(cl.configstrings[CS_LOADING_PROGRESS]));
    T_ASSERT(SCR_LayoutContextValue(UI_STAT_LOADING_PLAYER_PROGRESS + 3, &value)); T_FEQ(value, 0.4f, 0.0001f);
    T_ASSERT(SCR_LayoutContextValue(UI_STAT_LOADING_PLAYER_PROGRESS + 23, &value)); T_FEQ(value, 0.7f, 0.0001f);
    T_ASSERT(SCR_LayoutContextValue(UI_STAT_LOADING_PLAYER_PROGRESS + 0, &value)); T_FEQ(value, 1.0f, 0.0001f);
    T_ASSERT(SCR_LayoutContextValue(UI_STAT_LOADING_PLAYER_PROGRESS + 7, &value)); T_FEQ(value, 0.0f, 0.0001f);
    strlcpy(cl.configstrings[CS_LOADING_PROGRESS], saved, sizeof(cl.configstrings[CS_LOADING_PROGRESS]));
}

TEST(client_layout, hero_statusbars_decode_out_of_view_vitals_and_mana_pool_changes) {
    uint32_t const number = 17;
    __typeof__(cl.ui_entity_stats[number]) const saved = cl.ui_entity_stats[number];
    entityState_t const world = cl.ents[number].current;
    uint8_t data[64];
    sizeBuf_t msg;
    uiFrame_t frame = { .flags = { .type = FT_SIMPLESTATUSBAR }, .stat = ENT_HEALTH, .value = 17.0f };
    float value = -1.0f;

    frame.flagsvalue |= UIFLAG_ENTITY_STATUSBAR;
    cl.ents[number].current = (entityState_t){0};
    cl.ui_entity_stats[number].valid = 0;
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 1);
    MSG_WriteShort(&msg, 17); MSG_WriteByte(&msg, 128); MSG_WriteByte(&msg, 64); MSG_WriteByte(&msg, 1);
    MSG_WriteByte(&msg, svc_nop); /* Other server messages can follow in the same datagram. */
    msg.readcount = 0;
    T_ASSERT(CL_ParseUIEntityStats(&msg));
    T_EQ(msg.readcount, msg.cursize - 1);
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, BYTE2FLOAT(128), 0.0001f);
    frame.stat = ENT_MANA;
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, BYTE2FLOAT(64), 0.0001f);

    /* Mana bar exists in layout, but is hidden until its pool becomes available. */
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 1);
    MSG_WriteShort(&msg, 17); MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 0);
    msg.readcount = 0;
    CL_ParseUIEntityStats(&msg);
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));
    frame.stat = ENT_HEALTH;
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, 0.0f, 0.0001f);

    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 1);
    MSG_WriteShort(&msg, 17); MSG_WriteByte(&msg, 100); MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 1);
    msg.readcount = 0;
    CL_ParseUIEntityStats(&msg);
    frame.stat = ENT_MANA;
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, 0.0f, 0.0001f);
    frame.value = 17.5f;
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));
    frame.value = (float)MAX_CLIENT_ENTITIES;
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));
    frame.value = 17.0f;
    frame.stat = ENT_CARGO;
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));
    cl.ui_entity_stats[number] = saved;
    cl.ents[number].current = world;
}

/* A new roster/owner change must discard stale values before new updates. */
TEST(client_layout, hero_statusbars_clear_roster_on_reuse_and_ignore_malformed_packets) {
    void *saved = malloc(sizeof(cl.ui_entity_stats));
    uint8_t data[64];
    sizeBuf_t msg;
    uiFrame_t frame = { .flags = { .type = FT_SIMPLESTATUSBAR }, .stat = ENT_HEALTH, .value = 17.0f };
    /* Set before the lookups: MinGW's -O2 cannot see that a true SCR_LayoutStatusbarValue writes it
     * (-Wmaybe-uninitialized in the Windows release test build). -1 matches no expected fraction. */
    float value = -1.0f;

    T_NOT_NULL(saved);
    if (!saved) return;
    memcpy(saved, cl.ui_entity_stats, sizeof(cl.ui_entity_stats));
    frame.flagsvalue |= UIFLAG_ENTITY_STATUSBAR;
    cl.ui_entity_stats[17].hp = 255;
    cl.ui_entity_stats[17].valid = 1;
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 1); MSG_WriteByte(&msg, 0);
    msg.readcount = 0;
    CL_ParseUIEntityStats(&msg);
    T_ASSERT(!SCR_LayoutStatusbarValue(&frame, &value));

    /* Truncation must not mutate cached values, even with clear=true. */
    cl.ui_entity_stats[17].hp = 128;
    cl.ui_entity_stats[17].valid = 1;
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 1); MSG_WriteByte(&msg, 1); MSG_WriteShort(&msg, 17);
    msg.readcount = 0;
    CL_ParseUIEntityStats(&msg);
    T_EQ(msg.readcount, 0); /* A failed parser leaves cursor ownership to dispatch. */
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, BYTE2FLOAT(128), 0.0001f);

    /* A complete packet with an invalid row must also be rejected atomically,
     * including its clear bit. */
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, 1); MSG_WriteByte(&msg, 1);
    MSG_WriteShort(&msg, 0); MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 0); MSG_WriteByte(&msg, 0);
    msg.readcount = 0;
    CL_ParseUIEntityStats(&msg);
    T_EQ(msg.readcount, 0);
    T_ASSERT(SCR_LayoutStatusbarValue(&frame, &value));
    T_FEQ(value, BYTE2FLOAT(128), 0.0001f);
    memcpy(cl.ui_entity_stats, saved, sizeof(cl.ui_entity_stats));
    free(saved);
}

/* Change only the fields used by selection resolution, so these tests do not
 * disrupt unrelated renderer and client fixtures. Every test restores them. */
TEST(client_layout, selected_entity_lookup_is_reused_only_inside_a_draw) {
    uint32_t const saved_count = cl.num_entities;
    uint32_t saved_flags[4];
    __typeof__(layout_selected_cache) const saved_cache = layout_selected_cache;

    FOR_LOOP(i, 4) {
        saved_flags[i] = cl.ents[i].current.renderfx;
        cl.ents[i].current.renderfx = 0;
    }
    cl.num_entities = 4;
    layout_selected_cache = (__typeof__(layout_selected_cache)){0};
    cl.ents[1].current.renderfx = RF_SELECTED;
    cl.ents[2].current.renderfx = RF_SELECTED;

    /* The old scan's lowest selected slot has precedence. */
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[1].current);
    SCR_BeginSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[1].current);
    cl.ents[1].current.renderfx = 0;
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[1].current); /* no second scan */

    /* Nested overlays must not invalidate the enclosing HUD's result. */
    SCR_BeginSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[1].current);
    SCR_EndSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[1].current);
    SCR_EndSelectedEntityDraw();

    /* Independent direct draws and following frames see the new selection. */
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[2].current);
    SCR_BeginSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[2].current);
    SCR_EndSelectedEntityDraw();

    FOR_LOOP(i, 4) cl.ents[i].current.renderfx = saved_flags[i];
    cl.num_entities = saved_count;
    layout_selected_cache = saved_cache;
}

TEST(client_layout, selected_entity_lookup_caches_empty_selection_and_restarts) {
    uint32_t const saved_count = cl.num_entities;
    uint32_t saved_flags[3];
    __typeof__(layout_selected_cache) const saved_cache = layout_selected_cache;

    FOR_LOOP(i, 3) {
        saved_flags[i] = cl.ents[i].current.renderfx;
        cl.ents[i].current.renderfx = 0;
    }
    cl.num_entities = 3;
    layout_selected_cache = (__typeof__(layout_selected_cache)){0};

    SCR_BeginSelectedEntityDraw();
    T_NULL(SCR_LayoutSelectedEntity());
    cl.ents[0].current.renderfx = RF_SELECTED;
    T_NULL(SCR_LayoutSelectedEntity()); /* cached NULL, not a new scan */
    SCR_EndSelectedEntityDraw();

    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[0].current);
    SCR_BeginSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[0].current);
    SCR_EndSelectedEntityDraw();

    /* A reused slot and a new entity count cannot inherit the old result. */
    cl.num_entities = 0;
    T_NULL(SCR_LayoutSelectedEntity());
    SCR_BeginSelectedEntityDraw();
    T_NULL(SCR_LayoutSelectedEntity());
    SCR_EndSelectedEntityDraw();
    cl.num_entities = 3;
    cl.ents[0].current.renderfx = 0;
    cl.ents[2].current.renderfx = RF_SELECTED;
    SCR_BeginSelectedEntityDraw();
    T_EQ(SCR_LayoutSelectedEntity(), &cl.ents[2].current);
    SCR_EndSelectedEntityDraw();

    FOR_LOOP(i, 3) cl.ents[i].current.renderfx = saved_flags[i];
    cl.num_entities = saved_count;
    layout_selected_cache = saved_cache;
}

TEST(client_layout, radial_x_uses_inventory_right_click_command) {
    uint8_t data[64];
    sizeBuf_t old_message = cls.netchan.message;
    bool const old_open = gamepad_radial_open;
    int const old_page = gamepad_radial_page;
    int const old_sector = gamepad_radial_sector;
    gamepadRadialItem_t const old_item = gamepad_radial[1][8];
    gamepad_radial_open = true;
    gamepad_radial_page = 1;
    gamepad_radial_sector = 8;
    gamepad_radial[1][8] = (gamepadRadialItem_t){
        .frame = { .flags = { .type = FT_COMMANDBUTTON }, .text = "itemdrag 2" },
        .present = true,
    };
    SZ_Init(&cls.netchan.message, data, sizeof(data));

    T_ASSERT(SCR_GamepadRadialSecondaryClick());
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_stringcmd);
    T_STREQ(MSG_ReadString2(&cls.netchan.message), "itemdrag 2");

    gamepad_radial[1][8] = old_item;
    gamepad_radial_open = old_open;
    gamepad_radial_page = old_page;
    gamepad_radial_sector = old_sector;
    cls.netchan.message = old_message;
}
#endif
