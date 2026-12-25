/* vk_pipeline.c - pipelines, made when a program first meets a vertex layout and blending, and kept on disk. */
#ifdef BZ_VULKAN
#include "vk_local.h"

#define PIPELINE_SLOTS 1024 // open addressing; a long match meets about a hundred

static struct { vkPipelineKey_t key; VkPipeline pipeline; } slots[PIPELINE_SLOTS];
static uint32_t num_pipelines;

#define CACHE_QUIET_MS 5000  // no new pipeline for this long, before the file is written
#define CACHE_EVERY_MS 60000 // and no more often than this
#define CACHE_ROOM (1 << 20)  // for pipelines made between asking for the size and for the data
static struct {
    SDL_Thread *writer;
    uint32_t saved, made_at, saved_at; /* pipelines in the file; SDL_GetTicks of the last one made and of the last write */
    size_t read;                       /* bytes the file had at the start */
    bool warmed;                       /* the cache got more from vk_known.c than was read */
    double total_ms, longest_ms;
} keep;

static VkBlendFactor Factor(GLenum factor) {
    switch (factor) {
        case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
        case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
        case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
        case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
        case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
        case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        default: return VK_BLEND_FACTOR_ONE;
    }
}

VkResult VKR_MakePipeline(vkPipelineKey_t const *key, vkForm_t const *form, uint32_t wanted, VkShaderModule const *modules, VkPipeline *out) {
    VkVertexInputAttributeDescription attribs[VKR_ATTRIBS];
    VkVertexInputBindingDescription bindings[VKR_ATTRIBS];
    uint32_t num_attribs = 0, num_bindings = 0, used = 0;
    FOR_LOOP(i, VKR_ATTRIBS) {
        if (!(wanted & (1u << i))) continue;
        bool const has = form->mask & (1u << i);
        uint32_t const binding = has ? form->binding[i] : VKR_CONSTANT_BINDING;
        attribs[num_attribs++] = (VkVertexInputAttributeDescription){ i, binding, has ? form->format[i] : VK_FORMAT_R32G32B32A32_SFLOAT, has ? form->offset[i] : 0 };
        if (!(used & (1u << binding)))
            bindings[num_bindings++] = (VkVertexInputBindingDescription){ binding, has ? form->stride[binding] : 0, VK_VERTEX_INPUT_RATE_VERTEX };
        used |= 1u << binding;
    }
    VkPipelineShaderStageCreateInfo const stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = modules[0], .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = modules[1], .pName = "main" } };
    static VkDynamicState const dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY };
    VkBlendOp const op = key->equation == GL_MAX ? VK_BLEND_OP_MAX : VK_BLEND_OP_ADD;
    VkBlendFactor const src = Factor(key->src), dst = Factor(key->dst);
    VkPipelineColorBlendAttachmentState const blend = { .blendEnable = key->blend, .srcColorBlendFactor = src, .dstColorBlendFactor = dst,
        .colorBlendOp = op, .srcAlphaBlendFactor = src, .dstAlphaBlendFactor = dst, .alphaBlendOp = op, .colorWriteMask = key->mask };
    VkFormat const color = (VkFormat)key->color;
    VkPipelineRenderingCreateInfo const target = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = color != VK_FORMAT_UNDEFINED, .pColorAttachmentFormats = &color, .depthAttachmentFormat = (VkFormat)key->depth };
    /* OpenGL's fronts turn counterclockwise with y up. Rows are kept in OpenGL's order here, and Vulkan judges with y
     * down, so the same triangles turn clockwise. */
    VkGraphicsPipelineCreateInfo const info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &target,
        .stageCount = 2, .pStages = stages,
        .pVertexInputState = &(VkPipelineVertexInputStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = num_bindings, .pVertexBindingDescriptions = bindings,
            .vertexAttributeDescriptionCount = num_attribs, .pVertexAttributeDescriptions = attribs },
        .pInputAssemblyState = &(VkPipelineInputAssemblyStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = key->lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST },
        .pViewportState = &(VkPipelineViewportStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 },
        .pRasterizationState = &(VkPipelineRasterizationStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL, .frontFace = VK_FRONT_FACE_CLOCKWISE, .lineWidth = 1 },
        .pMultisampleState = &(VkPipelineMultisampleStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT, .alphaToCoverageEnable = key->coverage },
        .pDepthStencilState = &(VkPipelineDepthStencilStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO },
        .pColorBlendState = &(VkPipelineColorBlendStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .attachmentCount = color != VK_FORMAT_UNDEFINED, .pAttachments = &blend },
        .pDynamicState = &(VkPipelineDynamicStateCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .dynamicStateCount = sizeof(dynamic) / sizeof(*dynamic), .pDynamicStates = dynamic },
        .layout = vkr.layout };
    return vkCreateGraphicsPipelines(vkr.device, vkr.cache, 1, &info, NULL, out);
}

