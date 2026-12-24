#include "r_mdx.h"

/* A matrix group: its bones in the geoset's matrices, and where its vertices find them in the palette. A group of more
 * than MAX_SKIN_BONES takes one place, for the mean of all its bones; before #3144 the fifth and later were left out. */
typedef struct {
    uint32_t first, count;
    uint8_t skin[MAX_SKIN_BONES];
} mdxSkinGroup_t;

/* The groups of a geoset, at least one. The caller frees them. */
static mdxSkinGroup_t *mdx_read_groups(mdxGeoset_t const *geoset, uint32_t *count) {
    bool const any = geoset->num_matrixGroupSizes > 0 && geoset->matrixGroupSizes && geoset->matrices;
    *count = any ? (uint32_t)geoset->num_matrixGroupSizes : 1;
    mdxSkinGroup_t *groups = ri.MemAlloc(sizeof(*groups) * *count);
    uint32_t first = 0;
    memset(groups, 0, sizeof(*groups) * *count);
    if (any) FOR_LOOP(i, *count) {
        uint32_t const size = (uint32_t)MAX(0, geoset->matrixGroupSizes[i]), have = (uint32_t)MAX(0, geoset->num_matrices);
        groups[i].first = first;
        groups[i].count = first < have ? MIN(size, have - first) : 0;
        first += size;
    }
    return groups;
}

static mdxSkinGroup_t *mdx_vertex_group(mdxGeoset_t const *geoset, int vertex, mdxSkinGroup_t *groups, uint32_t count) {
    return groups + (geoset->vertexGroups ? MIN((uint8_t)geoset->vertexGroups[vertex], count - 1) : 0);
}

/* The place of a matrix in the palette, added to it if new; -1 when the palette is full. */
static int mdx_palette_place(mdxGeoset_t *geoset, mdxPaletteEntry_t entry) {
    FOR_LOOP(i, geoset->num_matrixPalette) {
        mdxPaletteEntry_t const *known = geoset->matrixPalette + i;
        if (known->first == entry.first && known->count == entry.count) return (int)i;
    }
    if (geoset->num_matrixPalette == MDX_MATRIX_PALETTE) return -1;
    geoset->matrixPalette[geoset->num_matrixPalette] = entry;
    return geoset->num_matrixPalette++;
}

/* Puts a group's bones into the palette. Returns false when it had no room for all of them. */
static bool mdx_use_group(mdxGeoset_t *geoset, mdxSkinGroup_t *group) {
    bool const mean = group->count > MAX_SKIN_BONES;
    bool fits = true;
    FOR_LOOP(i, mean ? 1 : group->count) {
        int const node = MAX(0, geoset->matrices[group->first + i]);
        int const place = mdx_palette_place(geoset, mean ? (mdxPaletteEntry_t){ (int)group->first, group->count }
                                                         : (mdxPaletteEntry_t){ node, 1 });
        group->skin[i] = (uint8_t)MAX(0, place);
        fits &= place >= 0;
    }
    return fits;
}

/* The node of a vertex's i-th bone in a mesh with weights by vertex; -1 when it weighs nothing. */
static int mdx_skin_node(mdxGeoset_t const *geoset, int vertex, uint32_t i) {
    uint16_t const *skin = geoset->skin + (size_t)vertex * MDX_SKIN_NUMBERS;
    if (!skin[MAX_SKIN_BONES + i]) return -1;
    return skin[i] < geoset->num_matrices ? MAX(0, geoset->matrices[skin[i]]) : 0;
}

/* Puts a vertex's weighted bones into the palette. Returns false when it had no room for all of them. */
static bool mdx_use_vertex(mdxGeoset_t *geoset, int vertex) {
    bool fits = true;
    FOR_LOOP(i, MAX_SKIN_BONES) {
        int const node = mdx_skin_node(geoset, vertex, i);
        if (node >= 0) fits &= mdx_palette_place(geoset, (mdxPaletteEntry_t){ node, 1 }) >= 0;
    }
    return fits;
}

static void *mdx_copy(void const *data, size_t size) {
    return data && size ? memcpy(ri.MemAlloc((long)size), data, size) : NULL;
}

