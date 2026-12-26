/* vk_device.c - the Vulkan device, the window's swapchain and the submission of frames (docs/nx/vulkan.md). */
#ifdef BZ_VULKAN
#include "vk_local.h"
#include <SDL2/SDL_vulkan.h>

struct vkr_s vkr;

/* Nothing sensible is left to draw with after one of these, and a console shows no message box: say it and stop. */
void VKR_Check(VkResult result, char const *what) {
    if (result >= VK_SUCCESS) return;
    fprintf(stderr, "Vulkan: %s failed (%d)%s\n", what, result, result == VK_ERROR_DEVICE_LOST ? ": the GPU stopped" : "");
    fflush(stderr);
    Sys_Exit(EXIT_FAILURE);
}

static bool HasExtension(VkExtensionProperties const *list, uint32_t count, char const *name) {
    FOR_LOOP(i, count) if (!strcmp(list[i].extensionName, name)) return true;
    return false;
}

static bool MakeInstance(SDL_Window *window) {
    char const *names[16];
    unsigned count = sizeof(names) / sizeof(*names);
    if (!SDL_Vulkan_GetInstanceExtensions(window, &count, names)) {
        fprintf(stderr, "Vulkan: the window system offers no surface: %s\n", SDL_GetError());
        return false;
    }
    VkApplicationInfo const app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "reforged-nx",
                                    .pEngineName = "Open Work Work", .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                  .enabledExtensionCount = count, .ppEnabledExtensionNames = names };
    char const *const validation = "VK_LAYER_KHRONOS_validation";
    char const *const wanted = SDL_getenv("BZ_VK_VALIDATE");
    if (wanted && atoi(wanted)) info.enabledLayerCount = 1, info.ppEnabledLayerNames = &validation;
    VkResult result = vkCreateInstance(&info, NULL, &vkr.instance);
    if (result == VK_ERROR_LAYER_NOT_PRESENT) {
        fprintf(stderr, "Vulkan: no validation layer is installed; going on without\n");
        info.enabledLayerCount = 0;
        result = vkCreateInstance(&info, NULL, &vkr.instance);
    }
    if (result != VK_SUCCESS) { fprintf(stderr, "Vulkan: vkCreateInstance failed (%d)\n", result); return false; }
    if (!SDL_Vulkan_CreateSurface(window, vkr.instance, &vkr.surface)) {
        fprintf(stderr, "Vulkan: no surface for the window: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

/* The queue family of `gpu` that draws and shows; -1 for none. */
static int32_t QueueFamily(VkPhysicalDevice gpu) {
    VkQueueFamilyProperties families[16];
    uint32_t count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
    FOR_LOOP(i, count) {
        VkBool32 shows = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, vkr.surface, &shows);
        if (shows && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) return (int32_t)i;
    }
    return -1;
}

/* A discrete card before an integrated one before a software one; 0 for a device that cannot run this. */
static int DeviceRank(VkPhysicalDevice gpu) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    if (props.apiVersion < VK_API_VERSION_1_3 || QueueFamily(gpu) < 0) return 0;
    switch (props.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 4;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 3;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
        default: return 1;
    }
}

static VkFormat DepthFormat(void) {
    static VkFormat const formats[] = { VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT };
    VkFormatFeatureFlags const need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    FOR_LOOP(i, 3) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(vkr.gpu, formats[i], &props);
        if ((props.optimalTilingFeatures & need) == need) return formats[i];
    }
    return VK_FORMAT_D16_UNORM;
}

