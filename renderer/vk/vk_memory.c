/* vk_memory.c - device memory of the Vulkan backend (docs/nx/vulkan.md#memory): spans of buffers, host-visible ones and
 * the GPU's own, the ring of transient data, image memory and the queue of things the GPU may still read. */
#ifdef BZ_VULKAN
#include "vk_local.h"

#define SPAN_MIN_SHIFT 8       // 256 bytes: the largest uniform offset alignment a device may ask for
#define SPAN_KINDS 28          // sizes 256, 384, 512, 768 ... 2 MiB
#define SPAN_LARGE (2u << 20)  // bytes; larger spans get a buffer of their own
#define SLAB_SIZE ((15u << 20) - (128u << 10)) // two fit into a 32 MiB section of the console's heap; its driver would put one
                                                // of 8 MiB into a piece of 16 and a bit, of which only one does
#define RING_SIZE (4u << 20)   // a frame's first chunks; those of a load are as large as a slab
#define RING_IDLE 240          // submissions after which an unused chunk of the ring is given back
#define STAGE_LIMIT (48u << 20) // bytes of transient data after which a load submits what it has
#define BLOCK_SIZE (32u << 20) // one device allocation of image memory
#define IMAGE_LARGE (16u << 20)
#define TARGET_LARGE (2u << 20) // bytes; pictures drawn into get memory of their own from here on: the console's driver
                                // compresses no other (docs/nx/vulkan.md#memory)
#define BUFFER_USAGE (VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | \
                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)

typedef struct { VkBuffer buffer; VkDeviceMemory memory; uint8_t *map; uint32_t size, used, live; bool fixed; } slab_t; /* live: spans in use */
typedef struct { slab_t slab; uint32_t size, used; int32_t next; VkDescriptorSet set; uint64_t last; } ring_t;
typedef struct { VkDeviceSize at, size; } range_t;
typedef struct { VkDeviceMemory memory; uint32_t type; range_t *free; uint32_t num_free, max_free; } block_t;
typedef struct { uint64_t serial; bool is_image; vkSpan_t span; vkImage_t image; } grave_t;

static struct {
    slab_t *slabs; uint32_t num_slabs, max_slabs;
    struct {                      /* of host-visible memory, and of the GPU's own */
        vkSpan_t *free[SPAN_KINDS]; uint32_t num_free[SPAN_KINDS], max_free[SPAN_KINDS];
        int32_t open;             /* the slab new spans are cut from, plus one */
    } pools[2];
    ring_t *rings; uint32_t num_rings, max_rings; int32_t ring_free, ring_empty; /* the second list: without memory */
    uint64_t staged;              /* bytes of transient data since the last submission */
    uint64_t large, reported;     /* bytes in images of their own; the total last logged */
    block_t *blocks; uint32_t num_blocks, max_blocks;
    grave_t *graves; uint32_t first_grave, num_graves, max_graves;
    VkDescriptorPool sets;
    int32_t host_type;
} mem = { .ring_free = -1, .ring_empty = -1, .host_type = -1 };

static void Rescue(void);

#ifdef __SWITCH__
uint64_t heapGetTotalSize(void), heapGetFreeSize(void); /* libounce */
#endif
static void Report(bool always) {
    uint64_t buffers = 0, rings = 0, images = mem.large;
    FOR_LOOP(i, mem.num_slabs) buffers += mem.slabs[i].size;
    FOR_LOOP(i, mem.num_rings) rings += mem.rings[i].size;
    FOR_LOOP(i, mem.num_blocks) if (mem.blocks[i].memory) images += BLOCK_SIZE;
    uint64_t const total = buffers + rings + images, step = 128u << 20;
    if (!always && total < mem.reported + step && total + step > mem.reported) return;
    mem.reported = total;
    fprintf(stderr, "[vk] memory: %u MB of buffers, %u MB of upload space, %u MB of pictures", (unsigned)(buffers >> 20),
            (unsigned)(rings >> 20), (unsigned)(images >> 20));
#ifdef __SWITCH__
    fprintf(stderr, "; %u of the program's %u MB free", (unsigned)(heapGetFreeSize() >> 20), (unsigned)(heapGetTotalSize() >> 20));
#endif
    fputc('\n', stderr);
}

