#include "r_local.h"

struct vshort {
    float x, y, z;
    float u, v;
    color32_t color;
};

#define WRITE_VERTICES(buffer, data) \
    for (int i = 0; i < sizeof(data) / sizeof(*data); i++) { \
        buffer[i].position.x = data[i].x; \
        buffer[i].position.y = data[i].y; \
        buffer[i].position.z = data[i].z; \
        buffer[i].texcoord.x = data[i].u; \
        buffer[i].texcoord.y = data[i].v; \
        buffer[i].color = data[i].color; \
    } \
    return buffer + sizeof(data) / sizeof(*data);

vertex_t *R_AddQuad(vertex_t *buffer, rect_t const *screen, rect_t const *uv, color32_t color, float z) {
    struct vshort const data[] = {
        { screen->x, screen->y, z, uv->x, uv->y, color },
        { screen->x+screen->w, screen->y, z, uv->x+uv->w, uv->y, color },
        { screen->x+screen->w, screen->y+screen->h, z, uv->x+uv->w, uv->y+uv->h, color },
        { screen->x, screen->y, z, uv->x, uv->y, color },
        { screen->x+screen->w, screen->y+screen->h, z, uv->x+uv->w, uv->y+uv->h, color },
        { screen->x, screen->y+screen->h, z, uv->x, uv->y+uv->h, color },
    };
    WRITE_VERTICES(buffer, data);
}

vertex_t *R_AddStrip(vertex_t *buffer, rect_t const *screen, color32_t color) {
    struct vshort const data[] = {
        { screen->x, screen->y, 0, 0, 0, color },
        { screen->x+screen->w, screen->y, 0, 0, 0, color },
        { screen->x+screen->w, screen->y+screen->h, 0, 0, 0, color },
        { screen->x, screen->y+screen->h, 0, 0, 0, color },
        { screen->x, screen->y, 0, 0, 0, color },
    };
    WRITE_VERTICES(buffer, data);
}

vertex_t *R_AddWireBox(vertex_t *buffer, box3_t const *box, color32_t color) {
    struct vshort const data[] = {
        { box->min.x, box->min.y, box->min.z, 0, 0, color },
        { box->max.x, box->min.y, box->min.z, 0, 0, color },
        { box->max.x, box->min.y, box->max.z, 0, 0, color },
        { box->min.x, box->min.y, box->max.z, 0, 0, color },
        { box->min.x, box->min.y, box->min.z, 0, 0, color },
        { box->min.x, box->max.y, box->min.z, 0, 0, color },
        { box->max.x, box->max.y, box->min.z, 0, 0, color },
        { box->max.x, box->max.y, box->max.z, 0, 0, color },
        { box->min.x, box->max.y, box->max.z, 0, 0, color },
        { box->min.x, box->max.y, box->min.z, 0, 0, color },
        { box->min.x, box->min.y, box->min.z, 0, 0, color },
        { box->min.x, box->max.y, box->min.z, 0, 0, color },
        { box->max.x, box->min.y, box->min.z, 0, 0, color },
        { box->max.x, box->max.y, box->min.z, 0, 0, color },
        { box->max.x, box->min.y, box->max.z, 0, 0, color },
        { box->max.x, box->max.y, box->max.z, 0, 0, color },
        { box->min.x, box->min.y, box->max.z, 0, 0, color },
        { box->min.x, box->max.y, box->max.z, 0, 0, color },
    };
    WRITE_VERTICES(buffer, data);
}

buffer_t *R_MakeVertexArrayObject(vertex_t const *vertices, uint32_t size) {
    buffer_t *buf = ri.MemAlloc(sizeof(buffer_t));

    memset(buf, 0, sizeof(*buf));
    R_Call(glGenVertexArrays, 1, &buf->vao);
    R_Call(glBindVertexArray, buf->vao);
   
    R_Call(glGenBuffers, 1, &buf->vbo);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, buf->vbo);

    R_Call(glEnableVertexAttribArray, attrib_position);
    R_Call(glEnableVertexAttribArray, attrib_color);
    R_Call(glEnableVertexAttribArray, attrib_texcoord);
    R_Call(glEnableVertexAttribArray, attrib_skin1);
    R_Call(glEnableVertexAttribArray, attrib_boneWeight1);
    R_Call(glEnableVertexAttribArray, attrib_normal);

    R_Call(glVertexAttribPointer, attrib_color, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vertex), FOFS(vertex, color));
    R_Call(glVertexAttribPointer, attrib_position, 3, GL_FLOAT, GL_FALSE, sizeof(struct vertex), FOFS(vertex, position));
    R_Call(glVertexAttribPointer, attrib_texcoord, 2, GL_FLOAT, GL_FALSE, sizeof(struct vertex), FOFS(vertex, texcoord));
    R_Call(glVertexAttribPointer, attrib_skin1, 4, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(struct vertex), FOFS(vertex, skin[0]));
    R_Call(glVertexAttribPointer, attrib_boneWeight1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vertex), FOFS(vertex, boneWeight[0]));
    R_Call(glVertexAttribPointer, attrib_normal, 3, GL_FLOAT, GL_FALSE, sizeof(struct vertex), FOFS(vertex, normal));


    if (vertices) {
        R_Call(glBufferData, GL_ARRAY_BUFFER, size * sizeof(vertex_t), vertices, GL_STATIC_DRAW);
    }

    return buf;
}

