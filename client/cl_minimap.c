#include "client.h"
#include "cl_hud_scale.h"
#include "cl_clock.h"
#include "cl_input_local.h"
#include "cl_peers.h"

#define CL_MINIMAP_PING_COUNT 16 // markers; bounds simultaneous transient minimap attention effects
#define CL_MINIMAP_RECENT_COUNT 8 // positions; bounds Warcraft-style recent-alert Space recall
#define CL_MINIMAP_PACKET_SIZE 17 // bytes; fixed svc_minimap_ping payload size used for bounds validation

typedef struct {
    bool active;
    vec2_t position;
    color32_t color;
    uint32_t start_time, end_time;
    uint32_t flags;
} minimapPing_t;

static bool minimap_drag_active;
static minimapPing_t minimap_pings[CL_MINIMAP_PING_COUNT];
static vec2_t minimap_recent[CL_MINIMAP_RECENT_COUNT];
static uint32_t minimap_recent_count, minimap_recent_cursor;

/* Keep each predicted XYZ sample terrain-relative before replacing its XY, including unacknowledged snapshots. */
void CL_PredictCameraPosition(vec2_t pos) {
    bool terrain = re.CameraUsesTerrainHeight();
    float height = terrain ? re.GetCameraHeightAtPoint(pos.x, pos.y) : 0.0f;
    FOR_LOOP(i, 2) {
        vec3_t *org = &cl.viewDef.camerastate[i].origin;
        /* Changing XY alone paired the previous terrain Z with the new location and caused acknowledgment jumps. */
        if (terrain) org->z += height - re.GetCameraHeightAtPoint(org->x, org->y);
        org->x = pos.x; org->y = pos.y;
    }
}

/* Apply one camera position through local prediction and the authoritative client message. */
void CL_SetCameraPosition(vec2_t position) {
    if (cl.playerstate.rdflags & RDF_CAMERA_LOCKED) return;
    position = CL_ClampCameraPosition(position);
    CL_PredictCameraPosition(position);
    cl.camera_prediction.active = true;
    cl.camera_prediction.scrolling = false;
    cl.camera_prediction.origin = position;
    cl.camera_prediction.focus_ms = cl.time;
    MSG_WriteByte(&cls.netchan.message, clc_input);
    MSG_WriteInput(&cls.netchan.message, &(inputCmd_t){ .action = BZ_INPUT_FOCUS, .focus = position });
}

void CL_ClearMinimap(void) {
    minimap_drag_active = false;
    memset(minimap_pings, 0, sizeof(minimap_pings));
    memset(minimap_recent, 0, sizeof(minimap_recent));
    minimap_recent_count = minimap_recent_cursor = 0;
}

/* Keep newest alert positions first so Space traversal is deterministic. */
static void CL_RememberMinimapPosition(vec2_t const *position) {
    uint32_t move = MIN(minimap_recent_count, CL_MINIMAP_RECENT_COUNT - 1);
    if (move) memmove(&minimap_recent[1], minimap_recent, move * sizeof(*minimap_recent));
    minimap_recent[0] = *position;
    minimap_recent_count = MIN(minimap_recent_count + 1, CL_MINIMAP_RECENT_COUNT);
    minimap_recent_cursor = 0;
}

/* Decode the fixed transient marker packet directly into client presentation state. A marker lives on the HUD's clock:
 * a pause holds the scene's, and with it a signal stayed until the pause ended (#2108). */
void CL_ParseMinimapPing(sizeBuf_t *msg) {
    uint32_t const now = CL_HudTime();
    minimapPing_t ping = { .active = true, .start_time = now };
    uint32_t slot = CL_MINIMAP_PING_COUNT, oldest = 0, oldest_age = 0;
    float duration;

    if (!msg || msg->cursize - msg->readcount < CL_MINIMAP_PACKET_SIZE) {
        fprintf(stderr, "CL_ParseMinimapPing: truncated payload\n");
        if (msg) msg->readcount = msg->cursize;
        return;
    }
    ping.position.x = MSG_ReadFloat(msg); ping.position.y = MSG_ReadFloat(msg);
    duration = MSG_ReadFloat(msg);
    ping.color = MAKE(color32_t, MSG_ReadByte(msg), MSG_ReadByte(msg), MSG_ReadByte(msg), MSG_ReadByte(msg));
    ping.flags = (uint32_t)MSG_ReadByte(msg);
    if (!isfinite(ping.position.x) || !isfinite(ping.position.y) || !isfinite(duration) || duration <= 0.0f ||
        duration > MINIMAP_PING_DURATION_MAX) {
        fprintf(stderr, "CL_ParseMinimapPing: invalid duration=%.3f\n", duration);
        return;
    }
    if (ping.flags & MINIMAP_PING_RESET_RECALL) {
        minimap_recent_count = minimap_recent_cursor = 0;
        return;
    }
    ping.end_time = now + (uint32_t)MAX(1.0f, duration * 1000.0f);
    FOR_LOOP(i, CL_MINIMAP_PING_COUNT) {
        uint32_t age;
        if (!minimap_pings[i].active) { slot = i; break; }
        age = CL_AgeAt(now, minimap_pings[i].start_time);
        if (slot == CL_MINIMAP_PING_COUNT && age >= oldest_age) { oldest = i; oldest_age = age; }
    }
    if (slot == CL_MINIMAP_PING_COUNT) slot = oldest;
    minimap_pings[slot] = ping;
    if (ping.flags & MINIMAP_PING_REMEMBER) CL_RememberMinimapPosition(&ping.position);
}