/* Memory of a type; when there is none, once more after everything that can be given back was. */
static VkResult Allocate(VkMemoryAllocateInfo const *info, VkDeviceMemory *memory) {
    uint64_t const start = SDL_GetPerformanceCounter();
    VkResult result = vkAllocateMemory(vkr.device, info, NULL, memory);
    VKR_CountMemory(start);
    if (result == VK_SUCCESS) return result;
    Rescue();
    result = vkAllocateMemory(vkr.device, info, NULL, memory);
    if (result != VK_SUCCESS) Report(true);
    return result;
}

static int32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags want) {
    FOR_LOOP(i, vkr.memory.memoryTypeCount)
        if ((bits & (1u << i)) && (vkr.memory.memoryTypes[i].propertyFlags & want) == want) return (int32_t)i;
    return -1;
}

/* What the GPU alone reads, it may cache. On the Switch 2 it caches nothing of what the processor can write to. */
static bool MakeFixedSlab(slab_t *slab, VkMemoryRequirements const *need) {
    int32_t const type = MemoryType(need->memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0 || Allocate(&(VkMemoryAllocateInfo){ .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need->size,
                                                      .memoryTypeIndex = (uint32_t)type }, &slab->memory) != VK_SUCCESS) return false;
    VKR_Check(vkBindBufferMemory(vkr.device, slab->buffer, slab->memory, 0), "vkBindBufferMemory");
    return true;
}

/* Host-visible memory the GPU has beside it where there is such, as on a console, where all memory is. */
static void MakeSlab(uint32_t size, bool fixed, slab_t *slab) {
    VkMemoryPropertyFlags const host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryRequirements need;
    memset(slab, 0, sizeof(*slab));
    slab->size = size, slab->fixed = fixed;
    VKR_Check(vkCreateBuffer(vkr.device, &(VkBufferCreateInfo){ .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
              .size = size, .usage = BUFFER_USAGE }, NULL, &slab->buffer), "vkCreateBuffer");
    vkGetBufferMemoryRequirements(vkr.device, slab->buffer, &need);
    if (fixed) { VKR_Check(MakeFixedSlab(slab, &need) ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY, "memory for a buffer"); return; }
    int32_t type = mem.host_type;
    if (type < 0) type = MemoryType(need.memoryTypeBits, host | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = MemoryType(need.memoryTypeBits, host);
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size,
                                  .memoryTypeIndex = (uint32_t)MAX(type, 0) };
    uint64_t const start = SDL_GetPerformanceCounter();
    VkResult result = vkAllocateMemory(vkr.device, &info, NULL, &slab->memory);
    VKR_CountMemory(start);
    /* A desktop card's window into its own memory may be small: go on in the computer's. */
    if (result != VK_SUCCESS && (type = MemoryType(need.memoryTypeBits, host)) >= 0) {
        info.memoryTypeIndex = (uint32_t)type;
        result = Allocate(&info, &slab->memory);
    }
    VKR_Check(result, "vkAllocateMemory for a buffer");
    mem.host_type = type;
    VKR_Check(vkBindBufferMemory(vkr.device, slab->buffer, slab->memory, 0), "vkBindBufferMemory");
    VKR_Check(vkMapMemory(vkr.device, slab->memory, 0, VK_WHOLE_SIZE, 0, (void **)&slab->map), "vkMapMemory");
}

static void FreeSlab(slab_t *slab) {
    if (slab->buffer) vkDestroyBuffer(vkr.device, slab->buffer, NULL);
    if (slab->memory) vkFreeMemory(vkr.device, slab->memory, NULL);
    memset(slab, 0, sizeof(*slab));
}

