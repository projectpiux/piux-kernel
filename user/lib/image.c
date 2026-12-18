#include "image.h"
#include "api.h"
#include "heap.h"
#include "png.h"
#include "../../kernel/fs/vfs.h"

/* Signature, length and name of the first chunk, width and height. */
#define PNG_HEADER_SIZE 24
#define READ_STEP 65536

static const uint8_t png_start[16] = {
    0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'
};

static uint32_t big_endian(const uint8_t *bytes) {
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

static int read_full(int descriptor, uint8_t *buffer, int size) {
    int total = 0;
    while (total < size) {
        int count = user_read(descriptor, buffer + total, size - total);
        if (count <= 0) break;
        total += count;
    }
    return total;
}

/* Reads what follows the header into a block that grows with the file. */
static image_status_t read_file(int descriptor, const uint8_t *header, uint8_t **file, int *file_size) {
    uint8_t *buffer = 0;
    int capacity = 0;
    int size = PNG_HEADER_SIZE;
    for (;;) {
        int count;
        uint8_t *larger;
        if (capacity >= IMAGE_MAX_FILE) {
            user_free(buffer);
            return IMAGE_FILE_TOO_LARGE;
        }
        capacity += READ_STEP;
        larger = user_realloc(buffer, (uint32_t)capacity);
        if (!larger) {
            user_free(buffer);
            return IMAGE_NO_MEMORY;
        }
        if (!buffer) for (int index = 0; index < PNG_HEADER_SIZE; index++) larger[index] = header[index];
        buffer = larger;
        count = read_full(descriptor, buffer + size, capacity - size);
        size += count;
        if (size < capacity) break;
    }
    *file = buffer;
    *file_size = size;
    return IMAGE_OK;
}

image_status_t image_load(const char *path, int channels, image_t *image) {
    uint8_t header[PNG_HEADER_SIZE];
    uint8_t *file;
    uint8_t *pixels;
    uint8_t *decoded;
    uint32_t width, height, size;
    int file_size;
    int decoded_width, decoded_height;
    image_status_t status;
    int descriptor = user_open(path, VFS_O_READ);
    if (descriptor < 0) return IMAGE_NO_FILE;

    /* The size comes first: an image that cannot be shown takes no memory. */
    status = read_full(descriptor, header, PNG_HEADER_SIZE) == PNG_HEADER_SIZE ? IMAGE_OK : IMAGE_NOT_PNG;
    for (int index = 0; index < (int)sizeof(png_start); index++)
        if (status == IMAGE_OK && header[index] != png_start[index]) status = IMAGE_NOT_PNG;
    width = big_endian(header + 16);
    height = big_endian(header + 20);
    if (status == IMAGE_OK && (width == 0 || height == 0)) status = IMAGE_NOT_PNG;
    if (status == IMAGE_OK && (width > IMAGE_MAX_WIDTH || height > IMAGE_MAX_HEIGHT)) status = IMAGE_TOO_LARGE;
    if (status != IMAGE_OK) {
        user_close(descriptor);
        return status;
    }

    /* The pixels that stay are allocated before the file and the buffers of the
       decoder, which are then at the end of the heap: freeing them gives the
       memory back to the kernel. */
    size = width * height * (uint32_t)channels;
    pixels = user_malloc(size);
    if (!pixels) {
        user_close(descriptor);
        return IMAGE_NO_MEMORY;
    }
    status = read_file(descriptor, header, &file, &file_size);
    user_close(descriptor);
    if (status != IMAGE_OK) {
        user_free(pixels);
        return status;
    }
    decoded = png_decode(file, file_size, &decoded_width, &decoded_height, channels);
    if (!decoded) status = png_out_of_memory() ? IMAGE_NO_MEMORY : IMAGE_NOT_PNG;
    else for (uint32_t index = 0; index < size; index++) pixels[index] = decoded[index];
    png_free(decoded);
    user_free(file);
    if (status != IMAGE_OK) {
        user_free(pixels);
        return status;
    }
    image->pixels = pixels;
    image->width = (int)width;
    image->height = (int)height;
    return IMAGE_OK;
}

void image_free(image_t *image) {
    user_free(image->pixels);
    image->pixels = 0;
    image->width = 0;
    image->height = 0;
}

const char *image_status_text(image_status_t status) {
    switch (status) {
    case IMAGE_OK: return "";
    case IMAGE_NO_FILE: return "Could not open the file";
    case IMAGE_FILE_TOO_LARGE: return "File is larger than 2 MB";
    case IMAGE_NOT_PNG: return "Not a PNG image, or damaged";
    case IMAGE_TOO_LARGE: return "Image is larger than 1920x1080";
    case IMAGE_NO_MEMORY: return "Not enough memory to open the image";
    }
    return "";
}
