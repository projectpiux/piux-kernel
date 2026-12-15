#include <stdint.h>
#include <stddef.h>
#include "memory.h"
#include "memory_internal.h"
#include "panic.h"
#include "vga_log.h"

/*
 * Kernel heap (kmalloc / kfree).
 *
 * Layout. The heap is one contiguous, identity-mapped range that starts at
 * the first page after the kernel image and grows upwards by claiming the
 * frames right above its top from the PMM (pmm_claim_range). It is carved
 * into blocks that tile it exactly, each one starting with a 32-byte header:
 *
 *   heap_base                                                     heap_top
 *   | hdr | payload ... | hdr | payload ...  | ... | hdr (end marker) |
 *
 * The last header is an end marker: a permanently "allocated" 32-byte block,
 * so walking forward always stops on it and never merges past the top.
 *
 * Boundary tags. Every header stores its own size and the size of the block
 * right below it (prev_size, 0 for the first block), so both neighbours of a
 * block are found in O(1) and freed blocks merge with free neighbours at once:
 * no two free blocks are ever adjacent.
 *
 * Free list. Free blocks are linked through their headers in a doubly linked
 * LIFO list, searched first-fit. A freshly freed block is found first, which
 * favours reuse of warm memory; kernel allocations are few and long-lived,
 * so a single list keeps the code simple without measurable cost.
 *
 * Alignment. Payloads are 16-byte aligned. kmalloc_aligned() looks for a
 * free block in which an aligned payload fits after a leading gap that is
 * either empty or large enough to stay behind as a free block of its own.
 *
 * Growth and shrinking. When no free block fits, the heap grows by at least
 * HEAP_GROW_MIN and the new space merges with a free last block. When the
 * last block becomes free and HEAP_TRIM_MIN or more bytes past HEAP_KEEP can
 * go, the tail pages are given back to the PMM.
 *
 * Corruption checks. Each header carries a check word computed over all its
 * fields and its own address; it is verified every time the allocator reads
 * a header. A canary right after the bytes the caller asked for catches
 * writes past the end of a block when the block is freed. Freed payloads are
 * filled with HEAP_POISON (the first HEAP_POISON_MAX bytes). A damaged header or canary stops the kernel with a
 * panic: carrying on with a corrupted heap would spread the damage. Invalid
 * frees (pointer never returned by kmalloc) and double frees are caller bugs
 * that leave the heap intact: they are reported and ignored.
 *
 * Concurrency. All entry points run with interrupts masked (memory_lock), so
 * the timer cannot preempt a task in the middle of a list update.
 */

#define HEAP_ALIGN 16U
#define HEAP_HEADER_SIZE 32U
#define HEAP_CANARY_SIZE 4U
#define HEAP_MIN_BLOCK 64U
#define HEAP_GROW_MIN (64U * 1024U)
#define HEAP_KEEP (64U * 1024U)
#define HEAP_TRIM_MIN (128U * 1024U)
#define HEAP_MAX_REQUEST 0x40000000U   /* 1 GiB: larger requests fail early */
#define HEAP_MAX_ALIGN (1024U * 1024U)

#define HEAP_MAGIC_USED 0x55534544U    /* "USED" */
#define HEAP_MAGIC_FREE 0x46524545U    /* "FREE" */
#define HEAP_MAGIC_END 0x454e4421U     /* "END!" */
#define HEAP_SEAL 0x5049554bU
#define HEAP_POISON 0xddU
#define HEAP_POISON_MAX (64U * 1024U)  /* bounds the time kfree runs with interrupts masked */

static const uint8_t heap_canary[HEAP_CANARY_SIZE] = { 0xa5, 0x5a, 0xc3, 0x3c };

typedef struct heap_block {
    uint32_t magic;                 /* HEAP_MAGIC_USED, _FREE or _END */
    uint32_t size;                  /* whole block, header included, multiple of 16 */
    uint32_t prev_size;             /* size of the block right below, 0 for the first */
    uint32_t requested;             /* bytes asked by the caller (used blocks) */
    struct heap_block *next_free;   /* free list links (free blocks) */
    struct heap_block *prev_free;
    uint32_t reserved;
    uint32_t check;                 /* see block_check_value() */
} heap_block_t;

_Static_assert(sizeof(heap_block_t) == HEAP_HEADER_SIZE, "heap header must stay 32 bytes");

