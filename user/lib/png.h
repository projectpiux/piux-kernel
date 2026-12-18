#pragma once
#include <stdint.h>

/* Decode a PNG from an in-memory buffer.
 * Returns the pixels, to free with png_free(), or NULL on error.
 * *w, *h: image width and height in pixels.
 * desired_comp: number of output channels (3=RGB, 4=RGBA, 0=file native).
 * Programs that read files use image.h. */
uint8_t *png_decode(const uint8_t *data, int len,
                    int *w, int *h, int desired_comp);

/* Whether the last png_decode failed because of memory and not of the data. */
int png_out_of_memory(void);

void png_free(uint8_t *pixels);
