/* vk_buffer.c - vertex, index and pixel buffers, and vertex arrays. What is drawn once goes straight into memory the GPU
 * reads; GL_STATIC_DRAW's is copied into the GPU's own, which it reads faster. A buffer the GPU may still be reading gets
 * fresh memory instead, so nothing ever waits. */
#ifdef BZ_VULKAN
#include "vk_local.h"

void vkgl_GenBuffers(GLsizei n, GLuint *names) {
    static uint32_t next = 1;
    if (!vkr.num_buffers) next = 1;
    FOR_LOOP(i, n) {
        if (next >= vkr.num_buffers && vkr.num_buffers) { /* look for freed names before growing */
            next = 1;
            while (next < vkr.num_buffers && vkr.buffers[next].live) next++;
        }
        while (next < vkr.num_buffers && vkr.buffers[next].live) next++;
        VKR_FIT(vkr.buffers, vkr.num_buffers, next);
        vkr.buffers[next] = (vkBuffer_t){ .live = true };
        names[i] = next++;
    }
}

void vkgl_DeleteBuffers(GLsizei n, GLuint const *names) {
    FOR_LOOP(i, n) {
        if (!names[i] || names[i] >= vkr.num_buffers || !vkr.buffers[names[i]].live) continue;
        VKR_FreeSpan(&vkr.buffers[names[i]].span);
        memset(vkr.buffers + names[i], 0, sizeof(*vkr.buffers));
        if (vkr.array_buffer == names[i]) vkr.array_buffer = 0;
        if (vkr.copy_buffer == names[i]) vkr.copy_buffer = 0;
        if (vkr.unpack_buffer == names[i]) vkr.unpack_buffer = 0;
    }
    VKR_ForgetDrawState(); /* a new buffer may take the name */
}

static GLuint *Slot(GLenum target) {
    switch (target) {
        case GL_ELEMENT_ARRAY_BUFFER: return vkr.array < vkr.num_arrays ? &vkr.arrays[vkr.array].elements : NULL;
        case GL_COPY_READ_BUFFER: return &vkr.copy_buffer;
        case GL_PIXEL_UNPACK_BUFFER: return &vkr.unpack_buffer;
        default: return &vkr.array_buffer;
    }
}
static vkBuffer_t *Bound(GLenum target) {
    GLuint const *slot = Slot(target);
    return slot && *slot && *slot < vkr.num_buffers ? vkr.buffers + *slot : NULL;
}

void vkgl_BindBuffer(GLenum target, GLuint name) {
    if (!vkr.num_arrays) VKR_FIT(vkr.arrays, vkr.num_arrays, 0);
    GLuint *slot = Slot(target);
    if (slot) *slot = name;
}

VkCommandBuffer VKR_Upload(void) {
    vkr.frame->upload_used = true;
    return vkr.frame->upload;
}

/* Whatever ran before, copies and earlier frames' drawing alike, is over for the copy that follows. */
static void OrderCopy(void) {
    vkCmdPipelineBarrier(VKR_Upload(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
        &(VkMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT }, 0, NULL, 0, NULL);
}

static void CopySpan(vkSpan_t const *from, uint32_t read, vkSpan_t const *to, uint32_t write, uint32_t size) {
    if (!size) return;
    OrderCopy();
    vkCmdCopyBuffer(VKR_Upload(), from->buffer, to->buffer, 1, &(VkBufferCopy){ from->offset + read, to->offset + write, size });
}

static bool Busy(vkBuffer_t const *buffer) { return buffer->used > vkr.done || buffer->written > vkr.done; }

static void Renew(vkBuffer_t *buffer, uint32_t size) {
    VKR_FreeSpan(&buffer->span);
    VKR_AllocSpan(size, buffer->fixed, &buffer->span);
    buffer->used = buffer->written = 0;
}

/* Data for memory the processor cannot write to goes by way of the ring. */
static void Stage(vkBuffer_t *buffer, uint32_t offset, uint32_t size, void const *data) {
    if (!size) return;
    vkSpan_t const from = VKR_Transient(size, 16);
    memcpy(from.map, data, size);
    CopySpan(&from, 0, &buffer->span, offset, size);
    buffer->written = vkr.serial;
}

void vkgl_BufferData(GLenum target, GLsizeiptr size, void const *data, GLenum usage) {
    vkBuffer_t *buffer = Bound(target);
    if (!buffer || size < 0) return;
    bool const fixed = usage == GL_STATIC_DRAW, moves = fixed != buffer->fixed;
    if (fixed && data && VKR_StageFull()) VKR_Flush(); /* a map's models, one after the other, would else all wait at once */
    buffer->fixed = fixed;
    if (moves || Busy(buffer) || buffer->span.size < (uint32_t)size || (buffer->span.size > 4096 && buffer->span.size / 4 > (uint32_t)size)) Renew(buffer, (uint32_t)size);
    buffer->size = (uint32_t)size;
    if (data && fixed) Stage(buffer, 0, (uint32_t)size, data);
    else if (data) memcpy(buffer->span.map, data, (size_t)size);
}

/* A buffer this frame has drawn from must keep what it held for those draws: later writes go to a copy of it. */
static void Separate(vkBuffer_t *buffer) {
    if (buffer->used != vkr.serial) return;
    vkSpan_t old = buffer->span;
    VKR_AllocSpan(buffer->size, buffer->fixed, &buffer->span);
    CopySpan(&old, 0, &buffer->span, 0, buffer->size);
    VKR_FreeSpan(&old);
    buffer->used = 0, buffer->written = vkr.serial;
}

void vkgl_BufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void const *data) {
    vkBuffer_t *buffer = Bound(target);
    if (!buffer || offset < 0 || size <= 0 || (uint64_t)offset + (uint64_t)size > buffer->size) return;
    if (!buffer->fixed && !Busy(buffer)) { memcpy(buffer->span.map + offset, data, (size_t)size); return; }
    Separate(buffer);
    Stage(buffer, (uint32_t)offset, (uint32_t)size, data);
}