/* Two kinds a power of two: 256, 384, 512, 768 ... */
static uint32_t KindSize(uint32_t kind) {
    uint32_t const power = 1u << (SPAN_MIN_SHIFT + kind / 2);
    return kind & 1 ? power + power / 2 : power;
}

static uint32_t NewSlab(uint32_t size, bool fixed) {
    uint32_t i = 0;
    while (i < mem.num_slabs && mem.slabs[i].buffer) i++;
    if (i == mem.num_slabs) { VKR_FIT(mem.slabs, mem.max_slabs, i); mem.num_slabs++; }
    MakeSlab(size, fixed, mem.slabs + i);
    return i;
}

static uint8_t *MapOf(slab_t const *slab, uint32_t at) { return slab->map ? slab->map + at : NULL; }

void VKR_AllocSpan(uint32_t size, bool fixed, vkSpan_t *span) {
    uint32_t kind = 0;
    size = MAX(size, 1);
    if (size > SPAN_LARGE) {
        uint32_t const slab = NewSlab(size, fixed);
        mem.slabs[slab].live = 1;
        *span = (vkSpan_t){ mem.slabs[slab].buffer, 0, mem.slabs[slab].map, size, (int32_t)slab, -1 };
        return;
    }
    while (KindSize(kind) < size) kind++;
    if (mem.pools[fixed].num_free[kind]) {
        *span = mem.pools[fixed].free[kind][--mem.pools[fixed].num_free[kind]];
        mem.slabs[span->slab].live++;
        return;
    }
    /* Every size is a multiple of 128, which is enough: only uniforms need 256, and those come from the ring. */
    uint32_t const bytes = KindSize(kind);
    int32_t *open = &mem.pools[fixed].open;
    if (!*open || mem.slabs[*open - 1].used + bytes > SLAB_SIZE) *open = (int32_t)NewSlab(SLAB_SIZE, fixed) + 1;
    slab_t *slab = mem.slabs + *open - 1;
    *span = (vkSpan_t){ slab->buffer, slab->used, MapOf(slab, slab->used), bytes, *open - 1, (int32_t)kind };
    slab->used += bytes, slab->live++;
}

static grave_t *NewGrave(void) {
    uint32_t const at = mem.first_grave + mem.num_graves;
    if (at >= mem.max_graves && mem.first_grave) {
        memmove(mem.graves, mem.graves + mem.first_grave, mem.num_graves * sizeof(*mem.graves));
        mem.first_grave = 0;
    }
    VKR_FIT(mem.graves, mem.max_graves, mem.first_grave + mem.num_graves);
    grave_t *grave = mem.graves + mem.first_grave + mem.num_graves++;
    memset(grave, 0, sizeof(*grave));
    grave->serial = vkr.serial;
    return grave;
}

void VKR_FreeSpan(vkSpan_t *span) {
    if (!span->buffer) return;
    NewGrave()->span = *span;
    memset(span, 0, sizeof(*span));
}

void VKR_FreeImage(vkImage_t *image) {
    if (image->image) {
        grave_t *grave = NewGrave();
        grave->is_image = true;
        grave->image = *image;
    }
    memset(image, 0, sizeof(*image));
}

static void BurySpan(vkSpan_t const *span) {
    if (span->kind < 0) { FreeSlab(mem.slabs + span->slab); return; }
    bool const fixed = mem.slabs[span->slab].fixed;
    uint32_t *const count = mem.pools[fixed].num_free + span->kind;
    mem.slabs[span->slab].live--;
    VKR_FIT(mem.pools[fixed].free[span->kind], mem.pools[fixed].max_free[span->kind], *count);
    mem.pools[fixed].free[span->kind][(*count)++] = *span;
}

