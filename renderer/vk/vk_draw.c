/* vk_draw.c - the state a draw is issued with, and draws. */
#ifdef BZ_VULKAN
#include "vk_local.h"

#define SET_SLOTS 4096     // texture sets kept; a power of two
#define SET_PROBES 8       // slots a set may lie in
#define SETS_PER_POOL 256

/* What the command buffer being recorded was last told, so nothing is said twice. */
static struct {
    bool known;
    VkPipeline pipeline;
    VkDescriptorSet sets[3];
    uint32_t at[2];
    VkViewport viewport;
    VkRect2D clip;
    int cull, depth_test, depth_write, compare, bias, topology;
    float factor, units;
    VkBuffer vertex[VKR_ATTRIBS], index;
    VkDeviceSize vertex_at[VKR_ATTRIBS], index_at;
    GLenum index_type;
} said;

/* The texture sets, kept from frame to frame: most draws use the pictures they used in the last one. `serial` is the
 * submission that last drew with a set; once that is through, the set may be written again for other pictures. */
static struct { uint64_t hash, serial; VkDescriptorSet set; } sets[SET_SLOTS];
static VkDescriptorPool set_pools[SET_SLOTS / SETS_PER_POOL];
static uint32_t num_sets;

void VKR_ForgetDrawState(void) {
    memset(&said, 0, sizeof(said));
    said.cull = said.depth_test = said.depth_write = said.compare = said.bias = said.topology = -1;
}
/* A picture went: its view's handle may come back as another's. */

void vkgl_BlendFunc(GLenum src, GLenum dst) { vkr.state.src = src, vkr.state.dst = dst; }
void vkgl_BlendEquation(GLenum mode) { vkr.state.equation = mode; }
void vkgl_DepthFunc(GLenum func) { vkr.state.depth_func = func; }
void vkgl_DepthMask(GLboolean on) { vkr.state.depth_write = on; }
void vkgl_CullFace(GLenum face) { vkr.state.cull_face = face; }
void vkgl_PolygonOffset(GLfloat factor, GLfloat units) { vkr.state.offset_factor = factor, vkr.state.offset_units = units; }
void vkgl_ColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    vkr.state.color_mask = (uint8_t)((r ? 1 : 0) | (g ? 2 : 0) | (b ? 4 : 0) | (a ? 8 : 0));
}
void vkgl_Viewport(GLint x, GLint y, GLsizei w, GLsizei h) { memcpy(vkr.state.viewport, (int[]){ x, y, w, h }, sizeof(vkr.state.viewport)); }
void vkgl_Scissor(GLint x, GLint y, GLsizei w, GLsizei h) { memcpy(vkr.state.clip, (int[]){ x, y, w, h }, sizeof(vkr.state.clip)); }

static bool *Switch(GLenum cap) {
    switch (cap) {
        case GL_BLEND: return &vkr.state.blend;
        case GL_DEPTH_TEST: return &vkr.state.depth_test;
        case GL_CULL_FACE: return &vkr.state.cull;
        case GL_SCISSOR_TEST: return &vkr.state.scissor;
        case GL_POLYGON_OFFSET_FILL: return &vkr.state.offset_fill;
        case GL_SAMPLE_ALPHA_TO_COVERAGE: return &vkr.state.coverage;
        default: return NULL;
    }
}
void vkgl_Enable(GLenum cap) { bool *on = Switch(cap); if (on) *on = true; }
void vkgl_Disable(GLenum cap) { bool *on = Switch(cap); if (on) *on = false; }
GLboolean vkgl_IsEnabled(GLenum cap) { bool const *on = Switch(cap); return on && *on; }
GLenum vkgl_GetError(void) { return GL_NO_ERROR; }

