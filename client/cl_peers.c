/*
 * cl_peers.c — what the other players of the game show of their screens while they play, and what this client tells of
 * its own (common/peers.h, docs/architecture/network.md#peers).
 *
 * The game decides who shows what to whom, what a pointer looks like, which command it is about to give and when it
 * fades. This file keeps each frame's snapshot, moves the pointers on between two samples and draws: the pointers and
 * their names under the HUD, a mark for each on the minimap, the structures about to be placed among the entities, and
 * the selections as rings (renderMark_t). The other way round it tells the game where this client's own pointer is,
 * only while the game asks for it (CURSOR_INPUT_REPORT).
 */
#include "cl_hud_scale.h"
#include "cl_peers.h"
#include "cl_input_local.h"
#include "cl_replay.h"
#include "common/peers.h"

#define PEER_REPORT_MSEC 100 // ms between two looks for the pointer's place, each worth a report if it moved: a frame of
                             // the game, which takes one sample to the others
#define PEER_REPEAT_MSEC 1000 // ms; a pointer at rest is told again this often: a report goes out once and may be lost
#define PEER_SPAN 150 // ms a pointer takes to a new sample: one and a half of the game's frames (CL_PeersShare)
#define PEER_GLIDE_MAX 1500.0f // world units, about a screen; one that went further in a frame jumped (minimap, camera)
#define PEER_AREA_ALPHA 170 // 0..255; a spell area at full strength, below the player's own (CURSOR_AREA_ALPHA, cl_view.c)
#define PEER_ICON_SIZE 0.019f // UI units; half a command button, so that the pointer stays the first thing seen
#define PEER_ICON_X 0.016f // UI units right of the pointer's tip, clear of every race's hand and crosshair
#define PEER_ICON_Y 0.003f // UI units below it
#define PEER_NAME_X 0.006f // UI units right of the pointer's tip
#define PEER_NAME_Y 0.026f // UI units below it, under the hand and the icon
#define PEER_MAP_ARM 4.0f // window pixels; half a minimap mark's length, longer than a unit's dot is wide
#define PEER_MAP_HALF 1.0f // window pixels; half its thickness

typedef struct {
    peerPointer_t now; /* the newest sample */
    vec2_t from;       /* world units; where it was drawn when that sample came */
    float from_alpha;  /* 0..255; how strong */
} peer_t;

/* The newest snapshot. A server frame replaces it whole, so nothing here outlives a player who stopped showing. */
static struct {
    peersHeader_t count;
    peer_t pointers[MAX_PEERS];
    peerGhost_t ghosts[MAX_PEER_GHOSTS];
    peerMark_t marks[MAX_PEER_MARKS];
    uint32_t at;     /* CL_RealTime() ms it came */
    uint32_t frames; /* sections since the client started, for `peers` */
} peers;

static struct {
    inputCmd_t cmd;  /* the last report */
    uint32_t at;     /* CL_RealTime() ms it went out */
    uint32_t looked; /* CL_RealTime() ms the pointer's place was last looked for */
    uint32_t count;  /* reports since the client started, for `peers` */
    bool sent;       /* since the game asked */
} report;

void CL_ClearPeers(void) { peers.count = (peersHeader_t){ 0 }; }

/* How far the pointers are on their way from where they were drawn to the newest sample, 0..1. Real time, not the
 * scene's: in a paused game, when players show each other the plan, the scene's clock stands still.
 *
 * The span is fixed, and longer than a frame of the game, so that a frame up to 50 ms late finds the pointer still on its
 * way. It was the time since the frame before: an early frame then sent the pointer off too fast, and it waited for the
 * next. With frames 10 ms early or late it stood still for 13 % of a movement and went up to twice its speed; now that is
 * 0 % and 1.4 times, for 45 ms more delay (270 in all, most of it the report's and the game's 100 ms). */
static float CL_PeersShare(void) {
    uint32_t const age = CL_RealTime() - peers.at;
    return age < PEER_SPAN ? (float)age / PEER_SPAN : 1.0f;
}