static bool MakeDevice(void) {
    VkPhysicalDevice gpus[8];
    uint32_t count = 8, extensions = 0;
    int best = 0;
    VkResult result = vkEnumeratePhysicalDevices(vkr.instance, &count, gpus);
    FOR_LOOP(i, result < 0 ? 0 : count) {
        int const rank = DeviceRank(gpus[i]);
        if (rank > best) best = rank, vkr.gpu = gpus[i];
    }
    if (!best) {
        fprintf(stderr, "Vulkan: no device with Vulkan 1.3 can draw to the window (%u devices, result %d)\n", count, result);
        return false;
    }
    vkr.family = (uint32_t)QueueFamily(vkr.gpu);
    vkGetPhysicalDeviceProperties(vkr.gpu, &vkr.props);
    vkGetPhysicalDeviceMemoryProperties(vkr.gpu, &vkr.memory);
    vkEnumerateDeviceExtensionProperties(vkr.gpu, NULL, &extensions, NULL);
    VkExtensionProperties *list = calloc(extensions + 1, sizeof(*list));
    if (list) vkEnumerateDeviceExtensionProperties(vkr.gpu, NULL, &extensions, list);
    bool const shows = list && HasExtension(list, extensions, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    free(list);

    VkPhysicalDeviceVulkan13Features has13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    VkPhysicalDeviceVulkan12Features has12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &has13 };
    VkPhysicalDeviceFeatures2 has = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &has12 };
    vkGetPhysicalDeviceFeatures2(vkr.gpu, &has);
    if (!shows || !has13.dynamicRendering || !has13.synchronization2 || !has12.descriptorBindingPartiallyBound) {
        fprintf(stderr, "Vulkan: %s lacks swapchain=%d dynamicRendering=%d synchronization2=%d partiallyBound=%d\n",
                vkr.props.deviceName, shows, has13.dynamicRendering, has13.synchronization2, has12.descriptorBindingPartiallyBound);
        return false;
    }
    vkr.bc = has.features.textureCompressionBC;
    if (!has.features.samplerAnisotropy) vkr.props.limits.maxSamplerAnisotropy = 1;

    float const priority = 1;
    char const *const names[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkPhysicalDeviceVulkan13Features use13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                               .dynamicRendering = VK_TRUE, .synchronization2 = VK_TRUE };
    VkPhysicalDeviceVulkan12Features use12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &use13,
                                               .descriptorIndexing = has12.descriptorIndexing,
                                               .descriptorBindingPartiallyBound = VK_TRUE };
    VkDeviceQueueCreateInfo const queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                            .queueFamilyIndex = vkr.family, .queueCount = 1, .pQueuePriorities = &priority };
    VkDeviceCreateInfo const info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &use12,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue, .enabledExtensionCount = 1, .ppEnabledExtensionNames = names,
        .pEnabledFeatures = &(VkPhysicalDeviceFeatures){ .samplerAnisotropy = has.features.samplerAnisotropy,
                                                         .textureCompressionBC = has.features.textureCompressionBC } };
    result = vkCreateDevice(vkr.gpu, &info, NULL, &vkr.device);
    if (result != VK_SUCCESS) { fprintf(stderr, "Vulkan: vkCreateDevice failed (%d)\n", result); return false; }
    vkGetDeviceQueue(vkr.device, vkr.family, 0, &vkr.queue);
    vkr.depth_format = DepthFormat();
    return true;
}

static VkPresentModeKHR PresentMode(void) {
    VkPresentModeKHR modes[8];
    uint32_t count = 8;
    if (vkr.interval) return VK_PRESENT_MODE_FIFO_KHR;
    vkGetPhysicalDeviceSurfacePresentModesKHR(vkr.gpu, vkr.surface, &count, modes);
    FOR_LOOP(i, count) if (modes[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) return modes[i];
    FOR_LOOP(i, count) if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) return modes[i];
    return VK_PRESENT_MODE_FIFO_KHR;
}

static void DropSwapchain(VkSwapchainKHR swapchain) {
    FOR_LOOP(i, vkr.num_swap) vkDestroySemaphore(vkr.device, vkr.swap_ready[i], NULL);
    vkr.num_swap = 0;
    if (swapchain) vkDestroySwapchainKHR(vkr.device, swapchain, NULL);
}

