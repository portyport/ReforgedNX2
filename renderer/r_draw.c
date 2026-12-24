#include "r_local.h"
#include "r_game.h"

#include "common/ui_constants.h"

/* The client canvas resolves the scene from its window and policy (docs/architecture/ui-canvas.md); the
 * renderer only maps it onto the whole drawable, so projection can never disagree with pointer mapping.
 * Before the first push (renderer start-up, standalone renderer tests) the authored scene applies. */
rect_t R_UISceneRect(void) {
    if (tr.uiScene.w > 0.0f && tr.uiScene.h > 0.0f) return tr.uiScene;
    return MAKE(rect_t, 0, 0, UI_BASE_WIDTH, UI_BASE_HEIGHT);
}

void R_SetUIScene(rect_t const *scene) {
    if (!scene || scene->w <= 0.0f || scene->h <= 0.0f) {
        fprintf(stderr, "R_SetUIScene: rejected empty scene\n");
        return;
    }
    tr.uiScene = *scene;
}

/* Share glyph batching internally; only scaled characters need a renderer export. */
static void r_draw_string_scaled(float x, float y, cstring_t text, float scale) {
    vertex_t simp[6 * 128];
    uint32_t count = 0;
    size2_t window = R_GetWindowSize();
    mat4_t ui_matrix;
    float char_width;
    float char_height;

    if (!text || scale <= 0.0f) return;

    char_width = SYSFONT_DRAW_WIDTH * scale;
    char_height = SYSFONT_DRAW_HEIGHT * scale;
    if (y <= -char_height) return;

    for (uint32_t i = 0; text[i] && i < 128; i++) {
        uint32_t ch = (uint8_t)text[i];
        float fx = ch & 15, fy = ch >> 4;
        if ((ch & 127) == 32) continue;
        R_AddQuad(simp + count, &(rect_t){ x + i * char_width, y, char_width, char_height }, &(rect_t){ fx / SYSFONT_COLS, fy / SYSFONT_ROWS, 1.f / SYSFONT_COLS, 1.f / SYSFONT_ROWS }, COLOR32_WHITE, 0);
        count += 6;
    }
    if (!count) return;

    Matrix4_ortho(&ui_matrix, 0.0f, window.width, window.height, 0.0f, 0.0f, 100.0f);

    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, count * sizeof(*simp), simp, GL_DYNAMIC_DRAW);
    tr.shader_ui.state.viewProjection = ui_matrix;
    
    R_BindTexture(tr.texture[TEX_FONT], 0);
    
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_TRIANGLES, count, 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_TRIANGLES, 0, count);
}

void R_DrawString(int x, int y, cstring_t text, int scale) {
    r_draw_string_scaled((float)x, (float)y, text, (float)scale);
}

void R_DrawCharScaled(float x, float y, int c, float scale) {
    char text[2] = { (char)c, 0 };
    r_draw_string_scaled(x, y, text, scale);
}

void R_DrawChar(int x, int y, int c) {
    R_DrawCharScaled((float)x, (float)y, c, 1.0f);
}

void R_DrawFill(rect_t const *rect, color32_t color) {
    vertex_t vertices[6];

    if (!rect || rect->w <= 0.0f || rect->h <= 0.0f || !color.a) return;
    /* Solid fills share the UI canvas and reset model transforms just like images. */
    R_AddQuad(vertices, rect, &(rect_t){0, 0, 1, 1}, color, 0);
    R_DrawImageBatch(tr.texture[TEX_WHITE], SHADER_UI, BLEND_MODE_BLEND,
                    0, false, NULL, vertices, 6, false);
}

void R_SetBlending(BLEND_MODE mode) {
    switch (mode) {
    case BLEND_MODE_ADD:
        R_Call(glBlendFunc, GL_ONE, GL_ONE);
        break;
    case BLEND_MODE_ADDALPHA:
        R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE);
        break;
    case BLEND_MODE_MODULATE:
        R_Call(glBlendFunc, GL_ZERO, GL_SRC_COLOR);
        break;
    case BLEND_MODE_MODULATE_2X:
        R_Call(glBlendFunc, GL_DST_COLOR, GL_SRC_COLOR);
        break;
    default:
        /* BLEND_MODE_NONE and alpha-key UI images retain source-alpha behavior. */
        R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        break;
    }
}