void vkgl_GetFloatv(GLenum name, GLfloat *value) {
    if (name == GL_MAX_TEXTURE_MAX_ANISOTROPY) *value = vkr.props.limits.maxSamplerAnisotropy;
}
void vkgl_GetIntegerv(GLenum name, GLint *value) {
    switch (name) {
        case GL_FRAMEBUFFER_BINDING: *value = (GLint)vkr.draw_target; break;
        case GL_VIEWPORT: memcpy(value, vkr.state.viewport, sizeof(vkr.state.viewport)); break;
        case GL_MAX_TEXTURE_SIZE: *value = (GLint)MIN(vkr.props.limits.maxImageDimension2D, 1u << (VKR_MIPS - 1)); break;
        case GL_NUM_EXTENSIONS: *value = 1 + vkr.bc; break;
        default: *value = 0; break;
    }
}
GLubyte const *vkgl_GetString(GLenum name) {
    static char version[64];
    uint32_t const v = vkr.props.driverVersion, api = vkr.props.apiVersion;
    if (name == GL_RENDERER) return (GLubyte const *)vkr.props.deviceName;
    if (name == GL_VENDOR) snprintf(version, sizeof(version), "Vulkan vendor 0x%04x", vkr.props.vendorID);
    else snprintf(version, sizeof(version), "Vulkan %u.%u.%u driver 0x%x", VK_API_VERSION_MAJOR(api), VK_API_VERSION_MINOR(api), VK_API_VERSION_PATCH(api), v);
    return (GLubyte const *)version;
}
GLubyte const *vkgl_GetStringi(GLenum name, GLuint index) {
    (void)name;
    if (!index) return (GLubyte const *)"GL_EXT_texture_filter_anisotropic";
    return index == 1 && vkr.bc ? (GLubyte const *)"GL_EXT_texture_compression_s3tc" : NULL;
}

static VkDescriptorSet NewSet(void) {
    uint32_t const pool = num_sets / SETS_PER_POOL;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!set_pools[pool])
        VKR_Check(vkCreateDescriptorPool(vkr.device, &(VkDescriptorPoolCreateInfo){ .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                  .maxSets = SETS_PER_POOL, .poolSizeCount = 1, .pPoolSizes = &(VkDescriptorPoolSize){
                      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SETS_PER_POOL * VKR_UNITS } }, NULL, set_pools + pool), "vkCreateDescriptorPool");
    VKR_Check(vkAllocateDescriptorSets(vkr.device, &(VkDescriptorSetAllocateInfo){
              .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = set_pools[pool],
              .descriptorSetCount = 1, .pSetLayouts = vkr.set_layouts + 2 }, &set), "a texture set");
    num_sets++;
    return set;
}

void VKR_ShutdownTextureSets(void) {
    FOR_LOOP(i, sizeof(set_pools) / sizeof(*set_pools))
        if (set_pools[i]) vkDestroyDescriptorPool(vkr.device, set_pools[i], NULL);
    memset(set_pools, 0, sizeof(set_pools));
    memset(sets, 0, sizeof(sets));
    num_sets = 0;
}

/* The slot of the pictures `hash` names: the one that holds them (`*found`), else a free one or the one idle longest. */
static uint32_t SetSlot(uint64_t hash, bool *found) {
    uint32_t const home = (uint32_t)(hash ^ hash >> 32);
    uint32_t best = SET_SLOTS;
    *found = false;
    FOR_LOOP(probe, SET_SLOTS) {
        uint32_t const at = (home + probe) & (SET_SLOTS - 1);
        if (probe >= SET_PROBES && best < SET_SLOTS) break;
        if (!sets[at].set) return best < SET_SLOTS ? best : at;
        if (probe < SET_PROBES && sets[at].hash == hash) { *found = true; return at; }
        if (sets[at].serial <= vkr.done && (best == SET_SLOTS || sets[at].serial < sets[best].serial)) best = at;
    }
    if (best < SET_SLOTS) return best;
    VKR_Check(VK_ERROR_OUT_OF_POOL_MEMORY, "a texture set"); /* two frames drew with SET_SLOTS sets: ends the game */
    return 0;
}

/* What a unit without a texture gives: opaque black, as in OpenGL. */
static GLuint NoTexture(void) {
    if (!vkr.white) {
        GLuint const was = vkr.bound[vkr.unit];
        vkgl_GenTextures(1, &vkr.white);
        vkr.bound[vkr.unit] = vkr.white;
        vkgl_TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, (uint8_t[]){ 0, 0, 0, 255 });
        vkgl_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        vkr.bound[vkr.unit] = was;
    }
    return vkr.white;
}

