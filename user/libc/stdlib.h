/*
 * stdlib.h: dynamic memory for Piux programs, in the C subset that cc
 * understands. The memory comes from the process heap (SYS_BRK), which the
 * kernel gives back when the program ends.
 *
 * Every block starts with two ints: the size of its usable part, a multiple of
 * 8, and the address of the next free block, meaningful only while it is free.
 * The free list is kept in address order, so that neighbours can be merged.
 */

#include "piux.h"

#define BLOCK_HEADER 8
/* Free memory at the end of the heap goes back to the kernel above this size. */
#define HEAP_KEEP 131072

int *free_list;

/* Returns n bytes aligned to 8, or 0. The content is not cleared. */
char *malloc(int n) {
    int *block;
    int *previous = 0;
    int *rest;
    int step;
    int padding;
    char *data;
    if (n <= 0 || n > 0x7FFF0000) {
        return 0;
    }
    n = (n + 7) & ~7;
    block = free_list;
    while (block != 0) {
        if (block[0] >= n) {
            break;
        }
        previous = block;
        block = block[1];
    }
    if (block == 0) {
        step = n + BLOCK_HEADER;
        if (step < HEAP_STEP) {
            step = HEAP_STEP;
        }
        /* The first block has to be aligned even if sbrk was used before. */
        padding = (8 - (sys_brk(0) & 7)) & 7;
        data = heap_grow(step + padding);
        if (data == 0 && step > n + BLOCK_HEADER) {
            step = n + BLOCK_HEADER;
            data = heap_grow(step + padding);
        }
        if (data == 0) {
            return 0;
        }
        block = data + padding;
        block[0] = step - BLOCK_HEADER;
        block[1] = 0;
        /* New memory is past every free block: it goes at the end of the list. */
        if (previous == 0) {
            free_list = block;
        } else {
            previous[1] = block;
        }
    }
    data = block;
    if (block[0] >= n + BLOCK_HEADER + 8) {
        rest = data + BLOCK_HEADER + n;
        rest[0] = block[0] - n - BLOCK_HEADER;
        rest[1] = block[1];
        block[0] = n;
    } else {
        rest = block[1];
    }
    if (previous == 0) {
        free_list = rest;
    } else {
        previous[1] = rest;
    }
    return data + BLOCK_HEADER;
}

/* p comes from malloc, calloc or realloc, and is freed once. free(0) is fine. */
void free(char *p) {
    int *block;
    int *previous = 0;
    int *next;
    char *end;
    if (p == 0) {
        return;
    }
    block = p - BLOCK_HEADER;
    next = free_list;
    while (next != 0 && next < block) {
        previous = next;
        next = next[1];
    }
    block[1] = next;
    if (previous == 0) {
        free_list = block;
    } else {
        previous[1] = block;
    }
    /* Merge with the following block, then with the preceding one. */
    end = block;
    end = end + BLOCK_HEADER + block[0];
    if (next != 0 && end == next) {
        block[0] = block[0] + BLOCK_HEADER + next[0];
        block[1] = next[1];
    }
    if (previous != 0) {
        end = previous;
        end = end + BLOCK_HEADER + previous[0];
        if (end == block) {
            previous[0] = previous[0] + BLOCK_HEADER + block[0];
            previous[1] = block[1];
            block = previous;
        }
    }
    /* A large free block at the very end of the heap goes back to the kernel. */
    if (block[1] == 0 && block[0] >= HEAP_KEEP) {
        end = block;
        end = end + BLOCK_HEADER + block[0];
        if (sys_brk(0) == end) {
            previous = 0;
            next = free_list;
            while (next != block) {
                previous = next;
                next = next[1];
            }
            if (sys_brk(block) == block) {
                if (previous == 0) {
                    free_list = 0;
                } else {
                    previous[1] = 0;
                }
            }
        }
    }
}

/* count elements of size bytes, all zero. */
char *calloc(int count, int size) {
    char *p;
    if (count <= 0 || size <= 0 || count > 0x7FFF0000 / size) {
        return 0;
    }
    p = malloc(count * size);
    if (p != 0) {
        mem_zero(p, count * size);
    }
    return p;
}

/* Changes the size of a block, moving it if needed. On failure it returns 0 and
   p is still valid. */
char *realloc(char *p, int n) {
    int *block;
    char *moved;
    if (p == 0) {
        return malloc(n);
    }
    if (n <= 0) {
        free(p);
        return 0;
    }
    block = p - BLOCK_HEADER;
    if (block[0] >= n) {
        return p;
    }
    moved = malloc(n);
    if (moved != 0) {
        mem_copy(moved, p, block[0]);
        free(p);
    }
    return moved;
}