static vec2_t CL_PeerPoint(peer_t const *peer) {
    return Vector2_lerp(&peer->from, &(vec2_t){ peer->now.x, peer->now.y }, CL_PeersShare());
}

static float CL_PeerAlpha(peer_t const *peer) { return LerpNumber(peer->from_alpha, peer->now.alpha, CL_PeersShare()); }

/* A pointer's new sample starts at the place it is drawn at now, found by its id; one that was not there before, or
 * jumped, is at the new place at once. A new one still fades in. */
static peer_t CL_PeerSample(peerPointer_t const *now, peer_t const *old, uint32_t num_old) {
    peer_t peer = { .now = *now, .from = { now->x, now->y } };
    FOR_LOOP(i, num_old) {
        if (old[i].now.id != now->id) continue;
        peer.from_alpha = old[i].from_alpha;
        if (Vector2_distance(&old[i].from, &peer.from) <= PEER_GLIDE_MAX) peer.from = old[i].from;
        break;
    }
    return peer;
}

/* In a game the server keeps to this player's boxes and leaves the rest out. A replay has all that its own player was
 * shown, so there the boxes of whoever watches it are kept to here. A pointer that is about to give an order has the
 * order's icon or area, or a structure in place of its hand. */
static void CL_TrimReplayPeers(void) {
    bool const cursors = Cvar_Integer("cl_ally_cursors", 1), orders = Cvar_Integer("cl_ally_orders", 1);
    uint32_t kept = 0;
    FOR_LOOP(i, peers.count.pointers) {
        peer_t peer = peers.pointers[i];
        bool const order = orders && (peer.now.icon || peer.now.area || !peer.now.model);
        if (!order && !cursors) continue;
        if (!order) peer.now.icon = peer.now.area = 0;
        peers.pointers[kept++] = peer;
    }
    peers.count.pointers = (uint8_t)kept;
    if (!orders) peers.count.ghosts = 0;
    if (!Cvar_Integer("cl_ally_selections", 1)) peers.count.marks = 0;
}

/* The BZ_GAME_DATAGRAM_PEERS section of a server frame. */
bool CL_ParsePeers(sizeBuf_t *msg) {
    uint32_t const left = msg->cursize - msg->readcount, num_old = peers.count.pointers;
    peersHeader_t count = { 0 };
    peerPointer_t pointer;
    peer_t old[MAX_PEERS];

    if (left >= sizeof(count)) memcpy(&count, msg->data + msg->readcount, sizeof(count));
    if (left < sizeof(count) || count.pointers > MAX_PEERS || count.ghosts > MAX_PEER_GHOSTS || count.marks > MAX_PEER_MARKS ||
        left - sizeof(count) < peers_size(&count)) {
        fprintf(stderr, "CL_ParsePeers: %u pointers, %u ghosts and %u marks in %u bytes\n", (unsigned)count.pointers,
                (unsigned)count.ghosts, (unsigned)count.marks, (unsigned)left);
        return false;
    }
    FOR_LOOP(i, num_old) {
        old[i] = peers.pointers[i];
        old[i].from = CL_PeerPoint(peers.pointers + i), old[i].from_alpha = CL_PeerAlpha(peers.pointers + i);
    }
    MSG_Read(msg, &peers.count, sizeof(peers.count));
    FOR_LOOP(i, count.pointers) {
        MSG_Read(msg, &pointer, sizeof(pointer));
        peers.pointers[i] = CL_PeerSample(&pointer, old, num_old);
    }
    MSG_Read(msg, peers.ghosts, count.ghosts * sizeof(*peers.ghosts));
    MSG_Read(msg, peers.marks, count.marks * sizeof(*peers.marks));
    if (CL_ReplayActive()) CL_TrimReplayPeers();
    peers.at = CL_RealTime();
    peers.frames++;
    return true;
}

/* A structure another player is about to place: the building itself, see-through and half its player's colour, and as
 * still as the player's own. It is no entity of the game: the pointer does not take it. */
