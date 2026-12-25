/* vk_target.c - what is drawn into: the drawable, framebuffers, clears, and copies out of them. */
#ifdef BZ_VULKAN
#include "vk_local.h"

static uint32_t NewName(bool const *live, size_t stride, uint32_t count) {
    uint32_t i = 1;
    while (i < count && *(bool const *)((char const *)live + i * stride)) i++;
    return i;
}

void vkgl_GenFramebuffers(GLsizei n, GLuint *names) {
    FOR_LOOP(i, n) {
        names[i] = vkr.targets ? NewName(&vkr.targets->live, sizeof(*vkr.targets), vkr.num_targets) : 1;
        VKR_FIT(vkr.targets, vkr.num_targets, names[i]);
        vkr.targets[names[i]] = (vkTarget_t){ .live = true };
    }
}

void vkgl_DeleteFramebuffers(GLsizei n, GLuint const *names) {
    FOR_LOOP(i, n) {
        if (!names[i] || names[i] >= vkr.num_targets) continue;
        if (vkr.draw_target == names[i]) VKR_EndPass(), vkr.draw_target = 0;
        if (vkr.read_target == names[i]) vkr.read_target = 0;
        vkr.targets[names[i]].live = false;
    }
}

void vkgl_BindFramebuffer(GLenum target, GLuint name) {
    if (target != GL_READ_FRAMEBUFFER && vkr.draw_target != name) {
        VKR_EndPass();
        vkr.draw_target = name;
    }
    if (target != GL_DRAW_FRAMEBUFFER) vkr.read_target = name;
}

void vkgl_FramebufferTexture2D(GLenum target, GLenum attachment, GLenum kind, GLuint name, GLint level) {
    GLuint const at = target == GL_READ_FRAMEBUFFER ? vkr.read_target : vkr.draw_target;
    (void)kind, (void)level;
    if (!at || at >= vkr.num_targets) return;
    if (at == vkr.draw_target) VKR_EndPass();
    if (attachment == GL_DEPTH_ATTACHMENT) vkr.targets[at].depth_texture = name;
    else vkr.targets[at].color = name;
}

void vkgl_GenRenderbuffers(GLsizei n, GLuint *names) {
    FOR_LOOP(i, n) {
        uint32_t at = 1;
        while (at < vkr.num_renderbuffers && vkr.renderbuffers[at].format) at++;
        VKR_FIT(vkr.renderbuffers, vkr.num_renderbuffers, at);
        vkr.renderbuffers[at] = (vkImage_t){ .format = vkr.depth_format };
        names[i] = at;
    }
}

void vkgl_DeleteRenderbuffers(GLsizei n, GLuint const *names) {
    FOR_LOOP(i, n) if (names[i] && names[i] < vkr.num_renderbuffers) { VKR_EndPass(); VKR_FreeImage(vkr.renderbuffers + names[i]); }
}

void vkgl_BindRenderbuffer(GLenum target, GLuint name) { (void)target; vkr.renderbuffer = name; }

/* Only depth is kept in a renderbuffer. */
void vkgl_RenderbufferStorage(GLenum target, GLenum format, GLsizei w, GLsizei h) {
    (void)target, (void)format;
    if (!vkr.renderbuffer || vkr.renderbuffer >= vkr.num_renderbuffers || w <= 0 || h <= 0) return;
    vkImage_t *image = vkr.renderbuffers + vkr.renderbuffer;
    VKR_EndPass();
    VKR_FreeImage(image);
    *image = (vkImage_t){ .format = vkr.depth_format, .w = (uint32_t)w, .h = (uint32_t)h, .levels = 1 };
    VKR_MakeImage(image, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
}

void vkgl_FramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum kind, GLuint name) {
    (void)target, (void)attachment, (void)kind;
    if (!vkr.draw_target || vkr.draw_target >= vkr.num_targets) return;
    VKR_EndPass();
    vkr.targets[vkr.draw_target].depth_buffer = name;
}

void VKR_TargetImages(GLuint name, vkImage_t **color, vkImage_t **depth) {
    *color = *depth = NULL;
    if (!name) { *color = &vkr.color, *depth = &vkr.depth; return; }
    if (name >= vkr.num_targets || !vkr.targets[name].live) return;
    vkTarget_t const *target = vkr.targets + name;
    if (target->color) *color = VKR_TextureImage(target->color);
    if (target->depth_texture) *depth = VKR_TextureImage(target->depth_texture);
    else if (target->depth_buffer && target->depth_buffer < vkr.num_renderbuffers) *depth = vkr.renderbuffers + target->depth_buffer;
    if (*depth && !(*depth)->image) *depth = NULL;
}