/* A mesh that refers to more matrices than one draw holds (MDX_MATRIX_PALETTE) becomes several, one after the other: the
 * first keeps the triangles whose matrices fit, its copy takes the rest and is looked at next. Every copy keeps all the
 * vertices and groups, as the number of groups decides how normals are lit (u_manyGroups). Four stock models have such
 * a mesh, the largest of 213 matrices: Tranquility's and three campaign screens'. Before #3144 every matrix past the
 * limit was the first one's. */
void MDX_SplitGeosets(mdxModel_t *model) {
    FOR_EACH_LIST(mdxGeoset_t, geo, model->geosets) {
        uint32_t count;
        int kept = 0;
        if (geo->num_matrices <= MDX_MATRIX_PALETTE || !geo->triangles) continue; /* an entry stands for one or more */
        mdxSkinGroup_t *groups = mdx_read_groups(geo, &count);
        geo->matrixPalette = ri.MemAlloc(sizeof(*geo->matrixPalette) * MDX_MATRIX_PALETTE);
        geo->num_matrixPalette = 0;
        for (bool fits = true; kept + 2 < geo->num_triangles; kept += 3) {
            FOR_LOOP(i, 3) {
                int const vertex = (uint16_t)geo->triangles[kept + i];
                if (vertex >= geo->num_vertices) continue;
                fits &= geo->skin ? mdx_use_vertex(geo, vertex)
                                  : mdx_use_group(geo, mdx_vertex_group(geo, vertex, groups, count));
            }
            if (!fits) break;
        }
        SAFE_DELETE(geo->matrixPalette, ri.MemFree);
        geo->num_matrixPalette = 0;
        ri.MemFree(groups);
        if (kept + 2 >= geo->num_triangles) continue;
        SAFE_DELETE(geo->coarse, MDLX_ReleaseModelGeoset); /* it would need the bones of both parts */
        mdxGeoset_t *rest = mdx_copy(geo, sizeof(*geo));
        size_t const verts = (size_t)geo->num_vertices;
        rest->vertices = mdx_copy(geo->vertices, verts * sizeof(*geo->vertices));
        rest->normals = mdx_copy(geo->normals, (size_t)geo->num_normals * sizeof(*geo->normals));
        rest->texcoord = mdx_copy(geo->texcoord, (size_t)geo->num_texcoord * MAX(1, geo->num_texcoordChannels) * sizeof(*geo->texcoord));
        rest->skin = mdx_copy(geo->skin, verts * MDX_SKIN_NUMBERS * sizeof(*geo->skin));
        rest->tangents = mdx_copy(geo->tangents, (size_t)geo->num_tangents * sizeof(*geo->tangents));
        rest->vertexGroups = mdx_copy(geo->vertexGroups, (size_t)geo->num_vertexGroups);
        rest->matrices = mdx_copy(geo->matrices, (size_t)geo->num_matrices * sizeof(*geo->matrices));
        rest->matrixGroupSizes = mdx_copy(geo->matrixGroupSizes, (size_t)geo->num_matrixGroupSizes * sizeof(*geo->matrixGroupSizes));
        rest->bounds = mdx_copy(geo->bounds, (size_t)geo->num_bounds * sizeof(*geo->bounds));
        rest->primitiveTypes = rest->primitiveCounts = NULL;
        rest->num_primitiveTypes = rest->num_primitiveCounts = 0;
        rest->num_triangles = geo->num_triangles - kept;
        rest->triangles = mdx_copy(geo->triangles + kept, (size_t)rest->num_triangles * sizeof(*geo->triangles));
        geo->num_triangles = kept;
        geo->next = rest;
    }
}

/* All of a vertex but its bones. A few models have no normals; theirs point up. */
static void mdx_pack_vertex(mdxGeoset_t const *geoset, int vertex, vertex_t *out) {
    out->position = geoset->vertices[vertex];
    out->normal = vertex < geoset->num_normals ? geoset->normals[vertex] : (vec3_t){ 0, 0, 1 };
    out->texcoord = vertex < geoset->num_texcoord ? geoset->texcoord[vertex] : (vec2_t){ 0, 0 };
    out->color = COLOR32_WHITE;
}