static void CL_AddPeerGhost(peerGhost_t const *ghost) {
    color32_t const team = re.TeamColor(ghost->color);
    renderEntity_t ent = {
        .origin = { ghost->x, ghost->y, re.GetHeightAtPoint(ghost->x, ghost->y) },
        .model = CL_Model(ghost->model),
        .team = ghost->color, .scale = ghost->scale, .angle = ghost->angle, .frame = ghost->frame, .oldframe = ghost->frame,
        .tint = { 128 + team.r / 2, 128 + team.g / 2, 128 + team.b / 2, ghost->alpha }, .tint_valid = true,
        .flags = RF_MDX_EMISSION_PAUSED | RF_MDX_ANIMATION_PAUSED | RF_NO_SHADOW | RF_NOT_SELECTABLE,
    };
    if (ent.model) V_AddEntity(&ent);
}

static void CL_AddPeerArea(peer_t const *peer) {
    renderDecal_t decal = {
        .origin = CL_PeerPoint(peer), .color = re.TeamColor(peer->now.color), .radius = peer->now.area_radius,
        .texture = CL_Pic(peer->now.area), .recolor = true,
    };
    decal.color.a = (uint8_t)(PEER_AREA_ALPHA * CL_PeerAlpha(peer) / 255.0f);
    if (peer->now.area && decal.texture && decal.radius > 0) V_AddDecal(&decal);
}

void CL_AddPeers(void) {
    FOR_LOOP(i, peers.count.ghosts) CL_AddPeerGhost(peers.ghosts + i);
    FOR_LOOP(i, peers.count.pointers) CL_AddPeerArea(peers.pointers + i);
}

/* A selected entity is found in the view by its number, so its ring moves with it. One that is not in the view (just
 * gone, or outside a trimmed snapshot) has no ring. */
void CL_MarkPeers(viewDef_t *view) {
    static struct { uint16_t slot; uint8_t rings; } seen[MAX_CLIENT_ENTITIES]; /* slot: 1 + the entity's index, 0 none */
    static renderMark_t marks[MAX_PEER_MARKS];

    view->marks = marks, view->num_marks = 0;
    if (!peers.count.marks) return;
    memset(seen, 0, sizeof(seen));
    /* Backwards, so that of an entity's two models (a carried one follows it) the first is found. */
    for (uint32_t i = MIN(view->num_entities, (uint32_t)MAX_CLIENT_ENTITIES); i--;)
        if (view->entities[i].number && view->entities[i].number < MAX_CLIENT_ENTITIES) seen[view->entities[i].number].slot = (uint16_t)(i + 1);
    FOR_LOOP(i, peers.count.marks) {
        peerMark_t const *mark = peers.marks + i;
        if (mark->entity >= MAX_CLIENT_ENTITIES || !seen[mark->entity].slot) continue;
        marks[view->num_marks++] = (renderMark_t){ .entity = seen[mark->entity].slot - 1u,
            .ring = seen[mark->entity].rings++, .color = re.TeamColor(mark->color) };
    }
}

static cstring_t CL_PeerName(peer_t const *peer) {
    cstring_t const name = CL_EntityName(peer->now.name);
    return name ? name : "";
}

/* The player's name, as two colours can look alike and names do not. White on a dark edge: in the player's own colour a
 * brown, purple or dark blue one was as dark as the grass it stood on (contrast 1.1 to 1.7). */
static void CL_DrawPeerName(peer_t const *peer, vec2_t at, color32_t color) {
    font_t const *const font = CL_Font(peers.count.font);
    size2_t const window = re.GetWindowSize();
    cstring_t const text = CL_PeerName(peer);
    if (!*text || !font || !window.width || !window.height) return;
    drawText_t const draw = {
        .font = font, .text = text, .color = color, .textWidth = SCR_UICanvasWidth(),
        .rect = { at.x + PEER_NAME_X, at.y + PEER_NAME_Y, SCR_UICanvasWidth(), UI_BASE_HEIGHT },
        .halign = FONT_JUSTIFYLEFT, .valign = FONT_JUSTIFYTOP,
        .shadowOffset = { SCR_UICanvasWidth() / window.width, UI_BASE_HEIGHT / window.height }, .shadowColor = { 0, 0, 0, 255 },
    };
    re.DrawText(&draw);
}

