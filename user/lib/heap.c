#include "heap.h"
#include "api.h"

/*
 * Every block has a header. The free ones are in a list in address order, so
 * that neighbours can be merged.
 */
typedef struct block {
    uint32_t size;              /* of the usable part, a multiple of 8 */
    struct block *next;         /* next free block, only while it is free */
} block_t;

#define HEADER ((uint32_t)sizeof(block_t))
#define SIZE_MAX_REQUEST 0x7FFF0000u
/* The heap grows by at least this much, and the free memory at its end goes back
   to the kernel when it is more than HEAP_KEEP. */
#define HEAP_STEP 65536u
#define HEAP_KEEP 131072u

static block_t *free_list;

static uint32_t block_end(const block_t *block) {
    return (uint32_t)(uintptr_t)block + HEADER + block->size;
}

static void *block_data(block_t *block) { return (uint8_t *)block + HEADER; }

static block_t *data_block(void *pointer) { return (block_t *)((uint8_t *)pointer - HEADER); }

static uint32_t align_up(uint32_t value) { return (value + 7) & ~7u; }

/* Adds at least `size` bytes, a multiple of 8, at the end of the heap; returns
   where they start. Start and end are aligned even if the program has moved the
   heap by itself, so that blocks touch each other and can be merged. */
static uint32_t heap_grow(uint32_t size, uint32_t *added) {
    uint32_t start = align_up(user_brk(0));
    uint32_t step = size < HEAP_STEP ? HEAP_STEP : size;
    if (user_brk(start + step) != start + step) {
        step = size;
        if (user_brk(start + step) != start + step) return 0;
    }
    *added = step;
    return start;
}

/* Puts a block in the list, merges it with its neighbours and gives back to the
   kernel what is left free at the end of the heap. */
static void insert_free(block_t *block) {
    block_t *previous = 0;
    block_t *before_previous = 0;
    block_t *next = free_list;
    while (next && next < block) {
        before_previous = previous;
        previous = next;
        next = next->next;
    }
    block->next = next;
    if (previous) previous->next = block;
    else free_list = block;

    if (next && block_end(block) == (uint32_t)(uintptr_t)next) {
        block->size += HEADER + next->size;
        block->next = next->next;
    }
    if (previous && block_end(previous) == (uint32_t)(uintptr_t)block) {
        previous->size += HEADER + block->size;
        previous->next = block->next;
        block = previous;
        previous = before_previous;
    }
    if (!block->next && block->size >= HEAP_KEEP && user_brk(0) == block_end(block) &&
        user_brk((uint32_t)(uintptr_t)block) == (uint32_t)(uintptr_t)block) {
        if (previous) previous->next = 0;
        else free_list = 0;
    }
}

/* Leaves `size` bytes to the block and frees the rest, if it is worth it. */
static void split(block_t *block, uint32_t size) {
    block_t *rest;
    if (block->size < size + HEADER + 8) return;
    rest = (block_t *)((uint8_t *)block + HEADER + size);
    rest->size = block->size - size - HEADER;
    block->size = size;
    insert_free(rest);
}

void *user_malloc(uint32_t size) {
    block_t **link = &free_list;
    block_t *block;
    if (size == 0 || size > SIZE_MAX_REQUEST) return 0;
    size = align_up(size);
    while (*link && (*link)->size < size) link = &(*link)->next;
    if (*link) {
        block = *link;
        *link = block->next;
    } else {
        uint32_t added;
        uint32_t start = heap_grow(size + HEADER, &added);
        if (!start) return 0;
        block = (block_t *)(uintptr_t)start;
        block->size = added - HEADER;
    }
    split(block, size);
    return block_data(block);
}

void user_free(void *pointer) {
    if (pointer) insert_free(data_block(pointer));
}

/* Makes a block larger without moving it: it takes the free one after it, or
   the heap grows if it is the last. */
static int extend(block_t *block, uint32_t size) {
    block_t **link = &free_list;
    uint32_t end = block_end(block);
    while (*link && *link < block) link = &(*link)->next;
    if (*link && (uint32_t)(uintptr_t)*link == end && block->size + HEADER + (*link)->size >= size) {
        block->size += HEADER + (*link)->size;
        *link = (*link)->next;
        return 1;
    }
    if (user_brk(0) == end) {
        uint32_t added;
        if (!heap_grow(size - block->size, &added)) return 0;
        block->size += added;
        return 1;
    }
    return 0;
}

void *user_realloc(void *pointer, uint32_t size) {
    block_t *block;
    void *moved;
    if (!pointer) return user_malloc(size);
    if (size == 0 || size > SIZE_MAX_REQUEST) return 0;
    block = data_block(pointer);
    size = align_up(size);
    if (size <= block->size || extend(block, size)) {
        split(block, size);
        return pointer;
    }
    moved = user_malloc(size);
    if (!moved) return 0;
    for (uint32_t index = 0; index < block->size; index++) ((uint8_t *)moved)[index] = ((uint8_t *)pointer)[index];
    user_free(pointer);
    return moved;
}
