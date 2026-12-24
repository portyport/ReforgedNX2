/* r_shader_caster.c - the programs that draw nothing but depth: what casts a shadow, and what the view draws early
 * (r_shadow.c). They take the state of sd_default and sd_model and stand in for them while shadowMode is BZ_SHADOW_CAST.
 *
 * A solid one never discards, so that the chip can leave out what is hidden before it shades. A cut-out one reads its
 * texture at one plain level: filtering it along the slant cost as much as all the rest of the shadow map. */
#include "r_local.h"
#include "r_shader.h"

static shaderProg_t ground_caster, model_caster[2][2]; /* [instanced][cut out] */

cstring_t R_CasterDefines(bool instancing, bool cutout) {
    static char defines[96];
    snprintf(defines, sizeof(defines), "#define BZ_CASTER 1\n%s%s", instancing ? "#define BZ_USE_INSTANCING 1\n" : "",
             cutout ? "#define BZ_CASTER_CUTOUT 1\n" : "");
    return defines;
}

shaderProg_t *R_GroundCaster(defaultState_t const *state) {
    if (state->shadowMode != BZ_SHADOW_CAST) return NULL;
    if (!ground_caster.progid) {
        static defaultState_t units; /* the loader hands out the same units as to sd_default */
        R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_default, .defines = R_CasterDefines(false, false), .prog = &ground_caster,
                                           .state = &units, .state_size = sizeof(units) });
    }
    return &ground_caster;
}

shaderProg_t *R_ModelCaster(bool instancing, modelState_t const *state) {
    if (state->shadowMode != BZ_SHADOW_CAST) return NULL;
    bool const cutout = state->alphaCutoff > 0.0f;
    shaderProg_t *caster = &model_caster[instancing][cutout];
    if (!caster->progid) {
        static modelState_t units;
        R_LoadShaderState(&(shaderLoad_t){ .desc = &sd_model, .defines = R_CasterDefines(instancing, cutout), .prog = caster,
                                           .state = &units, .state_size = sizeof(units) });
    }
    return caster;
}

void R_ShutdownCasters(void) {
    R_DeleteShader(&ground_caster);
    FOR_LOOP(i, 4) R_DeleteShader(&model_caster[i >> 1][i & 1]);
}