/* The fallback is measured in window pixels, then projected onto the authored UI canvas. */
static void CL_DrawMinimapFallback(minimapPing_t const *ping, vec2_t point) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (!canvas->window.width || !canvas->window.height) return;
    float const x = canvas->scene.w / canvas->window.width;
    float const y = canvas->scene.h / canvas->window.height;
    float const pulse = 3.0f + (float)(CL_AgeAt(CL_HudTime(), ping->start_time) % 500) / 250.0f;
    rect_t marker = { point.x - pulse * x, point.y - y, 2 * pulse * x, 2 * y };
    re.DrawFill(&marker, ping->color);
    marker = (rect_t){ point.x - x, point.y - pulse * y, 2 * x, 2 * pulse * y };
    re.DrawFill(&marker, ping->color);
    if (ping->flags & MINIMAP_PING_EXTRA_EFFECTS) {
        float const accent = pulse + 2;
        marker = (rect_t){ point.x - accent * x, point.y - accent * y, 2 * accent * x, y };
        re.DrawFill(&marker, ping->color);
    }
}

/* Draw authored models when supplied; otherwise use a generic colored attention marker. */
static void CL_DrawMinimapPings(void) {
    FOR_LOOP(i, CL_MINIMAP_PING_COUNT) {
        minimapPing_t *ping = &minimap_pings[i];
        vec2_t screen;
        if (!ping->active) continue;
        bool const over = (int32_t)(CL_HudTime() - ping->end_time) >= 0;
        if (!re.WorldToMinimap(&ping->position, &screen)) { ping->active = !over; continue; }
        if (cl.minimap_model) {
            /* Tinted as 1.29.2 tints the plain-textured Minimap-Ping.mdl (issue #574); the game's renderer picks the
             * sequences from the flags (#749). One id per slot, so two pings keep their own animation. The slot
             * stays past the duration while the renderer still draws the ping's end: 1.29.2 fades each ping out
             * after its duration, and dropping it at the duration cut that off (#749). */
            ping->active = re.DrawMinimapPing(&MAKE(drawMinimapPing_t, .model = cl.minimap_model, .x = screen.x, .y = screen.y, .tint = ping->color, .flags = ping->flags, .start_time = ping->start_time, .end_time = ping->end_time, .id = ping));
            continue;
        }
        if (over) { ping->active = false; continue; }
        CL_DrawMinimapFallback(ping, screen);
    }
}

/* Draw the server-authored minimap frame, all transient attention markers and the other players' pointers. */
void CL_LayoutDrawMinimap(uiFrame_t const *frame, rect_t const *screen) {
    /* bool is a byte and truncated bit 15 to zero, selecting the unloaded gameplay texture. */
    bool preview = frame->flagsvalue & UIFLAG_MINIMAP_PREVIEW;
    texture_t const *terrain = !preview && frame->tex.index ? CL_Pic(frame->tex.index) : NULL;
    re.DrawMinimap(screen, preview ? frame->text : NULL, terrain);
    if (preview) return;
    CL_DrawMinimapPings();
    CL_DrawPeersMinimap();
}

/* Left-click (or click-drag) on the minimap recenters the camera there, or gives a waiting command its point. The
 * held modifiers go along, as with a click in the world: Shift queues the order. */
bool CL_TryMinimapClick(float x, float y) {
    vec2_t world;
    /* TraceMinimap is mandatory; its result reports whether a minimap was hit. */
    if (!CL_GameplayInputReady() || !CL_TraceMinimap(x, y, &world)) return false;
    if (cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] & CURSOR_INPUT_MINIMAP_POINT) {
        MSG_WriteByte(&cls.netchan.message, clc_stringcmd);
        SZ_Printf(&cls.netchan.message, "point %d %d%s", (int)world.x, (int)world.y, CL_HeldOrderWords());
        return true;
    }
    minimap_drag_active = true;
    CL_SetCameraPosition(world);
    return true;
}

void CL_UpdateMinimapDrag(float x, float y) {
    vec2_t world;
    if (!minimap_drag_active || !CL_TraceMinimap(x, y, &world)) return;
    CL_SetCameraPosition(world);
}

void CL_EndMinimapDrag(void) { minimap_drag_active = false; }

/* Space cycles newest-first through remembered attention markers. */
bool CL_MinimapKeyEvent(int key, bool repeat) {
    if (key != SDLK_SPACE || !minimap_recent_count || !CL_GameplayInputReady() || CL_WindowModalActive()) return false;
    if (repeat) return true;
    if (minimap_recent_cursor >= minimap_recent_count) minimap_recent_cursor = 0;
    CL_SetCameraPosition(minimap_recent[minimap_recent_cursor++]);
    if (minimap_recent_cursor >= minimap_recent_count) minimap_recent_cursor = 0;
    return true;
}

#ifdef BZ_TESTS
uint32_t CL_MinimapPingCount(void) {
    uint32_t count = 0;
    FOR_LOOP(i, CL_MINIMAP_PING_COUNT) count += minimap_pings[i].active ? 1 : 0;
    return count;
}
uint32_t CL_MinimapRecentCount(void) { return minimap_recent_count; }
#endif