/* The bones and weights of a mesh that has them by vertex; false when the palette had no room for all. A vertex no triangle of this part uses follows the first. */
static bool mdx_pack_skin(mdxGeoset_t *geoset, vertex_t *vertices) {
    bool fits = true;
    FOR_LOOP(i, geoset->num_triangles) {
        int const vertex = (uint16_t)geoset->triangles[i];
        if (vertex < geoset->num_vertices) fits &= mdx_use_vertex(geoset, vertex);
    }
    if (!geoset->num_matrixPalette) mdx_palette_place(geoset, (mdxPaletteEntry_t){ 0, 1 });
    FOR_LOOP(vertex, geoset->num_vertices) FOR_LOOP(i, MAX_SKIN_BONES) {
        int const node = mdx_skin_node(geoset, (int)vertex, i);
        int place = 0;
        if (node >= 0) FOR_LOOP(p, geoset->num_matrixPalette)
            if (geoset->matrixPalette[p].first == node) { place = (int)p; break; }
        vertices[vertex].skin[i] = (uint8_t)place;
        vertices[vertex].boneWeight[i] =
            (uint8_t)MIN(255, geoset->skin[(size_t)vertex * MDX_SKIN_NUMBERS + MAX_SKIN_BONES + i]);
    }
    return fits;
}

/* A coarse mesh takes its geoset's palette, which grows by the bones it alone has. One that finds no room is not drawn. */
static void mdx_pack_coarse(mdxGeoset_t *geoset, mdxGeoset_t *coarse, vertex_t *vertices) {
    coarse->matrixPalette = geoset->matrixPalette, coarse->num_matrixPalette = geoset->num_matrixPalette;
    FOR_LOOP(vertex, coarse->num_vertices) mdx_pack_vertex(coarse, (int)vertex, &vertices[vertex]);
    if (!mdx_pack_skin(coarse, vertices)) coarse->num_triangles = 0;
    geoset->num_matrixPalette = coarse->num_matrixPalette;
    coarse->matrixPalette = NULL, coarse->num_matrixPalette = 0;
}

/* Keep geoset-local palette indices while packing every stream into the shared vertex format. */
static void mdx_pack_vertices(mdxGeoset_t *geoset, vertex_t *vertices) {
    if (geoset->skin) {
        geoset->matrixPalette = ri.MemAlloc(sizeof(*geoset->matrixPalette) * MDX_MATRIX_PALETTE);
        geoset->num_matrixPalette = 0;
        FOR_LOOP(vertex, geoset->num_vertices) mdx_pack_vertex(geoset, (int)vertex, &vertices[vertex]);
        if (!mdx_pack_skin(geoset, vertices))
            fprintf(stderr, "MDX geoset uses more than %d matrices; the rest move with its first\n", MDX_MATRIX_PALETTE);
        return;
    }
    uint32_t count;
    mdxSkinGroup_t *groups = mdx_read_groups(geoset, &count);
    bool *used = ri.MemAlloc((long)count);
    bool fits = true;
    memset(used, 0, count);
    geoset->matrixPalette = ri.MemAlloc(sizeof(*geoset->matrixPalette) * MDX_MATRIX_PALETTE);
    geoset->num_matrixPalette = 0;
    /* Only what is drawn: the parts of a split mesh hold each other's vertices too. */
    FOR_LOOP(i, geoset->num_triangles) {
        int const vertex = (uint16_t)geoset->triangles[i];
        if (vertex < geoset->num_vertices) used[mdx_vertex_group(geoset, vertex, groups, count) - groups] = true;
    }
    FOR_LOOP(i, count) if (used[i]) fits &= mdx_use_group(geoset, groups + i);
    if (!fits) fprintf(stderr, "MDX geoset uses more than %d matrices; the rest move with its first\n", MDX_MATRIX_PALETTE);
    if (!geoset->num_matrixPalette) mdx_palette_place(geoset, (mdxPaletteEntry_t){ 0, 1 }); /* no bones: the first node's */

    FOR_LOOP(vertex, geoset->num_vertices) {
        mdxSkinGroup_t const *group = mdx_vertex_group(geoset, (int)vertex, groups, count);
        uint32_t const bones = group->count > MAX_SKIN_BONES ? 1 : MAX(1, group->count);
        mdx_pack_vertex(geoset, (int)vertex, &vertices[vertex]);
        /* The bones of a group weigh alike; the weights add up to 255. */
        FOR_LOOP(i, MAX_SKIN_BONES) {
            vertices[vertex].skin[i] = group->skin[i];
            vertices[vertex].boneWeight[i] = i < bones ? (uint8_t)(255 / bones + (i < 255 % bones)) : 0;
        }
    }
    ri.MemFree(used);
    ri.MemFree(groups);
}

