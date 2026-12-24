/*
 * r_mdx_clock.c — frames of entities on the animation clock (RF_FRAME_CLOCK), advanced at render rate.
 *
 * The server samples an entity's frame once per tick (100 ms of game time) and the renderer draws between the two
 * latest samples. Lerping the sampled poses runs backwards across the loop of a short sequence (533 back to 333 in
 * Tree Tag's 300 ms YOlb Stand), and tracks read at the newer sample alone (layer alpha, geoset visibility) step at
 * 10 Hz, so the bolt's transparent first frame showed for a whole tick of every three (issue #1317). For an entity the
 * game marks as running on its clock, the frame drawn is the older sample advanced by the share of the tick already
 * shown, through the end of its sequence back to its start when the newer sample looped. The game still decides which
 * sequence plays and when it starts; see docs/games/warcraft-3/doodad-animation.md.
 */
#include "r_mdx.h"
#include "renderer/r_game.h"

/* Both samples in one sequence: the frame step between them is forward, across its loop when the newer one is
 * smaller. Samples in two sequences are a change the game made and are drawn as before. Both frames get the one
 * frame shown, so every track reads it and a second render of the same view (a paused scene) stays where it is. */
void R_AdvanceFrameClocks(viewDef_t *viewdef) {
    FOR_LOOP(i, viewdef->num_entities) {
        renderEntity_t *ent = &viewdef->entities[i];
        mdxModel_t const *mdx = ent->model && ent->model->modeltype == ID_MDLX ? ent->model->mdx : NULL;
        mdxSequence_t const *seq = mdx && (ent->flags & RF_FRAME_CLOCK) ? R_FindSequenceAtTime(mdx, ent->frame) : NULL;        if (!seq || seq != R_FindSequenceAtTime(mdx, ent->oldframe)) continue;
        uint32_t const start = seq->interval[0], len = seq->interval[1] - start;
        uint32_t const step = (ent->frame + len - ent->oldframe) % len;
        ent->frame = ent->oldframe = start + (ent->oldframe - start + (uint32_t)(step * viewdef->lerpfrac)) % len;    }
}
