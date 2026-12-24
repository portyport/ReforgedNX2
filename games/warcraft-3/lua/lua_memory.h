#ifndef lua_memory_h
#define lua_memory_h

/* lua_memory.h: the memory of a Lua map script. Every block carries the order it was allocated in, which lua_vendor.c
 * uses wherever the library would use an address: hashes and printed identities are then the same in every run. */

#include <stddef.h>
#include <stdint.h>

#define BZ_LUA_MEMORY_LIMIT (256u << 20) // bytes; what one map's Lua state may hold before it gets "not enough memory"

typedef struct {
    uint32_t serial;    /* counts from 1 in each state */
    uint32_t unused[3]; /* keeps the payload on 16 bytes, as malloc does */
} luaBlock_t;

typedef struct {
    size_t used, limit;
    uint32_t serial;
} luaMemory_t;

static inline uint32_t lua_block_serial(void const *block) {
    return block ? ((luaBlock_t const *)block)[-1].serial : 0;
}

/* The lua_Alloc of a map script; `context` is its luaMemory_t. */
void *lua_script_alloc(void *context, void *block, size_t osize, size_t nsize);

#endif /* lua_memory_h */
