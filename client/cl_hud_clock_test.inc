#include "cl_clock.h"

/* #2108: a pause holds the scene's clock, and the HUD's runs on in real time without a jump when the pause starts or
 * ends. The portrait, the minimap's signals and the autocast border read it (CL_HudTime, R_HudTime). */
TEST(client_camera, a_pause_holds_the_scene_and_the_huds_clock_runs_on) {
    viewDef_t const saved = cl.viewDef;
    player_t const saved_ps = cl.playerstate;
    struct frame const saved_frame = cl.frame;
    refExport_t const api = re;
    connstate_t const saved_state = cls.state;
    bool const loaded = world_loaded, built = world_view_built;
    uint32_t const saved_time = cl.time, saved_active = cl.num_active;
    uint32_t spent = 0;
    char paused[16];
    strlcpy(paused, Cvar_String("paused", "0"), sizeof(paused));

    re.GetWindowSize = v_test_window; re.CameraUsesTerrainHeight = v_test_absolute;
    re.RenderFrame = v_test_capture_frame;
    world_loaded = world_view_built = true; cls.state = ca_active; cl.num_active = 0;
    cl.viewDef = (viewDef_t){ 0 };
    cl.playerstate = (player_t){ .rdflags = RDF_NOFOG | RDF_NOFOGMASK };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1] = (viewCamera_t){
        .viewangles = { 326, 0, 0 }, .distance = 1650, .fov = 50, .znear = 100, .zfar = 5000 };
    cl.frame = (struct frame){ .valid = true, .serverframe = 10, .servertime = 1000 };

#define HUD_CLOCK_FRAME(now, real) (cl.time = (now), CL_TestAdvanceRealTime(real), spent += (real), V_RenderView())
    Cvar_Set("paused", "0");
    HUD_CLOCK_FRAME(1000, 10); HUD_CLOCK_FRAME(1020, 20);
    uint32_t const scene = v_test_rendered_view.time;
    T_EQ(v_test_rendered_view.hud_ahead, 0); T_EQ(v_test_rendered_view.hud_step, 0);

    Cvar_Set("paused", "1");
    HUD_CLOCK_FRAME(1020, 16);
    T_EQ(v_test_rendered_view.time, scene); T_EQ(v_test_rendered_view.deltaTime, 0);
    T_EQ(v_test_rendered_view.hud_ahead, 16); T_EQ(v_test_rendered_view.hud_step, 16);
    HUD_CLOCK_FRAME(1020, 2000);
    T_EQ(v_test_rendered_view.time, scene);
    T_EQ(v_test_rendered_view.hud_ahead, 2016); T_EQ(v_test_rendered_view.hud_step, 2000);
    T_EQ(CL_HudTime(), cl.time + 2016);

    Cvar_Set("paused", "0");
    HUD_CLOCK_FRAME(1040, 20);
    T_EQ(v_test_rendered_view.hud_ahead, 2016); T_EQ(v_test_rendered_view.hud_step, 0);
    T_EQ(v_test_rendered_view.deltaTime, v_test_rendered_view.time - scene);
#undef HUD_CLOCK_FRAME

    CL_TestAdvanceRealTime(0u - spent);
    Cvar_Set("paused", paused);
    cl.viewDef = saved; cl.playerstate = saved_ps; cl.frame = saved_frame; cl.time = saved_time;
    cl.num_active = saved_active; re = api; cls.state = saved_state;
    world_loaded = loaded; world_view_built = built;
}