static void R_SetUIClipScissor(rect_t const *clip) {
    rect_t const scene = R_UISceneRect();
    float x = (clip->x - scene.x) / scene.w;
    float y = 1.0f - ((clip->y + clip->h - scene.y) / scene.h);
    float w = clip->w / scene.w;
    float h = clip->h / scene.h;

    x = MAX(0.0f, MIN(1.0f, x));
    y = MAX(0.0f, MIN(1.0f, y));
    w = MAX(0.0f, MIN(1.0f - x, w));
    h = MAX(0.0f, MIN(1.0f - y, h));

    R_Call(glEnable, GL_SCISSOR_TEST);
    R_Call(glScissor,
           x * tr.drawableSize.width,
           y * tr.drawableSize.height,
           w * tr.drawableSize.width,
           h * tr.drawableSize.height);
}

static void R_ResetUIScissor(void) {
    R_Call(glScissor, 0, 0, tr.drawableSize.width, tr.drawableSize.height);
}

#define UI_RING_VERTICES 4096u // vertices; streaming ring VBO avoids per-quad glBufferData BO churn in Mesa

static buffer_t *ui_ring_buf;
static uint32_t ui_ring_offset;

void R_ShutdownDrawBuffers(void) {
    if (ui_ring_buf) {
        R_ReleaseVertexArrayObject(ui_ring_buf);
        ui_ring_buf = NULL;
    }
    ui_ring_offset = 0;
}

void R_DrawImageBatchEx(drawImageBatchParams_t const *params)
{
    if (!params || !params->vertices || !params->vertexCount) {
        return;
    }

    spriteProg_t *shader = R_SpriteShader(params->shader);
    
    mat4_t ui_matrix, model_matrix;
    rect_t const scene = R_UISceneRect();
    Matrix4_ortho(&ui_matrix, scene.x, scene.x + scene.w, scene.y + scene.h, scene.y, 0.0f, 100.0f);
    Matrix4_identity(&model_matrix);

    shader->state.viewProjection = ui_matrix;
    shader->state.model = model_matrix;
    shader->state.radialShade = params->radialShade;
    uint32_t first_vertex = 0;
    /* WebGL cannot map unsynchronized ranges. Use the direct upload below. */
#if !defined(BZ_GLSL_120) && !defined(__EMSCRIPTEN__)
    bool uploaded = false;
    if (params->vertexCount <= UI_RING_VERTICES) {
        if (!ui_ring_buf) {
            ui_ring_buf = R_MakeVertexArrayObject(NULL, 0);
            R_Call(glBindVertexArray, ui_ring_buf->vao);
            R_Call(glBindBuffer, GL_ARRAY_BUFFER, ui_ring_buf->vbo);
            R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertex_t) * UI_RING_VERTICES, NULL, GL_STREAM_DRAW);
            ui_ring_offset = 0;
        } else {
            R_Call(glBindVertexArray, ui_ring_buf->vao);
            R_Call(glBindBuffer, GL_ARRAY_BUFFER, ui_ring_buf->vbo);
            if (ui_ring_offset + params->vertexCount > UI_RING_VERTICES) {
                R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertex_t) * UI_RING_VERTICES, NULL, GL_STREAM_DRAW);
                ui_ring_offset = 0;
            }
        }
        /* Unsynchronized range map appends into the unused tail of the ring without stalling in-flight draws. */
        size_t const bytes = sizeof(vertex_t) * params->vertexCount;
        void *mapped = glMapBufferRange(GL_ARRAY_BUFFER, (GLintptr)(sizeof(vertex_t) * ui_ring_offset),
                                        (GLsizeiptr)bytes, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
        if (mapped) {
            memcpy(mapped, params->vertices, bytes);
            R_Call(glUnmapBuffer, GL_ARRAY_BUFFER);
            first_vertex = ui_ring_offset;
            ui_ring_offset += params->vertexCount;
            uploaded = true;
        }
    }
    if (!uploaded)
