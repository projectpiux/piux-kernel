#pragma once
#include <stdint.h>

/* Point the PNG decoder at a bump-allocator heap.  Call once before
   png_decode and again (with a fresh/reset buffer) for each new image. */
void png_heap_set(uint8_t *buf, int capacity);

/* Reset the bump pointer back to 0, invalidating any previously decoded
   pixel data that lived in the heap. */
void png_heap_reset(void);

/* Decode a PNG from an in-memory buffer.
 * Returns a pointer into the heap passed to png_heap_set, or NULL on error.
 * *w, *h: image width and height in pixels.
 * desired_comp: number of output channels (3=RGB, 4=RGBA, 0=file native). */
uint8_t *png_decode(const uint8_t *data, int len,
                    int *w, int *h, int desired_comp);