/* Slabs no span of which is in use, the open ones aside, are given back when there are more than `keep`. */
static bool IsIdle(int32_t slab) {
    return mem.slabs[slab].buffer && !mem.slabs[slab].live && slab + 1 != mem.pools[0].open && slab + 1 != mem.pools[1].open;
}
static void TrimSlabs(uint32_t keep) {
    uint32_t idle = 0;
    FOR_LOOP(i, mem.num_slabs) idle += IsIdle((int32_t)i);
    if (idle <= keep) return;
    FOR_LOOP(pool, 2) FOR_LOOP(kind, SPAN_KINDS) {
        vkSpan_t *const list = mem.pools[pool].free[kind];
        uint32_t left = 0;
        FOR_LOOP(i, mem.pools[pool].num_free[kind]) if (!IsIdle(list[i].slab)) list[left++] = list[i];
        mem.pools[pool].num_free[kind] = left;
    }
    FOR_LOOP(i, mem.num_slabs) if (IsIdle((int32_t)i)) FreeSlab(mem.slabs + i);
}

static void TrimRings(uint64_t idle) {
    int32_t *link = &mem.ring_free;
    while (*link >= 0) {
        int32_t const index = *link;
        ring_t *ring = mem.rings + index;
        if (vkr.serial - ring->last < idle) { link = &ring->next; continue; }
        *link = ring->next;
        FreeSlab(&ring->slab);
        ring->size = 0, ring->next = mem.ring_empty;
        mem.ring_empty = index;
    }
}

/* Gives a range of a block back, joined with the free ranges beside it; the list stays in order. */
static void BuryRange(block_t *block, range_t range) {
    uint32_t i = 0;
    while (i < block->num_free && block->free[i].at < range.at) i++;
    bool const before = i && block->free[i - 1].at + block->free[i - 1].size == range.at;
    bool const after = i < block->num_free && range.at + range.size == block->free[i].at;
    if (before && after) {
        block->free[i - 1].size += range.size + block->free[i].size;
        memmove(block->free + i, block->free + i + 1, (--block->num_free - i) * sizeof(range_t));
    } else if (before) {
        block->free[i - 1].size += range.size;
    } else if (after) {
        block->free[i].at = range.at, block->free[i].size += range.size;
    } else {
        VKR_FIT(block->free, block->max_free, block->num_free);
        memmove(block->free + i + 1, block->free + i, (block->num_free++ - i) * sizeof(range_t));
        block->free[i] = range;
    }
}

static void TrimBlocks(uint32_t keep) {
    FOR_LOOP(i, mem.num_blocks) {
        block_t *block = mem.blocks + i;
        if (!block->memory || block->num_free != 1 || block->free[0].size != BLOCK_SIZE) continue;
        if (keep) { keep--; continue; }
        vkFreeMemory(vkr.device, block->memory, NULL);
        block->memory = VK_NULL_HANDLE, block->num_free = 0;
    }
}

static void BuryImage(vkImage_t *image) {
    if (image->target && image->target != image->view) vkDestroyImageView(vkr.device, image->target, NULL);
    if (image->view) vkDestroyImageView(vkr.device, image->view, NULL);
    vkDestroyImage(vkr.device, image->image, NULL);
    if (image->memory.block < 0) vkFreeMemory(vkr.device, image->memory.memory, NULL), mem.large -= image->memory.size;
    else BuryRange(mem.blocks + image->memory.block, (range_t){ image->memory.offset, image->memory.size });
}

static bool TakeRange(block_t *block, VkMemoryRequirements const *need, VkDeviceSize *at) {
    FOR_LOOP(i, block->num_free) {
        range_t const range = block->free[i];
        VkDeviceSize const start = (range.at + need->alignment - 1) / need->alignment * need->alignment;
        VkDeviceSize const end = start + need->size;
        if (end > range.at + range.size) continue;
        block->free[i] = (range_t){ end, range.at + range.size - end };
        if (!block->free[i].size) memmove(block->free + i, block->free + i + 1, (--block->num_free - i) * sizeof(range_t));
        if (start > range.at) BuryRange(block, (range_t){ range.at, start - range.at });
        *at = start;
        return true;
    }
    return false;
}

