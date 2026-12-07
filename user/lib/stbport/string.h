#pragma once
#include <stddef.h>

/* External declarations only — the actual bodies live in png.c with
   -fno-builtin so GCC cannot turn the byte loops back into calls to memcpy. */
extern void *memcpy(void *, const void *, size_t);
extern void *memset(void *, int, size_t);
extern void *memmove(void *, const void *, size_t);