/* Overwrite a vertex range in place. A caller re-baking a fixed-size slice of a large static buffer keeps its
 * single draw call and avoids recreating the VAO. */
void R_UpdateVertexArrayObject(buffer_t const *buffer, uint32_t first, vertex_t const *vertices, uint32_t count) {
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, buffer->vbo);
    R_Call(glBufferSubData, GL_ARRAY_BUFFER, first * sizeof(vertex_t), count * sizeof(vertex_t), vertices);
}

/* Replace one range of a vertex buffer by a range of another length. The buffer is made again at its exact new size,
 * its head and tail copied across on the GPU (glCopyBufferSubData: GL 3.1, GLES 3.0, WebGL 2) and the new range
 * written between them; the old buffer is released and the new one returned. A whole-map batch whose slice changed
 * size keeps one draw call without keeping its vertices in memory or allocating the world's worst case. */
buffer_t *R_SpliceVertexArrayObject(buffer_t *buffer, vertexSplice_t const *splice) {
    uint32_t const first = splice->first, count = splice->count, tail = splice->total - first - splice->removed;
    buffer_t *fresh = R_MakeVertexArrayObject(NULL, 0);
    R_Call(glBufferData, GL_ARRAY_BUFFER, (first + count + tail) * sizeof(vertex_t), NULL, GL_STATIC_DRAW);
    R_Call(glBindBuffer, GL_COPY_READ_BUFFER, buffer->vbo);
    if (first) R_Call(glCopyBufferSubData, GL_COPY_READ_BUFFER, GL_ARRAY_BUFFER, 0, 0, first * sizeof(vertex_t));
    if (tail) R_Call(glCopyBufferSubData, GL_COPY_READ_BUFFER, GL_ARRAY_BUFFER, (first + splice->removed) * sizeof(vertex_t), (first + count) * sizeof(vertex_t), tail * sizeof(vertex_t));
    if (count) R_Call(glBufferSubData, GL_ARRAY_BUFFER, first * sizeof(vertex_t), count * sizeof(vertex_t), splice->vertices);
    R_ReleaseVertexArrayObject(buffer);
    return fresh;
}

buffer_t *R_MakeIndexedVertexArrayObject(vertex_t const *vertices, uint32_t num_vertices, uint32_t const *indices, uint32_t num_indices) {
    buffer_t *buf = R_MakeVertexArrayObject(vertices, num_vertices);

    R_Call(glBindVertexArray, buf->vao);
    R_Call(glGenBuffers, 1, &buf->ibo);
    R_Call(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, buf->ibo);
    R_Call(glBufferData, GL_ELEMENT_ARRAY_BUFFER, num_indices * sizeof(*indices), indices, GL_STATIC_DRAW);
    return buf;
}


/* Draw one subrange from a packed array buffer without manufacturing sequential indices. */
void R_DrawBufferRange(buffer_t const *buffer, drawRange_t const *draw) {
    if (!buffer || !draw || !draw->count) return;
    R_Call(glBindVertexArray, buffer->vao);
    R_StatsDraw(GL_TRIANGLES, draw->count, 1);
    R_Call(glDrawArrays, GL_TRIANGLES, draw->first, draw->count);
}

void R_DrawBufferRanges(buffer_t const *buffer, GLint const *firsts, GLsizei const *counts, GLsizei draw_count) {
    if (!buffer || !firsts || !counts || draw_count <= 0) return;
    if (draw_count == 1) {
        R_DrawBufferRange(buffer, &(drawRange_t){ .first = (uint32_t)firsts[0], .count = (uint32_t)counts[0] });
        return;
    }
    R_Call(glBindVertexArray, buffer->vao);
#if !defined(BZ_GL_ES3) && !defined(__EMSCRIPTEN__)
    uint32_t total = 0;
    for (GLsizei i = 0; i < draw_count; i++) total += (uint32_t)counts[i];
    R_StatsDraw(GL_TRIANGLES, total, 1);
    R_Call(glMultiDrawArrays, GL_TRIANGLES, firsts, counts, draw_count);
#else
    for (GLsizei i = 0; i < draw_count; i++) {
        R_StatsDraw(GL_TRIANGLES, (uint32_t)counts[i], 1);
        R_Call(glDrawArrays, GL_TRIANGLES, firsts[i], counts[i]);
    }
#endif
}

void R_ReleaseVertexArrayObject(buffer_t *buffer) {
    if (!buffer) {
        return;
    }
    if (buffer->ibo)
        R_Call(glDeleteBuffers, 1, &buffer->ibo);
    R_Call(glDeleteBuffers, 1, &buffer->vbo);
    R_Call(glDeleteVertexArrays, 1, &buffer->vao);
    buffer->ibo = 0;
    buffer->vbo = 0;
    buffer->vao = 0;
    ri.MemFree(buffer);
}