void vkgl_CopyBufferSubData(GLenum from, GLenum to, GLintptr read, GLintptr write, GLsizeiptr size) {
    vkBuffer_t *source = Bound(from), *buffer = Bound(to);
    if (!source || !buffer || size <= 0 || (uint64_t)read + (uint64_t)size > source->size || (uint64_t)write + (uint64_t)size > buffer->size) return;
    Separate(buffer);
    CopySpan(&source->span, (uint32_t)read, &buffer->span, (uint32_t)write, (uint32_t)size);
    source->used = buffer->written = vkr.serial;
}

/* The renderer maps only to write, and either all of a buffer or a part of it nothing was drawn from. */
void *vkgl_MapBufferRange(GLenum target, GLintptr offset, GLsizeiptr size, GLbitfield access) {
    vkBuffer_t *buffer = Bound(target);
    if (!buffer || buffer->fixed || offset < 0 || size <= 0 || (uint64_t)offset + (uint64_t)size > buffer->size) return NULL;
    if (!(access & GL_MAP_UNSYNCHRONIZED_BIT) && Busy(buffer)) {
        if (!(access & GL_MAP_INVALIDATE_BUFFER_BIT)) return NULL; /* the caller falls back to a plain upload */
        Renew(buffer, buffer->size);
    }
    return buffer->span.map + offset;
}
void *vkgl_MapBuffer(GLenum target, GLenum access) {
    vkBuffer_t const *buffer = Bound(target);
    (void)access;
    return buffer ? vkgl_MapBufferRange(target, 0, buffer->size, GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT) : NULL;
}
GLboolean vkgl_UnmapBuffer(GLenum target) { (void)target; return GL_TRUE; }

void vkgl_GenVertexArrays(GLsizei n, GLuint *names) {
    static uint32_t next = 1;
    if (!vkr.num_arrays) next = 1;
    FOR_LOOP(i, n) {
        if (next >= vkr.num_arrays) next = 1;
        while (next < vkr.num_arrays && vkr.arrays[next].live) next++;
        VKR_FIT(vkr.arrays, vkr.num_arrays, next);
        memset(vkr.arrays + next, 0, sizeof(*vkr.arrays));
        vkr.arrays[next].live = vkr.arrays[next].dirty = true;
        names[i] = next++;
    }
}
void vkgl_DeleteVertexArrays(GLsizei n, GLuint const *names) {
    FOR_LOOP(i, n) if (names[i] && names[i] < vkr.num_arrays) {
        vkr.arrays[names[i]].live = false;
        SAFE_DELETE(vkr.arrays[names[i]].layout, free);
        if (vkr.array == names[i]) vkr.array = 0;
    }
    VKR_ForgetDrawState();
}
void vkgl_BindVertexArray(GLuint name) {
    if (!vkr.num_arrays) VKR_FIT(vkr.arrays, vkr.num_arrays, 0);
    vkr.array = name < vkr.num_arrays ? name : 0;
}

void vkgl_EnableVertexAttribArray(GLuint index) {
    if (index >= VKR_ATTRIBS || vkr.array >= vkr.num_arrays || vkr.arrays[vkr.array].attribs[index].on) return;
    vkr.arrays[vkr.array].attribs[index].on = vkr.arrays[vkr.array].dirty = true;
}