static VkPipeline MakePipeline(vkProgram_t const *program, vkPipelineKey_t const *key) {
    VkPipeline pipeline = VK_NULL_HANDLE;
    uint64_t const start = SDL_GetPerformanceCounter();
    VKR_Check(VKR_MakePipeline(key, VKR_Form(key->form), program->stage[0]->attribs, program->module, &pipeline), "vkCreateGraphicsPipelines");
    double const ms = (double)(SDL_GetPerformanceCounter() - start) * 1000.0 / (double)SDL_GetPerformanceFrequency();
    keep.total_ms += ms, keep.longest_ms = MAX(keep.longest_ms, ms), keep.made_at = SDL_GetTicks();
    num_pipelines++;
    VKR_RecordPipeline(key, VKR_Form(key->form));
    return pipeline;
}

VkPipeline VKR_Pipeline(vkProgram_t const *program, uint32_t form, GLenum mode, VkFormat color, VkFormat depth) {
    vkState_t const *s = &vkr.state;
    vkPipelineKey_t key;
    memset(&key, 0, sizeof(key)); /* keys are compared byte by byte */
    key.vertex = (uint16_t)(program->stage[0] - vkr_stages), key.fragment = (uint16_t)(program->stage[1] - vkr_stages);
    key.form = (uint16_t)form;
    key.lines = mode == GL_LINES || mode == GL_LINE_STRIP;
    key.mask = s->color_mask, key.coverage = s->coverage;
    key.color = color, key.depth = depth;
    if (s->blend) key.blend = 1, key.src = (uint16_t)s->src, key.dst = (uint16_t)s->dst, key.equation = (uint16_t)s->equation;
    uint32_t i = (uint32_t)VKR_Hash(&key, sizeof(key), VKR_HASH_SEED) % PIPELINE_SLOTS;
    while (slots[i].pipeline && memcmp(&slots[i].key, &key, sizeof(key))) i = (i + 1) % PIPELINE_SLOTS;
    if (!slots[i].pipeline) {
        if (num_pipelines >= PIPELINE_SLOTS - 1) VKR_Check(VK_ERROR_TOO_MANY_OBJECTS, "the pipeline table");
        slots[i].key = key;
        slots[i].pipeline = MakePipeline(program, &key);
    }
    return slots[i].pipeline;
}

/* BZ_VK_CACHE names the file; without it every start compiles its pipelines anew. The driver checks what it reads. */
static cstring_t CachePath(void) { return SDL_getenv("BZ_VK_CACHE"); }

static void *ReadCache(size_t *size) {
    cstring_t const path = CachePath();
    FILE *file = path && *path ? fopen(path, "rb") : NULL;
    void *data = NULL;
    *size = 0;
    if (!file) return NULL;
    fseek(file, 0, SEEK_END);
    long const length = ftell(file);
    rewind(file);
    if (length > 0 && length < (64 << 20) && (data = malloc((size_t)length))) *size = fread(data, 1, (size_t)length, file);
    fclose(file);
    return data;
}

/* The whole file is written beside the old one first, so a game closed while it writes leaves one or the other. */
static int WriteCache(void *unused) {
    cstring_t const path = CachePath();
    char part[1024];
    size_t size = 0;
    void *data = NULL;
    (void)unused;
    snprintf(part, sizeof(part), "%s.part", path);
    if (vkGetPipelineCacheData(vkr.device, vkr.cache, &size, NULL) == VK_SUCCESS && size) data = malloc(size += CACHE_ROOM);
    if (data && vkGetPipelineCacheData(vkr.device, vkr.cache, &size, data) == VK_SUCCESS) {
        FILE *file = fopen(part, "wb");
        bool const whole = file && fwrite(data, 1, size, file) == size;
        if (file && !fclose(file) && whole) {
            remove(path); /* a card's file system does not rename over a file */
            rename(part, path);
        }
    }
    free(data);
    return 0;
}

