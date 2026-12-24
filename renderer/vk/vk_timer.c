/* vk_timer.c - how long the graphics chip works on a frame: a time stamp where its commands begin and one before the copy
 * to the screen, which waits for the display. Read when the frame's fence is through, so nothing waits for them. */
#ifdef BZ_VULKAN
#include "vk_local.h"

static struct {
    VkQueryPool pool;
    uint64_t mask, last_end; /* the bits of a stamp that count; where the last frame read ended */
    bool begun[VKR_FRAMES], ended[VKR_FRAMES];
    float ms;
    uint64_t waited; /* SDL's ticks, since VKR_TakeWaitMs */
} timer;

void VKR_InitTimer(void) {
    VkQueueFamilyProperties families[16];
    uint32_t count = 16;
    memset(&timer, 0, sizeof(timer));
    vkGetPhysicalDeviceQueueFamilyProperties(vkr.gpu, &count, families);
    uint32_t const bits = vkr.family < count ? families[vkr.family].timestampValidBits : 0;
    if (!bits || vkr.props.limits.timestampPeriod <= 0) return;
    timer.mask = bits >= 64 ? UINT64_MAX : (1ull << bits) - 1;
    if (vkCreateQueryPool(vkr.device, &(VkQueryPoolCreateInfo){ .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                          .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 * VKR_FRAMES }, NULL, &timer.pool) != VK_SUCCESS)
        timer.pool = VK_NULL_HANDLE;
}

/* The frame's own buffers are free again and its new main one has just begun. */
void VKR_TimeBegin(void) {
    uint32_t const slot = (uint32_t)(vkr.frame - vkr.frames);
    uint64_t at[2];
    if (!timer.pool) return;
    if (timer.ended[slot] && vkGetQueryPoolResults(vkr.device, timer.pool, 2 * slot, 2, sizeof(at), at, sizeof(*at),
                                                   VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        /* The chip starts on a frame while it still finishes the one before: that time is not this one's. */
        uint64_t const end = at[1] & timer.mask, start = MAX(at[0] & timer.mask, MIN(timer.last_end, end));
        timer.ms = (float)((double)(end - start) * vkr.props.limits.timestampPeriod / 1e6);
        timer.last_end = end;
    }
    vkCmdResetQueryPool(vkr.frame->main, timer.pool, 2 * slot, 2);
    vkCmdWriteTimestamp(vkr.frame->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timer.pool, 2 * slot);
    timer.begun[slot] = true, timer.ended[slot] = false;
}

/* Between passes. The first call of a submission counts. */
void VKR_TimeEnd(void) {
    uint32_t const slot = (uint32_t)(vkr.frame - vkr.frames);
    if (!timer.begun[slot] || timer.ended[slot]) return;
    vkCmdWriteTimestamp(vkr.frame->main, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, 2 * slot + 1);
    timer.ended[slot] = true;
}

/* Of the last frame that is through; 0 when the chip has no clock for it. */
float VKR_FrameMs(void) { return timer.ms; }

/* The wait that began at `start` is over. */
void VKR_CountWait(uint64_t start) { timer.waited += SDL_GetPerformanceCounter() - start; }

float VKR_TakeWaitMs(void) {
    float const ms = (float)(1000.0 * (double)timer.waited / (double)SDL_GetPerformanceFrequency());
    timer.waited = 0;
    return ms;
}

void VKR_ShutdownTimer(void) {
    if (timer.pool) vkDestroyQueryPool(vkr.device, timer.pool, NULL);
    memset(&timer, 0, sizeof(timer));
}
#endif
