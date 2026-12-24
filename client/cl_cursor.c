/*
 * cl_cursor.c: keeps the pointer inside the game window while the game world owns input, as Warcraft III 1.29.2 does
 * in fullscreen and in a window alike, so the screen edge always scrolls on a desk with two monitors. The client
 * decides from its own input owners and from the windows the game marks UI_WINDOW_FREE_CURSOR; the renderer, which
 * owns the SDL window, confines the pointer (re.SetMouseGrab). Retail's rules and where they come from:
 * docs/architecture/cursor-confinement.md.
 */
#include "cl_input_local.h"

/* Retail confines its cursor from the start of a game until its game menu opens, the local player's game ends or the
 * window loses focus; chat, script dialogs, the quest, ally and log dialogs and cinematics keep it. The front-end
 * menus, the loading screen and the console (which retail lacks) free it. cl_confine_cursor 0 frees it always, for
 * scripted runs whose windows must not hold the desktop's pointer. */
static bool CL_CursorConfined(void) {
    return CL_InputFocused() && cls.state == ca_active && cl.playerstate.client_ui_state != CLIENT_UI_LOADING &&
           (cls.key_dest == key_game || cls.key_dest == key_message) && !CL_WindowFreesCursor() &&
           Cvar_Integer("cl_confine_cursor", 1);
}

/* CL_FramePrepare runs this every frame after the input poll and the server's packets, so an owner that changed in
 * either (focus, the console, a window) applies the same frame; SDL ignores a call that changes nothing. */
void CL_UpdateCursorGrab(void) { re.SetMouseGrab(CL_CursorConfined()); }

#ifdef BZ_TESTS
#include "shared/test.h"

#define CURSOR_TEST_WINDOW 0x7c000001u // window id; one no other client test opens

static int cursor_test_grab; /* what re.SetMouseGrab was last asked: -1 never since the reset, else 0 or 1 */
static void CL_TestSetMouseGrab(bool grab) { cursor_test_grab = grab; }
/* The headless binary has no window: a zero size keeps the frame's edge scroll from reading the pointer. */
static size2_t CL_TestCursorWindowSize(void) { return (size2_t){ 0, 0 }; }

/* The input half of a client frame (CL_FramePrepare): the event, if any, reaches CL_Input through SDL's queue as a
 * poll delivers it, then the grab is updated. True when the frame asked the renderer to confine the pointer. */
static bool CL_TestCursorFrame(SDL_Event event) {
    cursor_test_grab = -1;
    if (event.type) T_EQ(SDL_PushEvent(&event), 1);
    CL_Input();
    CL_UpdateCursorGrab();
    T_NE(cursor_test_grab, -1);
    return cursor_test_grab == 1;
}

static SDL_Event CL_TestFocus(bool gained) {
    return (SDL_Event){ .window = { .type = SDL_WINDOWEVENT,
        .event = gained ? SDL_WINDOWEVENT_FOCUS_GAINED : SDL_WINDOWEVENT_FOCUS_LOST } };
}

/* The server's svc_window as the game writes it (open: no frames, an empty text arena; close: the id). */
static void CL_TestCursorWindow(uint8_t op, uint32_t flags) {
    uint8_t data[64];
    sizeBuf_t msg;
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, svc_window); MSG_WriteByte(&msg, op); MSG_WriteLong(&msg, CURSOR_TEST_WINDOW);
    if (op == UI_WINDOW_OPEN) {
        MSG_WriteLong(&msg, CURSOR_TEST_WINDOW); MSG_WriteLong(&msg, flags);
        MSG_WriteLong(&msg, 0); MSG_WriteShort(&msg, 0); MSG_WriteLong(&msg, 1); MSG_WriteByte(&msg, 0);
    }
    CL_ParseServerMessage(&msg);
    T_EQ(CL_WindowFreesCursor(), op == UI_WINDOW_OPEN && (flags & UI_WINDOW_FREE_CURSOR));
}