/* Primary UVs stay in the shared packed vertex format; secondary channels occupy a compact separate stream. */
void MDX_PackModelGeometry(mdxModel_t *model, vertex_t *vertices, uint16_t *indices) {
    uint32_t base = 0, elems = 0;
    FOR_EACH_MESH(geo, model) {
        if (geo == geo_of) mdx_pack_vertices(geo, vertices + base);
        else mdx_pack_coarse(geo_of, geo, vertices + base);
        memcpy(indices + elems, geo->triangles, geo->num_triangles * sizeof(*indices));
        geo->indexofs = elems * sizeof(*indices);
        elems += geo->num_triangles; base += geo->num_vertices;
    }
}

/* Free any CPU buffers still owned by a packed geometry bundle. Safe on any thread. */
void MDX_FreeGeometryPack(mdxGeometryPack_t *pack) {
    if (!pack) return;
    if (pack->vertices) ri.MemFree(pack->vertices);
    if (pack->indices) ri.MemFree(pack->indices);
    if (pack->uvs) ri.MemFree(pack->uvs);
    if (pack->tangents) ri.MemFree(pack->tangents);
    memset(pack, 0, sizeof(*pack));
}

/* The tangents of all geosets, a byte a number: a stream of their own, as classic models have none. */
static void mdx_pack_tangents(mdxModel_t const *model, mdxGeometryPack_t *out) {
    bool any = false;
    uint32_t base = 0;
    FOR_EACH_MESH(geo, model) any |= geo->tangents && geo->num_tangents >= geo->num_vertices;
    if (!any) return;
    out->tangents = ri.MemAlloc((long)(out->verts * sizeof(*out->tangents)));
    memset(out->tangents, 0, out->verts * sizeof(*out->tangents)); /* a zero tangent: the normal map is not used */
    FOR_EACH_MESH(geo, model) {
        if (geo->tangents && geo->num_tangents >= geo->num_vertices) FOR_LOOP(i, geo->num_vertices) FOR_LOOP(k, 4) {
            float const v = (&geo->tangents[i].x)[k];
            out->tangents[base + i][k] = (int8_t)lroundf(MIN(MAX(v, -1.0f), 1.0f) * 127.0f);
        }
        base += geo->num_vertices;
    }
}

/* Pure-CPU geometry packing (vertices, indices, secondary UVs and geoset palettes). Zero GL calls. */
void MDX_PackBuffersCPU(mdxModel_t *model, mdxGeometryPack_t *out) {
    uint32_t verts = 0, elems = 0, uvcount = 0, uvbase = 0;
    memset(out, 0, sizeof(*out));
    if (!model || !model->geosets) return;
    FOR_EACH_MESH(geo, model) {
        verts += geo->num_vertices;
        elems += geo->num_triangles;
        uvcount += MAX(0, geo->num_texcoordChannels - 1) * geo->num_vertices;
    }
    out->verts = verts;
    out->elems = elems;
    out->uvcount = uvcount;
    out->vertices = ri.MemAlloc(verts * sizeof(*out->vertices));
    out->indices = ri.MemAlloc(elems * sizeof(*out->indices));
    MDX_PackModelGeometry(model, out->vertices, out->indices);
    mdx_pack_tangents(model, out);
    if (uvcount) {
        out->uvs = ri.MemAlloc(uvcount * sizeof(*out->uvs));
        FOR_EACH_MESH(geo, model) {
            uint32_t count = MAX(0, geo->num_texcoordChannels - 1) * geo->num_vertices;
            if (count) memcpy(out->uvs + uvbase, geo->texcoord + geo->num_texcoord, count * sizeof(*out->uvs));
            uvbase += count;
        }
    }
}