#endif
    {
        R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
        R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
        R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertex_t) * params->vertexCount, params->vertices, GL_DYNAMIC_DRAW);
    }
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glDepthMask, GL_FALSE);
    if (params->opaque) {
        R_Call(glDisable, GL_BLEND);
    } else {
        R_Call(glEnable, GL_BLEND);
        /* BLEND_MODE_NONE historically still uses source alpha for UI textures. */
        R_SetBlending(params->alphamode);
    }
    R_BindTexture(params->texture, 0);
    bool const repeatS = params->repeat || (params->wrap & TEXMAP_FLAG_WRAP_U);
    bool const repeatT = params->repeat || (params->wrap & TEXMAP_FLAG_WRAP_V);
    R_SetTextureSampling(params->texture ? params->texture : tr.texture[TEX_WHITE], repeatS, repeatT, !params->atlas);
    R_Call(glDisable, GL_CULL_FACE);
    if (params->hasClip) {
        R_SetUIClipScissor(params->clip);
    }
    R_StatsDraw(GL_TRIANGLES, params->vertexCount, 1);
    R_ApplyShader(shader);
    R_Call(glDrawArrays, GL_TRIANGLES, (GLint)first_vertex, (GLsizei)params->vertexCount);
    if (params->hasClip) {
        R_ResetUIScissor();
    }

    if (params->opaque) {
        R_Call(glEnable, GL_BLEND);
    }
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void R_DrawImageBatch(texture_t const *texture,
                      SHADERTYPE shaderType,
                      BLEND_MODE alphamode,
                      float uRadialShade,
                      bool hasClip,
                      rect_t const *clip,
                      vertex_t const *vertices,
                      uint32_t num_vertices,
                      bool repeat)
{
    R_DrawImageBatchEx(&(drawImageBatchParams_t){
        .texture = texture,
        .shader = shaderType,
        .alphamode = alphamode,
        .radialShade = uRadialShade,
        .hasClip = hasClip,
        .clip = clip,
        .vertices = vertices,
        .vertexCount = num_vertices,
        .repeat = repeat,
    });
}

/* Runs while the scene viewport and scissor are bound, so the UI-scene quad
 * fills exactly the 3D view and later 2D UI stays on top. */
void R_DrawViewBlend(void) {
    vertex_t quad[6];
    rect_t const *area = &tr.viewDef.blend.rect;
    rect_t const screen = area->w > 0.0f && area->h > 0.0f ? *area : R_UISceneRect();

    if (!tr.viewDef.blend.color.a) return;
    R_AddQuad(quad, &screen, &tr.viewDef.blend.uv, tr.viewDef.blend.color, 0);
    R_DrawImageBatchEx(&(drawImageBatchParams_t){
        .texture = tr.viewDef.blend.texture,
        .shader = SHADER_UI,
        .alphamode = tr.viewDef.blend.mode,
        .vertices = quad,
        .vertexCount = 6,
        .wrap = tr.viewDef.blend.wrap,
    });
}

void R_DrawImageEx(drawImage_t const *drawImage) {
    vertex_t simp[6];
    R_AddQuad(simp, &drawImage->screen, &drawImage->uv, drawImage->color, 0);

    if (drawImage->angle) {
        float const cx = drawImage->screen.x + drawImage->screen.w * 0.5f;
        float const cy = drawImage->screen.y + drawImage->screen.h * 0.5f;
        float const radians = drawImage->angle * (float)(M_PI / 180.0);
        float const c = cosf(radians);
        float const s = sinf(radians);

        FOR_LOOP(i, 6) {
            float const x = simp[i].position.x - cx;
            float const y = simp[i].position.y - cy;
            simp[i].position.x = cx + x * c - y * s;
            simp[i].position.y = cy + x * s + y * c;
        }
    }

    R_DrawImageBatch(drawImage->texture,
                     drawImage->shader,
                     drawImage->alphamode,
                     drawImage->uRadialShade,
                     drawImage->flags & DRAW_CLIP,
                     &drawImage->clip,
                     simp,
                     6,
                     drawImage->uv.w > 1 || drawImage->uv.h > 1);
}

