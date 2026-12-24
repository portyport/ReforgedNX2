/* vk_image.c - pictures in the GPU's memory: making one, moving it between uses, copying one to another. */
#ifdef BZ_VULKAN
#include "vk_local.h"

void VKR_MakeImage(vkImage_t *image, VkImageUsageFlags usage) {
    static uint32_t made;
    bool const depth = image->format == vkr.depth_format;
    image->aspect = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    image->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    image->made = ++made;
    image->levels = MAX(image->levels, 1), image->layers = MAX(image->layers, 1);
    VKR_Check(vkCreateImage(vkr.device, &(VkImageCreateInfo){ .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
              .flags = image->layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, .imageType = VK_IMAGE_TYPE_2D, .format = image->format, .extent = { image->w, image->h, 1 },
              .mipLevels = image->levels, .arrayLayers = image->layers, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
              .usage = usage }, NULL, &image->image), "vkCreateImage");
    VKR_AllocImageMemory(image->image, &image->memory);
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image->image,
                                   .viewType = image->layers == 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D, .format = image->format,
                                   .subresourceRange = { image->aspect, 0, image->levels, 0, image->layers } };
    VKR_Check(vkCreateImageView(vkr.device, &info, NULL, &image->view), "vkCreateImageView");
    image->target = image->view;
    if (image->levels > 1 && (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) {
        info.subresourceRange.levelCount = 1;
        VKR_Check(vkCreateImageView(vkr.device, &info, NULL, &image->target), "vkCreateImageView");
    }
}

static void LayoutUse(VkImageLayout layout, VkPipelineStageFlags *stage, VkAccessFlags *access, bool from) {
    switch (layout) {
        case VK_IMAGE_LAYOUT_UNDEFINED:
            *stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, *access = 0; break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT, *access = VK_ACCESS_TRANSFER_WRITE_BIT; break;
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_TRANSFER_BIT, *access = from ? 0 : VK_ACCESS_TRANSFER_READ_BIT; break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            *access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | (from ? 0 : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT); break;
        case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
            *stage = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
            *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | (from ? 0 : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT); break;
        default: /* sampled */
            *stage = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            *access = from ? 0 : VK_ACCESS_SHADER_READ_BIT; break;
    }
}

/* Makes the picture ready for its next use. The same layout twice still orders the two uses. */
void VKR_Barrier(VkCommandBuffer cmd, vkImage_t *image, VkImageLayout to) {
    VkPipelineStageFlags before, after;
    VkAccessFlags wrote, reads;
    LayoutUse(image->layout, &before, &wrote, true);
    LayoutUse(to, &after, &reads, false);
    vkCmdPipelineBarrier(cmd, before, after, 0, 0, NULL, 0, NULL, 1, &(VkImageMemoryBarrier){
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = wrote, .dstAccessMask = reads,
        .oldLayout = image->layout, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image->image,
        .subresourceRange = { image->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS } });
    image->layout = to;
}

/* Copies a rectangle (x0, y0, x1, y1, either way round) of `from` to one of `to`, which the caller has made ready. */
void VKR_BlitImage(VkCommandBuffer cmd, vkImage_t *from, int const *src, VkImage to, int const *dst, VkFilter filter) {
    VkImageLayout const rest = from->layout;
    VKR_Barrier(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdBlitImage(cmd, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
        &(VkImageBlit){ .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .srcOffsets = { { src[0], src[1], 0 }, { src[2], src[3], 1 } },
                        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .dstOffsets = { { dst[0], dst[1], 0 }, { dst[2], dst[3], 1 } } }, filter);
    if (rest != VK_IMAGE_LAYOUT_UNDEFINED) VKR_Barrier(cmd, from, rest);
}
#endif
