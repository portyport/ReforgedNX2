/*
 * cl_replay.c — replay playback (docs/architecture/replays.md).
 *
 * Quake 2 played a demo by handing its messages to the parser as if a server had sent them; a replay is played the
 * same way. The client is "connected" to nothing: CL_ReplayFrame feeds the records of the chosen perspective and view
 * up to the replay clock into CL_ParseServerMessage, the map loads from the recorded signon like any game, and what
 * the client would send (orders, begin, sound receipts) is dropped in CL_SendCmd. A seek clears what records rebuild
 * and applies the perspective's events and its latest keyframe again (Replay_Seek); nothing is simulated.
 */
#include "client.h"
#include "cl_music.h"
#include "cl_replay.h"
#include "ui_layout.h"
#include "common/server_api.h"

clReplay_t cl_replay;
uint32_t const cl_replay_speeds[CL_REPLAY_NUM_SPEEDS] = { 1, 2, 4, 8, 16 };

static bool cl_replay_visiting, cl_replay_free_pending; /* inside the parser; a stop there frees after it */
static bool cl_replay_shown;                            /* the map is loaded and the first perspective shown */

/* Apply one record as a server message. The data is the replay's own inflated buffer. */
static void CL_ReplayVisit(replayEntry_t const *entry, uint8_t const *data, void *ctx) {
    (void)ctx;
    if (!cl_replay.active) return; /* the parser left the replay (an error): skip the rest */
    sizeBuf_t msg = { .data = (uint8_t *)data, .maxsize = entry->size, .cursize = entry->size };
    CL_ParseServerMessage(&msg);
}

/* Run a reader call over the records; a CL_ReplayStop from inside the parser frees the replay only after it. */
static uint32_t CL_ReplayApply(uint32_t until, bool seek) {
    uint32_t cursor;
    cl_replay_visiting = true;
    cursor = seek ? Replay_Seek(&cl_replay.rp, cl_replay.perspective, cl_replay.view, until, CL_ReplayVisit, NULL)
                  : Replay_Advance(&cl_replay.rp, cl_replay.cursor, cl_replay.perspective, cl_replay.view, until,
                                   CL_ReplayVisit, NULL);
    cl_replay_visiting = false;
    if (cl_replay_free_pending) Replay_Free(&cl_replay.rp), cl_replay_free_pending = false;
    return cursor;
}

uint32_t CL_ReplayEnd(void) { return cl_replay.rp.header.start + cl_replay.rp.header.duration; }

/* The configstrings that register an asset only grow during a game and stay; every other one is cleared before a seek,
 * and the perspective's BEGIN and events set again what was set at the time sought. */
static bool CL_ReplayKeepsConfigString(uint32_t index) {
    return (index > CS_MODELS && index < CS_MODELS + MAX_MODELS) ||
           (index > CS_IMAGES && index < CS_IMAGES + MAX_IMAGES) ||
           (index > CS_SOUNDS && index < CS_SOUNDS + MAX_SOUNDS) ||
           (index > CS_FONTS && index < CS_FONTS + MAX_FONTSTYLES) || index == CS_ORDER_MARKER;
}

/* Forget what the records rebuild: server-authored HUD and windows, fog, transient effects, sounds and the snapshot
 * history. The map, its registered assets and the entity baselines stay. */
static void CL_ReplayReset(void) {
    S_StopAllSounds();
    CL_MusicReset();
    CL_ClearTEnts();
    CL_WindowClear();
    CL_ClearMinimap();
    FOR_LOOP(layer, MAX_LAYOUT_LAYERS) if (layer != LAYER_LOADING) SCR_ClearLayoutLayer(layer);
    if (cl.fow.visible) {
        uint32_t const cells = cl.fow.width * cl.fow.height;
        memset(cl.fow.visible, 0, cells), memset(cl.fow.explored, 0, cells), memset(cl.fow.texture, 0, cells);
        cl.fow.generation++;
    }
    FOR_LOOP(i, MAX_CONFIGSTRINGS) if (!CL_ReplayKeepsConfigString(i)) cl.configstrings[i][0] = '\0';
    CL_ResetFrameHistory();
}

/* Show the current perspective and view at `time`, from a cleared client. */
static void CL_ReplayShow(uint32_t time) {
    uint32_t const begin = Replay_BeginTime(&cl_replay.rp, cl_replay.perspective);
    time = MAX(MIN(time, CL_ReplayEnd()), begin);
    CL_ReplayReset();
    cl_replay.seeking = true;
    cl_replay.cursor = CL_ReplayApply(time, true);
    cl_replay.seeking = false;
    S_StopAllSounds(); /* nothing the seek passed keeps playing */
    cl_replay.time = time, cl_replay.half = 0;
    if (cls.state == ca_active) cl.time = time;
}

void CL_ReplaySeek(uint32_t time) {
    if (cl_replay.active && cl_replay_shown) CL_ReplayShow(time);
}

