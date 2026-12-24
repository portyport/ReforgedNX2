/*
 * r_marks.c — the broken rings of other players' marks around entities (viewDef_t.marks, client/tr_marks.h), and ground
 * pictures in another player's colour (renderDecal_t.recolor).
 *
 * A mark lies where the entity's own ring lies (R_RenderRing), outside it. Its line and its dashes have one size in the
 * world around a small entity and a large one, which no picture stretched over the entity can keep, so a program works
 * the ring out for every pixel, from the share of that pixel each dash covers. That needs no texture, and far away the
 * ring stays as even as near. The program is built with the first mark: a player who is shown none does not pay for it.
 */
#include "r_local.h"
#include "r_game.h"
#include "r_shader.h"

#define MARK_LINE 4.0f // world units; the line's width, about that of the own ring's around a middling entity
#define MARK_SOFT 1.5f // world units; the least a pixel reaches as the ring is worked out: the width of its soft edges
#define MARK_DASH 14.0f // world units; a dash's length: clearly a line, and still some ten of them round a small entity
#define MARK_GAP 9.0f // world units; the gap after it, twice the line's width so that it stays open from far away
#define MARK_SHARE (MARK_DASH / (MARK_DASH + MARK_GAP)) // 0..1; what a dash takes of itself and its gap
#define MARK_OWN (62.0f / 64) // share of the entity's radius; where the own ring's textures end, soft edge included
#define MARK_CLEAR 3.0f // world units between the own ring and the first mark, and between two marks
#define MARK_EMPTY 3.0f // world units of the square left outside the line: pixels up to twice that see no cut edge
#define MARK_RISE 256.0f // world units; how far the ground under a ring may lie above or below its entity, for culling
#define RECOLOR_LINE 0.5f // 0..1; share of a bright colour in a recoloured picture's white lines, the rest stays white.
                          // A darker one has less, brown 0.15: dark lines do not show on grass, nor brown ones on earth

/* The share of a pixel a mark covers, 0..1: a band and a row of dashes, each averaged over the pixel. `off` is the
 * pixel's distance from the middle of the line and `wide` its reach across it, in world units; `turn` is its place
 * along the line and `span` its reach along it, in dashes with their gaps. A dash smaller than a pixel so fades into an
 * even, fainter line instead of flickering, and a whole number of dashes closes the ring without a seam.
 * GLSL and C read the one text, so that the program draws what tests/test_renderer_marks.inc measures. GLSL allows a
 * const local only for a constant, so there is none. */
#define MARK_COVER \
float mark_cover(float off, float wide, float turn, float span) { \
    float band = MIN(off + wide / 2.0f, MARK_LINE / 2.0f) - MAX(off - wide / 2.0f, MARK_LINE / -2.0f); \
    float from = turn - span / 2.0f, to = turn + span / 2.0f; \
    float drawn = (floor(to) - floor(from)) * MARK_SHARE + \
                  MIN(to - floor(to), MARK_SHARE) - MIN(from - floor(from), MARK_SHARE); \
    return MAX(band, 0.0f) / wide * drawn / span; \
}
#define MARK_TEXT(...) #__VA_ARGS__
#define MARK_GLSL(...) MARK_TEXT(__VA_ARGS__) /* expands the C macros in it into GLSL source text */

/* ring: radius of the line's middle, number of dashes, side of the square; both lengths in world units */
typedef struct { spriteState_t base; vec3_t ring; } markState_t;
static struct { shaderProg_t prog; markState_t state; } mark_shader;

static char const mark_fragment[] =
    BZ_ENHANCED_FOG_GLSL
    MARK_GLSL(MARK_COVER) "\n"
    "vec4 frag() {\n"
    "  vec2 at = (v_texcoord - vec2(0.5)) * u_ring.z;\n" /* world units from the middle of the ring */
    "  vec2 dx = dFdx(at), dy = dFdy(at);\n"
    "  float dist = length(at);\n"
    "  if (dist < u_ring.x * 0.5) return vec4(0.0);\n" /* nothing there, and the middle itself has no direction */
    "  vec2 across = at / dist, along = vec2(-across.y, across.x);\n"
    "  float wide = max(length(vec2(dot(dx, across), dot(dy, across))), " MARK_GLSL(MARK_SOFT) ");\n"
    "  float span = max(length(vec2(dot(dx, along), dot(dy, along))), " MARK_GLSL(MARK_SOFT) ") / dist;\n"
    "  float dashes = u_ring.y / 6.2831853;\n" /* in one radian */
    "  vec4 col = v_color;\n"
    "  col.a *= mark_cover(dist - u_ring.x, wide, atan(at.y, at.x) * dashes, span * dashes);\n"
    BZ_SCENE_FOG_GLSL
    "  return col;\n"
    "}\n";