void R_DrawImage(texture_t const *texture, rect_t const *screen, rect_t const *uv, color32_t color) {
    R_DrawImageEx(&MAKE(drawImage_t,
                        .texture = texture,
                        .screen = *screen,
                        .uv = uv ? *uv : MAKE(rect_t,0,0,1,1),
                        .color = color,
                        .shader = SHADER_UI));
}

static void R_ReleaseCinematicPBO(void) {
    if (!tr.cinematic_pbo) return;
    R_Call(glDeleteBuffers, 1, &tr.cinematic_pbo);
    tr.cinematic_pbo = 0;
    tr.cinematic_pbo_size = 0;
}

static void R_DisableCinematicPBO(void) {
    R_ReleaseCinematicPBO();
    tr.cinematic_pbo_disabled = true;
}

/* Map a pixel-unpack buffer so video uploads do not make the driver copy client memory synchronously. */
static bool R_MapCinematicFrame(drawCinematicFrame_t const *frame) {
    uint32_t size = frame->width * frame->height * 4;
    void *mapped;
    GLboolean unmapped;

    if (tr.cinematic_pbo_disabled) return false;
    if (!tr.cinematic_pbo) R_Call(glGenBuffers, 1, &tr.cinematic_pbo);
    if (!tr.cinematic_pbo) {
        if (!tr.cinematic_pbo_warned) {
            fprintf(stderr, "Renderer: cinematic PBO allocation unavailable; using direct pixel uploads\n");
            tr.cinematic_pbo_warned = true;
        }
        tr.cinematic_pbo_disabled = true;
        return false;
    }
    R_Call(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, tr.cinematic_pbo);
    if (tr.cinematic_pbo_size != size) {
        R_Call(glBufferData, GL_PIXEL_UNPACK_BUFFER, size, NULL, GL_STREAM_DRAW);
        tr.cinematic_pbo_size = size;
    }
#ifdef BZ_GL_ES3
    mapped = glMapBufferRange(GL_PIXEL_UNPACK_BUFFER, 0, size, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT);
#else
    mapped = glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
#endif
    if (!mapped) {
        if (!tr.cinematic_pbo_warned) {
            fprintf(stderr, "Renderer: cinematic PBO mapping unavailable; using direct pixel uploads\n");
            tr.cinematic_pbo_warned = true;
        }
        R_DisableCinematicPBO();
        R_Call(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, 0);
        return false;
    }
    memcpy(mapped, frame->pixels, size);
    unmapped = glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
    if (!unmapped) {
        if (!tr.cinematic_pbo_warned) {
            fprintf(stderr, "Renderer: cinematic PBO mapping failed; using direct pixel uploads\n");
            tr.cinematic_pbo_warned = true;
        }
        R_DisableCinematicPBO();
        R_Call(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, 0);
        return false;
    }
    R_Call(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, frame->width, frame->height, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    R_Call(glBindBuffer, GL_PIXEL_UNPACK_BUFFER, 0);
    return true;
}

/* Upload and draw one decoded cinematic frame while keeping the video texture renderer-owned. */
void R_DrawCinematicFrame(drawCinematicFrame_t const *frame) {
    if (!frame) {
        SAFE_DELETE(tr.cinematic, R_ReleaseTexture);
        R_ReleaseCinematicPBO();
        tr.cinematic_pbo_disabled = false;
        tr.cinematic_pbo_warned = false;
        return;
    }
    if (!frame->pixels || !frame->width || !frame->height || frame->screen.w <= 0 || frame->screen.h <= 0) return;
    if (!tr.cinematic || tr.cinematic->width != frame->width || tr.cinematic->height != frame->height) {
        SAFE_DELETE(tr.cinematic, R_ReleaseTexture);
        tr.cinematic = R_AllocateTexture(frame->width, frame->height);
        if (!tr.cinematic) return;
        R_LoadTextureMipLevel(tr.cinematic, &(texMip_t){ frame->pixels, frame->width, frame->height, 0, PIXEL_RGBA });
    } else {
        R_BindGLTexture(GL_TEXTURE_2D, tr.cinematic->texid);
        if (!R_MapCinematicFrame(frame))
            R_Call(glTexSubImage2D, GL_TEXTURE_2D, 0, 0, 0, frame->width, frame->height, GL_RGBA, GL_UNSIGNED_BYTE, frame->pixels);
    }
    R_DrawImage(tr.cinematic, &frame->screen, &(rect_t){0, 0, 1, 1}, COLOR32_WHITE);
}

static bool R_MinimapPointForWorld(vec3_t const *world, rect_t const *screen, vec2_t *out) {
    float nx;
    float ny;

    if (!world || !screen || !out) {
        return false;
    }

    /* The frame shows the game's playable area, not the whole world: a map's margin clamps to the frame's edge
     * (issue #509; contacts and the camera box spanned the whole terrain, off the picture by the margins). */
    rect_t const area = R_MinimapWorld();
    if (area.w <= 0.0f || area.h <= 0.0f) {
        return false;
    }

    nx = (world->x - area.x) / area.w;
    ny = (world->y - area.y) / area.h;
    nx = MAX(0.0f, MIN(1.0f, nx));
    ny = MAX(0.0f, MIN(1.0f, ny));

    out->x = screen->x + nx * screen->w;
    out->y = screen->y + (1.0f - ny) * screen->h;
    return true;
}

bool R_MinimapCameraBounds(rect_t const *screen, line3_t const rays[4], rect_t *box) {
    vec2_t points[4];
    vec3_t const target = tr.viewDef.target;
    plane3_t const ground = { .normal = { 0, 0, 1 }, .distance = -target.z };
    /* Measure each corner's travel from its own ray origin. A corner clipped
     * before reaching the target plane contributes the vector back to the eye. */
    FOR_LOOP(i, 4) {
        vec3_t hit, delta;
        if (rays[i].b.z > target.z)
            delta = Vector3_sub(&tr.viewDef.camerastate[0].eye, &rays[i].b);
        else {
            if (!Line3_intersect_plane3(&rays[i], &ground, &hit)) return false;
            delta = Vector3_sub(&hit, &rays[i].a);
        }
        points[i] = (vec2_t){ delta.x, delta.y };
    }
    /* Centre the upright outline on the target at the overlay's scale. 1.29.2 clamps it to the picture only on an
     * axis it covers entirely, which puts its left and bottom lines on the picture's first column and last row
     * (#1199); on an axis it covers in part, an edge past the picture is not drawn (#1206). Clamping both cases drew
     * every clipped edge on the picture's border. */
    rect_t const span = Rect_bounds(points, 4), area = R_MinimapWorld(), r = tr.minimapRect;
    if (area.w <= 0.0f || area.h <= 0.0f) return false;
    float const w = span.w * r.w / area.w, h = span.h * r.h / area.h;
    float const cx = r.x + (target.x - area.x) * r.w / area.w, cy = r.y + r.h - (target.y - area.y) * r.h / area.h;
    *box = (rect_t){ cx - w * 0.5f, cy - h * 0.5f, w, h };
    if (box->x <= screen->x && box->x + box->w >= screen->x + screen->w) box->x = screen->x, box->w = screen->w;
    if (box->y <= screen->y && box->y + box->h >= screen->y + screen->h) box->y = screen->y, box->h = screen->h;
    return true;
}

/* The outline's edges that lie on the picture, as pairs of segment ends; returns how many ends. 1.29.2 counts the
 * picture's first column and last row but not one past its right or top (#1199, #1206), and the sides stop at its
 * border. */
uint32_t R_MinimapOutlineEdges(rect_t const *screen, rect_t const *box, vec2_t ends[8]) {
    float const x1 = screen->x + screen->w, y1 = screen->y + screen->h;
    float const lft = MAX(screen->x, box->x), rgt = MIN(x1, box->x + box->w);
    float const top = MAX(screen->y, box->y), bot = MIN(y1, box->y + box->h);
    uint32_t n = 0;
    FOR_LOOP(i, 2) {
        float const x = box->x + i * box->w, y = box->y + i * box->h;
        if (x >= screen->x && x < x1 && top < bot) ends[n++] = (vec2_t){ x, top }, ends[n++] = (vec2_t){ x, bot };
        if (y > screen->y && y <= y1 && lft < rgt) ends[n++] = (vec2_t){ lft, y }, ends[n++] = (vec2_t){ rgt, y };
    }
    return n;
}

void R_DrawUILineStrip(vertex_t const *vertices, uint32_t count) {
    mat4_t ui_matrix, model_matrix;
    rect_t const scene = R_UISceneRect();

    Matrix4_ortho(&ui_matrix, scene.x, scene.x + scene.w, scene.y + scene.h, scene.y, 0.0f, 100.0f);
    Matrix4_identity(&model_matrix);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glDepthMask, GL_FALSE);
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    tr.shader_ui.state.viewProjection = ui_matrix;
    tr.shader_ui.state.model = model_matrix;
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertex_t) * count, vertices, GL_DYNAMIC_DRAW);
    R_StatsDraw(GL_LINE_STRIP, count, 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_LINE_STRIP, 0, count);
    R_Call(glDepthMask, GL_TRUE);
}