static bool CacheIsBehind(void) {
    cstring_t const path = CachePath();
    return path && *path && vkr.cache && (keep.saved != num_pipelines || keep.warmed);
}

static void NotePipelines(void) {
    fprintf(stderr, "[vk] %u pipelines made in %.0f ms, the longest in %.0f ms\n", num_pipelines, keep.total_ms, keep.longest_ms);
    keep.saved = num_pipelines, keep.warmed = false;
    keep.saved_at = SDL_GetTicks();
}

/* Called every frame. A console's game is mostly closed from outside, with no last word, so what was compiled is written
 * down while it runs: once nothing new came for some seconds, and off this thread. */
void VKR_KeepPipelines(void) {
    uint32_t const now = SDL_GetTicks();
    size_t size = 0;
    if (VKR_PipelinesWarmed() && vkGetPipelineCacheData(vkr.device, vkr.cache, &size, NULL) == VK_SUCCESS)
        keep.warmed = size > keep.read;
    if (!CacheIsBehind() || now - keep.made_at < CACHE_QUIET_MS || (keep.saved && now - keep.saved_at < CACHE_EVERY_MS)) return;
    if (keep.writer) SDL_WaitThread(keep.writer, NULL); /* a minute old: long done */
    NotePipelines();
    keep.writer = SDL_CreateThread(WriteCache, "pipelines", NULL);
}

void VKR_SavePipelines(void) {
    VKR_StopWarming();
    if (keep.writer) SDL_WaitThread(keep.writer, NULL);
    keep.writer = NULL;
    if (!CacheIsBehind()) return;
    NotePipelines();
    WriteCache(NULL);
}

void VKR_InitPipelines(void) {
    size_t size = 0;
    void *data = ReadCache(&size);
    VkPipelineCacheCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = size, .pInitialData = data };
    if (vkCreatePipelineCache(vkr.device, &info, NULL, &vkr.cache) != VK_SUCCESS) {
        info.initialDataSize = size = 0;
        VKR_Check(vkCreatePipelineCache(vkr.device, &info, NULL, &vkr.cache), "vkCreatePipelineCache");
    }
    free(data);

    VkDescriptorSetLayoutBinding block = { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL_GRAPHICS, NULL };
    VkDescriptorSetLayoutBinding units[VKR_UNITS];
    VkDescriptorBindingFlags flags[VKR_UNITS];
    FOR_LOOP(i, VKR_UNITS) {
        units[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_ALL_GRAPHICS, NULL };
        flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    VkDescriptorSetLayoutBindingFlagsCreateInfo const partial = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                                  .bindingCount = VKR_UNITS, .pBindingFlags = flags };
    VkDescriptorSetLayoutCreateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &block };
    VKR_Check(vkCreateDescriptorSetLayout(vkr.device, &set, NULL, vkr.set_layouts), "vkCreateDescriptorSetLayout");
    vkr.set_layouts[1] = vkr.set_layouts[0];
    set.pNext = &partial, set.bindingCount = VKR_UNITS, set.pBindings = units;
    VKR_Check(vkCreateDescriptorSetLayout(vkr.device, &set, NULL, vkr.set_layouts + 2), "vkCreateDescriptorSetLayout");
    VKR_Check(vkCreatePipelineLayout(vkr.device, &(VkPipelineLayoutCreateInfo){ .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
              .setLayoutCount = 3, .pSetLayouts = vkr.set_layouts }, NULL, &vkr.layout), "vkCreatePipelineLayout");
    VKR_AllocSpan(16, false, &vkr.constants);
    memcpy(vkr.constants.map, (float[]){ 0, 0, 0, 1 }, 16);
    keep.read = size;
    VKR_WarmPipelines();
}

void VKR_ShutdownPipelines(void) {
    FOR_LOOP(i, PIPELINE_SLOTS) if (slots[i].pipeline) vkDestroyPipeline(vkr.device, slots[i].pipeline, NULL);
    memset(slots, 0, sizeof(slots));
    num_pipelines = 0;
    memset(&keep, 0, sizeof(keep));
    vkDestroyPipelineLayout(vkr.device, vkr.layout, NULL);
    vkDestroyDescriptorSetLayout(vkr.device, vkr.set_layouts[0], NULL);
    vkDestroyDescriptorSetLayout(vkr.device, vkr.set_layouts[2], NULL);
    vkDestroyPipelineCache(vkr.device, vkr.cache, NULL);
}
#endif
