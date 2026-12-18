#ifndef PIUX_USER_HEAP_H
#define PIUX_USER_HEAP_H

#include <stdint.h>

/*
 * Dynamic memory of a program, on top of SYS_BRK. Large memory goes back to the
 * kernel as soon as it is at the end of the heap: who needs both a block to keep
 * and others to work with allocates the first one before the others.
 *
 * (C programs compiled by cc on Piux have the same in user/libc/stdlib.h.)
 */

/* Aligned to 8 bytes and not cleared; 0 if there is no memory. */
void *user_malloc(uint32_t size);

/* On failure returns 0 and the block stays as it was. */
void *user_realloc(void *pointer, uint32_t size);

void user_free(void *pointer);

#endif
