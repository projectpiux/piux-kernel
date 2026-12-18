#include <stdint.h>
#include <stddef.h>
#include "png.h"
#include "heap.h"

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
#define STBI_MALLOC(sz)             decoder_alloc(0, (sz))
#define STBI_FREE(p)                user_free(p)
#define STBI_REALLOC_SIZED(p,os,ns) decoder_alloc((p), (ns))

/* The decoder has several names for a failed allocation: it is noted here. */
static int allocation_failed;

static void *decoder_alloc(void *block, size_t size) {
    void *result = user_realloc(block, (uint32_t)size);
    if (!result) allocation_failed = 1;
    return result;
}

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

/* ---- Public API ------------------------------------------------------- */

uint8_t *png_decode(const uint8_t *data, int len,
                    int *w, int *h, int desired_comp) {
    allocation_failed = 0;
    return stbi_load_from_memory(data, len, w, h, 0, desired_comp);
}

int png_out_of_memory(void) { return allocation_failed; }

void png_free(uint8_t *pixels) { user_free(pixels); }