/* False while the window has no size to show a picture in. */
static bool MakeSwapchain(void) {
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR formats[64], format;
    uint32_t count = 64;
    int w = 0, h = 0;
    vkDeviceWaitIdle(vkr.device);
    VKR_Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vkr.gpu, vkr.surface, &caps), "surface capabilities");
    vkGetPhysicalDeviceSurfaceFormatsKHR(vkr.gpu, vkr.surface, &count, formats);
    if (!count) return false;
    format = formats[0];
    FOR_LOOP(i, count) /* the renderer writes finished colours, so a format that would encode them again is wrong */
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM || formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) { format = formats[i]; break; }
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) {
        SDL_Vulkan_GetDrawableSize(vkr.window, &w, &h);
        size.width = MAX(caps.minImageExtent.width, MIN(caps.maxImageExtent.width, (uint32_t)MAX(w, 0)));
        size.height = MAX(caps.minImageExtent.height, MIN(caps.maxImageExtent.height, (uint32_t)MAX(h, 0)));
    }
    if (!size.width || !size.height) return false;
    uint32_t images = MAX(caps.minImageCount, 3);
    if (caps.maxImageCount) images = MIN(images, caps.maxImageCount);
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) alpha = caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha;
    VkSwapchainKHR const old = vkr.swapchain;
    VKR_Check(vkCreateSwapchainKHR(vkr.device, &(VkSwapchainCreateInfoKHR){
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = vkr.surface, .minImageCount = images,
        .imageFormat = format.format, .imageColorSpace = format.colorSpace, .imageExtent = size, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT, .preTransform = caps.currentTransform, .compositeAlpha = alpha,
        .presentMode = PresentMode(), .clipped = VK_TRUE, .oldSwapchain = old }, NULL, &vkr.swapchain), "vkCreateSwapchainKHR");
    DropSwapchain(old);
    count = VKR_SWAP_MAX;
    VKR_Check(vkGetSwapchainImagesKHR(vkr.device, vkr.swapchain, &count, vkr.swap_images), "vkGetSwapchainImagesKHR");
    vkr.num_swap = count;
    FOR_LOOP(i, count)
        VKR_Check(vkCreateSemaphore(vkr.device, &(VkSemaphoreCreateInfo){ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO },
                  NULL, vkr.swap_ready + i), "vkCreateSemaphore");
    vkr.swap_format = format.format, vkr.swap_size = size, vkr.swap_stale = false;
    fprintf(stderr, "Vulkan: swapchain %ux%u, %u images, format %d, vsync=%d\n", size.width, size.height, count, format.format, vkr.interval);
    return true;
}