/* A connected client in the game world with the window focused; the caller restores what it saved. */
static void CL_TestCursorGame(uint8_t *data, uint32_t size) {
    memset(&cl, 0, sizeof(cl));
    T_EQ(SDL_InitSubSystem(SDL_INIT_EVENTS), 0); SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    re.SetMouseGrab = CL_TestSetMouseGrab; re.GetWindowSize = CL_TestCursorWindowSize;
    cls.state = ca_active; cls.key_dest = key_game; cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    SZ_Init(&cls.netchan.message, data, size);
    T_ASSERT(CL_TestCursorFrame(CL_TestFocus(true)));
}

TEST(client_cursor, game_menu_console_and_focus_loss_free_the_pointer_until_play_resumes) {
    uint8_t data[256];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static const old_cls = cls;
    refExport_t const old_re = re;
    SDL_Event const tilde = { .key = { .type = SDL_KEYDOWN, .keysym.sym = SDLK_BACKQUOTE } };

    memcpy(old_cl, &cl, sizeof(cl));
    CL_TestCursorGame(data, sizeof(data));
    /* F10: the game opens its menu window with UI_WINDOW_FREE_CURSOR; closing it confines the pointer again. */
    CL_TestCursorWindow(UI_WINDOW_OPEN, UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_FREE_CURSOR);
    T_ASSERT(!CL_TestCursorFrame((SDL_Event){ 0 }));
    CL_TestCursorWindow(UI_WINDOW_CLOSE, 0);
    T_ASSERT(CL_TestCursorFrame((SDL_Event){ 0 }));
    /* The console takes the keyboard: the pointer is free until it closes again. */
    T_ASSERT(!CL_TestCursorFrame(tilde));
    T_EQ(cls.key_dest, key_console);
    T_ASSERT(CL_TestCursorFrame(tilde));
    T_EQ(cls.key_dest, key_game);
    /* Alt+Tab: focus loss frees it at once, focus regained confines it again. */
    T_ASSERT(!CL_TestCursorFrame(CL_TestFocus(false)));
    T_ASSERT(!CL_TestCursorFrame((SDL_Event){ 0 }));
    T_ASSERT(CL_TestCursorFrame(CL_TestFocus(true)));

    CL_WindowClear();
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls; re = old_re;
}

TEST(client_cursor, chat_script_dialogs_and_cinematics_keep_it_front_end_and_loading_free_it) {
    uint8_t data[256];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static const old_cls = cls;
    refExport_t const old_re = re;
    float const old_confine = Cvar_Value("cl_confine_cursor", 1);

    memcpy(old_cl, &cl, sizeof(cl));
    CL_TestCursorGame(data, sizeof(data));
    cls.key_dest = key_message; /* chat entry */
    T_ASSERT(CL_TestCursorFrame((SDL_Event){ 0 }));
    cls.key_dest = key_game;
    /* A script dialog (DialogDisplay) is modal but keeps the pointer, as do the quest, ally and log dialogs. */
    CL_TestCursorWindow(UI_WINDOW_OPEN, UI_WINDOW_MODAL | UI_WINDOW_UNIQUE | UI_WINDOW_NO_PAUSE | UI_WINDOW_NO_ESCAPE);
    T_ASSERT(CL_TestCursorFrame((SDL_Event){ 0 }));
    CL_TestCursorWindow(UI_WINDOW_CLOSE, 0);
    cl.playerstate.client_ui_state = CLIENT_UI_CINEMATIC;
    T_ASSERT(CL_TestCursorFrame((SDL_Event){ 0 }));
    cl.playerstate.client_ui_state = CLIENT_UI_LOADING;
    T_ASSERT(!CL_TestCursorFrame((SDL_Event){ 0 }));
    cl.playerstate.client_ui_state = CLIENT_UI_GAME;
    cls.state = ca_connected; /* the front-end and the lobby */
    T_ASSERT(!CL_TestCursorFrame((SDL_Event){ 0 }));
    cls.state = ca_active;
    Cvar_Set("cl_confine_cursor", "0");
    T_ASSERT(!CL_TestCursorFrame((SDL_Event){ 0 }));
    Cvar_SetValue("cl_confine_cursor", old_confine);
    T_ASSERT(CL_TestCursorFrame((SDL_Event){ 0 }));

    CL_WindowClear();
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls; re = old_re;
}