void R_DrawMinimapCameraRect(rect_t const *screen) {
    size2_t window = R_GetWindowSize();
    /* The camera image, not the wider rect RDF_FILL_SCISSOR draws: the outline keeps retail's framing. */
    rect_t const image = tr.view_image;
    float left = image.x * window.width;
    float right = (image.x + image.w) * window.width;
    float top = (1.0f - (image.y + image.h)) * window.height;
    float bottom = (1.0f - image.y) * window.height;
    vec2_t ends[8];
    rect_t box;
    color32_t color = MAKE(color32_t, 255, 255, 255, 220);

    if (!screen ||
        (tr.viewDef.rdflags & (RDF_NOWORLDMODEL | RDF_NOFRUSTUMCULL)) ||
        window.width == 0 ||
        window.height == 0) {
        return;
    }

    line3_t const rays[4] = {
        R_LineForScreenPoint(&tr.viewDef, left, top),
        R_LineForScreenPoint(&tr.viewDef, right, top),
        R_LineForScreenPoint(&tr.viewDef, right, bottom),
        R_LineForScreenPoint(&tr.viewDef, left, bottom),
    };
    if (!R_MinimapCameraBounds(screen, rays, &box)) return;
    uint32_t const count = R_MinimapOutlineEdges(screen, &box, ends);
    for (uint32_t i = 0; i < count; i += 2) {
        vertex_t const seg[2] = {
            { .position = { ends[i].x, ends[i].y, 0 }, .color = color },
            { .position = { ends[i + 1].x, ends[i + 1].y, 0 }, .color = color },
        };
        R_DrawUILineStrip(seg, 2);
    }
}