void VKR_AllocImageMemory(vkImage_t *picture, VkImageUsageFlags usage) {
    VkImage const image = picture->image;
    vkImageMemory_t *const memory = &picture->memory;
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(vkr.device, image, &need);
    bool const target = picture->levels == 1 && need.size >= TARGET_LARGE &&
                        (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT));
    int32_t type = MemoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0) type = MemoryType(need.memoryTypeBits, 0);
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .memoryTypeIndex = (uint32_t)type };
    *memory = (vkImageMemory_t){ .size = need.size, .block = -1 };
    if (target || need.size > IMAGE_LARGE) {
        VkMemoryDedicatedAllocateInfo const own = { .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = image };
        info.allocationSize = need.size, info.pNext = &own;
        VKR_Check(Allocate(&info, &memory->memory), "vkAllocateMemory for a large image");
        mem.large += need.size;
    } else {
        uint32_t i = 0;
        while (i < mem.num_blocks && (mem.blocks[i].type != (uint32_t)type || !TakeRange(mem.blocks + i, &need, &memory->offset))) i++;
        if (i == mem.num_blocks) {
            VkDeviceMemory made = VK_NULL_HANDLE;
            info.allocationSize = BLOCK_SIZE;
            VKR_Check(Allocate(&info, &made), "vkAllocateMemory for images");
            i = 0;
            while (i < mem.num_blocks && mem.blocks[i].memory) i++;
            VKR_FIT(mem.blocks, mem.max_blocks, i);
            mem.num_blocks = MAX(mem.num_blocks, i + 1);
            mem.blocks[i].memory = made, mem.blocks[i].type = (uint32_t)type;
            BuryRange(mem.blocks + i, (range_t){ 0, BLOCK_SIZE });
            TakeRange(mem.blocks + i, &need, &memory->offset);
        }
        memory->memory = mem.blocks[i].memory;
        memory->block = (int32_t)i;
    }
    VKR_Check(vkBindImageMemory(vkr.device, image, memory->memory, memory->offset), "vkBindImageMemory");
}

/* One descriptor per ring chunk: a block's place in it is the dynamic offset. */
static VkDescriptorSet MakeRingSet(VkBuffer buffer, VkDescriptorSet set) {
    if (!mem.sets) {
        VkDescriptorPoolSize const size = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024 };
        VKR_Check(vkCreateDescriptorPool(vkr.device, &(VkDescriptorPoolCreateInfo){
                  .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1024, .poolSizeCount = 1,
                  .pPoolSizes = &size }, NULL, &mem.sets), "vkCreateDescriptorPool");
    }
    if (!set) VKR_Check(vkAllocateDescriptorSets(vkr.device, &(VkDescriptorSetAllocateInfo){
              .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = mem.sets, .descriptorSetCount = 1,
              .pSetLayouts = &vkr.set_layouts[0] }, &set), "vkAllocateDescriptorSets");
    vkUpdateDescriptorSets(vkr.device, 1, &(VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                           .dstSet = set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
                           .pBufferInfo = &(VkDescriptorBufferInfo){ buffer, 0, VKR_UNIFORM_MAX } }, 0, NULL);
    return set;
}

/* Chunks belong to the frame that takes them until its fence is passed. The end of each is kept clear so that a whole
 * block's range always fits behind an offset. */