GLenum vkgl_CheckFramebufferStatus(GLenum target) {
    vkImage_t *color, *depth;
    VKR_TargetImages(target == GL_READ_FRAMEBUFFER ? vkr.read_target : vkr.draw_target, &color, &depth);
    if (color && !(color->aspect & VK_IMAGE_ASPECT_COLOR_BIT)) return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
    return color || depth ? GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
}

void vkgl_DrawBuffers(GLsizei n, GLenum const *buffers) { (void)n, (void)buffers; } /* a target without colour has none */
void vkgl_ReadBuffer(GLenum buffer) { (void)buffer; }
void vkgl_ClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    vkr.state.clear[0] = r, vkr.state.clear[1] = g, vkr.state.clear[2] = b, vkr.state.clear[3] = a;
}

void VKR_BeginPass(void) {
    vkImage_t *color, *depth;
    if (vkr.pass) return;
    VKR_TargetImages(vkr.draw_target, &color, &depth);
    if (!color && !depth) return;
    vkImage_t const *size = color ? color : depth;
    VkRenderingAttachmentInfo at[2] = { { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO }, { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO } };
    if (color) {
        bool const fresh = color->layout == VK_IMAGE_LAYOUT_UNDEFINED;
        VKR_Barrier(vkr.frame->main, color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        color->used = vkr.serial;
        at[0].imageView = color->target, at[0].imageLayout = color->layout, at[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[0].loadOp = (vkr.clear_waiting & GL_COLOR_BUFFER_BIT) || fresh ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        if (vkr.clear_waiting & GL_COLOR_BUFFER_BIT) memcpy(at[0].clearValue.color.float32, vkr.state.clear, sizeof(vkr.state.clear));
    }
    if (depth) {
        bool const fresh = depth->layout == VK_IMAGE_LAYOUT_UNDEFINED;
        VKR_Barrier(vkr.frame->main, depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        depth->used = vkr.serial;
        at[1].imageView = depth->target, at[1].imageLayout = depth->layout, at[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        at[1].loadOp = (vkr.clear_waiting & GL_DEPTH_BUFFER_BIT) || fresh ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        at[1].clearValue.depthStencil.depth = 1;
    }
    vkr.clear_waiting = 0;
    vkCmdBeginRendering(vkr.frame->main, &(VkRenderingInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { { 0, 0 }, { size->w, depth && color ? MIN(size->h, depth->h) : size->h } }, .layerCount = 1,
        .colorAttachmentCount = color != NULL, .pColorAttachments = at, .pDepthAttachment = depth ? at + 1 : NULL });
    vkr.pass = true;
}

/* A picture drawn into goes back to being one that can be sampled. The drawable and renderbuffers never are. */
static void RestImage(vkImage_t *image) {
    if (!image || image == &vkr.color || image == &vkr.depth) return;
    if (image >= vkr.renderbuffers && image < vkr.renderbuffers + vkr.num_renderbuffers) return;
    VKR_Barrier(vkr.frame->main, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void VKR_EndPass(void) {
    vkImage_t *color, *depth;
    if (!vkr.pass && vkr.clear_waiting) VKR_BeginPass();
    vkr.clear_waiting = 0;
    if (!vkr.pass) return;
    vkCmdEndRendering(vkr.frame->main);
    vkr.pass = false;
    VKR_TargetImages(vkr.draw_target, &color, &depth);
    RestImage(color);
    RestImage(depth);
}

void vkgl_Clear(GLbitfield mask) {
    vkImage_t *color, *depth;
    vkState_t const *s = &vkr.state;
    VKR_TargetImages(vkr.draw_target, &color, &depth);
    vkImage_t const *size = color ? color : depth;
    if (!color || !s->color_mask) mask &= ~(GLbitfield)GL_COLOR_BUFFER_BIT;
    if (!depth || !s->depth_write) mask &= ~(GLbitfield)GL_DEPTH_BUFFER_BIT;
    mask &= GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT;
    if (!size || !mask) return;
    int x0 = 0, y0 = 0, x1 = (int)size->w, y1 = (int)size->h;
    if (s->scissor) {
        x0 = MAX(x0, s->clip[0]), y0 = MAX(y0, s->clip[1]);
        x1 = MIN(x1, s->clip[0] + s->clip[2]), y1 = MIN(y1, s->clip[1] + s->clip[3]);
        if (x1 <= x0 || y1 <= y0) return;
    }
    bool const whole = !x0 && !y0 && x1 == (int)size->w && y1 == (int)size->h;
    if (!vkr.pass && whole) { vkr.clear_waiting |= mask; return; }
    VKR_BeginPass();
    VkClearAttachment clears[2];
    uint32_t count = 0;
    if (mask & GL_COLOR_BUFFER_BIT) {
        clears[count] = (VkClearAttachment){ .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        memcpy(clears[count++].clearValue.color.float32, s->clear, sizeof(s->clear));
    }
    if (mask & GL_DEPTH_BUFFER_BIT) clears[count++] = (VkClearAttachment){ .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .clearValue.depthStencil.depth = 1 };
    vkCmdClearAttachments(vkr.frame->main, count, clears, 1,
        &(VkClearRect){ { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } }, 0, 1 });
}

/* Trims a blit's destination to the scissor and moves its source edges along; false when nothing is left. */
static bool ClipSpan(int *s0, int *s1, int *d0, int *d1, int low, int high) {
    float const scale = (float)(*s1 - *s0) / (float)(*d1 - *d0);
    int const a = MAX(*d0, low), b = MIN(*d1, high);
    if (b <= a) return false;
    int const from = *s0 + (int)lroundf((float)(a - *d0) * scale), to = *s0 + (int)lroundf((float)(b - *d0) * scale);
    *s0 = from, *s1 = to, *d0 = a, *d1 = b;
    return to != from;
}

void vkgl_BlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                          GLbitfield mask, GLenum filter) {
    vkImage_t *from, *to, *depth;
    VKR_EndPass();
    VKR_TargetImages(vkr.read_target, &from, &depth);
    VKR_TargetImages(vkr.draw_target, &to, &depth);
    if (!(mask & GL_COLOR_BUFFER_BIT) || !from || !to || from == to || dx1 <= dx0 || dy1 <= dy0) return;
    int const *clip = vkr.state.clip;
    bool const scissor = vkr.state.scissor;
    if (!ClipSpan(&sx0, &sx1, &dx0, &dx1, scissor ? MAX(clip[0], 0) : 0, scissor ? MIN(clip[0] + clip[2], (int)to->w) : (int)to->w) ||
        !ClipSpan(&sy0, &sy1, &dy0, &dy1, scissor ? MAX(clip[1], 0) : 0, scissor ? MIN(clip[1] + clip[3], (int)to->h) : (int)to->h)) return;
    if (from->layout == VK_IMAGE_LAYOUT_UNDEFINED) return;
    VkImageLayout const rest = to->layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : to->layout;
    VKR_Barrier(vkr.frame->main, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VKR_BlitImage(vkr.frame->main, from, (int[]){ sx0, sy0, sx1, sy1 }, to->image, (int[]){ dx0, dy0, dx1, dy1 },
                  filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    VKR_Barrier(vkr.frame->main, to, rest);
    from->used = to->used = vkr.serial;
}

/* Waits for the GPU: screenshots, cursors and the pictures a game reads as data. */
void vkgl_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void *pixels) {
    vkImage_t *from, *depth, copy = { .format = VK_FORMAT_R8G8B8A8_UNORM, .w = (uint32_t)w, .h = (uint32_t)h, .levels = 1 };
    (void)format, (void)type;
    memset(pixels, 0, (size_t)w * (size_t)h * 4);
    VKR_EndPass();
    VKR_TargetImages(vkr.read_target, &from, &depth);
    if (!from || w <= 0 || h <= 0 || x < 0 || y < 0 || (uint32_t)(x + w) > from->w || (uint32_t)(y + h) > from->h) return;
    /* Through a picture of the wanted format, which also unpacks a compressed one. */
    VKR_MakeImage(&copy, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VKR_Barrier(vkr.frame->main, &copy, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VKR_BlitImage(vkr.frame->main, from, (int[]){ x, y, x + w, y + h }, copy.image, (int[]){ 0, 0, w, h }, VK_FILTER_NEAREST);
    VKR_Barrier(vkr.frame->main, &copy, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkSpan_t span;
    VKR_AllocSpan((uint32_t)w * (uint32_t)h * 4, false, &span);
    vkCmdCopyImageToBuffer(vkr.frame->main, copy.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, span.buffer, 1, &(VkBufferImageCopy){
        .bufferOffset = span.offset, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { (uint32_t)w, (uint32_t)h, 1 } });
    vkCmdPipelineBarrier(vkr.frame->main, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
        &(VkMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT }, 0, NULL, 0, NULL);
    VKR_Flush();
    memcpy(pixels, span.map, (size_t)w * (size_t)h * 4);
    VKR_FreeSpan(&span);
    VKR_FreeImage(&copy);
}
#endif