void vkgl_VertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean norm, GLsizei stride, void const *offset) {
    if (index >= VKR_ATTRIBS || vkr.array >= vkr.num_arrays) return;
    vkAttrib_t *attrib = vkr.arrays[vkr.array].attribs + index;
    vkAttrib_t next = { .on = attrib->on, .norm = norm, .size = (uint8_t)size, .type = type, .stride = (uint32_t)stride,
                        .offset = (uint32_t)(uintptr_t)offset, .buffer = vkr.array_buffer };
    if (attrib->norm == next.norm && attrib->size == next.size && attrib->type == next.type && attrib->stride == next.stride &&
        attrib->offset == next.offset && attrib->buffer == next.buffer) return;
    *attrib = next;
    vkr.arrays[vkr.array].dirty = true;
}

static VkFormat AttribFormat(vkAttrib_t const *a) {
    static VkFormat const floats[] = { VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT };
    static VkFormat const unorm[] = { VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    static VkFormat const uscaled[] = { VK_FORMAT_R8_USCALED, VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8B8A8_USCALED, VK_FORMAT_R8G8B8A8_USCALED };
    static VkFormat const shorts[] = { VK_FORMAT_R16_SSCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED, VK_FORMAT_R16G16B16A16_SSCALED };
    uint32_t const i = (uint32_t)MAX(1, MIN(a->size, 4)) - 1;
    if (a->type == GL_BYTE && a->norm) return VK_FORMAT_R8G8B8A8_SNORM; /* four numbers: tangents */
    if (a->type == GL_UNSIGNED_BYTE) return a->norm ? unorm[i] : uscaled[i];
    return a->type == GL_SHORT ? shorts[i] : floats[i];
}

/* Vertex arrays differ far less in form than in number: a pipeline goes by the form, shared between arrays. */
static vkForm_t *forms;
static uint32_t num_forms, max_forms;

vkForm_t const *VKR_Form(uint32_t index) { return forms + index; }

static uint32_t FormIndex(vkForm_t const *form) {
    FOR_LOOP(i, num_forms) if (!memcmp(forms + i, form, sizeof(*form))) return i;
    VKR_FIT(forms, max_forms, num_forms);
    FOR_LOOP(i, VKR_ATTRIBS) {
        VkFormatProperties props = { 0 };
        if (form->mask & (1u << i)) vkGetPhysicalDeviceFormatProperties(vkr.gpu, form->format[i], &props);
        if ((form->mask & (1u << i)) && !(props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT))
            fprintf(stderr, "Vulkan: this GPU cannot read vertex format %d (attribute %u)\n", form->format[i], i);
    }
    forms[num_forms] = *form;
    return num_forms++;
}

/* Arrays of one buffer and stride whose offsets lie in one vertex share a binding. */
vkLayout_t const *VKR_ArrayLayout(vkArray_t *array) {
    vkForm_t form;
    if (!array->dirty && array->layout) return array->layout;
    if (!array->layout && !(array->layout = malloc(sizeof(*array->layout)))) VKR_Check(VK_ERROR_OUT_OF_HOST_MEMORY, "a vertex layout");
    vkLayout_t *made = array->layout;
    memset(made, 0, sizeof(*made));
    memset(&form, 0, sizeof(form));
    FOR_LOOP(i, VKR_ATTRIBS) {
        vkAttrib_t const *a = array->attribs + i;
        if (!a->on || !a->buffer) continue;
        uint32_t const base = a->offset / MAX(a->stride, 1) * MAX(a->stride, 1);
        uint32_t b = 0;
        while (b < made->bindings && (made->binding[b].buffer != a->buffer || form.stride[b] != a->stride || made->binding[b].base != base)) b++;
        if (b == VKR_CONSTANT_BINDING) continue;
        if (b == made->bindings) {
            made->binding[b].buffer = a->buffer, made->binding[b].base = base, form.stride[b] = a->stride;
            made->bindings++;
        }
        form.mask |= 1u << i;
        form.binding[i] = (uint8_t)b, form.offset[i] = (uint16_t)(a->offset - base), form.format[i] = AttribFormat(a);
    }
    made->form = FormIndex(&form);
    array->dirty = false;
    return made;
}

void VKR_ShutdownBuffers(void) {
    FOR_LOOP(i, vkr.num_buffers) VKR_FreeSpan(&vkr.buffers[i].span);
    FOR_LOOP(i, vkr.num_arrays) free(vkr.arrays[i].layout);
    FOR_LOOP(i, vkr.num_renderbuffers) VKR_FreeImage(vkr.renderbuffers + i);
    free(vkr.buffers), free(vkr.arrays), free(vkr.targets), free(vkr.renderbuffers), free(forms);
    vkr.buffers = NULL, vkr.arrays = NULL, vkr.targets = NULL, vkr.renderbuffers = NULL, forms = NULL;
    vkr.num_buffers = vkr.num_arrays = vkr.num_targets = vkr.num_renderbuffers = num_forms = max_forms = 0;
}
#endif
