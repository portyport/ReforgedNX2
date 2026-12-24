/* Included by cl_view.c: an entity names its models, pictures, sound and name by numbers from the host. One past its
 * table was read out of the memory behind the table: the client drew what it found there, or crashed. */
#include "sound/s_local.h"

static uint64_t v_past; /* its address is the picture and the model the tests plant behind the tables */

typedef struct { model_t *model; texture_t *pic; int entities; } vPast_t;

static vPast_t v_past_plant(void) {
    vPast_t const saved = { cl.portraits[0], cl.dynamicPics[0], view_state.num_entities };
    _Static_assert(offsetof(struct client_state, portraits) == offsetof(struct client_state, models) + sizeof(cl.models),
                   "a model behind cl.models");
    _Static_assert(offsetof(struct client_state, dynamicPics) == offsetof(struct client_state, pics) + sizeof(cl.pics),
                   "a picture behind cl.pics");
    cl.portraits[0] = (model_t *)&v_past, cl.dynamicPics[0] = (texture_t *)&v_past;
    view_state.num_entities = 0;
    return saved;
}
static void v_past_remove(vPast_t const *saved) {
    cl.portraits[0] = saved->model, cl.dynamicPics[0] = saved->pic, view_state.num_entities = saved->entities;
}

TEST(client_entities, a_number_past_its_table_gives_an_entity_no_art) {
    entityState_t cursor = { .model = MAX_MODELS, .pathing_width = 1, .pathing_height = 1 };
    centity_t const cent = { .current = { .number = 7, .image = MAX_IMAGES, .shadow = MAX_IMAGES,
                                          .splat = 100u << 16 | MAX_IMAGES, .name = CS_MAX_NAMES + 1 } };
    uint8_t data[64];
    sizeBuf_t msg;
    vPast_t saved = v_past_plant();
    V_AddClientEntity(&cent, false);
    T_EQ(view_state.num_entities, 1);
    T_NULL(view_state.entities[0].skin);
    T_NULL(view_state.entities[0].shadow);
    T_NULL(view_state.entities[0].splat);
    T_NULL(view_state.entities[0].name);

    /* A projectile that is no entity (TE_MISSILE). */
    CL_ClearTEnts();
    SZ_Init(&msg, data, sizeof(data));
    MSG_WriteByte(&msg, TE_MISSILE);
    MSG_WritePos(&msg, &(vec3_t){ 0 });
    MSG_WriteShort(&msg, MAX_MODELS), MSG_WriteShort(&msg, 900), MSG_WriteShort(&msg, 1000), MSG_WriteAngle(&msg, 0);
    CL_ParseTEnt(&msg);
    view_state.num_entities = 0;
    CL_AddTEnts();
    T_EQ(view_state.num_entities, 1);
    T_NULL(view_state.entities[0].model);
    CL_ClearTEnts();
    v_past_remove(&saved);

    /* The building under the pointer. */
    clPlaceSaved_t const place = CL_PlaceSetup(&cursor);
    saved = v_past_plant();
    CL_AddBuilding();
    T_EQ(view_state.num_entities, 1);
    T_NULL(view_state.entities[0].model);
    v_past_remove(&saved);
    CL_PlaceRestore(&place);
}

/* The strings after the sounds name pictures and fonts: an entity's event with a number past the sounds played one of
 * those as a sound file, and further up what stands behind the strings. */
TEST(client_sound, an_event_past_the_sound_table_plays_nothing) {
    sState_t *const saved = malloc(sizeof(s));
    sfxcache_t sample = { .length = 1, .loopstart = -1, .data = { 1000 } };
    PATHSTR last, next;
    T_NOT_NULL(saved);
    if (!saved) return;
    *saved = s;
    memcpy(last, cl.configstrings[CS_SOUNDS + MAX_SOUNDS - 1], sizeof(last));
    memcpy(next, cl.configstrings[CS_SOUNDS + MAX_SOUNDS], sizeof(next));
    memset(&s, 0, sizeof(s));
    s.initialized = true, s.known_sfx = calloc(1, sizeof(*s.known_sfx)); /* S_FindSfx may grow it: heap only */
    T_NOT_NULL(s.known_sfx);
    if (s.known_sfx) {
        ARRAY_COUNT(s.known_sfx) = s.known_sfx_capacity = 1;
        strlcpy(s.known_sfx[0].path, "past-test.wav", sizeof(s.known_sfx[0].path));
        s.known_sfx[0].cache = &sample;
        FOR_LOOP(past, 2) {
            strlcpy(cl.configstrings[CS_SOUNDS + MAX_SOUNDS - 1 + past], "past-test.wav", sizeof(last));
            memset(s.channels, 0, sizeof(s.channels));
            CL_EntityEvent(&(entityState_t){ .number = 7, .event = 1, .sound = MAX_SOUNDS - 1 + past });
            T_EQ(s.channels[0].active, !past);
        }
    }
    free(s.known_sfx), s = *saved, free(saved);
    memcpy(cl.configstrings[CS_SOUNDS + MAX_SOUNDS - 1], last, sizeof(last));
    memcpy(cl.configstrings[CS_SOUNDS + MAX_SOUNDS], next, sizeof(next));
}