static uint32_t heap_base;
static uint32_t heap_top;
static heap_block_t *heap_end_marker;   /* 0 until the heap first grows */
static heap_block_t *free_list;
static uint32_t used_bytes, used_blocks, free_bytes, free_blocks;

static uint32_t round_up(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static uint32_t block_check_value(const heap_block_t *block) {
    return block->magic ^ block->size ^ (block->prev_size << 1) ^ (block->requested << 2) ^
           (uint32_t)(uintptr_t)block->next_free ^ ((uint32_t)(uintptr_t)block->prev_free << 3) ^
           (uint32_t)(uintptr_t)block ^ HEAP_SEAL;
}

static void block_seal(heap_block_t *block) {
    block->check = block_check_value(block);
}

static void heap_corrupted(const char *what, const void *where) __attribute__((noreturn));
static void heap_corrupted(const char *what, const void *where) {
    static char message[96];
    const char *prefix = "kernel heap corrupted: ";
    uint32_t length = 0;
    while (*prefix && length < sizeof(message) - 1) message[length++] = *prefix++;
    while (*what && length < sizeof(message) - 1) message[length++] = *what++;
    message[length] = '\0';
    vga_log_fail("heap: %s (block 0x%x)", message, (uint32_t)(uintptr_t)where);
    kernel_panic_msg(message);
}

/* Checks one header in isolation: placement, check word, magic and size. */
static void block_verify(const heap_block_t *block) {
    uint32_t address = (uint32_t)(uintptr_t)block;
    if (address < heap_base || address >= heap_top || heap_top - address < HEAP_HEADER_SIZE ||
        (address & (HEAP_ALIGN - 1))) heap_corrupted("block outside the heap", block);
    if (block->check != block_check_value(block)) heap_corrupted("bad header check word", block);
    if (block->magic == HEAP_MAGIC_END) {
        if (block->size != HEAP_HEADER_SIZE || address + HEAP_HEADER_SIZE != heap_top)
            heap_corrupted("misplaced end marker", block);
    } else if (block->magic == HEAP_MAGIC_USED || block->magic == HEAP_MAGIC_FREE) {
        if (block->size < HEAP_MIN_BLOCK || (block->size & (HEAP_ALIGN - 1)) ||
            block->size > heap_top - HEAP_HEADER_SIZE - address) heap_corrupted("bad block size", block);
    } else {
        heap_corrupted("bad block magic", block);
    }
    if (block->prev_size == 0 ? address != heap_base :
        (block->prev_size > address - heap_base || (block->prev_size & (HEAP_ALIGN - 1))))
        heap_corrupted("bad previous block size", block);
}

/* Neighbours: the header returned is verified, the one passed in is not
   (callers use these while a header is being rewritten). */
static heap_block_t *block_next(const heap_block_t *block) {
    heap_block_t *next = (heap_block_t *)((uintptr_t)block + block->size);
    block_verify(next);
    return next;
}

static heap_block_t *block_previous(const heap_block_t *block) {
    heap_block_t *previous;
    if (!block->prev_size) return 0;
    previous = (heap_block_t *)((uintptr_t)block - block->prev_size);
    block_verify(previous);
    if (previous->size != block->prev_size) heap_corrupted("boundary tags disagree", block);
    return previous;
}

static void block_set_prev_size(heap_block_t *block, uint32_t prev_size) {
    block->prev_size = prev_size;
    block_seal(block);
}

static void free_list_insert(heap_block_t *block) {
    block->magic = HEAP_MAGIC_FREE;
    block->requested = 0;
    block->prev_free = 0;
    block->next_free = free_list;
    if (free_list) {
        free_list->prev_free = block;
        block_seal(free_list);
    }
    free_list = block;
    block_seal(block);
    free_bytes += block->size;
    free_blocks++;
}

static void free_list_remove(heap_block_t *block) {
    if (block->prev_free) {
        block->prev_free->next_free = block->next_free;
        block_seal(block->prev_free);
    } else {
        free_list = block->next_free;
    }
    if (block->next_free) {
        block->next_free->prev_free = block->prev_free;
        block_seal(block->next_free);
    }
    block->next_free = 0;
    block->prev_free = 0;
    free_bytes -= block->size;
    free_blocks--;
}

static void end_marker_place(uint32_t top, uint32_t prev_size) {
    heap_block_t *marker = (heap_block_t *)(uintptr_t)(top - HEAP_HEADER_SIZE);
    marker->magic = HEAP_MAGIC_END;
    marker->size = HEAP_HEADER_SIZE;
    marker->prev_size = prev_size;
    marker->requested = 0;
    marker->next_free = 0;
    marker->prev_free = 0;
    marker->reserved = 0;
    block_seal(marker);
    heap_end_marker = marker;
}

/* Cuts a block taken off the free list down to size bytes; a large enough
   remainder goes back to the free list. */
static void block_split(heap_block_t *block, uint32_t size) {
    heap_block_t *next = block_next(block);
    heap_block_t *rest;
    if (block->size - size < HEAP_MIN_BLOCK) return;
    rest = (heap_block_t *)((uintptr_t)block + size);
    rest->size = block->size - size;
    rest->prev_size = size;
    rest->reserved = 0;
    block->size = size;
    block_set_prev_size(next, rest->size);
    free_list_insert(rest);
}

/* First fit over the free list. Returns the payload or 0. */
static void *heap_take(uint32_t need, uint32_t alignment, uint32_t requested) {
    for (heap_block_t *block = free_list; block; block = block->next_free) {
        uint32_t payload, gap;
        block_verify(block);
        if (block->magic != HEAP_MAGIC_FREE) heap_corrupted("live block on the free list", block);
        payload = (uint32_t)(uintptr_t)block + HEAP_HEADER_SIZE;
        gap = round_up(payload, alignment) - payload;
        /* A leading gap must be able to stand as a free block of its own. */
        while (gap != 0 && gap < HEAP_MIN_BLOCK) gap += alignment;
        if (gap >= block->size || block->size - gap < need) continue;

        free_list_remove(block);
        if (gap) {
            heap_block_t *next = block_next(block);
            heap_block_t *aligned = (heap_block_t *)((uintptr_t)block + gap);
            aligned->size = block->size - gap;
            aligned->prev_size = gap;
            aligned->reserved = 0;
            block->size = gap;
            free_list_insert(block);
            aligned->magic = HEAP_MAGIC_USED;
            aligned->next_free = 0;
            aligned->prev_free = 0;
            block_seal(aligned);
            block_set_prev_size(next, aligned->size);
            block = aligned;
        }
        block_split(block, need);
        block->magic = HEAP_MAGIC_USED;
        block->requested = requested;
        block->next_free = 0;
        block->prev_free = 0;
        block_seal(block);
        {
            uint8_t *tail = (uint8_t *)(uintptr_t)block + HEAP_HEADER_SIZE + requested;
            for (uint32_t index = 0; index < HEAP_CANARY_SIZE; index++) tail[index] = heap_canary[index];
        }
        used_bytes += block->size;
        used_blocks++;
        return (uint8_t *)(uintptr_t)block + HEAP_HEADER_SIZE;
    }
    return 0;
}

/* Claims at least bytes more from the PMM at the top of the heap. */
static int heap_grow(uint32_t bytes) {
    uint32_t size = round_up(bytes < HEAP_GROW_MIN ? HEAP_GROW_MIN : bytes, PAGE_SIZE);
    heap_block_t *block;
    if (pmm_claim_range(heap_top, size / PAGE_SIZE) < 0) {
        size = round_up(bytes, PAGE_SIZE);
        if (size < 2 * PAGE_SIZE) size = 2 * PAGE_SIZE;
        if (pmm_claim_range(heap_top, size / PAGE_SIZE) < 0) return -1;
    }
    if (!heap_end_marker) {
        block = (heap_block_t *)(uintptr_t)heap_base;
        block->size = size - HEAP_HEADER_SIZE;
        block->prev_size = 0;
    } else {
        /* The old end marker becomes the header of the new space. */
        block = heap_end_marker;
        block_verify(block);
        block->size = size;
    }
    block->reserved = 0;
    heap_top += size;
    end_marker_place(heap_top, block->size);
    {
        heap_block_t *previous = block_previous(block);
        if (previous && previous->magic == HEAP_MAGIC_FREE) {
            free_list_remove(previous);
            previous->size += block->size;
            block = previous;
            block_set_prev_size(heap_end_marker, block->size);
        }
    }
    free_list_insert(block);
    return 0;
}

/* Gives the pages past a free last block back to the PMM. */
static void heap_trim(heap_block_t *block) {
    uint32_t start = (uint32_t)(uintptr_t)block;
    uint32_t keep_top;
    if (block_next(block) != heap_end_marker) return;
    keep_top = round_up(start + HEAP_MIN_BLOCK + HEAP_HEADER_SIZE, PAGE_SIZE);
    if (keep_top < heap_base + HEAP_KEEP) keep_top = heap_base + HEAP_KEEP;
    if (keep_top >= heap_top || heap_top - keep_top < HEAP_TRIM_MIN) return;
    free_list_remove(block);
    block->size = keep_top - HEAP_HEADER_SIZE - start;
    pmm_release_range(keep_top, (heap_top - keep_top) / PAGE_SIZE);
    heap_top = keep_top;
    end_marker_place(heap_top, block->size);
    free_list_insert(block);
}

void heap_init(uint32_t base) {
    heap_base = base;
    heap_top = base;
    heap_end_marker = 0;
    free_list = 0;
    used_bytes = 0;
    used_blocks = 0;
    free_bytes = 0;
    free_blocks = 0;
}

void *kmalloc_aligned(uint32_t size, uint32_t alignment) {
    uint32_t need, flags;
    void *result;
    if (size == 0 || size > HEAP_MAX_REQUEST) return 0;
    if (alignment & (alignment - 1)) return 0;
    if (alignment < HEAP_ALIGN) alignment = HEAP_ALIGN;
    if (alignment > HEAP_MAX_ALIGN) return 0;
    need = round_up(HEAP_HEADER_SIZE + size + HEAP_CANARY_SIZE, HEAP_ALIGN);
    if (need < HEAP_MIN_BLOCK) need = HEAP_MIN_BLOCK;

    flags = memory_lock();
    result = heap_take(need, alignment, size);
    if (!result) {
        /* Room for the block, a leading gap and the new end marker. */
        uint32_t extra = HEAP_HEADER_SIZE + (alignment > HEAP_ALIGN ? alignment + HEAP_MIN_BLOCK : 0);
        if (heap_grow(need + extra) == 0) result = heap_take(need, alignment, size);
    }
    memory_unlock(flags);
    return result;
}

void *kmalloc(uint32_t size) {
    return kmalloc_aligned(size, HEAP_ALIGN);
}

/* Walks the whole heap, verifying every header (a damaged one panics).
   Returns 1 when address is the payload of a block. */
static int heap_is_payload(uint32_t address) {
    heap_block_t *block;
    if (!heap_end_marker) return 0;
    block = (heap_block_t *)(uintptr_t)heap_base;
    block_verify(block);
    while (block != heap_end_marker) {
        if ((uint32_t)(uintptr_t)block + HEAP_HEADER_SIZE == address) return 1;
        block = block_next(block);
    }
    return 0;
}

void kfree(void *address) {
    uint32_t value = (uint32_t)(uintptr_t)address;
    uint32_t flags;
    heap_block_t *block, *next, *previous;
    if (!address) return;
    flags = memory_lock();
    if (!heap_end_marker || value < heap_base + HEAP_HEADER_SIZE || value >= heap_top ||
        (value & (HEAP_ALIGN - 1))) {
        memory_unlock(flags);
        vga_log_fail("kfree: 0x%x is not a heap pointer, ignored", value);
        return;
    }
    block = (heap_block_t *)(uintptr_t)(value - HEAP_HEADER_SIZE);
    if (block->check != block_check_value(block) ||
        (block->magic != HEAP_MAGIC_USED && block->magic != HEAP_MAGIC_FREE)) {
        /* Either a pointer kmalloc never returned or a damaged header: the
           walk panics in the second case. */
        if (heap_is_payload(value)) heap_corrupted("damaged header of a live block", block);
        memory_unlock(flags);
        vga_log_fail("kfree: 0x%x was not returned by kmalloc, ignored", value);
        return;
    }
    if (block->magic == HEAP_MAGIC_FREE) {
        memory_unlock(flags);
        vga_log_fail("kfree: double free of 0x%x ignored", value);
        return;
    }
    block_verify(block);
    {
        const uint8_t *tail = (const uint8_t *)(uintptr_t)value + block->requested;
        for (uint32_t index = 0; index < HEAP_CANARY_SIZE; index++) {
            if (tail[index] != heap_canary[index]) heap_corrupted("write past the end of a block", block);
        }
    }
    used_bytes -= block->size;
    used_blocks--;

    /* Mark the header free before any merge: if it ends up inside a bigger
       block, a second kfree of this pointer still reads "free". */
    block->magic = HEAP_MAGIC_FREE;
    block->requested = 0;
    block_seal(block);
    {
        uint8_t *payload = (uint8_t *)(uintptr_t)value;
        uint32_t length = block->size - HEAP_HEADER_SIZE;
        if (length > HEAP_POISON_MAX) length = HEAP_POISON_MAX;
        for (uint32_t index = 0; index < length; index++) payload[index] = HEAP_POISON;
    }

    next = block_next(block);
    if (next->magic == HEAP_MAGIC_FREE) {
        free_list_remove(next);
        block->size += next->size;
    }
    previous = block_previous(block);
    if (previous && previous->magic == HEAP_MAGIC_FREE) {
        free_list_remove(previous);
        previous->size += block->size;
        block = previous;
    }
    next = (heap_block_t *)((uintptr_t)block + block->size);
    block_verify(next);
    block_set_prev_size(next, block->size);
    free_list_insert(block);
    heap_trim(block);
    memory_unlock(flags);
}

void memory_heap_stats(memory_heap_stats_t *stats) {
    uint32_t flags;
    if (!stats) return;
    flags = memory_lock();
    stats->base = heap_base;
    stats->top = heap_top;
    stats->used_bytes = used_bytes;
    stats->free_bytes = free_bytes;
    stats->used_blocks = used_blocks;
    stats->free_blocks = free_blocks;
    memory_unlock(flags);
}

static int check_failed(const char *what, const void *where) {
    vga_log_fail("heap check: %s (0x%x)", what, (uint32_t)(uintptr_t)where);
    return -1;
}

/* Full consistency check, for tests and diagnostics: unlike the allocator
   paths it reports problems instead of panicking. Returns 0 when sound. */
int memory_heap_check(void) {
    uint32_t flags = memory_lock();
    uint32_t address = heap_base, prev_size = 0, previous_free = 0;
    uint32_t walked_used = 0, walked_free = 0, walked_used_bytes = 0, walked_free_bytes = 0;
    uint32_t listed = 0;
    int result = 0;

    if (!heap_end_marker) {
        result = free_list || used_blocks || free_blocks ? check_failed("empty heap with blocks", 0) : 0;
        memory_unlock(flags);
        return result;
    }
    for (;;) {
        const heap_block_t *block = (const heap_block_t *)(uintptr_t)address;
        if (address < heap_base || heap_top - address < HEAP_HEADER_SIZE) {
            result = check_failed("walk left the heap", block);
            break;
        }
        if (block->check != block_check_value(block)) { result = check_failed("bad check word", block); break; }
        if (block->prev_size != prev_size) { result = check_failed("bad boundary tag", block); break; }
        if (block->magic == HEAP_MAGIC_END) {
            if (address + HEAP_HEADER_SIZE != heap_top || block != heap_end_marker)
                result = check_failed("misplaced end marker", block);
            break;
        }
        if (block->size < HEAP_MIN_BLOCK || (block->size & (HEAP_ALIGN - 1)) ||
            block->size > heap_top - address) { result = check_failed("bad size", block); break; }
        if (block->magic == HEAP_MAGIC_FREE) {
            if (previous_free) { result = check_failed("two adjacent free blocks", block); break; }
            walked_free++;
            walked_free_bytes += block->size;
            previous_free = 1;
        } else if (block->magic == HEAP_MAGIC_USED) {
            const uint8_t *tail = (const uint8_t *)block + HEAP_HEADER_SIZE + block->requested;
            if (block->requested + HEAP_HEADER_SIZE + HEAP_CANARY_SIZE > block->size) {
                result = check_failed("request larger than its block", block);
                break;
            }
            for (uint32_t index = 0; index < HEAP_CANARY_SIZE; index++) {
                if (tail[index] != heap_canary[index]) result = check_failed("canary overwritten", block);
            }
            if (result) break;
            walked_used++;
            walked_used_bytes += block->size;
            previous_free = 0;
        } else {
            result = check_failed("bad magic", block);
            break;
        }
        prev_size = block->size;
        address += block->size;
    }
    if (!result) {
        const heap_block_t *previous = 0;
        for (const heap_block_t *block = free_list; block; block = block->next_free) {
            if (++listed > walked_free || block->magic != HEAP_MAGIC_FREE || block->prev_free != previous) {
                result = check_failed("free list broken", block);
                break;
            }
            previous = block;
        }
    }
    if (!result && (listed != walked_free || walked_free != free_blocks || walked_used != used_blocks ||
                    walked_free_bytes != free_bytes || walked_used_bytes != used_bytes)) {
        result = check_failed("counters disagree with the walk", 0);
    }
    memory_unlock(flags);
    return result;
}
