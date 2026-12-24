#ifndef lua_bytes_h
#define lua_bytes_h

/* lua_bytes.h: the block of bytes a saved Lua state is written into and read from. Writing grows it. Reading never
 * leaves it: past the end, or at a number no writer makes, `failed` is set and every read gives zero from then on. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *data;
    size_t size, room; /* bytes in it, and how many fit before it grows */
    size_t at;         /* where reading goes on */
    bool failed;       /* no memory, or damaged */
} luaBytes_t;

static inline void lua_bytes_free(luaBytes_t *bytes) {
    free(bytes->data);
    *bytes = (luaBytes_t){ 0 };
}

static inline bool lua_bytes_reserve(luaBytes_t *bytes, size_t size) {
    if (bytes->failed) return false;
    if (size <= bytes->room - bytes->size) return true;
    size_t const room = (bytes->size + size) * 2 + 4096; // bytes; room to grow without a copy at every write
    uint8_t *const data = realloc(bytes->data, room);
    if (!data) { bytes->failed = true; return false; }
    bytes->data = data, bytes->room = room;
    return true;
}

static inline void lua_put_bytes(luaBytes_t *bytes, void const *data, size_t size) {
    if (!size || !lua_bytes_reserve(bytes, size)) return;
    memcpy(bytes->data + bytes->size, data, size);
    bytes->size += size;
}

static inline void lua_put_byte(luaBytes_t *bytes, uint8_t value) { lua_put_bytes(bytes, &value, 1); }

/* Seven bits a byte, low ones first: most numbers in a save are small. */
static inline void lua_put_number(luaBytes_t *bytes, uint64_t value) {
    uint8_t text[10]; // bytes; 64 bits in groups of seven
    size_t size = 0;
    for (; value > 127; value >>= 7) text[size++] = (uint8_t)(value | 128);
    text[size++] = (uint8_t)value;
    lua_put_bytes(bytes, text, size);
}

/* Small negative numbers short too: 0, -1, 1, -2 become 0, 1, 2, 3. */
static inline void lua_put_signed(luaBytes_t *bytes, int64_t value) {
    lua_put_number(bytes, (uint64_t)value << 1 ^ (value < 0 ? UINT64_MAX : 0));
}

static inline size_t lua_bytes_left(luaBytes_t const *bytes) { return bytes->failed ? 0 : bytes->size - bytes->at; }

/* The next `size` bytes where they lie, or NULL. */
static inline uint8_t const *lua_get_block(luaBytes_t *bytes, size_t size) {
    if (size > lua_bytes_left(bytes)) { bytes->failed = true; return NULL; }
    bytes->at += size;
    return bytes->data + bytes->at - size;
}

static inline void lua_get_bytes(luaBytes_t *bytes, void *data, size_t size) {
    uint8_t const *const block = size ? lua_get_block(bytes, size) : NULL;
    if (block) memcpy(data, block, size);
    else memset(data, 0, size);
}

static inline uint8_t lua_get_byte(luaBytes_t *bytes) {
    uint8_t const *const block = lua_get_block(bytes, 1);
    return block ? *block : 0;
}

static inline uint64_t lua_get_number(luaBytes_t *bytes) {
    uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        uint8_t const part = lua_get_byte(bytes);
        if (shift == 63 && part > 1) break;
        value |= (uint64_t)(part & 127) << shift;
        if (part < 128) return bytes->failed ? 0 : value;
    }
    bytes->failed = true;
    return 0;
}

static inline int64_t lua_get_signed(luaBytes_t *bytes) {
    uint64_t const value = lua_get_number(bytes);
    return (int64_t)(value >> 1 ^ (value & 1 ? UINT64_MAX : 0));
}

#endif /* lua_bytes_h */
