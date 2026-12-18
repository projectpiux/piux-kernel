#ifndef PIUX_USER_IMAGE_H
#define PIUX_USER_IMAGE_H

#include <stdint.h>

/* Limits on what is accepted. */
#define IMAGE_MAX_WIDTH  1920
#define IMAGE_MAX_HEIGHT 1080
#define IMAGE_MAX_FILE   (2 * 1024 * 1024)

typedef enum {
    IMAGE_OK,
    IMAGE_NO_FILE,
    IMAGE_FILE_TOO_LARGE,
    IMAGE_NOT_PNG,
    IMAGE_TOO_LARGE,
    IMAGE_NO_MEMORY
} image_status_t;

typedef struct {
    uint8_t *pixels;            /* width * height * channels bytes, by rows */
    int width;
    int height;
} image_t;

/* Reads a PNG file. channels is 3 (RGB) or 4 (RGBA). When it succeeds the
   caller frees the pixels with image_free(); when it fails *image is as it
   was. The memory for the decoding is given back before it returns. */
image_status_t image_load(const char *path, int channels, image_t *image);

void image_free(image_t *image);

/* A sentence for the user; "" for IMAGE_OK. */
const char *image_status_text(image_status_t status);

#endif