/* The descriptor set of the program's textures. Runs before the pass begins: a texture may have to be made first. */
static VkDescriptorSet TextureSet(vkProgram_t const *program) {
    struct { VkSampler sampler; uint64_t made; } key[VKR_UNITS];
    VkImageView views[VKR_UNITS];
    uint32_t const count = program->stage[0]->samplers;
    bool found;
    if (!count) return VK_NULL_HANDLE;
    vkTarget_t const *target = vkr.draw_target ? vkr.targets + vkr.draw_target : NULL;
    FOR_LOOP(i, count) {
        GLuint name = vkr.bound[program->units[i] & (VKR_UNITS - 1)];
        if (target && name && (name == target->color || name == target->depth_texture)) name = 0; /* it is being drawn into */
        vkImage_t *image = name ? VKR_TextureImage(name) : NULL;
        if (!image) image = VKR_TextureImage(name = NoTexture());
        image->used = vkr.serial;
        key[i].sampler = VKR_TextureSampler(vkr.textures + name), key[i].made = image->made;
        views[i] = image->view;
    }
    uint64_t const hash = VKR_Hash(key, count * sizeof(*key), VKR_HASH_SEED);
    uint32_t const slot = SetSlot(hash, &found);
    sets[slot].serial = vkr.serial;
    if (found) return sets[slot].set;
    if (!sets[slot].set) sets[slot].set = NewSet();
    sets[slot].hash = hash;
    VkDescriptorImageInfo info[VKR_UNITS];
    VkWriteDescriptorSet writes[VKR_UNITS];
    FOR_LOOP(i, count) {
        info[i] = (VkDescriptorImageInfo){ key[i].sampler, views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[slot].set, .dstBinding = i,
            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = info + i };
    }
    vkUpdateDescriptorSets(vkr.device, count, writes, 0, NULL);
    return sets[slot].set;
}

static void BindBlocks(VkCommandBuffer cmd, vkProgram_t *program, VkDescriptorSet textures) {
    VkPipelineBindPoint const point = VK_PIPELINE_BIND_POINT_GRAPHICS;
    uint32_t const align = (uint32_t)MAX(vkr.props.limits.minUniformBufferOffsetAlignment, 16);
    FOR_LOOP(i, 2) {
        uint32_t const bytes = i ? program->stage[0]->large : program->stage[0]->small;
        if (!bytes) continue;
        if (program->dirty[i] || program->copied != vkr.serial) {
            vkSpan_t const span = VKR_Transient(MAX(program->filled[i], 16), align);
            memcpy(span.map, program->data[i], program->filled[i]);
            program->set[i] = VKR_TransientSet(&span), program->at[i] = (uint32_t)span.offset;
            program->dirty[i] = false;
        }
        if (said.sets[i] == program->set[i] && said.at[i] == program->at[i]) continue;
        vkCmdBindDescriptorSets(cmd, point, vkr.layout, i, 1, program->set + i, 1, program->at + i);
        said.sets[i] = program->set[i], said.at[i] = program->at[i];
    }
    program->copied = vkr.serial;
    if (textures && said.sets[2] != textures) {
        vkCmdBindDescriptorSets(cmd, point, vkr.layout, 2, 1, &textures, 0, NULL);
        said.sets[2] = textures;
    }
}