bool R_WorldToMinimap(vec2_t const *world, vec2_t *outScreen) {
    vec3_t point;

    if (!tr.hasMinimap || !world || !outScreen) {
        return false;
    }
    point = (vec3_t){ world->x, world->y, 0.0f };
    return R_MinimapPointForWorld(&point, &tr.minimapRect, outScreen);
}

/* Inverse of R_MinimapPointForWorld: map a window-pixel click over the minimap
 * to a world position for camera focus or point-order input. */
bool R_TraceMinimap(float x, float y, vec2_t *outWorld) {
    size2_t window;
    rect_t scene;
    float ux, uy, nx, ny;

    if (!tr.hasMinimap || !outWorld) {
        return false;
    }
    window = R_GetWindowSize();
    if (window.width == 0 || window.height == 0) {
        return false;
    }
    scene = R_UISceneRect();
    /* window-pixel -> UI coords (same ortho R_DrawImageBatch draws the UI with) */
    ux = scene.x + (x / (float)window.width)  * scene.w;
    uy = scene.y + (y / (float)window.height) * scene.h;

    rect_t const r = tr.minimapRect;
    if (ux < r.x || ux > r.x + r.w || uy < r.y || uy > r.y + r.h) {
        return false;
    }
    rect_t const area = R_MinimapWorld(); /* the playable area, as R_MinimapPointForWorld */
    if (area.w <= 0.0f || area.h <= 0.0f) {
        return false;
    }
    nx = (ux - r.x) / r.w;
    ny = 1.0f - (uy - r.y) / r.h; /* y is flipped in R_MinimapPointForWorld */
    outWorld->x = area.x + nx * area.w;
    outWorld->y = area.y + ny * area.h;
    return true;
}