/* Watch another player, or switch between their fog and full vision, at the time shown. A player who had not joined
 * yet is shown from when they did. A guest's recording and a computer's perspective have their player's fog alone. */
bool CL_ReplaySetView(uint32_t perspective, replayView_t view) {
    if (!cl_replay.active || !cl_replay_shown || !Replay_HasView(&cl_replay.rp.header, perspective, view) ||
        Replay_BeginTime(&cl_replay.rp, perspective) == UINT32_MAX)
        return false;
    cl_replay.perspective = perspective, cl_replay.view = view;
    CL_ReplayShow(cl_replay.time);
    return true;
}

/* Full vision draws no fog and no black mask, whatever the perspective's own view had. */
uint32_t CL_ReplayViewFlags(void) {
    return cl_replay.active && cl_replay.view == REPLAY_VIEW_FULL ? RDF_NOFOG | RDF_NOFOGMASK : 0;
}

/* A name in <home>/replays, its folders included ("Autosaved/Custom/Replay_2026_12_13_0901"): relative, folders
 * separated by '/', never "..". An absolute path, a Windows one and one that climbs out are not. */
static bool CL_ReplayInFolder(cstring_t name) {
    return name && *name && name[0] != '/' && !strchr(name, '\\') && !strchr(name, ':') && !strstr(name, "..");
}

/* A replay's file: a name in <home>/replays (CL_ReplayInFolder), with or without its extension; anything else is a
 * path. A relative path with a folder was a path before View Replay opened folders; now it names one of them. */
static bool CL_ReplayPath(cstring_t name, string_t out, uint32_t size) {
    PATHSTR dir;
    size_t const len = strlen(name), ext = strlen(BZ_REPLAY_EXTENSION);
    bool const has_ext = len > ext && !strcasecmp(name + len - ext, BZ_REPLAY_EXTENSION);
    if (!CL_ReplayInFolder(name)) return snprintf(out, size, "%s", name) < (int)size;
    FS_UserPath(BZ_REPLAY_DIR, dir, sizeof(dir));
    return snprintf(out, size, "%s/%s%s", dir, name, has_ext ? "" : BZ_REPLAY_EXTENSION) < (int)size;
}

/* The menu's list (mi.ListReplays): dir's folders, then its replays newest first, without their extension; dir is
 * "" for <home>/replays or one of its folders. */
uint32_t CL_ReplayList(cstring_t dir, string_t out, uint32_t out_size) {
    PATHSTR rel;
    out[0] = '\0';
    if ((*dir && !CL_ReplayInFolder(dir)) ||
        snprintf(rel, sizeof(rel), "%s%s%s", BZ_REPLAY_DIR, *dir ? "/" : "", dir) >= (int)sizeof(rel)) {
        fprintf(stderr, "CL_Replay: %s is not a folder of %s\n", dir, BZ_REPLAY_DIR);
        return 0;
    }
    return FS_ListUserFiles(rel, BZ_REPLAY_EXTENSION, out, out_size);
}

/* The menu's replay pane (mi.ReadReplay): one listed replay's header; a name in the replays folder, never a path. One
 * of another protocol is refused, as playing it is (Replay_Load): the menu offered it, and nothing played. */
bool CL_ReplayReadHeader(cstring_t name, replayHeader_t *hdr) {
    PATHSTR path;
    if (!CL_ReplayInFolder(name)) return false;
    return CL_ReplayPath(name, path, sizeof(path)) && Replay_ReadHeader(path, hdr) &&
           hdr->protocol == BZ_PROTOCOL_VERSION;
}

/* `replay [file]`: watch a replay, a name in <home>/replays (its folders too) or a path; LastReplay.owr without one. */
bool CL_ReplayStart(cstring_t name) {
    PATHSTR path;
    if (cls.state != ca_disconnected || SV_IsActive()) {
        CON_printf("Leave the game before watching a replay.");
        return false;
    }
    if (!CL_ReplayPath(name && *name ? name : BZ_REPLAY_LAST, path, sizeof(path))) {
        CON_printf("Cannot play the replay %s: its path is too long.", name);
        return false;
    }
    CL_ReplayStop();
    if (!Replay_Load(&cl_replay.rp, path) || !cl_replay.rp.header.num_perspectives) {
        CON_printf("Cannot play the replay %s.", path);
        Replay_Free(&cl_replay.rp);
        return false;
    }
    fprintf(stderr, "CL_Replay: playing %s (%s, %u s, perspectives: %u)\n", path, cl_replay.rp.header.map,
            cl_replay.rp.header.duration / 1000, cl_replay.rp.header.num_perspectives);
    CL_ClearState();
    cl_replay.active = true, cl_replay.paused = false, cl_replay.speed = CL_REPLAY_NORMAL_SPEED, cl_replay.held = 0;
    cl_replay.perspective = 0, cl_replay.view = REPLAY_VIEW_FOG, cl_replay_shown = false;
    cl_replay.time = MAX(cl_replay.rp.header.start, Replay_BeginTime(&cl_replay.rp, 0));
    cls.state = ca_connected;
    /* Only the signon now: it loads the map under its loading screen, and snapshots wait until the map is in
     * (CL_ReplayFrame). A server ends the signon with "precache"; the recording starts after it, so playback says
     * it. */
    cl_replay_visiting = true;
    FOR_EACH_ARRAY(replayEntry_t, e, cl_replay.rp.entries)
        if (e->type == REPLAY_REC_SIGNON) CL_ReplayVisit(e, cl_replay.rp.data + e->offset, NULL);
    cl_replay_visiting = false;
    if (cl_replay_free_pending) Replay_Free(&cl_replay.rp), cl_replay_free_pending = false;
    cl.precache_ready = cl_replay.active;
    return cl_replay.active;
}

