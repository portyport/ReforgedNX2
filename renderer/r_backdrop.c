/*
 * r_backdrop.c — Single-mesh backdrop renderer.
 *
 * Builds all 9-slice quads (background + up to 8 edge/corner pieces) into
 * vertex arrays and draws them in at most 2 drawcalls (background texture,
 * edge texture), replacing per-piece DrawImageEx calls in the client layout
 * renderer.
 */

#include "r_local.h"
#include "r_game.h"

#define NUM_BACKDROP_CORNERS 8

#define BACKDROP_SIDE_INSET 0.95f // of a corner; 1.29.2's side edges begin that far in, under the corners' ends (0x87b9d5)

/* The nine pieces, by 1.29.2's backdrop builder (Warcraft III.exe 0x87ac80, #2978). Fix: the corner size was clamped
 * to half the shorter side, so a frame thinner than its border (CinematicTopBorder: 0.0275 high, corner size 0.04) had
 * its stones squashed to a thin line. 1.29.2 keeps the size: that edge starts above its frame, and the corners of a
 * compact frame (the multiboard's 0.024 title with 0.0125) overlap. Pieces with no size left are not drawn. */
static void backdrop_rects(rect_t const *screen, rect_t *rects, float corner_size) {
    float const c = MAX(0.0f, corner_size);
    float const x[] = { 0, c, screen->w - c, screen->w }, w[] = { c, screen->w - 2 * c, c };
    float const y[] = { 0, c, screen->h - c, screen->h }, h[] = { c, screen->h - 2 * c, c };
    FOR_LOOP(i, BACKDROP_SIZE)
        rects[i] = MAKE(rect_t, screen->x + x[i % 3], screen->y + y[i / 3], w[i % 3], h[i / 3]);
    rects[BACKDROP_LEFT_EDGE].y = rects[BACKDROP_RIGHT_EDGE].y = screen->y + BACKDROP_SIDE_INSET * c;
    rects[BACKDROP_LEFT_EDGE].h = rects[BACKDROP_RIGHT_EDGE].h = screen->h - 2 * BACKDROP_SIDE_INSET * c;
}

/* How often a piece repeats its strip: an edge once for each corner size between the corners, with a part left over.
 * Fix: the edge's length over the texture's height in pixels, rounded up, gave a script dialog three long stones where
 * 1.29.2 has four. */
static float backdrop_edge_tile(drawBackdrop_t const *db, BACKDROPCORNER edge) {
    switch (edge) {
        case BACKDROP_LEFT_EDGE:
        case BACKDROP_RIGHT_EDGE:
            return db->screen.h / db->corner.size - 2;
        case BACKDROP_TOP_EDGE:
        case BACKDROP_BOTTOM_EDGE:
            return (db->span > 0 ? db->span : db->screen.w) / db->corner.size - 2;
        default:
            return 1;
    }
}

static bool backdrop_edge_flip(BACKDROPCORNER edge) {
    return edge == BACKDROP_TOP_EDGE || edge == BACKDROP_BOTTOM_EDGE;
}

static rect_t backdrop_edge_uv(float tile, int idx, bool flip) {
    /* WC3 edge files hold 8 equal horizontal strips. A top or bottom edge starts its strip at its right end. */
    float const k = 1.0f / NUM_BACKDROP_CORNERS;
    return flip ? MAKE(rect_t, idx * k, tile, k, -tile) : MAKE(rect_t, idx * k, 0, k, tile);
}