void R_DrawMinimapScene(rect_t const *screen, cstring_t map, texture_t const *terrain) {
    if (!screen) {
        return;
    }

    if (!map) { tr.minimapRect = *screen; tr.hasMinimap = true; }

    /* Each game owns its minimap content and authoritative texture source. */
    R_DrawMinimap(screen, map, terrain);
}

void R_DrawPic(texture_t const *texture, float x, float y) {
    rect_t screen = { x, y, texture->width / 2000.0, texture->height / 2000.0};
    R_DrawImage(texture, &screen, NULL, COLOR32_WHITE);
}

void R_DrawWireRect(rect_t const *rect, color32_t color) {
    static vertex_t simp[5];
    R_AddStrip(simp, rect, color);

    mat4_t ui_matrix;
    size2_t const window = R_GetWindowSize();
    Matrix4_ortho(&ui_matrix, 0.0f, window.width, window.height, 0.0f, 0.0f, 100.0f);

    tr.shader_ui.state.viewProjection = ui_matrix;
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(simp), simp, GL_DYNAMIC_DRAW);
    
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_LINE_STRIP, sizeof(simp) / sizeof(*simp), 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_LINE_STRIP, 0, sizeof(simp) / sizeof(*simp));
}

/* Pixel-space selection paint circle. Its line uses the same UI shader/scissor
 * as the existing marquee; no new textures or game-specific renderer state. */
void R_DrawSelectionCircle(vec2_t center, float radius, color32_t color) {
    enum { SEGMENTS = 64 };
    vertex_t vertices[SEGMENTS + 1] = {0};
    mat4_t projection;
    size2_t const window = R_GetWindowSize();
    if (!(radius > 0.0f)) return;
    FOR_LOOP(i, SEGMENTS + 1) {
        float theta = (float)i * (2.0f * (float)M_PI / SEGMENTS);
        vertices[i].position = (vec3_t){ center.x + sinf(theta) * radius,
                                         center.y - cosf(theta) * radius, 0 };
        vertices[i].color = color;
    }
    Matrix4_ortho(&projection, 0.0f, window.width, window.height, 0.0f, 0.0f, 100.0f);
    tr.shader_ui.state.viewProjection = projection;
    R_SetupScissor(&(rect_t){0, 0, 1, 1});
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_DYNAMIC_DRAW);
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_LINE_STRIP, SEGMENTS + 1, 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_LINE_STRIP, 0, SEGMENTS + 1);
    R_SetupScissor(&(rect_t){0, 0, 1, 1});
}

/* Ten pie wedges for the controller command menu. Separator rays lie
 * midway between icon slots, preserving 12 and 6 o'clock as slot centres. */
void R_DrawRadialSpokes(vec2_t center, float radius, color32_t color) {
    enum { SPOKES = 10 };
    vertex_t vertices[SPOKES * 2] = {0};
    mat4_t projection;
    size2_t const window = R_GetWindowSize();
    if (!(radius > 0.0f)) return;
    FOR_LOOP(i, SPOKES) {
        float a = ((float)i + 0.5f) * 2.0f * (float)M_PI / SPOKES;
        float dx = sinf(a), dy = -cosf(a);
        vertices[2*i].position = (vec3_t){ center.x + dx * radius * 0.17f,
                                          center.y + dy * radius * 0.17f, 0 };
        vertices[2*i+1].position = (vec3_t){ center.x + dx * radius,
                                            center.y + dy * radius, 0 };
        vertices[2*i].color = vertices[2*i+1].color = color;
    }
    Matrix4_ortho(&projection, 0.0f, window.width, window.height, 0.0f, 0.0f, 100.0f);
    tr.shader_ui.state.viewProjection = projection;
    R_SetupScissor(&(rect_t){0,0,1,1});
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_DYNAMIC_DRAW);
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_LINES, SPOKES * 2, 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_LINES, 0, SPOKES * 2);
}