/* The picture everything is drawn into, as large as the window; a frame's end copies it to the swapchain. */
void VKR_FitDrawable(void) {
    int w = 0, h = 0;
    VKR_GetDrawableSize(vkr.window, &w, &h);
    if (w <= 0 || h <= 0 || (vkr.color.w == (uint32_t)w && vkr.color.h == (uint32_t)h)) return;
    VKR_EndPass();
    VKR_FreeImage(&vkr.color);
    VKR_FreeImage(&vkr.depth);
    vkr.color = (vkImage_t){ .format = VK_FORMAT_R8G8B8A8_UNORM, .w = (uint32_t)w, .h = (uint32_t)h, .levels = 1 };
    vkr.depth = (vkImage_t){ .format = vkr.depth_format, .w = (uint32_t)w, .h = (uint32_t)h, .levels = 1 };
    VKR_MakeImage(&vkr.color, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VKR_MakeImage(&vkr.depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    vkr.swap_stale = true;
}

static void BeginFrame(void) {
    vkFrame_t *frame = vkr.frame;
    VkCommandBufferBeginInfo const begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                             .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (frame->serial) {
        uint64_t const start = SDL_GetPerformanceCounter();
        VKR_Check(vkWaitForFences(vkr.device, 1, &frame->fence, VK_TRUE, UINT64_MAX), "vkWaitForFences");
        VKR_CountWait(start);
        vkResetFences(vkr.device, 1, &frame->fence);
        vkr.done = MAX(vkr.done, frame->serial);
    }
    VKR_Reclaim(frame);
    vkResetCommandPool(vkr.device, frame->pool, 0);
    vkBeginCommandBuffer(frame->upload, &begin);
    vkBeginCommandBuffer(frame->main, &begin);
    VKR_TimeBegin();
    frame->upload_used = false;
    frame->serial = ++vkr.serial;
    VKR_ForgetDrawState();
}

/* What was drawn goes to the GPU and waits for nothing. `fence` is for the last submission of the frame. */
static void SubmitFrame(VkFence fence) {
    vkFrame_t *frame = vkr.frame;
    VKR_MakeWaitingTextures();
    VKR_EndPass();
    VKR_TimeEnd();
    /* What was copied is there for everything drawn after it. */
    if (frame->upload_used)
        vkCmdPipelineBarrier(frame->upload, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                             &(VkMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                                 .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                                 .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT }, 0, NULL, 0, NULL);
    VKR_Check(vkEndCommandBuffer(frame->upload), "vkEndCommandBuffer");
    VKR_Check(vkEndCommandBuffer(frame->main), "vkEndCommandBuffer");
    VkCommandBuffer const buffers[] = { frame->upload, frame->main };
    VkSubmitInfo const submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = frame->upload_used ? 2 : 1,
                                  .pCommandBuffers = frame->upload_used ? buffers : buffers + 1 };
    VKR_Check(vkQueueSubmit(vkr.queue, 1, &submit, fence), "vkQueueSubmit");
}

void VKR_Flush(void) {
    SubmitFrame(vkr.frame->fence);
    BeginFrame(); /* the same frame: it waits for its own fence */
}

SDL_GLContext VKR_CreateContext(SDL_Window *window) {
    memset(&vkr, 0, sizeof(vkr));
    vkr.window = window;
    vkr.unpack_alignment = 4;
    vkr.state = (vkState_t){ .depth_write = true, .src = GL_ONE, .dst = GL_ZERO, .equation = GL_FUNC_ADD,
                             .depth_func = GL_LESS, .cull_face = GL_BACK, .color_mask = 15 };
    if (!MakeInstance(window) || !MakeDevice()) { VKR_DeleteContext(NULL); SDL_SetError("no Vulkan 1.3 device"); return NULL; }
    FOR_LOOP(i, VKR_FRAMES) {
        vkFrame_t *frame = vkr.frames + i;
        VkCommandBuffer buffers[3];
        frame->ring_head = -1;
        VKR_Check(vkCreateCommandPool(vkr.device, &(VkCommandPoolCreateInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                  .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, .queueFamilyIndex = vkr.family }, NULL, &frame->pool), "vkCreateCommandPool");
        VKR_Check(vkAllocateCommandBuffers(vkr.device, &(VkCommandBufferAllocateInfo){
                  .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = frame->pool,
                  .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 3 }, buffers), "vkAllocateCommandBuffers");
        frame->upload = buffers[0], frame->main = buffers[1], frame->show = buffers[2];
        VKR_Check(vkCreateFence(vkr.device, &(VkFenceCreateInfo){ .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }, NULL, &frame->fence), "vkCreateFence");
        VKR_Check(vkCreateSemaphore(vkr.device, &(VkSemaphoreCreateInfo){ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO },
                  NULL, &frame->acquired), "vkCreateSemaphore");
    }
    vkr.frame = vkr.frames;
    VKR_InitPipelines();
    VKR_InitTimer();
    BeginFrame();
    VKR_FitDrawable();
    int w = 0, h = 0;
    VKR_GetDrawableSize(window, &w, &h);
    vkgl_Viewport(0, 0, w, h);
    vkgl_Scissor(0, 0, w, h);
    return (SDL_GLContext)&vkr;
}

void VKR_DeleteContext(SDL_GLContext context) {
    (void)context;
    if (vkr.device) {
        vkDeviceWaitIdle(vkr.device);
        if (vkr.frame) {
            VKR_SavePipelines();
            VKR_ShutdownTextures();
            VKR_ShutdownBuffers();
            VKR_ShutdownPrograms();
            VKR_ShutdownPipelines();
            VKR_FreeImage(&vkr.color);
            VKR_FreeImage(&vkr.depth);
            vkr.done = UINT64_MAX;
        }
        FOR_LOOP(i, VKR_FRAMES) {
            vkFrame_t *frame = vkr.frames + i;
            if (!frame->pool) continue;
            VKR_Reclaim(frame);
            vkDestroyCommandPool(vkr.device, frame->pool, NULL);
            vkDestroyFence(vkr.device, frame->fence, NULL);
            vkDestroySemaphore(vkr.device, frame->acquired, NULL);
        }
        VKR_ShutdownTextureSets();
        VKR_ShutdownTimer();
        VKR_ShutdownMemory();
        DropSwapchain(vkr.swapchain);
        vkDestroyDevice(vkr.device, NULL);
    }
    if (vkr.surface) vkDestroySurfaceKHR(vkr.instance, vkr.surface, NULL);
    if (vkr.instance) vkDestroyInstance(vkr.instance, NULL);
    memset(&vkr, 0, sizeof(vkr));
}

void VKR_GetDrawableSize(SDL_Window *window, int *w, int *h) { SDL_Vulkan_GetDrawableSize(window, w, h); }
int VKR_GetSwapInterval(void) { return vkr.interval; }
int VKR_SetSwapInterval(int interval) {
    vkr.swap_stale |= vkr.interval != interval;
    vkr.interval = interval;
    return 0;
}

/* The index of the swapchain image to show next, or -1 when the window can show none now. */
static int32_t NextSwapImage(void) {
    FOR_LOOP(attempt, 3) {
        uint32_t index = 0;
        if ((!vkr.swapchain || vkr.swap_stale) && !MakeSwapchain()) return -1;
        VkResult const result = vkAcquireNextImageKHR(vkr.device, vkr.swapchain, UINT64_MAX, vkr.frame->acquired, VK_NULL_HANDLE, &index);
        if (result == VK_SUBOPTIMAL_KHR) vkr.swap_stale = true;
        if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) return (int32_t)index;
        if (result != VK_ERROR_OUT_OF_DATE_KHR) VKR_Check(result, "vkAcquireNextImageKHR");
        vkr.swap_stale = true;
    }
    return -1;
}