static void CL_DrawPeer(peer_t const *peer) {
    vec2_t const at = CL_PeerPoint(peer);
    color32_t color = re.TeamColor(peer->now.color), white = COLOR32_WHITE;
    model_t const *const model = CL_Model(peer->now.model);
    texture_t const *const icon = CL_Pic(peer->now.icon);
    vec2_t screen;

    color.a = white.a = (uint8_t)CL_PeerAlpha(peer);
    if (!color.a || !SCR_ProjectWorldPoint(&(vec3_t){ at.x, at.y, re.GetHeightAtPoint(at.x, at.y) }, &screen)) return;
    if (model)
        re.DrawCursor(&(drawCursor_t){ .peer = true, .game = true, .model = model, .interaction = peer->now.interaction,
                                       .origin = screen, .tint = color, .time = CL_RealTime() });
    if (icon)
        re.DrawImage(icon, &(rect_t){ screen.x + PEER_ICON_X, screen.y + PEER_ICON_Y, PEER_ICON_SIZE, PEER_ICON_SIZE }, NULL, white);
    CL_DrawPeerName(peer, screen, white);
}

/* Over the world and under the HUD, as if the pointers were part of the scene. */
void CL_DrawPeers(void) { FOR_LOOP(i, peers.count.pointers) CL_DrawPeer(peers.pointers + i); }

/* A small cross for each pointer, dark around its player's colour: the shape tells it from the units' dots. */
void CL_DrawPeersMinimap(void) {
    uiCanvas_t const *canvas = CL_Canvas();
    if (!canvas->window.width || !canvas->window.height) return;
    float const x = canvas->scene.w / canvas->window.width, y = canvas->scene.h / canvas->window.height;
    FOR_LOOP(i, peers.count.pointers) {
        peer_t const *peer = peers.pointers + i;
        vec2_t const at = CL_PeerPoint(peer);
        color32_t const team = re.TeamColor(peer->now.color);
        uint8_t const alpha = (uint8_t)CL_PeerAlpha(peer);
        vec2_t screen;
        if (!alpha || !re.WorldToMinimap(&at, &screen)) continue;
        FOR_LOOP(pass, 2) {
            float const edge = pass ? 0 : 1, arm = PEER_MAP_ARM + edge, half = PEER_MAP_HALF + edge;
            color32_t const color = pass ? MAKE(color32_t, team.r, team.g, team.b, alpha) : MAKE(color32_t, 0, 0, 0, alpha);
            re.DrawFill(&(rect_t){ screen.x - arm * x, screen.y - half * y, 2 * arm * x, 2 * half * y }, color);
            re.DrawFill(&(rect_t){ screen.x - half * x, screen.y - arm * y, 2 * half * x, 2 * arm * y }, color);
        }
    }
}

/* Where this client's pointer is over the world: under it, at the map place it is over on the minimap, or where a held
 * structure would go, which is never on the minimap: a click there moves the view. Nowhere over the rest of the HUD,
 * while it turns or drags the camera, behind a dialog and in a window without focus. Typing a chat line keeps it:
 * players point at what they write about. */
static bool CL_PointerWorld(vec2_t *world) {
    vec2_t at = mouse.origin;
    vec3_t point;
    if (!CL_PointerInGame() || (cls.key_dest != key_game && cls.key_dest != key_message) || CL_MouseCaptured()) return false;
    if (!CL_PlacementPointer(&at)) {
        if (!cl.cursorEntity && CL_TraceMinimap(at.x, at.y, world)) return true;
        if (CL_MouseOverGameplayUI()) return false;
    }
    if (!CL_PlacementPoint(at.x, at.y, &point)) return false;
    *world = (vec2_t){ point.x, point.y };
    return true;
}

/* Every client frame. Nothing goes out unless somebody watches, and nothing at all from a player who opted out: the game
 * asks none, but the host may run another game than ours. Then the place is looked for once in each of the game's frames,
 * as that takes a trace through the terrain, and told if it changed, or once a second from a pointer that rests. */
