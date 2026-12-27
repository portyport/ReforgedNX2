/* vk_texture.c - textures and their samplers. A texture's levels arrive one by one; they wait in transient memory and
 * become a picture when it is first drawn with, or at the latest when the frame is submitted. */
#ifdef BZ_VULKAN
#include "vk_local.h"

#define SAMPLER_CACHE 128 // distinct filter, wrap and anisotropy sets; the renderer makes about a dozen

typedef struct { VkFormat format; uint8_t block, bytes; } texFormat_t; /* a block's side in texels and its size */

vkTexture_t *VKR_Texture(GLuint name) { return name < vkr.num_textures && vkr.textures[name].live ? vkr.textures + name : NULL; }
static vkTexture_t *BoundTexture(void) { return VKR_Texture(vkr.bound[vkr.unit]); }

void vkgl_ActiveTexture(GLenum unit) { vkr.unit = MIN(unit - GL_TEXTURE0, VKR_UNITS - 1); }
/* A unit holds one texture here, of either kind: no two programs of the renderer use a unit for both. */
void vkgl_BindTexture(GLenum target, GLuint name) { if (target == GL_TEXTURE_2D || target == GL_TEXTURE_CUBE_MAP) vkr.bound[vkr.unit] = name; }
void vkgl_PixelStorei(GLenum name, GLint value) { if (name == GL_UNPACK_ALIGNMENT) vkr.unpack_alignment = value; }

void vkgl_GenTextures(GLsizei n, GLuint *names) {
    uint32_t next = MAX(vkr.next_texture, 1);
    FOR_LOOP(i, n) {
        while (next < vkr.num_textures && vkr.textures[next].live) next++;
        VKR_FIT(vkr.textures, vkr.num_textures, next);
        vkr.textures[next] = (vkTexture_t){ .live = true, .min_filter = GL_NEAREST_MIPMAP_LINEAR, .mag_filter = GL_LINEAR,
                                            .wrap_s = GL_REPEAT, .wrap_t = GL_REPEAT, .anisotropy = 1, .max_level = 1000 };
        names[i] = next++;
    }
    vkr.next_texture = next;
}

void vkgl_DeleteTextures(GLsizei n, GLuint const *names) {
    FOR_LOOP(i, n) {
        vkTexture_t *texture = VKR_Texture(names[i]);
        if (!texture) continue;
        FOR_LOOP(unit, VKR_UNITS) if (vkr.bound[unit] == names[i]) vkr.bound[unit] = 0;
        VKR_FreeImage(&texture->image);
        free(texture->waiting);
        /* The name stays unused until the frame's end: the waiting list may hold it. */
        memset(texture, 0, sizeof(*texture));
        vkr.freed_textures = true;
    }
}

static texFormat_t TextureFormat(GLenum internal, GLenum format) {
    switch (internal) {
        case GL_COMPRESSED_RGB_S3TC_DXT1_EXT: return (texFormat_t){ VK_FORMAT_BC1_RGB_UNORM_BLOCK, 4, 8 };
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT: return (texFormat_t){ VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 4, 8 };
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT: return (texFormat_t){ VK_FORMAT_BC2_UNORM_BLOCK, 4, 16 };
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT: return (texFormat_t){ VK_FORMAT_BC3_UNORM_BLOCK, 4, 16 };
        case GL_COMPRESSED_RG_RGTC2: return (texFormat_t){ VK_FORMAT_BC5_UNORM_BLOCK, 4, 16 };
        case GL_R8: case GL_RED: return (texFormat_t){ VK_FORMAT_R8_UNORM, 1, 1 };
        case GL_RGBA16F: return (texFormat_t){ VK_FORMAT_R16G16B16A16_SFLOAT, 1, 8 };
        case GL_RGBA32F: return (texFormat_t){ VK_FORMAT_R32G32B32A32_SFLOAT, 1, 16 };
        case GL_DEPTH_COMPONENT: case GL_DEPTH_COMPONENT24: return (texFormat_t){ vkr.depth_format, 1, 4 };
        default: return (texFormat_t){ format == GL_BGRA ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM, 1, 4 };
    }
}
static texFormat_t FormatOf(VkFormat format) {
    static GLenum const internal[] = { GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
        GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_COMPRESSED_RG_RGTC2, GL_R8, GL_RGBA16F, GL_RGBA32F };
    FOR_LOOP(i, sizeof(internal) / sizeof(*internal)) if (TextureFormat(internal[i], 0).format == format) return TextureFormat(internal[i], 0);
    return (texFormat_t){ format, 1, 4 };
}
static uint32_t LevelBytes(texFormat_t f, uint32_t w, uint32_t h) {
    return (w + f.block - 1) / f.block * ((h + f.block - 1) / f.block) * f.bytes;
}

