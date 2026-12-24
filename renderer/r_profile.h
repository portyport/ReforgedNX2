#ifndef R_PROFILE_H
#define R_PROFILE_H

#include "../client/frame_stats.h"

typedef enum {
    RP_OTHER, RP_FOG, RP_SHADOW, RP_WORLD, RP_ENTITIES, RP_ALPHA, RP_PARTICLES, RP_SCALE, RP_UI,
    RP_SWAP, RP_SLEEP, RP_LAMPS, RP_FOLIAGE, RP_DEPTH, RP_AO, RP_WATER, RP_COUNT /* at most FRAME_PARTS */
} renderPass_t;

typedef struct {
    uint32_t alive, batches, texfull, blends, texsum;
    uint64_t bytes;
} particlePerf_t;

void R_ProfileBeginFrame(void);
void R_ProfileStage(renderPass_t pass);
void R_ProfileEndFrame(void);
void R_ProfileShutdown(void);
/* Around a load on the drawing thread: the milliseconds of the outermost count, `name` is the last one's. */
void R_LoadBegins(void);
void R_LoadEnds(char const *name);
void R_ProfileParts(frameStats_t *stats); /* of the frame that has just ended, at the start of the next */
void R_ProfileParticles(particlePerf_t const *stats);

#endif