void CL_ReportPointer(void) {
    inputCmd_t cmd = { .action = BZ_INPUT_POINTER };
    uint32_t const now = CL_RealTime();
    vec2_t world;

    if (cls.state != ca_active || CL_ReplayActive() || !(cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] & CURSOR_INPUT_REPORT) ||
        !Cvar_Integer("cl_share_plans", 1)) {
        report.sent = false;
        return;
    }
    if (report.sent && now - report.looked < PEER_REPORT_MSEC) return;
    report.looked = now;
    if (CL_PointerWorld(&world)) cmd.pointer.on = true, cmd.pointer.x = peers_coord(world.x), cmd.pointer.y = peers_coord(world.y);
    if (report.sent && now - report.at < PEER_REPEAT_MSEC && cmd.pointer.on == report.cmd.pointer.on &&
        cmd.pointer.x == report.cmd.pointer.x && cmd.pointer.y == report.cmd.pointer.y) return;
    CL_SendInput(&cmd);
    report.cmd = cmd, report.at = now, report.sent = true, report.count++;
}

static cstring_t CL_PeerAsset(uint32_t first, uint32_t count, uint32_t index) {
    return index && index < count ? cl.configstrings[first + index] : "-";
}

/* `peers`, for a scripted run (OWW_UI_TEST): how many frames had the section and how many reports went out since the
 * client started, its own last report, then the newest snapshot, one line a record, a pointer with the place and the
 * strength it is drawn at now and that place's window pixel. Nothing else tells which section a client got;
 * tools/lan_ally_plans.py checks a game of Ally Plans by it. */
void CL_Peers_f(void) {
    size2_t const window = re.GetWindowSize();
    fprintf(stderr, "PEERS frames=%u reports=%u own=%u,%d,%d pointers=%u ghosts=%u marks=%u\n", (unsigned)peers.frames,
            (unsigned)report.count, (unsigned)report.cmd.pointer.on, report.cmd.pointer.x, report.cmd.pointer.y,
            (unsigned)peers.count.pointers, (unsigned)peers.count.ghosts, (unsigned)peers.count.marks);
    FOR_LOOP(i, peers.count.pointers) {
        peer_t const *peer = peers.pointers + i;
        vec2_t const at = CL_PeerPoint(peer);
        vec2_t screen;
        bool const seen = SCR_ProjectWorldPoint(&(vec3_t){ at.x, at.y, re.GetHeightAtPoint(at.x, at.y) }, &screen);
        fprintf(stderr, "PEER id=%u color=%u alpha=%u use=%u at=%d,%d drawn=%.0f,%.0f,%.0f px=%.0f,%.0f model=%s icon=%s area=%s radius=%u name=%s\n",
                (unsigned)peer->now.id, (unsigned)peer->now.color, (unsigned)peer->now.alpha, (unsigned)peer->now.interaction,
                peer->now.x, peer->now.y, at.x, at.y, CL_PeerAlpha(peer),
                seen ? screen.x / SCR_UICanvasWidth() * window.width : -1.0f, seen ? screen.y / UI_BASE_HEIGHT * window.height : -1.0f,
                CL_PeerAsset(CS_MODELS, MAX_MODELS, peer->now.model), CL_PeerAsset(CS_IMAGES, MAX_IMAGES, peer->now.icon),
                CL_PeerAsset(CS_IMAGES, MAX_IMAGES, peer->now.area), (unsigned)peer->now.area_radius, CL_PeerName(peer));
    }
    FOR_LOOP(i, peers.count.ghosts)
        fprintf(stderr, "PEER_GHOST color=%u alpha=%u at=%d,%d model=%s\n", (unsigned)peers.ghosts[i].color,
                (unsigned)peers.ghosts[i].alpha, peers.ghosts[i].x, peers.ghosts[i].y,
                CL_PeerAsset(CS_MODELS, MAX_MODELS, peers.ghosts[i].model));
    FOR_LOOP(i, peers.count.marks)
        fprintf(stderr, "PEER_MARK color=%u entity=%u\n", (unsigned)peers.marks[i].color, (unsigned)peers.marks[i].entity);
}
