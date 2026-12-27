/* vk_local.h - what the files of renderer/vk/ share. Everything here belongs to the render thread. */
#ifndef vk_local_h
#define vk_local_h

#include "../r_local.h"
#include <vulkan/vulkan.h>

#define VKR_FRAMES 2            // command buffers in flight: one the GPU draws, one being recorded
#define VKR_UNITS 16            // texture units, the bindings of descriptor set 2
#define VKR_ATTRIBS 16          // vertex attribute locations
#define VKR_CONSTANT_BINDING 15 // vertex binding of an attribute whose array is off: 0, 0, 0, 1
#define VKR_UNIFORM_MAX 16384   // bytes of one uniform block; the least a Vulkan device must allow
#define VKR_MIPS 15             // mip levels of a 16384 texel side
#define VKR_SWAP_MAX 8          // swapchain images

/* A range of memory: host-visible, or the GPU's own, which has no `map`. `slab` and `kind` return it to where it came from. */
typedef struct {
    VkBuffer buffer;
    VkDeviceSize offset;
    uint8_t *map;
    uint32_t size;
    int32_t slab, kind;
} vkSpan_t;

typedef struct { VkDeviceMemory memory; VkDeviceSize offset, size; int32_t block; } vkImageMemory_t;

typedef struct {
    VkImage image;
    VkImageView view, target; /* every mip for sampling, the first one for drawing into */
    vkImageMemory_t memory;
    VkFormat format;
    VkImageAspectFlags aspect;
    VkImageLayout layout;     /* between passes and copies */
    uint32_t made;            /* its number among all images made: a view's handle may come back for another picture */
    uint32_t w, h, levels, layers; /* layers: 6 of a cube, 0 or 1 otherwise */
    uint64_t used;            /* the submission that last drew with it */
} vkImage_t;

/* What a level of a texture waits with until its picture is made: the number of levels is known only then. */
typedef struct { vkSpan_t data; uint32_t w, h; } vkLevel_t;

typedef struct {
    bool live;
    vkImage_t image;
    VkFormat format;
    vkLevel_t *waiting;       /* VKR_MIPS of them a face */
    bool cube;
    uint32_t waiting_mask;
    bool queued;              /* on vkr.queue_textures */
    bool grows;               /* VKR_TextureGrows */
    GLenum min_filter, mag_filter, wrap_s, wrap_t;
    float anisotropy;
    int max_level;
    VkSampler sampler;        /* null after a parameter changed */
} vkTexture_t;

typedef struct {
    bool live;
    vkSpan_t span;
    uint32_t size;
    uint64_t used, written;   /* the submissions that last read it and that last copied into it */
    bool fixed;               /* written once and drawn often: lies in the GPU's own memory */
} vkBuffer_t;

typedef struct { bool on, norm; uint8_t size; GLenum type; uint32_t stride, offset; GLuint buffer; } vkAttrib_t;

typedef struct {
    bool live, dirty;
    vkAttrib_t attribs[VKR_ATTRIBS];
    GLuint elements;
    struct vkLayout_s *layout; /* made when first drawn with after a change */
} vkArray_t;

typedef struct { bool live; GLuint color, depth_texture, depth_buffer; } vkTarget_t;

/* The vertex input half of a pipeline, and the buffers a vertex array fills it with. */
typedef struct {
    uint32_t mask;
    uint8_t binding[VKR_ATTRIBS];
    uint16_t offset[VKR_ATTRIBS];
    VkFormat format[VKR_ATTRIBS];
    uint32_t stride[VKR_ATTRIBS]; /* of a binding */
} vkForm_t;

typedef struct {
    uint16_t vertex, fragment, form;  /* indices of vkr_stages and of the vertex forms */
    uint16_t src, dst, equation;
    uint8_t lines, blend, mask, coverage;
    uint32_t color, depth;            /* VkFormat of the target's pictures */
} vkPipelineKey_t;
typedef struct vkLayout_s {
    uint32_t form, bindings;
    struct { GLuint buffer; uint32_t base; } binding[VKR_ATTRIBS];
} vkLayout_t;