/* The own ring's program with the ring worked out in place of its picture: both fade alike in the distance fog. */
static void R_LoadMarkShader(void) {
    static shader_desc_t desc; /* the program keeps it */
    uint32_t i = 0;
    desc = sd_splat;
    desc.Name = "mark";
    desc.FragmentBody = mark_fragment;
    while (desc.Uniforms[i].name) i++;
    desc.Uniforms[i] = (shaderUniform_t){ .name = "u_ring", .offset = offsetof(markState_t, ring),
                                          .type = UT_FLOAT_VEC3, .precision = PRECISION_HIGH };
    R_LoadShader(&desc, NULL, &mark_shader);
}

/* u_ring of the mark `ring` steps outside an entity's own ring of radius `own`. The dashes are as many as fit, a whole
 * number, so their length differs by a few hundredths from one ring to another. */
static vec3_t R_MarkRing(float own, uint32_t ring) {
    float const radius = own * MARK_OWN + MARK_CLEAR + MARK_LINE / 2 + ring * (MARK_LINE + MARK_CLEAR);
    float const dashes = roundf(2 * (float)M_PI * radius / (MARK_DASH + MARK_GAP));
    return (vec3_t){ radius, MAX(dashes, 3), 2 * (radius + MARK_LINE / 2 + MARK_EMPTY) };
}

/* Most of what the others select is elsewhere on the map. */
static bool R_MarkInView(renderEntity_t const *entity, float half) {
    vec3_t const at = entity->origin;
    box3_t const box = {
        .min = { at.x - half, at.y - half, at.z - entity->ground_offset - MARK_RISE },
        .max = { at.x + half, at.y + half, at.z + MARK_RISE },
    };
    return (tr.viewDef.rdflags & RDF_NOFRUSTUMCULL) || Frustum_ContainsAABox(&tr.viewDef.frustum, &box);
}

/* After all the viewer's own rings (R_DrawEntityOverlays), and like them only around what is shown and has a size. */
void R_DrawMarks(void) {
    FOR_LOOP(i, tr.viewDef.num_marks) {
        renderMark_t const *mark = tr.viewDef.marks + i;
        renderEntity_t const *entity = tr.viewDef.entities + mark->entity;
        float const own = R_SelectionRadius(entity);
        vec3_t const ring = R_MarkRing(own, mark->ring);
        if ((entity->flags & RF_HIDDEN) || !entity->model || own <= 0 || !R_MarkInView(entity, ring.z / 2)) continue;
        if (!mark_shader.prog.progid) R_LoadMarkShader();
        mark_shader.state.base = tr.shader_splat.state; /* the own rings' fog */
        mark_shader.state.ring = ring;
        /* The program reads no texture, but the splat path draws nothing without one. */
        R_RenderRing(entity, &(ringDraw_t){ .radius = ring.z / 2, .texture = tr.texture[TEX_WHITE],
                                            .shader = R_SPLAT_SHADER(&mark_shader), .color = mark->color });
    }
}

/* A picture in the vertex colour, whatever its own hue is: its strongest channel tells how bright a texel is and its
 * weakest how white, and what is white in it, the lines, is lighter than the rest. The own rings' program multiplies:
 * it made a blue picture green for yellow and left it blue for pink, and brown did not show on grass. Lines left white
 * took the colour out of a picture that is mostly lines, and a blue player's looked like the blue picture itself. */
static spriteProg_t recolor_shader;
static char const recolor_fragment[] =
    BZ_ENHANCED_FOG_GLSL
    "vec4 frag() {\n"
    "  vec4 tex = texture(u_texture, v_texcoord);\n"
    "  float low = min(tex.r, min(tex.g, tex.b)), high = max(tex.r, max(tex.g, tex.b));\n"
    "  float light = 1.0 - " MARK_GLSL(RECOLOR_LINE) " * max(v_color.r, max(v_color.g, v_color.b));\n"
    "  vec2 inside = step(abs(v_texcoord - vec2(0.5)), vec2(0.5));\n" /* sd_splat's crop: the picture does not repeat */
    "  vec3 rgb = high * v_color.rgb + light * low * (1.0 - v_color.rgb);\n"
    "  vec4 col = vec4(rgb, tex.a * v_color.a * inside.x * inside.y);\n"
    BZ_SCENE_FOG_GLSL
    "  return col;\n"
    "}\n";

/* The program for a decal on the ground (R_DrawDecals) or on a raised surface (R_RenderSupportedDecal). The recolouring
 * one is built with the first decal that asks for it and has the own rings' fog, like the marks'. */
splat_shader_t *R_DecalShader(renderDecal_t const *decal) {
    static shader_desc_t desc; /* the program keeps it */
    if (!decal->recolor) return R_SPLAT_SHADER(&tr.shader_splat);
    if (!recolor_shader.prog.progid) {
        desc = sd_splat;
        desc.Name = "recolor";
        desc.FragmentBody = recolor_fragment;
        R_LoadShader(&desc, NULL, &recolor_shader);
    }
    recolor_shader.state = tr.shader_splat.state;
    return R_SPLAT_SHADER(&recolor_shader);
}

void R_ShutdownMarks(void) {
    R_DeleteShader(&mark_shader.prog);
    R_DeleteShader(&recolor_shader.prog);
}
