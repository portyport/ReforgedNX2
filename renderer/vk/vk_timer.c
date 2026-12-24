/* vk_timer.c - how long the graphics chip works on a frame: a time stamp where its commands begin and one before the copy
 * to the screen, which waits for the display. Read when the frame's fence is through, so nothing waits for them. */
#ifdef BZ_VULKAN
#include "vk_local.h"
#include "../../client/frame_stats.h"

#define TIME_STAMPS 48 // of a frame; the parts it is drawn in begin at one each, the last ends the frame

static struct {
    VkQueryPool pool;
    uint8_t part[VKR_FRAMES][TIME_STAMPS]; /* what begins at each stamp */
    uint32_t stamps[VKR_FRAMES];
    float parts[FRAME_PARTS];
    uint64_t memory; /* SDL's ticks, since VKR_TakeMemoryMs */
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
                          .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = TIME_STAMPS * VKR_FRAMES }, NULL, &timer.pool) != VK_SUCCESS)
        timer.pool = VK_NULL_HANDLE;
}

/* The frame's own buffers are free again and its new main one has just begun. */
void VKR_TimeBegin(void) {
    uint32_t const slot = (uint32_t)(vkr.frame - vkr.frames);
    uint32_t const count = timer.stamps[slot];
    uint64_t at[TIME_STAMPS];
    if (!timer.pool) return;
    if (timer.ended[slot] && vkGetQueryPoolResults(vkr.device, timer.pool, TIME_STAMPS * slot, count, sizeof(at), at, sizeof(*at),
                                                   VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        /* The chip starts on a frame while it still finishes the one before: that time is not this one's. */
        uint64_t const last = at[count - 1] & timer.mask, start = MAX(at[0] & timer.mask, MIN(timer.last_end, last));
        uint64_t from = start; /* `last` is not `end`: FOR_LOOP has a variable of that name */
        memset(timer.parts, 0, sizeof(timer.parts));
        FOR_LOOP(i, count - 1) {
            uint64_t const to = MIN(last, MAX(from, at[i + 1] & timer.mask));
            timer.parts[timer.part[slot][i]] += (float)((double)(to - from) * vkr.props.limits.timestampPeriod / 1e6);
            from = to;
        }
        timer.ms = (float)((double)(last - start) * vkr.props.limits.timestampPeriod / 1e6);
        timer.last_end = last;
    }
    vkCmdResetQueryPool(vkr.frame->main, timer.pool, TIME_STAMPS * slot, TIME_STAMPS);
    vkCmdWriteTimestamp(vkr.frame->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timer.pool, TIME_STAMPS * slot);
    timer.begun[slot] = true, timer.ended[slot] = false, timer.part[slot][0] = 0, timer.stamps[slot] = 1;
}

/* Of the parts a frame is drawn in, `part` begins: when the chip is through with what came before. */
void VKR_TimePart(uint32_t part) {
    uint32_t const slot = (uint32_t)(vkr.frame - vkr.frames), at = timer.stamps[slot];
    if (!timer.begun[slot] || timer.ended[slot] || at >= TIME_STAMPS - 1 || part >= FRAME_PARTS || timer.part[slot][at - 1] == part) return;
    vkCmdWriteTimestamp(vkr.frame->main, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, TIME_STAMPS * slot + at);
    timer.part[slot][at] = (uint8_t)part, timer.stamps[slot]++;
}

float const *VKR_PartsMs(void) { return timer.parts; }

/* Between passes. The first call of a submission counts. */
void VKR_TimeEnd(void) {
    uint32_t const slot = (uint32_t)(vkr.frame - vkr.frames);
    if (!timer.begun[slot] || timer.ended[slot]) return;
    vkCmdWriteTimestamp(vkr.frame->main, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, TIME_STAMPS * slot + timer.stamps[slot]);
    timer.ended[slot] = true, timer.stamps[slot]++;
}

/* Of the last frame that is through; 0 when the chip has no clock for it. */
float VKR_FrameMs(void) { return timer.ms; }

/* The wait that began at `start` is over. */
void VKR_CountWait(uint64_t start) { timer.waited += SDL_GetPerformanceCounter() - start; }

/* The device took from `start` until now to give memory or to take it back. */
void VKR_CountMemory(uint64_t start) { timer.memory += SDL_GetPerformanceCounter() - start; }

float VKR_TakeMemoryMs(void) {
    float const ms = (float)(1000.0 * (double)timer.memory / (double)SDL_GetPerformanceFrequency());
    timer.memory = 0;
    return ms;
}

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
