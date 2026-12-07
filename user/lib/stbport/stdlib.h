#pragma once
#include <stddef.h>

/* abs used by formats excluded via STBI_ONLY_PNG, but we define it
   anyway so stb_image.h compiles without touching <stdlib.h>. */
static inline int abs(int x) { return x < 0 ? -x : x; }

/* malloc / free / realloc are intentionally absent: stb_image uses
   STBI_MALLOC / STBI_FREE / STBI_REALLOC_SIZED instead. */