/* Bytes of one source texel as the renderer hands it over. */
static uint32_t SourceBytes(GLenum format, GLenum type) {
    uint32_t const channels = format == GL_RED ? 1 : format == GL_RGB || format == GL_BGR ? 3 : 4;
    return channels * (type == GL_FLOAT ? 4 : type == GL_HALF_FLOAT ? 2 : 1);
}

/* Packs source rows as the picture's format wants them: no padding, four channels, its order of red and blue. */
static void PackRows(uint8_t *out, uint8_t const *in, uint32_t w, uint32_t h, GLenum format, GLenum type, VkFormat to) {
    uint32_t const bytes = SourceBytes(format, type), align = (uint32_t)vkr.unpack_alignment;
    uint32_t const pitch = (w * bytes + align - 1) / align * align;
    bool const swap = (format == GL_BGRA || format == GL_BGR) != (to == VK_FORMAT_B8G8R8A8_UNORM) && type == GL_UNSIGNED_BYTE && format != GL_RED;
    if (!swap && bytes != 3) {
        FOR_LOOP(y, h) memcpy(out + (size_t)y * w * bytes, in + (size_t)y * pitch, w * bytes);
        return;
    }
    FOR_LOOP(y, h) {
        uint8_t const *row = in + (size_t)y * pitch;
        FOR_LOOP(x, w) {
            uint8_t const *t = row + x * bytes;
            *out++ = t[swap ? 2 : 0], *out++ = t[1], *out++ = t[swap ? 0 : 2], *out++ = bytes == 4 ? t[3] : 255;
        }
    }
}

static void Queue(GLuint name) {
    static uint32_t max;
    vkTexture_t *texture = vkr.textures + name;
    if (texture->queued) return;
    if (!vkr.queue_textures) max = 0;
    VKR_FIT(vkr.queue_textures, max, vkr.num_queued);
    vkr.queue_textures[vkr.num_queued++] = name;
    texture->queued = true;
}

/* From here on the bound texture is only added to: no texel that something was drawn with gets another value. It is then
 * written ahead of all drawing even while the frame uses it. Else each write ended the pass, and the chip put its colour
 * and depth away and fetched them again in the middle of the scene. Not when the frame has drawn with it before this. */
void VKR_TextureGrows(void) {
    GLuint const name = vkr.bound[vkr.unit];
    vkImage_t const *image = VKR_TextureImage(name);
    if (image) vkr.textures[name].grows = image->used != vkr.serial;
}

/* The commands a texture is written with: ahead of the frame's drawing, unless the frame drew with it already. */
static VkCommandBuffer WriteCommands(vkImage_t const *image) {
    if (image->used != vkr.serial) return VKR_Upload();
    VKR_EndPass();
    return vkr.frame->main;
}

/* Called before a texture's first level: a map's textures, one after the other, would else all wait at once. */
static void SubmitFull(vkTexture_t const *texture) { if (!texture->waiting && VKR_StageFull()) VKR_Flush(); }

static uint32_t Faces(vkTexture_t const *texture) { return texture->cube ? 6 : 1; }