static VkCompareOp Compare(GLenum func) {
    switch (func) {
        case GL_NEVER: return VK_COMPARE_OP_NEVER;
        case GL_LESS: return VK_COMPARE_OP_LESS;
        case GL_EQUAL: return VK_COMPARE_OP_EQUAL;
        case GL_LEQUAL: return VK_COMPARE_OP_LESS_OR_EQUAL;
        case GL_GREATER: return VK_COMPARE_OP_GREATER;
        case GL_NOTEQUAL: return VK_COMPARE_OP_NOT_EQUAL;
        case GL_GEQUAL: return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default: return VK_COMPARE_OP_ALWAYS;
    }
}
static VkPrimitiveTopology Topology(GLenum mode) {
    switch (mode) {
        case GL_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case GL_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case GL_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case GL_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

/* False when the clip rectangle leaves nothing to draw. */
static bool SayState(VkCommandBuffer cmd, GLenum mode, uint32_t w, uint32_t h) {
    vkState_t const *s = &vkr.state;
    int x0 = 0, y0 = 0, x1 = (int)w, y1 = (int)h;
    if (s->scissor) {
        x0 = MAX(0, s->clip[0]), y0 = MAX(0, s->clip[1]);
        x1 = MIN(x1, s->clip[0] + s->clip[2]), y1 = MIN(y1, s->clip[1] + s->clip[3]);
    }
    if (x1 <= x0 || y1 <= y0 || s->viewport[2] <= 0 || s->viewport[3] <= 0) return false;
    VkViewport const viewport = { (float)s->viewport[0], (float)s->viewport[1], (float)s->viewport[2], (float)s->viewport[3], 0, 1 };
    VkRect2D const clip = { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
    int const cull = !s->cull ? VK_CULL_MODE_NONE : s->cull_face == GL_FRONT ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT;
    int const test = s->depth_test, write = s->depth_test && s->depth_write, compare = Compare(s->depth_func), topology = Topology(mode);
    bool const all = !said.known;
    if (all || memcmp(&said.viewport, &viewport, sizeof(viewport))) vkCmdSetViewport(cmd, 0, 1, &viewport), said.viewport = viewport;
    if (all || memcmp(&said.clip, &clip, sizeof(clip))) vkCmdSetScissor(cmd, 0, 1, &clip), said.clip = clip;
    if (said.cull != cull) vkCmdSetCullMode(cmd, (VkCullModeFlags)cull), said.cull = cull;
    if (said.depth_test != test) vkCmdSetDepthTestEnable(cmd, (VkBool32)test), said.depth_test = test;
    if (said.depth_write != write) vkCmdSetDepthWriteEnable(cmd, (VkBool32)write), said.depth_write = write;
    if (said.compare != compare) vkCmdSetDepthCompareOp(cmd, (VkCompareOp)compare), said.compare = compare;
    if (said.topology != topology) vkCmdSetPrimitiveTopology(cmd, (VkPrimitiveTopology)topology), said.topology = topology;
    if (said.bias != s->offset_fill) vkCmdSetDepthBiasEnable(cmd, s->offset_fill), said.bias = s->offset_fill;
    if (all || (s->offset_fill && (said.factor != s->offset_factor || said.units != s->offset_units))) {
        vkCmdSetDepthBias(cmd, s->offset_units, 0, s->offset_factor);
        said.factor = s->offset_factor, said.units = s->offset_units;
    }
    said.known = true;
    return true;
}

static void BindVertices(VkCommandBuffer cmd, vkLayout_t const *layout, bool constants) {
    FOR_LOOP(i, layout->bindings) {
        GLuint const name = layout->binding[i].buffer;
        vkBuffer_t *buffer = name < vkr.num_buffers ? vkr.buffers + name : NULL;
        bool const has = buffer && buffer->span.buffer;
        VkBuffer const from = has ? buffer->span.buffer : vkr.constants.buffer;
        VkDeviceSize const at = has ? buffer->span.offset + layout->binding[i].base : vkr.constants.offset;
        if (has) buffer->used = vkr.serial;
        if (said.vertex[i] == from && said.vertex_at[i] == at) continue;
        vkCmdBindVertexBuffers(cmd, i, 1, &from, &at);
        said.vertex[i] = from, said.vertex_at[i] = at;
    }
    if (constants && !said.vertex[VKR_CONSTANT_BINDING]) {
        vkCmdBindVertexBuffers(cmd, VKR_CONSTANT_BINDING, 1, &vkr.constants.buffer, &vkr.constants.offset);
        said.vertex[VKR_CONSTANT_BINDING] = vkr.constants.buffer;
    }
}

/* BZ_VK_NODRAW=1 records every draw with no instances: what is left of a frame's time is the processor's. */
static uint32_t Instances(GLsizei instances) {
    static int off = -1;
    if (off < 0) {
        char const *const wanted = SDL_getenv("BZ_VK_NODRAW");
        off = wanted && atoi(wanted);
    }
    return off ? 0 : (uint32_t)instances;
}

/* Everything a draw needs; null when it would draw nothing. */
static VkCommandBuffer Prepare(GLenum mode) {
    vkImage_t *color, *depth;
    vkProgram_t *program = vkr.program ? vkr.programs + vkr.program : NULL;
    vkArray_t *array = vkr.array && vkr.array < vkr.num_arrays ? vkr.arrays + vkr.array : NULL;
    if (!program || !program->linked || !array) return VK_NULL_HANDLE;
    VkCommandBuffer const cmd = vkr.frame->main;
    VkDescriptorSet const textures = TextureSet(program);
    VKR_TargetImages(vkr.draw_target, &color, &depth);
    if (!color && !depth) return VK_NULL_HANDLE;
    VKR_BeginPass();
    vkImage_t const *size = color ? color : depth;
    if (!SayState(cmd, mode, size->w, depth ? MIN(size->h, depth->h) : size->h)) return VK_NULL_HANDLE;
    vkLayout_t const *layout = VKR_ArrayLayout(array);
    VkPipeline const pipeline = VKR_Pipeline(program, layout->form, mode, color ? color->format : VK_FORMAT_UNDEFINED,
                                             depth ? depth->format : VK_FORMAT_UNDEFINED);
    if (said.pipeline != pipeline) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        said.pipeline = pipeline;
    }
    BindBlocks(cmd, program, textures);
    BindVertices(cmd, layout, program->stage[0]->attribs & ~VKR_Form(layout->form)->mask);
    return cmd;
}

void vkgl_DrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances) {
    VkCommandBuffer const cmd = count > 0 && instances > 0 ? Prepare(mode) : VK_NULL_HANDLE;
    if (cmd) vkCmdDraw(cmd, (uint32_t)count, Instances(instances), (uint32_t)first, 0);
}
void vkgl_DrawArrays(GLenum mode, GLint first, GLsizei count) { vkgl_DrawArraysInstanced(mode, first, count, 1); }

void vkgl_MultiDrawArrays(GLenum mode, GLint const *first, GLsizei const *count, GLsizei draws) {
    VkCommandBuffer const cmd = draws > 0 ? Prepare(mode) : VK_NULL_HANDLE;
    if (cmd) FOR_LOOP(i, draws) if (count[i] > 0) vkCmdDraw(cmd, (uint32_t)count[i], Instances(1), (uint32_t)first[i], 0);
}

void vkgl_DrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, void const *offset, GLsizei instances) {
    VkCommandBuffer const cmd = count > 0 && instances > 0 ? Prepare(mode) : VK_NULL_HANDLE;
    if (!cmd) return;
    GLuint const name = vkr.arrays[vkr.array].elements;
    vkBuffer_t *buffer = name && name < vkr.num_buffers ? vkr.buffers + name : NULL;
    uint32_t const bytes = type == GL_UNSIGNED_SHORT ? 2 : 4;
    if (!buffer || !buffer->span.buffer) return;
    buffer->used = vkr.serial;
    if (said.index != buffer->span.buffer || said.index_at != buffer->span.offset || said.index_type != type) {
        vkCmdBindIndexBuffer(cmd, buffer->span.buffer, buffer->span.offset, bytes == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
        said.index = buffer->span.buffer, said.index_at = buffer->span.offset, said.index_type = type;
    }
    vkCmdDrawIndexed(cmd, (uint32_t)count, Instances(instances), (uint32_t)((uintptr_t)offset / bytes), 0, 0);
}
void vkgl_DrawElements(GLenum mode, GLsizei count, GLenum type, void const *offset) {
    vkgl_DrawElementsInstanced(mode, count, type, offset, 1);
}
#endif
