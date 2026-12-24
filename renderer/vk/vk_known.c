/* vk_known.c - the pipelines that games were seen to need, compiled beside the menu into the cache of the driver, so
 * that the first battle after a start without a cache file does not stop for each of them.
 *
 * BZ_VK_RECORD names a file that gets a line for every pipeline made while drawing; tools/nx/known_pipelines.py merges
 * such files into vk_known.inc. */
#ifdef BZ_VULKAN
#include "vk_local.h"

typedef struct {
    cstring_t vertex, fragment; /* the stages' names: a list older than the shaders is no use, and no harm */
    vkPipelineKey_t key;
    vkForm_t form;
} known_t;
static known_t const known[] = {
#include "vk_known.inc"
    { 0 } /* the end */
};
#define NUM_KNOWN (sizeof(known) / sizeof(*known) - 1)

static struct {
    SDL_Thread *thread;
    SDL_atomic_t stop, done;
    uint32_t made;
    double ms;
} warm;

static bool SameStages(known_t const *entry) {
    return entry->key.vertex < vkr_num_stages && entry->key.fragment < vkr_num_stages &&
           !strcmp(vkr_stages[entry->key.vertex].name, entry->vertex) && !strcmp(vkr_stages[entry->key.fragment].name, entry->fragment);
}

/* A picture format of the machine that made the list may be missing here. */
static bool HasFormats(vkPipelineKey_t const *key) {
    VkFormatProperties color = { 0 }, depth = { 0 };
    if (key->color) vkGetPhysicalDeviceFormatProperties(vkr.gpu, (VkFormat)key->color, &color);
    if (key->depth) vkGetPhysicalDeviceFormatProperties(vkr.gpu, (VkFormat)key->depth, &depth);
    return (!key->color || (color.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) &&
           (!key->depth || (depth.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
}

/* The drawing thread makes its own pipelines, which the cache then answers at once. These are only for the cache. */
static int Warm(void *unused) {
    uint64_t const start = SDL_GetPerformanceCounter();
    (void)unused;
    for (uint32_t i = 0; i < NUM_KNOWN && !SDL_AtomicGet(&warm.stop); i++) {
        if (!SameStages(known + i) || !HasFormats(&known[i].key)) continue;
        vkStage_t const *stages[2] = { vkr_stages + known[i].key.vertex, vkr_stages + known[i].key.fragment };
        VkShaderModule modules[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
        VkPipeline pipeline = VK_NULL_HANDLE;
        bool ready = true;
        FOR_LOOP(k, 2) ready = ready && vkCreateShaderModule(vkr.device, &(VkShaderModuleCreateInfo){
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = stages[k]->bytes, .pCode = stages[k]->code }, NULL, modules + k) == VK_SUCCESS;
        if (ready && VKR_MakePipeline(&known[i].key, &known[i].form, stages[0]->attribs, modules, &pipeline) == VK_SUCCESS) warm.made++;
        vkDestroyPipeline(vkr.device, pipeline, NULL);
        FOR_LOOP(k, 2) vkDestroyShaderModule(vkr.device, modules[k], NULL);
    }
    warm.ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    SDL_AtomicSet(&warm.done, 1);
    return 0;
}

/* Without a file to keep them in, every start would compile them all. */
void VKR_WarmPipelines(void) {
    cstring_t const path = SDL_getenv("BZ_VK_CACHE");
    memset(&warm, 0, sizeof(warm));
    if (NUM_KNOWN && path && *path) warm.thread = SDL_CreateThread(Warm, "pipelines ahead", NULL);
}

/* True once, when the thread has come to its end. */
bool VKR_PipelinesWarmed(void) {
    if (!warm.thread || !SDL_AtomicGet(&warm.done)) return false;
    SDL_WaitThread(warm.thread, NULL);
    warm.thread = NULL;
    fprintf(stderr, "[vk] %u of %u known pipelines made ahead in %.0f ms\n", warm.made, (uint32_t)NUM_KNOWN, warm.ms);
    return true;
}

void VKR_StopWarming(void) {
    SDL_AtomicSet(&warm.stop, 1);
    if (warm.thread) SDL_WaitThread(warm.thread, NULL);
    warm.thread = NULL;
}

void VKR_RecordPipeline(vkPipelineKey_t const *key, vkForm_t const *form) {
    cstring_t const path = SDL_getenv("BZ_VK_RECORD");
    FILE *file = path && *path ? fopen(path, "ab") : NULL;
    if (!file) return;
    fprintf(file, "{ \"%s\", \"%s\", { .vertex = %u, .fragment = %u, .src = %u, .dst = %u, .equation = %u, .lines = %u, .blend = %u, .mask = %u, "
            ".coverage = %u, .color = %u, .depth = %u }, { .mask = %u", vkr_stages[key->vertex].name, vkr_stages[key->fragment].name,
            key->vertex, key->fragment, key->src, key->dst, key->equation, key->lines, key->blend, key->mask, key->coverage, key->color, key->depth, form->mask);
    FOR_LOOP(i, VKR_ATTRIBS) if (form->mask & (1u << i))
        fprintf(file, ", .binding[%u] = %u, .offset[%u] = %u, .format[%u] = %u, .stride[%u] = %u", i, form->binding[i], i, form->offset[i],
                i, form->format[i], form->binding[i], form->stride[form->binding[i]]);
    fprintf(file, " } },\n");
    fclose(file);
}
#endif