vkSpan_t VKR_Transient(uint32_t size, uint32_t align) {
    ring_t *ring = vkr.frame->ring_head >= 0 ? mem.rings + vkr.frame->ring_head : NULL;
    uint32_t at = ring ? (ring->used + align - 1) & ~(align - 1) : 0;
    if (!ring || at + size + VKR_UNIFORM_MAX > ring->size) {
        uint32_t const want = MAX(mem.staged < 4 * RING_SIZE ? RING_SIZE : SLAB_SIZE, size + VKR_UNIFORM_MAX);
        int32_t *link = &mem.ring_free;
        while (*link >= 0 && mem.rings[*link].size < want) link = &mem.rings[*link].next;
        int32_t index = *link;
        if (index >= 0) {
            *link = mem.rings[index].next;
        } else {
            index = mem.ring_empty;
            if (index >= 0) {
                mem.ring_empty = mem.rings[index].next;
            } else {
                index = (int32_t)mem.num_rings;
                VKR_FIT(mem.rings, mem.max_rings, mem.num_rings);
                mem.num_rings++;
            }
            MakeSlab(want, false, &mem.rings[index].slab);
            mem.rings[index].size = want;
            mem.rings[index].set = MakeRingSet(mem.rings[index].slab.buffer, mem.rings[index].set);
        }
        ring = mem.rings + index;
        mem.staged += ring->size;
        ring->next = vkr.frame->ring_head, ring->used = 0;
        vkr.frame->ring_head = index;
        at = 0;
    }
    ring->used = at + size;
    return (vkSpan_t){ ring->slab.buffer, at, ring->slab.map + at, size, (int32_t)(ring - mem.rings), -1 };
}

VkDescriptorSet VKR_TransientSet(vkSpan_t const *span) { return mem.rings[span->slab].set; }

bool VKR_StageFull(void) { return mem.staged >= STAGE_LIMIT; }

static void TakeBack(vkFrame_t *frame) {
    while (frame->ring_head >= 0) {
        ring_t *ring = mem.rings + frame->ring_head;
        int32_t const next = ring->next;
        ring->next = mem.ring_free, ring->last = vkr.serial;
        mem.ring_free = frame->ring_head;
        frame->ring_head = next;
    }
    while (mem.num_graves && mem.graves[mem.first_grave].serial <= vkr.done) {
        grave_t grave = mem.graves[mem.first_grave++];
        mem.num_graves--;
        if (grave.is_image) BuryImage(&grave.image);
        else BurySpan(&grave.span);
    }
    if (!mem.num_graves) mem.first_grave = 0;
}

/* The GPU has finished `frame`: its chunks are free, and so is all that was let go of until then. */
void VKR_Reclaim(vkFrame_t *frame) {
    TakeBack(frame);
    mem.staged = 0;
    TrimRings(RING_IDLE), TrimSlabs(2), TrimBlocks(1);
    Report(false);
}

/* No memory is left: waits for the GPU and gives back all that nothing uses. What this frame took stays. */
static void Rescue(void) {
    fprintf(stderr, "[vk] out of memory: giving back what is unused\n");
    vkDeviceWaitIdle(vkr.device);
    if (vkr.serial) vkr.done = MAX(vkr.done, vkr.serial - 1);
    FOR_LOOP(i, VKR_FRAMES) if (vkr.frames + i != vkr.frame) TakeBack(vkr.frames + i);
    TrimRings(0), TrimSlabs(0), TrimBlocks(0);
}

void VKR_ShutdownMemory(void) {
    FOR_LOOP(i, mem.num_slabs) FreeSlab(mem.slabs + i);
    FOR_LOOP(i, mem.num_rings) FreeSlab(&mem.rings[i].slab);
    FOR_LOOP(i, mem.num_blocks) { vkFreeMemory(vkr.device, mem.blocks[i].memory, NULL); free(mem.blocks[i].free); }
    FOR_LOOP(pool, 2) FOR_LOOP(i, SPAN_KINDS) free(mem.pools[pool].free[i]);
    if (mem.sets) vkDestroyDescriptorPool(vkr.device, mem.sets, NULL);
    free(mem.slabs), free(mem.rings), free(mem.blocks), free(mem.graves);
    memset(&mem, 0, sizeof(mem));
    mem.ring_free = mem.ring_empty = -1, mem.host_type = -1;
}
#endif