/* Filled ten-sector highlight. Sector 0 is centered at twelve o'clock and
 * sector 5 at six o'clock, matching the controller's stick quantization. */
void R_DrawRadialSector(vec2_t center, float radius, int sector, color32_t color) {
    enum { ARC_STEPS = 12 };
    vertex_t vertices[ARC_STEPS + 2] = {0};
    mat4_t projection;
    size2_t const window = R_GetWindowSize();
    if (!(radius > 0.0f) || sector < 0 || sector >= 10) return;
    vertices[0].position = (vec3_t){ center.x, center.y, 0 };
    vertices[0].color = color;
    float const half_width = (float)M_PI / 10.0f;
    float const middle = (float)sector * 2.0f * (float)M_PI / 10.0f;
    FOR_LOOP(i, ARC_STEPS + 1) {
        float const angle = middle - half_width + (2.0f * half_width * i / ARC_STEPS);
        vertices[i + 1].position = (vec3_t){ center.x + sinf(angle) * radius,
                                             center.y - cosf(angle) * radius, 0 };
        vertices[i + 1].color = color;
    }
    Matrix4_ortho(&projection, 0.0f, window.width, window.height, 0.0f, 0.0f, 100.0f);
    tr.shader_ui.state.viewProjection = projection;
    R_SetupScissor(&(rect_t){0, 0, 1, 1});
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_DYNAMIC_DRAW);
    R_BindTexture(tr.texture[TEX_WHITE], 0);
    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_TRIANGLE_FAN, ARC_STEPS + 2, 1);
    R_ApplyShader(&tr.shader_ui);
    R_Call(glDrawArrays, GL_TRIANGLE_FAN, 0, ARC_STEPS + 2);
}

void R_DrawSelectionRect(rect_t const *rect, color32_t color) {
    /* Selection is a world overlay even though the marquee is drawn in window coordinates. */
    R_SetupScissor(&tr.viewDef.scissor);
    R_DrawWireRect(rect, color);
    R_SetupScissor(&(rect_t){0, 0, 1, 1});
}

void R_DrawBoundingBox(box3_t const *box, mat4_t const *modelMatrix, mat4_t const *vpMatrix, color32_t color) {
    static const int edges[12][2] = {
        {0,1},{1,2},{2,3},{3,0},
        {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7},
    };
    vec3_t corners[8] = {
        { box->min.x, box->min.y, box->min.z },
        { box->max.x, box->min.y, box->min.z },
        { box->max.x, box->max.y, box->min.z },
        { box->min.x, box->max.y, box->min.z },
        { box->min.x, box->min.y, box->max.z },
        { box->max.x, box->min.y, box->max.z },
        { box->max.x, box->max.y, box->max.z },
        { box->min.x, box->max.y, box->max.z },
    };
    vertex_t simp[24] = { 0 };
    for (int i = 0; i < 12; i++) {
        simp[i * 2 + 0].position = corners[edges[i][0]];
        simp[i * 2 + 0].color = color;
        simp[i * 2 + 1].position = corners[edges[i][1]];
        simp[i * 2 + 1].color = color;
    }

    tr.shader_default.state.viewProjection = *vpMatrix;
    tr.shader_default.state.model = *modelMatrix;
    R_Call(glBindVertexArray, tr.buffer[RBUF_TEMP1]->vao);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, tr.buffer[RBUF_TEMP1]->vbo);
    R_Call(glBufferData, GL_ARRAY_BUFFER, sizeof(simp), simp, GL_DYNAMIC_DRAW);

    R_BindTexture(tr.texture[TEX_WHITE], 0);

    R_Call(glDisable, GL_CULL_FACE);
    R_Call(glDisable, GL_DEPTH_TEST);
    R_Call(glEnable, GL_BLEND);
    R_Call(glBlendFunc, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    R_StatsDraw(GL_LINES, 24, 1);
    R_ApplyShader(&tr.shader_default);
    R_Call(glDrawArrays, GL_LINES, 0, 24);
    R_Call(glEnable, GL_DEPTH_TEST);
}