/* One stage of a program as tools/nx/vkbake.c wrote it. */
enum { VKR_BLOCK_SMALL, VKR_BLOCK_LARGE, VKR_BLOCK_SAMPLER }; /* the descriptor set too */
typedef struct {
    char const *name;
    uint8_t block, components, columns; /* of a sampler: its unit binding is `offset` */
    uint16_t count;
    uint32_t offset, stride;            /* bytes; from one array element, or matrix, to the next */
} vkUniform_t;
typedef struct {
    uint64_t hash;                      /* of the GLSL the renderer hands over */
    char const *name;
    uint32_t const *code;
    uint32_t bytes;
    vkUniform_t const *uniforms;
    uint32_t num_uniforms, attribs, small, large, samplers;
} vkStage_t;
extern vkStage_t const vkr_stages[];
extern uint32_t const vkr_num_stages;
uint64_t VKR_Hash(void const *data, size_t size, uint64_t seed);
#define VKR_HASH_SEED 14695981039346656037ull // FNV-1a, 64 bits

typedef struct {
    bool live, linked;
    GLuint shader[2];
    vkStage_t const *stage[2];
    VkShaderModule module[2];
    uint8_t *data[2];                   /* the two uniform blocks as last set */
    uint32_t filled[2];                 /* bytes of each that have been set */
    bool dirty[2];
    VkDescriptorSet set[2];             /* where the blocks were last copied, in submission `copied` */
    uint32_t at[2];
    uint64_t copied;
    bool one_large;                     /* the large block is one array, copied as far as it was filled */
    int32_t units[VKR_UNITS];
} vkProgram_t;

typedef struct {
    VkCommandPool pool;
    VkCommandBuffer upload, main, show; /* submitted in this order; the last is the copy to the screen */
    bool upload_used;
    VkFence fence;
    VkSemaphore acquired;
    int32_t ring_head;                  /* chunks of the transient ring this frame took */
    uint64_t serial;
} vkFrame_t;

typedef struct {
    bool blend, depth_test, depth_write, cull, offset_fill, scissor, coverage;
    GLenum src, dst, equation, depth_func, cull_face;
    uint8_t color_mask;
    float offset_factor, offset_units;
    int viewport[4], clip[4];
    float clear[4];
} vkState_t;

extern struct vkr_s {
    VkInstance instance;
    VkPhysicalDevice gpu;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties memory;
    bool bc;                            /* block-compressed textures */
    SDL_Window *window;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat swap_format, depth_format;
    VkExtent2D swap_size;
    VkImage swap_images[VKR_SWAP_MAX];
    VkSemaphore swap_ready[VKR_SWAP_MAX];
    uint32_t num_swap;
    bool swap_stale;
    int interval;
    vkFrame_t frames[VKR_FRAMES], *frame;
    uint64_t serial, done;              /* the submission being recorded; the last the GPU finished */
    vkImage_t color, depth;             /* the drawable: rows run bottom to top, as OpenGL's do */

    vkTexture_t *textures;
    vkBuffer_t *buffers;
    vkArray_t *arrays;
    vkTarget_t *targets;
    vkImage_t *renderbuffers;
    vkProgram_t *programs;
    uint32_t num_textures, num_buffers, num_arrays, num_targets, num_renderbuffers, num_programs;
    GLuint *queue_textures;
    uint32_t num_queued;
    uint32_t next_texture; /* no unused name lies before it, but for those deleted since the last frame's end */
    bool freed_textures;

    vkState_t state;
    GLuint unit, bound[VKR_UNITS], array, array_buffer, copy_buffer, unpack_buffer;
    GLuint program, draw_target, read_target, renderbuffer;
    int unpack_alignment;
    bool pass;                          /* between vkCmdBeginRendering and vkCmdEndRendering */
    GLbitfield clear_waiting;           /* a clear the next pass begins with */
    VkDescriptorSetLayout set_layouts[3];
    VkPipelineLayout layout;
    VkPipelineCache cache;
    vkSpan_t constants;
    GLuint white;
} vkr;

/* vk_device.c */
void VKR_Check(VkResult result, char const *what);
void VKR_Flush(void); /* submits what is recorded and waits for it */
void VKR_FitDrawable(void);