static bool CL_TestCursorNoMap(float x, float y, vec2_t *world) { (void)x, (void)y, (void)world; return false; }
static bool CL_TestCursorNoEntity(viewDef_t const *view, float x, float y, uint32_t *number) {
    (void)view, (void)x, (void)y, (void)number;
    return false;
}
/* The ground lies one world unit under each pixel. */
static bool CL_TestCursorGround(viewDef_t const *view, float x, float y, vec3_t *point) {
    (void)view;
    *point = (vec3_t){ x, y, 0 };
    return true;
}

/* While the game asks for it (CURSOR_INPUT_REPORT), the frame's input ends with where the pointer is over the world
 * (client/cl_peers.c): where the events of this frame took it, not where it was before them. */
TEST(client_cursor, a_watched_pointer_is_reported_where_the_frames_input_took_it) {
    uint8_t data[256];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static const old_cls = cls;
    refExport_t const old_re = re;
    mouseEvent_t const old_mouse = mouse;
    inputCmd_t cmd = { 0 };

    memcpy(old_cl, &cl, sizeof(cl));
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i); /* no HUD over the world */
    CL_TestCursorGame(data, sizeof(data));
    re.TraceMinimap = CL_TestCursorNoMap, re.TraceLocation = CL_TestCursorGround, re.TraceEntity = CL_TestCursorNoEntity;
    SZ_Clear(&cls.netchan.message);
    CL_TestCursorFrame((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 10, .y = 20 } });
    T_EQ(cls.netchan.message.cursize, 0); /* nobody watches */
    cl.playerstate.stats[UI_PLAYERSTAT_CURSOR_FLAGS] = CURSOR_INPUT_REPORT;
    CL_TestCursorFrame((SDL_Event){ .motion = { .type = SDL_MOUSEMOTION, .x = 120, .y = 90 } });
    T_EQ(MSG_ReadByte(&cls.netchan.message), clc_input);
    T_ASSERT(MSG_ReadInput(&cls.netchan.message, &cmd));
    T_EQ(cls.netchan.message.readcount, cls.netchan.message.cursize);
    T_ASSERT(cmd.action == BZ_INPUT_POINTER && cmd.pointer.on);
    T_EQ(cmd.pointer.x, 120); T_EQ(cmd.pointer.y, 90);

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls; re = old_re; mouse = old_mouse;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
}

/* An order needs all that pointing at the world does (CL_PointerInGame) and the keyboard as well: neither a client that
 * has not entered the game nor one that types a chat line gives any, though the second goes on pointing. */
TEST(client_cursor, an_order_needs_a_running_game_and_the_keyboard) {
    uint8_t data[256];
    struct client_state *old_cl = MemAlloc(sizeof(cl));
    struct client_static const old_cls = cls;
    refExport_t const old_re = re;

    memcpy(old_cl, &cl, sizeof(cl));
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_ClearLayoutLayer(i); /* no dialog is up */
    CL_TestCursorGame(data, sizeof(data));
    T_ASSERT(CL_GameplayInputReady());
    cls.state = ca_connected;
    T_ASSERT(!CL_GameplayInputReady() && !CL_PointerInGame());
    cls.state = ca_active, cls.key_dest = key_message;
    T_ASSERT(!CL_GameplayInputReady() && CL_PointerInGame());

    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_QuitSubSystem(SDL_INIT_EVENTS);
    memcpy(&cl, old_cl, sizeof(cl)); MemFree(old_cl); cls = old_cls; re = old_re;
    FOR_LOOP(i, MAX_LAYOUT_LAYERS) SCR_SetLayoutLayer(i, cl.layout[i]);
}
#endif
