#include <stdint.h>
#include <stddef.h>
#include "png.h"

/* ---- Bump allocator --------------------------------------------------- */

static uint8_t *heap_base;
static int      heap_cap;
static int      heap_pos;

void png_heap_set(uint8_t *buf, int capacity) {
    heap_base = buf;
    heap_cap  = capacity;
    heap_pos  = 0;
}

void png_heap_reset(void) { heap_pos = 0; }

static void *bump_alloc(size_t size) {
    int pos = (heap_pos + 7) & ~7;
    if (!heap_base || pos + (int)size > heap_cap) return 0;
    heap_pos = pos + (int)size;
    return heap_base + pos;
}

static void *bump_realloc(void *p, size_t old_size, size_t new_size) {
    uint8_t *bp = (uint8_t *)p;
    /* Extend in-place when this block is at the top of the heap */
    if (bp && bp + (int)old_size == heap_base + heap_pos) {
        int diff = (int)new_size - (int)old_size;
        if (heap_pos + diff > heap_cap) return 0;
        heap_pos += diff;
        return p;
    }
    /* Otherwise allocate new and copy old bytes over */
    void *q = bump_alloc(new_size);
    if (!q) return 0;
    if (p) {
        size_t copy = old_size < new_size ? old_size : new_size;
        uint8_t *src = (uint8_t *)p, *dst = (uint8_t *)q;
        for (size_t i = 0; i < copy; i++) dst[i] = src[i];
    }
    return q;
}

/* ---- memcpy / memset / memmove with EXTERNAL linkage ------------------
   Compiled with -fno-builtin so GCC cannot recurse into these.
   They are visible to the whole desktop.elf link. */
void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    for (size_t i = 0; i < n; i++) dp[i] = sp[i];
    return d;
}

void *memset(void *s, int c, size_t n) {
    uint8_t *p = (uint8_t *)s;
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)c;
    return s;
}

void *memmove(void *d, const void *s, size_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    if (dp < sp) {
        for (size_t i = 0; i < n; i++) dp[i] = sp[i];
    } else {
        for (size_t i = n; i > 0; i--) dp[i-1] = sp[i-1];
    }
    return d;
}

/* ---- stb_image configuration ------------------------------------------ */

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x)              ((void)0)
#define STBI_MALLOC(sz)             bump_alloc(sz)
#define STBI_FREE(p)                ((void)(p))
#define STBI_REALLOC_SIZED(p,os,ns) bump_realloc((p),(os),(ns))

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

/* ---- Public API ------------------------------------------------------- */

uint8_t *png_decode(const uint8_t *data, int len,
                    int *w, int *h, int desired_comp) {
    return stbi_load_from_memory(data, len, w, h, 0, desired_comp);
}
