/*
 * cl_occluders.c -- Fade Occluding Objects: a tree or another destructable or doodad entity between the camera and a
 * selected unit turns half transparent. Classic graphics only, as in 3.0.
 */
#include "cl_occluders.h"

#define OCCLUDER_SELECTED 24 // units looked past; a selection is at most two dozen
#define OCCLUDER_REACH 110.0f // world units; how near the line of sight an object's middle lies to hide something
#define OCCLUDER_HEIGHT 260.0f // world units; about a tree's
#define OCCLUDED_HEIGHT 60.0f // world units; a unit's middle
#define OCCLUDER_ALPHA 110

/* Whether an object standing at `at` is in the way from `eye` to the point `seen`. */
static bool CL_Occludes(vec3_t const *at, vec3_t const *eye, vec3_t const *seen) {
    float const dx = seen->x - eye->x, dy = seen->y - eye->y, length = dx * dx + dy * dy;
    if (length <= 0) return false;
    float const t = ((at->x - eye->x) * dx + (at->y - eye->y) * dy) / length;
    if (t <= 0 || t >= 1) return false; /* behind the camera, or beyond the unit */
    float const off_x = at->x - eye->x - dx * t, off_y = at->y - eye->y - dy * t;
    return off_x * off_x + off_y * off_y <= OCCLUDER_REACH * OCCLUDER_REACH &&
           eye->z + (seen->z - eye->z) * t <= at->z + OCCLUDER_HEIGHT;
}

void CL_FadeOccluders(renderEntity_t *entities, uint32_t count, vec3_t const *eye) {
    vec3_t seen[OCCLUDER_SELECTED];
    uint32_t selected = 0;
    if (!Cvar_Integer("cl_fade_occluders", 0) || Cvar_Integer("fs_graphics", 0)) return;
    for (uint32_t i = 0; i < count && selected < OCCLUDER_SELECTED; i++) {
        if (!(entities[i].flags & RF_SELECTED) || !(entities[i].flags & RF_UNIT)) continue;
        seen[selected] = entities[i].origin;
        seen[selected++].z += OCCLUDED_HEIGHT;
    }
    for (uint32_t i = 0; selected && i < count; i++) {
        renderEntity_t *entity = entities + i;
        if (!entity->model || (entity->flags & (RF_UNIT | RF_BUILDING | RF_GROUND_SURFACE | RF_HIDDEN))) continue;
        FOR_LOOP(j, selected) {
            if (!CL_Occludes(&entity->origin, eye, seen + j)) continue;
            if (!entity->tint_valid) entity->tint = COLOR32_WHITE;
            entity->tint.a = MIN(entity->tint.a, OCCLUDER_ALPHA);
            entity->tint_valid = true;
            break;
        }
    }
}

#ifdef BZ_TESTS
#include "test.h"

/* A tree before the unit fades; one behind it, beside the line or under the line of sight does not. */
TEST(client_view, occluders_between_the_camera_and_a_selected_unit_fade) {
    model_t model = { 0 };
    vec3_t const eye = { 0, -1000, 1000 };
    renderEntity_t scene[] = {
        { .origin = { 0, 0, 0 }, .model = &model, .flags = RF_SELECTED | RF_UNIT },
        { .origin = { 30, -100, 0 }, .model = &model },  /* in the way */
        { .origin = { 0, 100, 0 }, .model = &model },    /* behind */
        { .origin = { 200, -100, 0 }, .model = &model }, /* beside */
        { .origin = { 0, -700, 0 }, .model = &model },   /* the line passes over it */
    };
    int const old = Cvar_Integer("cl_fade_occluders", 0);
    Cvar_Set("cl_fade_occluders", "1");
    CL_FadeOccluders(scene, sizeof(scene) / sizeof(*scene), &eye);
    T_ASSERT(scene[1].tint_valid && scene[1].tint.a == OCCLUDER_ALPHA);
    T_ASSERT(!scene[0].tint_valid && !scene[2].tint_valid && !scene[3].tint_valid && !scene[4].tint_valid);
    Cvar_Set("cl_fade_occluders", old ? "1" : "0");
}
#endif
