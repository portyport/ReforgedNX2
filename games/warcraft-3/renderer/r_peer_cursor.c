/*
 * r_peer_cursor.c — another player's cursor (drawCursor_t.peer, client/cl_peers.c): the race's own in the player's
 * colour, with a black edge and a size smaller. No animation is kept from frame to frame, so this client's own cursor
 * plays on undisturbed.
 *
 * The colour says whose pointer it is. The size and the edge say that it is not one's own: 1.29.2 colours the own
 * cursor too, green, yellow or red over a unit, and the races' hands are green, violet and grey by themselves.
 */
#include "r_peer_cursor.h"
#include "mdx/r_mdx.h"
#include "renderer/r_async.h"
#include "games/warcraft-3/common/cursor.h"

#define PEER_CURSOR_SCALE 0.8f // of the race's cursor; smaller at a glance beside the own one, and the pose still clear
#define PEER_TONE_MIDDLE 0.4f // 0..1, a texel's brightness; one that bright takes the player's very colour
#define PEER_TONE_LIGHT 0.25f // 0..1; how far the brightest texel goes on from that colour towards white
#define PEER_CURSOR_CELL 32u // texels; the sheet's cells hold a picture each, and the black edge stays in its own
#define PEER_EDGE_ALPHA 128 // 0..255; from here on a texel belongs to the shape the edge goes around

static uint32_t peer_missing; /* a bit for each interaction (wc3PointerInteraction_t) whose pose was reported missing */

static uint8_t R_PeerCursorTone(uint8_t color, float shade, float light) {
    return (uint8_t)(color * shade + (255 - color) * light + 0.5f);
}

/* A texel of the race's art in a player's colour. Its brightness alone counts, by its strongest channel, so a green, a
 * violet and a grey hand come out in the same colour: from black up to it, then on towards white. A tint multiplied the
 * two colours instead, which left a red player's cyan crosshair black, and dark colours had no light to show a shape.
 * What is clear turns black: the art has bright colours there, and filtering brings them back around the edge. */
static color32_t R_PeerCursorTexel(color32_t texel, color32_t color) {
    if (!texel.a) return (color32_t){ 0 };
    float const bright = MAX(texel.r, MAX(texel.g, texel.b)) / 255.0f;
    float const shade = MIN(1.0f, bright / PEER_TONE_MIDDLE);
    float const light = MAX(0.0f, bright - PEER_TONE_MIDDLE) / (1.0f - PEER_TONE_MIDDLE) * PEER_TONE_LIGHT;
    return (color32_t){ R_PeerCursorTone(color.r, shade, light), R_PeerCursorTone(color.g, shade, light),
                        R_PeerCursorTone(color.b, shade, light), texel.a };
}

/* Whether the black edge covers a texel of the art: a clear one beside the drawn shape, in the same cell of the sheet.
 * Without the edge a brown player's crosshair was not to be seen on earth, nor a white player's hand on snow. */
static bool R_PeerCursorEdge(color32_t const *art, size2_t size, uint32_t x, uint32_t y) {
    static int8_t const beside[][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    if (art[y * size.width + x].a >= PEER_EDGE_ALPHA) return false;
    FOR_LOOP(i, 4) {
        uint32_t const nx = x + beside[i][0], ny = y + beside[i][1]; /* left of 0 is past every cell */
        if (nx / PEER_CURSOR_CELL != x / PEER_CURSOR_CELL || ny / PEER_CURSOR_CELL != y / PEER_CURSOR_CELL) continue;
        if (nx < size.width && ny < size.height && art[ny * size.width + nx].a >= PEER_EDGE_ALPHA) return true;
    }
    return false;
}

/* A cursor's texture in a player's colour, made when it is first drawn. The texture cache keeps it under a name that no
 * file has and frees it with the others. A texture that cannot be read back (a compressed one; R_ReadTexture logs it)
 * is kept there as it is. */
static texture_t const *R_PeerCursorTexture(mdxTexture_t const *art, color32_t color) {
    texture_t const *own = art->resolved;
    size2_t const size = { own->width, own->height };
    uint32_t const count = size.width * size.height;
    char name[64];

    snprintf(name, sizeof(name), "peer cursor %u #%02X%02X%02X", own->texid, color.r, color.g, color.b);
    texture_t *texture = R_FindLoadedTexture(name);
    if (texture) return texture;
    /* The copy, which the upload frees, and behind it the art, which the edge still needs as it was. */
    color32_t *pixels = ri.MemAlloc((long)(2 * count * sizeof(*pixels))), *texels = pixels + count;
    if (R_ReadTexture(own, texels)) {
        FOR_LOOP(i, count)
            pixels[i] = R_PeerCursorEdge(texels, size, i % size.width, i / size.width) ? COLOR32_BLACK : R_PeerCursorTexel(texels[i], color);
        texture = R_UploadDecodedTexture(&(decodedTexture_t){
            .width = size.width, .height = size.height, .mip_count = 1, .generate_mips = true,
            .mips[0] = { .pixels = pixels, .width = size.width, .height = size.height, .format = PIXEL_RGBA } });
        R_SetTextureWrap(texture, art->nWrapping & 0x1, art->nWrapping & 0x2); /* its cells touch the edges */
    } else {
        ri.MemFree(pixels);
        texture = (texture_t *)own;
    }
    R_CacheLoadedTexture(name, texture);
    return texture;
}

bool R_DrawPeerCursor(drawCursor_t const *cursor, cstring_t anim) {
    model_t const *model = cursor->model;
    uint32_t const pose = 1u << (cursor->interaction & 31);
    color32_t tint = { 255, 255, 255, cursor->tint.a };

    /* No model: a structure stands for the pointer. No MDX data: a missing file, which the loader has reported. Alpha 0:
     * faded away, but a sprite takes it for "no tint" and would be drawn at full strength. */
    if (!model || !model->mdx || !tint.a) return false;
    /* The client draws a held item's icon beside the pointer. HoldItem without the item shows a white square there. */
    if (cursor->interaction == WC3_POINTER_HOLDING) anim = "Normal";
    mdxModel_t *mdx = model->mdx;
    mdxSequence_t const *sequence = MDLX_FindSequenceByName(mdx, anim);
    if (!sequence || sequence->interval[1] <= sequence->interval[0]) {
        if (!(peer_missing & pose)) fprintf(stderr, "WC3 cursor of another player: missing or invalid sequence %s\n", anim);
        peer_missing |= pose;
        return false;
    }
    vec2_t const tip = R_CursorHotspot(cursor->origin);
    drawSprite_t sprite = { .model = model, .anim = anim, .x = tip.x, .y = tip.y, .scale = PEER_CURSOR_SCALE,
                            .start_time = R_HudTime() - cursor->time };
    /* The model is drawn at once, so it borrows the copies for the draw. As the sprite's skin a copy would only reach
     * the held item's place: a skin replaces no texture of the model's own. */
    FOR_LOOP(i, mdx->num_textures) {
        mdxTexture_t *art = mdx->textures + i;
        texture_t const *own = art->resolved;
        if (art->replaceableID != TEXREPL_NONE || !own) continue;
        sprite.id = art->resolved = R_PeerCursorTexture(art, cursor->tint);
        if (art->resolved == own) tint = cursor->tint;
    }
    MDLX_DrawSpriteInstance(&sprite, tint);
    FOR_LOOP(i, mdx->num_textures)
        if (mdx->textures[i].resolved) mdx->textures[i].resolved = R_FindTextureByID((uint32_t)mdx->textures[i].texid);
    return true;
}