void R_DrawBackdrop(drawBackdrop_t const *db) {
    rect_t rects[BACKDROP_SIZE];
    rect_t background;
    vertex_t vertices[(1 + NUM_BACKDROP_CORNERS) * 6];
    uint32_t num_vertices;
    BACKDROPCORNER const corners[NUM_BACKDROP_CORNERS] = {
        BACKDROP_LEFT_EDGE,
        BACKDROP_RIGHT_EDGE,
        BACKDROP_TOP_EDGE,
        BACKDROP_BOTTOM_EDGE,
        BACKDROP_TOP_LEFT_CORNER,
        BACKDROP_TOP_RIGHT_CORNER,
        BACKDROP_BOTTOM_LEFT_CORNER,
        BACKDROP_BOTTOM_RIGHT_CORNER,
    };
    size2_t backSize;

    if (!db || (!db->bg.texture && !db->edge.texture)) {
        return;
    }

    backdrop_rects(&db->screen, rects, db->corner.size);

    /* --- background quad (possibly tiled) --- */
    if (db->bg.texture) {
        backSize = R_GetTextureSize(db->bg.texture);

        background = db->screen;
        background.x += db->insets.left;
        background.y += db->insets.top;
        background.w -= db->insets.left + db->insets.right;
        background.h -= db->insets.top + db->insets.bottom;

        if (background.w > 0.0f && background.h > 0.0f) {
            rect_t bg_uv = { 0, 0, 1, 1 };
            float const size = db->backgroundSize > 0 ? db->backgroundSize : db->corner.size;
            if ((db->flags & DRAW_TILE) && size > 0) {
                /* 1.29.2 counts the repeats over the whole frame and fits them into the inset rectangle, so an inset
                 * button shows its whole icon; without BackdropBackgroundSize it takes the corner size (0x87ae25). */
                bg_uv.w = (db->span > 0 ? db->span : db->screen.w) / size;
                bg_uv.h = db->screen.h / size;
            } else if ((db->flags & DRAW_TILE) && backSize.width > 0 && backSize.height > 0) {
                bg_uv.w = background.w / (backSize.width / 1000.f);
                bg_uv.h = background.h / (backSize.height / 1000.f);
            }

            /* FDF mirroring is independent of tiling; untiled button art also uses it. */
            if (db->flags & DRAW_MIRRORED) {
                bg_uv.x = bg_uv.w;
                bg_uv.w = -bg_uv.w;
            }
            num_vertices = 0;
            R_AddQuad(vertices + num_vertices, &background, &bg_uv, db->bg.color, 0);
            num_vertices += 6;

            /* Opaque is opt-in (Q2 Draw_Pic keeps alpha); a translucent tint always blends. */
            R_DrawImageBatchEx(&(drawImageBatchParams_t){
                .texture = db->bg.texture,
                .shader = SHADER_UI,
                .alphamode = BLEND_MODE_BLEND,
                .vertices = vertices,
                .vertexCount = num_vertices,
                .repeat = (db->flags & DRAW_TILE) && (fabsf(bg_uv.w) > 1 || bg_uv.h > 1),
                .opaque = (db->flags & DRAW_BG_OPAQUE) && db->bg.color.a == 255,
                /* A corner-sized tile is far below its texture's size, and the smaller mips of the boards' stock one
                 * are more see-through (alpha 153, level 0 has 191). 1.29.2 shows level 0. */
                .atlas = (db->flags & DRAW_TILE) && db->backgroundSize <= 0,
            });
        }
    }

    /* --- edge/corner quads (batched into one drawcall) --- */
    if (db->edge.texture) {
        bool edge_repeat = false;

        num_vertices = 0;
        FOR_LOOP(i, NUM_BACKDROP_CORNERS) {
            BACKDROPCORNER const c = corners[i];
            if ((db->corner.flags & (1 << c)) == 0 || rects[c].w <= 0.0f || rects[c].h <= 0.0f)
                continue;

            float const tile = backdrop_edge_tile(db, c);
            bool const flip = backdrop_edge_flip(c);
            rect_t const uv = backdrop_edge_uv(tile, i, flip);

            if (tile <= 0.0f) continue; /* the corners already meet */
            if (tile > 1.0f) edge_repeat = true;
            R_AddQuad(vertices + num_vertices, rects + c, &uv, db->edge.color, 0);
            if (flip) {
                vec2_t tmp = vertices[num_vertices + 1].texcoord;
                vertices[num_vertices + 1].texcoord = vertices[num_vertices + 5].texcoord;
                vertices[num_vertices + 5].texcoord = tmp;
            }
            num_vertices += 6;
        }

        if (num_vertices > 0) {
            /* The 8 strips sit side by side in one texture, so its smaller mip levels blend each strip into its
               neighbours: edges keep level 0, as every UI image did before mips (docs/renderer-backend.md). */
            R_DrawImageBatchEx(&(drawImageBatchParams_t){ .texture = db->edge.texture, .shader = SHADER_UI, .alphamode = BLEND_MODE_BLEND, .vertices = vertices, .vertexCount = num_vertices, .repeat = edge_repeat, .atlas = true });
        }
    }
}