/* vk_memory.c */
void VKR_AllocSpan(uint32_t size, bool fixed, vkSpan_t *span); /* fixed: only the GPU sees it */
void VKR_FreeSpan(vkSpan_t *span);                      /* once the GPU is done with it */
vkSpan_t VKR_Transient(uint32_t size, uint32_t align);  /* lives until this submission is done */
VkDescriptorSet VKR_TransientSet(vkSpan_t const *span); /* a uniform block's descriptor over the span's buffer */
bool VKR_StageFull(void); /* so much waits to be copied that it should be submitted before more is added */
void VKR_AllocImageMemory(vkImage_t *image, VkImageUsageFlags usage);
void VKR_FreeImage(vkImage_t *image);                   /* once the GPU is done with it */
void VKR_Reclaim(vkFrame_t *frame);
void VKR_ShutdownMemory(void);

/* vk_image.c */
void VKR_MakeImage(vkImage_t *image, VkImageUsageFlags usage);
void VKR_Barrier(VkCommandBuffer cmd, vkImage_t *image, VkImageLayout to);
void VKR_BlitImage(VkCommandBuffer cmd, vkImage_t *from, int const *src, VkImage to, int const *dst, VkFilter filter);

/* vk_texture.c */
vkTexture_t *VKR_Texture(GLuint name);
vkImage_t *VKR_TextureImage(GLuint name);               /* its picture, made now if levels were waiting */
VkSampler VKR_TextureSampler(vkTexture_t *texture);
void VKR_MakeWaitingTextures(void);
void VKR_ShutdownTextures(void);

/* vk_target.c */
void VKR_TargetImages(GLuint target, vkImage_t **color, vkImage_t **depth);
void VKR_BeginPass(void);
void VKR_EndPass(void);                                 /* a waiting clear is done first */

/* vk_buffer.c */
VkCommandBuffer VKR_Upload(void);                       /* copies that run before everything drawn this submission */
void VKR_ShutdownBuffers(void);
vkLayout_t const *VKR_ArrayLayout(vkArray_t *array);
vkForm_t const *VKR_Form(uint32_t index);

/* vk_shader.c, vk_pipeline.c, vk_draw.c */
void VKR_ShutdownPrograms(void);
void VKR_InitPipelines(void);
VkPipeline VKR_Pipeline(vkProgram_t const *program, uint32_t form, GLenum mode, VkFormat color, VkFormat depth);
void VKR_KeepPipelines(void);                           /* writes the new ones to the file now and then */
void VKR_SavePipelines(void);
void VKR_ShutdownPipelines(void);
/* wanted: the attributes the vertex stage reads. Any thread may call it. */
VkResult VKR_MakePipeline(vkPipelineKey_t const *key, vkForm_t const *form, uint32_t wanted, VkShaderModule const *modules, VkPipeline *out);
void VKR_ForgetDrawState(void);                         /* a new command buffer knows nothing */
void VKR_ShutdownTextureSets(void);

/* vk_known.c */
void VKR_WarmPipelines(void);
bool VKR_PipelinesWarmed(void);
void VKR_StopWarming(void);
void VKR_RecordPipeline(vkPipelineKey_t const *key, vkForm_t const *form);

/* vk_timer.c */
void VKR_InitTimer(void);
void VKR_TimeBegin(void);
void VKR_TimeEnd(void);
void VKR_CountMemory(uint64_t start);
void VKR_CountWait(uint64_t start);
void VKR_ShutdownTimer(void);

/* Grows a table of objects so that `index` is in it. */
#define VKR_FIT(table, count, index) do { \
    if ((index) >= (count)) { \
        uint32_t const vkr_n = MAX((index) + 1, (count) * 2 + 64); \
        (table) = realloc((table), vkr_n * sizeof(*(table))); \
        if (!(table)) VKR_Check(VK_ERROR_OUT_OF_HOST_MEMORY, #table); \
        memset((table) + (count), 0, (vkr_n - (count)) * sizeof(*(table))); \
        (count) = vkr_n; \
    } \
} while (0)

#endif