/* Upload CPU-packed geometry into model-owned GL buffers/VAOs on the main thread, then free CPU copies. */
void MDX_UploadBuffersGPU(mdxModel_t *model, mdxGeometryPack_t *pack) {
    static const struct { GLuint attr; GLint size; GLenum type; GLboolean norm; size_t ofs; } attrs[] = {
        { attrib_position, 3, GL_FLOAT, GL_FALSE, offsetof(vertex_t, position) },
        { attrib_texcoord, 2, GL_FLOAT, GL_FALSE, offsetof(vertex_t, texcoord) },
        { attrib_normal, 3, GL_FLOAT, GL_FALSE, offsetof(vertex_t, normal) },
        { attrib_color, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(vertex_t, color) },
        { attrib_skin1, 4, GL_UNSIGNED_BYTE, GL_FALSE, offsetof(vertex_t, skin) },
        { attrib_boneWeight1, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(vertex_t, boneWeight) },
    };
    uint32_t base = 0, uvbase = 0;
    if (!model || !model->geosets || !pack) return;
    R_Call(glGenBuffers, pack->uvcount ? BZ_MDX_UV_BUFFER + 1 : BZ_MDX_UV_BUFFER, model->buffers);
    R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_VERTEX_BUFFER]);
    R_Call(glBufferData, GL_ARRAY_BUFFER, pack->verts * sizeof(*pack->vertices), pack->vertices, GL_STATIC_DRAW);
    if (pack->uvcount && pack->uvs) {
        R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_UV_BUFFER]);
        R_Call(glBufferData, GL_ARRAY_BUFFER, pack->uvcount * sizeof(*pack->uvs), pack->uvs, GL_STATIC_DRAW);
    }
    if (pack->tangents) {
        R_Call(glGenBuffers, 1, &model->buffers[BZ_MDX_TANGENT_BUFFER]);
        R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_TANGENT_BUFFER]);
        R_Call(glBufferData, GL_ARRAY_BUFFER, pack->verts * sizeof(*pack->tangents), pack->tangents, GL_STATIC_DRAW);
    }
    FOR_EACH_MESH(geo, model) {
        ARRAY_COUNT(geo->vaos) = MAX(1, geo->num_texcoordChannels);
        geo->vaos = ri.MemAlloc(ARRAY_COUNT(geo->vaos) * sizeof(*geo->vaos));
        R_Call(glGenVertexArrays, ARRAY_COUNT(geo->vaos), geo->vaos);
        FOR_LOOP(channel, ARRAY_COUNT(geo->vaos)) {
            R_Call(glBindVertexArray, geo->vaos[channel]);
            R_Call(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, model->buffers[BZ_MDX_INDEX_BUFFER]);
            R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_VERTEX_BUFFER]);
            FOR_LOOP(i, sizeof(attrs) / sizeof(*attrs)) {
                R_Call(glEnableVertexAttribArray, attrs[i].attr);
                R_Call(glVertexAttribPointer, attrs[i].attr, attrs[i].size, attrs[i].type, attrs[i].norm, sizeof(vertex_t), (void *)(base * sizeof(vertex_t) + attrs[i].ofs));
            }
            if (pack->tangents) {
                R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_TANGENT_BUFFER]);
                R_Call(glEnableVertexAttribArray, attrib_tangent);
                R_Call(glVertexAttribPointer, attrib_tangent, 4, GL_BYTE, GL_TRUE, sizeof(*pack->tangents), (void *)((uintptr_t)base * sizeof(*pack->tangents)));
            }
            if (channel) {
                R_Call(glBindBuffer, GL_ARRAY_BUFFER, model->buffers[BZ_MDX_UV_BUFFER]);
                R_Call(glVertexAttribPointer, attrib_texcoord, 2, GL_FLOAT, GL_FALSE, sizeof(vec2_t), (void *)((uintptr_t)(uvbase + (channel - 1) * geo->num_vertices) * sizeof(vec2_t)));
            }
        }
        uvbase += MAX(0, geo->num_texcoordChannels - 1) * geo->num_vertices;
        base += geo->num_vertices;
    }
    /* Upload once after binding a VAO: core GL owns the element-buffer binding in the VAO. */
    R_Call(glBufferData, GL_ELEMENT_ARRAY_BUFFER, pack->elems * sizeof(*pack->indices), pack->indices, GL_STATIC_DRAW);
    MDX_FreeGeometryPack(pack);
}

/* Build compact model-owned GPU storage after all geoset blocks have been parsed. */
void MDX_BuildBuffers(mdxModel_t *model) {
    mdxGeometryPack_t pack;
    if (!model || !model->geosets) return;
    MDX_PackBuffersCPU(model, &pack);
    MDX_UploadBuffersGPU(model, &pack);
}