static void SwapBarrier(VkImage image, VkImageLayout from, VkImageLayout to) {
    bool const first = from == VK_IMAGE_LAYOUT_UNDEFINED;
    vkCmdPipelineBarrier(vkr.frame->show, VK_PIPELINE_STAGE_TRANSFER_BIT,
        first ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1,
        &(VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = first ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = first ? VK_ACCESS_TRANSFER_WRITE_BIT : 0,
            .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } });
}

/* The drawable's rows run bottom to top; the copy to the screen turns them over. It alone waits for an image of the
 * screen to be free, which may take until the next refresh: the picture is drawn by then. */
static void ShowDrawable(uint32_t index) {
    vkFrame_t *frame = vkr.frame;
    VkImage const image = vkr.swap_images[index];
    int const w = (int)vkr.color.w, h = (int)vkr.color.h, sw = (int)vkr.swap_size.width, sh = (int)vkr.swap_size.height;
    VkPipelineStageFlags const stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    vkBeginCommandBuffer(frame->show, &(VkCommandBufferBeginInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                                                  .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT });
    SwapBarrier(image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VKR_BlitImage(frame->show, &vkr.color, (int[]){ 0, h, w, 0 }, image, (int[]){ 0, 0, sw, sh },
                  w == sw && h == sh ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    SwapBarrier(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VKR_Check(vkEndCommandBuffer(frame->show), "vkEndCommandBuffer");
    VKR_Check(vkQueueSubmit(vkr.queue, 1, &(VkSubmitInfo){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
              .pWaitSemaphores = &frame->acquired, .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &frame->show,
              .signalSemaphoreCount = 1, .pSignalSemaphores = &vkr.swap_ready[index] }, frame->fence), "vkQueueSubmit");
    VkResult const result = vkQueuePresentKHR(vkr.queue, &(VkPresentInfoKHR){ .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1, .pWaitSemaphores = &vkr.swap_ready[index], .swapchainCount = 1,
        .pSwapchains = &vkr.swapchain, .pImageIndices = &index });
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) vkr.swap_stale = true;
    else VKR_Check(result, "vkQueuePresentKHR");
}

static bool hold_picture;
void VKR_HoldPicture(bool hold) { hold_picture = hold; }

void VKR_SwapWindow(SDL_Window *window) {
    (void)window;
    SubmitFrame(VK_NULL_HANDLE);
    uint64_t const start = SDL_GetPerformanceCounter();
    int32_t const index = hold_picture ? -1 : NextSwapImage();
    if (index >= 0) ShowDrawable((uint32_t)index), VKR_CountWait(start); /* some systems wait where it is shown */
    else VKR_Check(vkQueueSubmit(vkr.queue, 0, NULL, vkr.frame->fence), "vkQueueSubmit");
    vkr.frame = vkr.frames + (vkr.frame - vkr.frames + 1) % VKR_FRAMES;
    BeginFrame();
    VKR_FitDrawable();
    VKR_KeepPipelines();
}

SDL_bool VKR_ExtensionSupported(char const *name) {
    for (GLuint i = 0; vkgl_GetStringi(GL_EXTENSIONS, i); i++)
        if (!strcmp((char const *)vkgl_GetStringi(GL_EXTENSIONS, i), name)) return SDL_TRUE;
    return SDL_FALSE;
}
#endif
