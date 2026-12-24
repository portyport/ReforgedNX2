/* Included by cl_view.c: what other players show (client/cl_peers.c) in the scene of a paused game, in a view without a
 * world and after the game. */
#include "common/peers.h"

static float v_peers_height(float x, float y) { (void)x, (void)y; return 0; }
static color32_t v_peers_team(uint32_t team) { (void)team; return COLOR32_WHITE; }
static void v_peers_no_map(cstring_t map) { (void)map; }

/* The section of a player who aims a spell with an area at `x`, where the structure of another one is to stand, and has
 * entity 41 selected. */
static void v_peers_section(int16_t x) {
    uint8_t data[64];
    sizeBuf_t msg;
    SZ_Init(&msg, data, sizeof(data));
    MSG_Write(&msg, &(peersHeader_t){ .pointers = 1, .ghosts = 1, .marks = 1 }, sizeof(peersHeader_t));
    MSG_Write(&msg, &(peerPointer_t){ .id = 1, .alpha = 255, .x = x, .area = 1, .area_radius = 100 }, sizeof(peerPointer_t));
    MSG_Write(&msg, &(peerGhost_t){ .x = x, .model = 1, .alpha = 255, .scale = 1 }, sizeof(peerGhost_t));
    MSG_Write(&msg, &(peerMark_t){ .entity = 41 }, sizeof(peerMark_t));
    CL_ParsePeers(&msg);
}

/* The machine that hosts a paused game draws its last scene again (V_AdvanceSceneTime) while the game sends on. Players
 * pause to agree on a plan, so what the others show moves on in that scene: each frame has it once, at its new place. */
TEST(client_entities, other_players_plan_on_in_a_paused_scene) {
    static model_t model;
    static uint64_t area; /* stands for a texture of the renderer's */
    viewDef_t const saved = cl.viewDef;
    player_t const saved_ps = cl.playerstate;
    refExport_t const api = re;
    connstate_t const saved_state = cls.state;
    bool const loaded = world_loaded, built = world_view_built;
    uint32_t const saved_active = cl.num_active, saved_first = cl.active_entities[0], saved_generation = cl.entities_generation;
    model_t *const saved_model = cl.models[1];
    __typeof__(cl.pics[1]) const saved_pic = cl.pics[1];
    centity_t const saved_ent = cl.ents[41];
    entityState_t *const saved_cursor = cl.cursorEntity;
    char paused[16];
    strlcpy(paused, Cvar_String("paused", "0"), sizeof(paused));

    re.GetWindowSize = v_test_window, re.CameraUsesTerrainHeight = v_test_absolute, re.RenderFrame = v_test_capture_frame;
    re.GetHeightAtPoint = v_peers_height, re.TeamColor = v_peers_team;
    cl.models[1] = &model, cl.pics[1] = (texture_t *)&area, cl.cursorEntity = NULL;
    cl.ents[41] = (centity_t){ .prev = { .number = 41, .model = 1 }, .current = { .number = 41, .model = 1 } };
    cl.active_entities[0] = 41, cl.num_active = 1, cl.entities_generation = saved_generation + 1 ? saved_generation + 1 : 1;
    world_loaded = true, world_view_built = false, cls.state = ca_active;
    cl.viewDef = (viewDef_t){ 0 };
    cl.playerstate = (player_t){ 0 };
    cl.viewDef.camerastate[0] = cl.viewDef.camerastate[1] = (viewCamera_t){
        .viewangles = { 326, 0, 0 }, .distance = 1650, .fov = 50, .znear = 100, .zfar = 5000
    };
    Cvar_Set("paused", "1");
    v_peers_section(100);
    V_RenderView(); /* builds the scene once, as for a map that starts paused */
    T_EQ(v_test_rendered_view.num_entities, 2); T_EQ(v_test_rendered_view.num_decals, 2); /* the first is this player's own */
    T_FEQ(v_test_rendered_view.entities[1].origin.x, 100, 0.001f);
    v_peers_section(200);
    V_RenderView();
    T_EQ(v_test_rendered_view.num_entities, 2); T_EQ(v_test_rendered_view.num_decals, 2);
    T_FEQ(v_test_rendered_view.entities[1].origin.x, 200, 0.001f);
    T_EQ(v_test_rendered_view.num_marks, 1); T_EQ(v_test_rendered_view.marks[0].entity, 0);

    /* The view behind a menu or a loading screen has no entities, so no mark may name one. */
    world_loaded = false;
    V_RenderView();
    T_EQ(v_test_rendered_view.num_entities, 0); T_EQ(v_test_rendered_view.num_marks, 0);
    world_loaded = true;
    CL_ClearPeers();
    V_RenderView();
    T_EQ(v_test_rendered_view.num_entities, 1); T_EQ(v_test_rendered_view.num_decals, 1);
    T_EQ(v_test_rendered_view.num_marks, 0);

    Cvar_Set("paused", paused);
    V_ClearScene();
    cl.viewDef = saved, cl.playerstate = saved_ps, cl.num_active = saved_active, cl.active_entities[0] = saved_first;
    cl.models[1] = saved_model, cl.pics[1] = saved_pic, cl.ents[41] = saved_ent;
    cl.cursorEntity = saved_cursor, cl.entities_generation = saved_generation;
    view_state.cached_generation = 0; /* the next real frame rebuilds */
    re = api, cls.state = saved_state, world_loaded = loaded, world_view_built = built;
}

/* A game takes what its players showed along when it ends (CL_ClearState): the next one is another map with other
 * entities, and its first scene is drawn before one of its frames says who shows what there. */
TEST(client_entities, a_game_that_ends_takes_the_players_plans_along) {
    renderEntity_t entity = { .number = 41 };
    viewDef_t view = { .entities = &entity, .num_entities = 1 };
    refExport_t const api = re;

    re.RegisterMap = v_peers_no_map, re.TeamColor = v_peers_team;
    v_peers_section(100);
    CL_MarkPeers(&view);
    T_EQ(view.num_marks, 1);
    CL_ClearState();
    CL_MarkPeers(&view);
    T_EQ(view.num_marks, 0);
    CL_ClearPeers();
    re = api;
}