static uint32_t FullChain(uint32_t w, uint32_t h) {
    uint32_t levels = 1;
    while ((w | h) >> levels) levels++;
    return levels;
}

static void CopyLevels(vkTexture_t *texture, VkCommandBuffer cmd) {
    FOR_LOOP(face, Faces(texture)) FOR_LOOP(i, VKR_MIPS) { /* each level may lie in another buffer */
        vkLevel_t const *level = texture->waiting + face * VKR_MIPS + i;
        if (!(texture->waiting_mask & (1u << i)) || !level->data.buffer) continue;
        vkCmdCopyBufferToImage(cmd, level->data.buffer, texture->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
            &(VkBufferImageCopy){ .bufferOffset = level->data.offset,
                .imageSubresource = { texture->image.aspect, i, face, 1 }, .imageExtent = { level->w, level->h, 1 } });
    }
}

static VkImageUsageFlags TextureUsage(VkFormat format) {
    VkImageUsageFlags const all = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    /* Nothing is ever copied into depth, and the console's driver keeps no coarse depth for a picture that allows it. */
    if (format == vkr.depth_format) return VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    return FormatOf(format).block > 1 ? all : all | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
}

static void MakePicture(vkTexture_t *texture, uint32_t least_levels) {
    uint32_t levels = MAX(least_levels, 1);
    if (!texture->waiting_mask) return;
    while (texture->waiting_mask >> levels) levels++;
    vkImage_t old = texture->image;
    /* A level more than the picture has: start again with all of them, taking over what is not written now. */
    bool const fits = old.image && old.format == texture->format && old.levels >= levels;
    if (!fits) {
        uint32_t w = old.w, h = old.h;
        FOR_LOOP(i, VKR_MIPS) if (texture->waiting_mask & (1u << i)) { w = texture->waiting[i].w << i, h = texture->waiting[i].h << i; break; }
        texture->image = (vkImage_t){ .format = texture->format, .w = w, .h = h, .levels = MIN(levels, FullChain(w, h)), .layers = Faces(texture) };
        VKR_MakeImage(&texture->image, TextureUsage(texture->format));
        texture->sampler = VK_NULL_HANDLE;
    }
    VkCommandBuffer const cmd = WriteCommands(&old);
    if (texture->format == vkr.depth_format) {
        VKR_Barrier(cmd, &texture->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        if (!fits) VKR_FreeImage(&old);
        texture->waiting_mask = 0;
        return;
    }
    VKR_Barrier(cmd, &texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (!fits && old.image && old.format == texture->format && old.w == texture->image.w && old.h == texture->image.h) {
        VKR_Barrier(cmd, &old, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        FOR_LOOP(i, MIN(old.levels, texture->image.levels)) if (!(texture->waiting_mask & (1u << i)))
            vkCmdCopyImage(cmd, old.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, texture->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                &(VkImageCopy){ .srcSubresource = { old.aspect, i, 0, 1 }, .dstSubresource = { old.aspect, i, 0, 1 },
                                .extent = { MAX(old.w >> i, 1), MAX(old.h >> i, 1), 1 } });
    }
    CopyLevels(texture, cmd);
    VKR_Barrier(cmd, &texture->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (!fits) VKR_FreeImage(&old);
    texture->waiting_mask = 0;
}

vkImage_t *VKR_TextureImage(GLuint name) {
    vkTexture_t *texture = VKR_Texture(name);
    if (!texture) return NULL;
    MakePicture(texture, 1);
    return texture->image.image ? &texture->image : NULL;
}

void VKR_MakeWaitingTextures(void) {
    FOR_LOOP(i, vkr.num_queued) {
        vkTexture_t *texture = VKR_Texture(vkr.queue_textures[i]);
        if (!texture || !texture->queued) continue;
        MakePicture(texture, 1);
        texture->queued = false;
        free(texture->waiting);
        texture->waiting = NULL;
    }
    vkr.num_queued = 0;
    if (vkr.freed_textures) vkr.next_texture = 1, vkr.freed_textures = false; /* nothing holds the deleted names now */
}

/* Makes room for a level's data, NULL data leaving it as it comes. */
static vkLevel_t *WaitingLevel(vkTexture_t *texture, uint32_t face, uint32_t level, uint32_t w, uint32_t h) {
    if (!texture->waiting) {
        texture->waiting = calloc(VKR_MIPS * Faces(texture), sizeof(*texture->waiting));
        if (!texture->waiting) VKR_Check(VK_ERROR_OUT_OF_HOST_MEMORY, "a texture's levels");
        texture->waiting_mask = 0;
    }
    Queue((GLuint)(texture - vkr.textures));
    vkLevel_t *waiting = texture->waiting + face * VKR_MIPS + level;
    *waiting = (vkLevel_t){ .w = w, .h = h };
    texture->waiting_mask |= 1u << level;
    return waiting;
}

static void SetLevel(vkTexture_t *texture, GLint level, texFormat_t format, uint32_t w, uint32_t h) {
    if (level) return;
    /* A new first level of another size or format replaces the texture; its other levels are gone. */
    if (texture->image.image && (texture->image.w != w || texture->image.h != h || texture->format != format.format))
        VKR_FreeImage(&texture->image);
    if (texture->waiting_mask && (texture->waiting[0].w != w || texture->waiting[0].h != h || texture->format != format.format)) texture->waiting_mask = 0;
}

void vkgl_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                     GLenum type, void const *data) {
    vkTexture_t *texture = BoundTexture();
    (void)target, (void)border;
    if (!texture || level < 0 || level >= VKR_MIPS || w <= 0 || h <= 0) return;
    SubmitFull(texture);
    texFormat_t f = TextureFormat((GLenum)internal, format);
    if (level && f.block == 1 && f.bytes == 4) f.format = texture->format; /* a chain keeps its first level's order */
    SetLevel(texture, level, f, (uint32_t)w, (uint32_t)h);
    texture->format = f.format;
    if (!data && !level && texture->image.image) return; /* the same size again, its contents as they come */
    vkLevel_t *waiting = WaitingLevel(texture, 0, (uint32_t)level, (uint32_t)w, (uint32_t)h);
    if (!data) return;
    waiting->data = VKR_Transient(LevelBytes(f, (uint32_t)w, (uint32_t)h), 16);
    PackRows(waiting->data.map, data, (uint32_t)w, (uint32_t)h, format, type, f.format);
}

void vkgl_CompressedTexImage2D(GLenum target, GLint level, GLenum internal, GLsizei w, GLsizei h, GLint border,
                               GLsizei size, void const *data) {
    vkTexture_t *texture = BoundTexture();
    texFormat_t const f = TextureFormat(internal, 0);
    uint32_t const face = target == GL_TEXTURE_2D ? 0 : target - GL_TEXTURE_CUBE_MAP_POSITIVE_X;
    (void)border;
    if (!texture || level < 0 || level >= VKR_MIPS || w <= 0 || h <= 0) return;
    SubmitFull(texture);
    uint32_t const need = LevelBytes(f, (uint32_t)w, (uint32_t)h);
    if (target != GL_TEXTURE_2D && !texture->image.image && !texture->waiting) texture->cube = true;
    if (face && !texture->cube) return; /* a name that was a plain texture stays one */
    SetLevel(texture, level, f, (uint32_t)w, (uint32_t)h);
    texture->format = f.format;
    vkLevel_t *waiting = WaitingLevel(texture, face, (uint32_t)level, (uint32_t)w, (uint32_t)h);
    waiting->data = VKR_Transient(need, 16);
    memcpy(waiting->data.map, data, MIN(need, (uint32_t)size));
    if ((uint32_t)size < need) memset(waiting->data.map + size, 0, need - (uint32_t)size);
}

void vkgl_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                        void const *data) {
    GLuint const name = vkr.bound[vkr.unit];
    vkImage_t *image = VKR_TextureImage(name);
    vkSpan_t from;
    (void)target;
    if (!image || w <= 0 || h <= 0 || x < 0 || y < 0 || (uint32_t)level >= image->levels) return;
    if ((uint32_t)(x + w) > MAX(image->w >> level, 1) || (uint32_t)(y + h) > MAX(image->h >> level, 1)) return;
    vkBuffer_t *unpack = vkr.unpack_buffer < vkr.num_buffers && vkr.unpack_buffer ? vkr.buffers + vkr.unpack_buffer : NULL;
    if (unpack && image->format == VK_FORMAT_R8G8B8A8_UNORM && format == GL_RGBA && !((uintptr_t)data & 15)) {
        from = unpack->span, from.offset += (uintptr_t)data; /* a film's picture: the GPU reads it where it was written */
        unpack->used = vkr.serial;
    } else {
        if (unpack) data = unpack->span.map + (uintptr_t)data;
        from = VKR_Transient(LevelBytes(FormatOf(image->format), (uint32_t)w, (uint32_t)h), 16);
        PackRows(from.map, data, (uint32_t)w, (uint32_t)h, format, type, image->format);
    }
    VkCommandBuffer const cmd = vkr.textures[name].grows ? VKR_Upload() : WriteCommands(image);
    VKR_Barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd, from.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &(VkBufferImageCopy){
        .bufferOffset = from.offset, .imageSubresource = { image->aspect, (uint32_t)level, 0, 1 },
        .imageOffset = { x, y, 0 }, .imageExtent = { (uint32_t)w, (uint32_t)h, 1 } });
    VKR_Barrier(cmd, image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static void MipBarrier(VkCommandBuffer cmd, vkImage_t const *image, uint32_t level, uint32_t count, VkImageLayout from, VkImageLayout to) {
    bool const read = to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, read ? VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, NULL, 0, NULL, 1, &(VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = read ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image->image, .subresourceRange = { image->aspect, level, count, 0, 1 } });
}

void vkgl_GenerateMipmap(GLenum target) {
    vkTexture_t *texture = BoundTexture();
    (void)target;
    if (!texture) return;
    vkImage_t const *old = &texture->image;
    uint32_t const w = texture->waiting_mask & 1 ? texture->waiting[0].w : old->w, h = texture->waiting_mask & 1 ? texture->waiting[0].h : old->h;
    if (!w || !h) return;
    uint32_t const levels = FullChain(w, h);
    if (!(texture->waiting_mask & 1) && old->levels < levels) return; /* the renderer asks right after a first level only */
    texture->waiting_mask &= 1;
    MakePicture(texture, levels);
    vkImage_t *image = &texture->image;
    VkCommandBuffer const cmd = WriteCommands(image);
    VKR_Barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    for (uint32_t i = 1; i < image->levels; i++) {
        MipBarrier(cmd, image, i - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        vkCmdBlitImage(cmd, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
            &(VkImageBlit){ .srcSubresource = { image->aspect, i - 1, 0, 1 }, .dstSubresource = { image->aspect, i, 0, 1 },
                .srcOffsets = { { 0 }, { (int32_t)MAX(w >> (i - 1), 1), (int32_t)MAX(h >> (i - 1), 1), 1 } },
                .dstOffsets = { { 0 }, { (int32_t)MAX(w >> i, 1), (int32_t)MAX(h >> i, 1), 1 } } }, VK_FILTER_LINEAR);
    }
    if (image->levels > 1) MipBarrier(cmd, image, 0, image->levels - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    MipBarrier(cmd, image, image->levels - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    image->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void vkgl_TexParameterf(GLenum target, GLenum name, GLfloat value) {
    vkTexture_t *texture = BoundTexture();
    (void)target;
    if (!texture || name != GL_TEXTURE_MAX_ANISOTROPY || texture->anisotropy == value) return;
    texture->anisotropy = value, texture->sampler = VK_NULL_HANDLE;
}

void vkgl_TexParameteri(GLenum target, GLenum name, GLint value) {
    vkTexture_t *texture = BoundTexture();
    (void)target;
    if (!texture) return;
    vkTexture_t const was = *texture;
    switch (name) {
        case GL_TEXTURE_MIN_FILTER: texture->min_filter = (GLenum)value; break;
        case GL_TEXTURE_MAG_FILTER: texture->mag_filter = (GLenum)value; break;
        case GL_TEXTURE_WRAP_S: texture->wrap_s = (GLenum)value; break;
        case GL_TEXTURE_WRAP_T: texture->wrap_t = (GLenum)value; break;
        case GL_TEXTURE_MAX_LEVEL: texture->max_level = value; break;
        default: return;
    }
    if (memcmp(&was, texture, sizeof(was))) texture->sampler = VK_NULL_HANDLE;
}

static struct { uint32_t key; float anisotropy; VkSampler sampler; } samplers[SAMPLER_CACHE];
static uint32_t num_samplers;

VkSampler VKR_TextureSampler(vkTexture_t *texture) {
    if (texture->sampler) return texture->sampler;
    GLenum const min = texture->min_filter;
    bool const nearest = min == GL_NEAREST || min == GL_NEAREST_MIPMAP_NEAREST || min == GL_NEAREST_MIPMAP_LINEAR;
    bool const mips = min != GL_NEAREST && min != GL_LINEAR, blend = min == GL_NEAREST_MIPMAP_LINEAR || min == GL_LINEAR_MIPMAP_LINEAR;
    uint32_t const last = mips ? (uint32_t)MAX(0, MIN(texture->max_level, (int)MAX(texture->image.levels, 1) - 1)) : 0;
    bool const clamp_s = texture->wrap_s != GL_REPEAT, clamp_t = texture->wrap_t != GL_REPEAT, near_mag = texture->mag_filter == GL_NEAREST;
    float const anisotropy = MIN(texture->anisotropy, vkr.props.limits.maxSamplerAnisotropy);
    uint32_t const key = (uint32_t)nearest | near_mag << 1 | blend << 2 | clamp_s << 3 | clamp_t << 4 | last << 5;
    uint32_t i = 0;
    while (i < num_samplers && (samplers[i].key != key || samplers[i].anisotropy != anisotropy)) i++;
    if (i == num_samplers) {
        if (i == SAMPLER_CACHE) return texture->sampler = samplers[0].sampler;
        VKR_Check(vkCreateSampler(vkr.device, &(VkSamplerCreateInfo){ .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = near_mag ? VK_FILTER_NEAREST : VK_FILTER_LINEAR, .minFilter = nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR,
            .mipmapMode = blend ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = clamp_s ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeV = clamp_t ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .anisotropyEnable = anisotropy > 1, .maxAnisotropy = anisotropy,
            .maxLod = last ? (float)last : 0.25f }, NULL, &samplers[i].sampler), "vkCreateSampler");
        samplers[i].key = key, samplers[i].anisotropy = anisotropy;
        num_samplers++;
    }
    return texture->sampler = samplers[i].sampler;
}

void VKR_ShutdownTextures(void) {
    FOR_LOOP(i, vkr.num_textures) {
        VKR_FreeImage(&vkr.textures[i].image);
        free(vkr.textures[i].waiting);
    }
    FOR_LOOP(i, num_samplers) vkDestroySampler(vkr.device, samplers[i].sampler, NULL);
    num_samplers = 0;
    free(vkr.textures), free(vkr.queue_textures);
    vkr.textures = NULL, vkr.queue_textures = NULL, vkr.num_textures = vkr.num_queued = vkr.next_texture = 0;
}
#endif