/* End the playback; CL_Disconnect calls it before it clears the client. */
void CL_ReplayStop(void) {
    if (!cl_replay.active && !cl_replay.rp.data) return;
    cl_replay.active = false;
    if (cl_replay_visiting) cl_replay_free_pending = true;
    else Replay_Free(&cl_replay.rp);
}

/* Each client frame: run the replay clock (once the map is loaded) and apply what it reached. The replay clock is
 * the game clock, so snapshots interpolate towards it at any speed. The replay stops, paused, at its end, holds it
 * CL_REPLAY_EXIT_MSEC of real time, whatever the speed, and returns to Single Player as 1.29.2's does (#845), unless
 * it ended on the score screen it recorded, whose OK leaves it (cl_window.c). It used to stay paused there. */
void CL_ReplayFrame(uint32_t msec) {
    if (!cl_replay.active || !cl.refresh_prepped) return;
    bool const at_end = cl_replay.time == CL_ReplayEnd(); /* the end was shown before this frame */
    if (!cl_replay_shown) {
        cl_replay_shown = true; /* the map is in: the first perspective begins */
        CL_ReplayShow(cl_replay.time);
        return;
    }
    if (!cl_replay.paused) {
        uint32_t const step = msec * cl_replay_speeds[cl_replay.speed] + cl_replay.half;
        cl_replay.time = MIN(cl_replay.time + step / 2, CL_ReplayEnd()), cl_replay.half = step % 2;
        if (cl_replay.time == CL_ReplayEnd()) cl_replay.paused = true;
    }
    cl_replay.cursor = CL_ReplayApply(cl_replay.time, false);
    if (cl_replay.active && cls.state == ca_active) cl.time = cl_replay.time;
    bool const hold = at_end && cl_replay.time == CL_ReplayEnd() && !CL_WindowPresentationActive();
    cl_replay.held = hold ? cl_replay.held + msec : 0;
    if (cl_replay.active && cl_replay.held >= CL_REPLAY_EXIT_MSEC) CL_Disconnect("Replay ended.", false);
}

static void CL_Replay_f(void) { CL_ReplayStart(Cmd_Argv(1)); }
static void CL_ReplayPause_f(void) {
    cl_replay.paused = cl_replay.active && !cl_replay.paused && cl_replay.time < CL_ReplayEnd();
}
/* `replay_speed <+1|-1>`: one step faster or slower, 0.5x to 8x. */
static void CL_ReplaySpeed_f(void) {
    int const speed = (int)cl_replay.speed + atoi(Cmd_Argv(1));
    cl_replay.speed = (uint32_t)MAX(0, MIN(speed, CL_REPLAY_NUM_SPEEDS - 1));
}
/* `replay_seek <seconds>`: to a game time; `replay_skip <seconds>`: by seconds, back when negative. */
static void CL_ReplaySeek_f(void) {
    CL_ReplaySeek(cl_replay.rp.header.start + (uint32_t)MAX(0, atoi(Cmd_Argv(1))) * 1000);
}
static void CL_ReplaySkip_f(void) {
    int64_t const time = (int64_t)cl_replay.time + (int64_t)atoi(Cmd_Argv(1)) * 1000;
    CL_ReplaySeek((uint32_t)MAX(0, time));
}
/* `replay_view <perspective> [full]`: watch a player (1 = the first), with their fog or with full vision. */
static void CL_ReplayView_f(void) {
    replayView_t const view = !strcmp(Cmd_Argv(2), "full") ? REPLAY_VIEW_FULL : REPLAY_VIEW_FOG;
    if (!CL_ReplaySetView((uint32_t)MAX(0, atoi(Cmd_Argv(1)) - 1), view)) CON_printf("No such player in this replay.");
}

void CL_ReplayInit(void) {
    Cmd_AddCommand("replay", CL_Replay_f);
    Cmd_AddCommand("replay_pause", CL_ReplayPause_f);
    Cmd_AddCommand("replay_speed", CL_ReplaySpeed_f);
    Cmd_AddCommand("replay_seek", CL_ReplaySeek_f);
    Cmd_AddCommand("replay_skip", CL_ReplaySkip_f);
    Cmd_AddCommand("replay_view", CL_ReplayView_f);
}
