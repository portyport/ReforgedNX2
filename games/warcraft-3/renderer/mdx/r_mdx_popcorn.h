#ifndef R_MDX_POPCORN_H
#define R_MDX_POPCORN_H

#include "r_mdx.h"
#include "../pkfx/pkfx.h"

#define POPCORN_UNITS 100.0f // world units in a metre, which the programs count in

/* A program as the models use it. */
struct mdxProgram_s {
    struct mdxProgram_s *next; /* in popcorn.programs, once it is shared */
    uint32_t users;
    bool shared;
    pkfxEffect_t *effect;
    mdxFileName_t path;
};

/* What plays one emitter of one entity. */
typedef struct {
    mdxPopcorn_t const *corn; /* NULL: free */
    mdxModel_t const *model;
    uintptr_t instance_id;
    uint32_t number, generation;
    pkfxInstance_t *instance; /* NULL: it played out */
    uint32_t id;    /* cparticle_t.emitter_id */
    uint32_t frame; /* of the entity, when last drawn */
    uint32_t time;  /* ms, of its view */
    uint32_t tick;  /* the world's frame in which its model was drawn */
    float alone;    /* seconds since it lost its model; 0 while it has one */
    float away;     /* seconds since its model was drawn */
    float scale;    /* of the particles' pictures: its node's */
    float side, density; /* popcornSpot_t; 0 for what belongs to an entity */
    color32_t tint;
    bool on, world; /* its sequence plays it; seen in the world, not in a portrait or menu */
    uint16_t bucket, next;
} popcornPlayer_t;

/* Effects that belong to no entity: a cell of weather. */
typedef struct {
    mdxModel_t const *model; /* its emitters all play, whatever their sequences say */
    uint32_t key;            /* the caller's, not 0; one key plays one model at one place */
    vec3_t origin;
    float side, density; /* world units of the square that weather fills about `origin`; a factor for how much there is */
    bool on;             /* false: nothing new starts and what is there plays out */
} popcornSpot_t;

/* Reads the programs of a freshly parsed model, on any thread, and adds their textures to its own. model->plays_popcorn
 * says whether they are all of its effects; if not, r_mdx_classic.c and r_mdx_glow.c find something to stand in. */
void MDLX_LoadPopcorn(mdxModel_t *model);
void MDLX_BoundPopcorn(mdxModel_t *model);        /* widens the bounds of a model without meshes */
void MDLX_SharePopcorn(mdxModel_t *model);        /* main thread: one copy of a program for all models */
void MDLX_ReleasePopcorn(mdxPopcorn_t *corn);     /* a model's list of them */
void MDLX_ForgetPopcorn(mdxModel_t const *model); /* main thread, before the model goes */

/* Plays and draws a model's emitters in the solid pass, its pose being bound; `emits` is false while they are held. */
void MDLX_RenderPopcorn(renderEntity_t const *entity, mdxModel_t const *model, mat4_t const *model_matrix, bool emits);
/* The same for a spot, once in each frame of the world's view before MDLX_FinishPopcorn. One that is no longer called for
 * plays out if it is in the view, and is dropped after ten seconds. */
void MDLX_PlayPopcornAt(popcornSpot_t const *spot);
void MDLX_FinishPopcorn(void); /* after the world's models: plays out what lost its model */
void MDLX_ResetPopcorn(void);  /* a new map */
void MDLX_DrawPopcorn(popcornPlayer_t const *player); /* r_mdx_popcorn_draw.c */

#endif
