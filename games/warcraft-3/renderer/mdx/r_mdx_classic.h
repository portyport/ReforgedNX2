#ifndef R_MDX_CLASSIC_H
#define R_MDX_CLASSIC_H

#include "r_mdx.h"

enum { MUTE_PARTICLES = 1, MUTE_RIBBONS = 2 }; /* mdxModel_t.muted */
#define CLASSIC_NO_SEQUENCE UINT16_MAX

/* What a Reforged model has for effects: its Classic version (r_mdx_classic.c). */
bool MDLX_WantsClassic(mdxModel_t const *mdx, cstring_t path);
/* Makes a freshly parsed Classic model the companion of `mdx`, whose file is `path`, on any thread; false when it adds nothing. */
bool MDLX_FitClassic(mdxModel_t *mdx, mdxModel_t *classic, cstring_t path);
void R_LoadClassicEffects(mdxModel_t *mdx, cstring_t path); /* r_game_async.c: reads and uploads it at once */

/* r_mdx_glow.c: the light under a hero, whose emitter that is. */
#define HERO_GLOW_PATH "SharedFX/Hero_Glow/Hero_Glow.pkfx"
bool MDLX_PopcornPlays(cstring_t states, cstring_t sequence);
void MDLX_AddHeroGlow(mdxModel_t *model); /* for model->hero_glow, whose node goes to a bone of the glow */

/* The entity to draw the effects of `mdx` with, posed as `entity` is; false when it has none. */
bool MDLX_ClassicEntity(renderEntity_t const *entity, mdxModel_t const *mdx, renderEntity_t *out);
void MDLX_RenderClassicEffects(renderEntity_t const *entity, mdxModel_t const *mdx, mat4_t const *transform);

#endif
