#include <stdint.h>
#include "wallpaper.h"
#include "../lib/api.h"
#include "../lib/heap.h"
#include "../lib/image.h"
#include "../../kernel/fs/vfs.h"

/*
 * Desktop background. The PNG file is decoded once, when it is chosen, and kept
 * as RGB pixels at the size of the screen: not at its own size, which can need
 * more memory and shows nothing more. If the resolution changes the file is read
 * again. A rectangle is drawn in bands with video_restore_region (32-bit pixels
 * 0x00RRGGBB, row stride = width).
 */

#define WALLPAPER_BAND        32
#define PATH_LIMIT            256
#define CONFIG_DIRECTORY      "piux"
#define CONFIG_NAME           "wallpaper.conf"

static uint8_t *pixels;         /* 0 when the background is the gradient */
static uint32_t *band_pixels;   /* one band, as wide as the screen */
static int pixels_width;
static int pixels_height;
static char loaded_path[WALLPAPER_PATH_SIZE];

/* ---- small string helpers (no C library in user space) ---- */

static int text_length(const char *text) {
    int length = 0;
    while (text[length]) length++;
    return length;
}

static void copy_text(char *destination, const char *source, int capacity) {
    int index = 0;
    if (capacity <= 0) return;
    while (source[index] && index + 1 < capacity) {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static int text_equal(const char *a, const char *b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}

static int append_text(char *destination, int capacity, const char *source) {
    int length = text_length(destination);
    int index = 0;
    while (source[index]) {
        if (length + 1 >= capacity) {
            destination[length] = '\0';
            return -1;
        }
        destination[length++] = source[index++];
    }
    destination[length] = '\0';
    return 0;
}

/* ---- loading ---- */

static void release(void) {
    user_free(band_pixels);
    user_free(pixels);
    band_pixels = 0;
    pixels = 0;
    loaded_path[0] = '\0';
}

/* Makes room for an image of the size of the screen. What is there already is
   kept if it has the right size. */
static int reserve(int width, int height) {
    if (pixels && pixels_width == width && pixels_height == height) return 0;
    release();
    pixels = user_malloc((uint32_t)width * (uint32_t)height * 3u);
    band_pixels = user_malloc((uint32_t)width * WALLPAPER_BAND * 4u);
    if (!pixels || !band_pixels) {
        release();
        return -1;
    }
    pixels_width = width;
    pixels_height = height;
    return 0;
}

/* Cover mapping: the largest window with the screen's aspect ratio is taken
   from the centre of the image and stretched to the screen. */
static void scale_to_screen(const image_t *image) {
    int window_width;
    int window_height;
    int origin_x;
    int origin_y;
    uint8_t *destination = pixels;

    if ((uint32_t)image->width * (uint32_t)pixels_height > (uint32_t)image->height * (uint32_t)pixels_width) {
        window_height = image->height;
        window_width = image->height * pixels_width / pixels_height;
    } else {
        window_width = image->width;
        window_height = image->width * pixels_height / pixels_width;
    }
    if (window_width <= 0) window_width = 1;
    if (window_height <= 0) window_height = 1;
    origin_x = (image->width - window_width) / 2;
    origin_y = (image->height - window_height) / 2;

    for (int row = 0; row < pixels_height; row++) {
        const uint8_t *source_row = image->pixels +
            (uint32_t)(origin_y + row * window_height / pixels_height) * (uint32_t)image->width * 3u;
        for (int column = 0; column < pixels_width; column++) {
            const uint8_t *source = source_row + (uint32_t)(origin_x + column * window_width / pixels_width) * 3u;
            *destination++ = source[0];
            *destination++ = source[1];
            *destination++ = source[2];
        }
    }
}

/* Reads the file for the present size of the screen. On failure the background
   stays as it was. */
static int load_for_screen(const char *path) {
    int had_pixels = pixels != 0;
    char wanted[WALLPAPER_PATH_SIZE];
    image_t image;
    if (video_pixel_width <= 0 || video_pixel_height <= 0) return -1;
    copy_text(wanted, path, sizeof wanted);         /* it may be loaded_path */
    /* First, so that it is below the memory that the decoding gives back. */
    if (reserve(video_pixel_width, video_pixel_height) < 0) return -1;
    if (image_load(wanted, 3, &image) != IMAGE_OK) {
        if (!had_pixels || !loaded_path[0]) release();
        return -1;
    }
    scale_to_screen(&image);
    image_free(&image);
    copy_text(loaded_path, wanted, sizeof loaded_path);
    return 0;
}

int wallpaper_load(const char *path) {
    if (!path || !path[0]) {
        release();
        return 0;
    }
    /* Skip the disk read if the same file is already in memory. */
    if (pixels && text_equal(loaded_path, path)) return 0;
    return load_for_screen(path);
}

const char *wallpaper_path(void) {
    return loaded_path;
}

int wallpaper_draw(int x, int y, int width, int height) {
    if (!pixels) return -1;
    if ((pixels_width != video_pixel_width || pixels_height != video_pixel_height) &&
        load_for_screen(loaded_path) < 0) return -1;

    if (x < 0) { width += x; x = 0; }
    if (y < 0) { height += y; y = 0; }
    if (x + width > pixels_width) width = pixels_width - x;
    if (y + height > pixels_height) height = pixels_height - y;
    if (width <= 0 || height <= 0) return 0;

    for (int row = y; row < y + height; row += WALLPAPER_BAND) {
        int band = y + height - row;
        if (band > WALLPAPER_BAND) band = WALLPAPER_BAND;
        for (int line = 0; line < band; line++) {
            const uint8_t *source = pixels + ((uint32_t)(row + line) * (uint32_t)pixels_width + (uint32_t)x) * 3u;
            uint32_t *destination = band_pixels + line * width;
            for (int column = 0; column < width; column++, source += 3)
                destination[column] = ((uint32_t)source[0] << 16) | ((uint32_t)source[1] << 8) | source[2];
        }
        video_restore_region(x, row, width, band, (const uint8_t *)band_pixels);
    }
    return 0;
}

/* ---- configuration ---- */

/* $XDG_CONFIG_HOME when absolute, otherwise $HOME/.config. */
static int config_base(char *buffer, int capacity) {
    char value[PATH_LIMIT];
    if (user_getenv("XDG_CONFIG_HOME", value, sizeof value) > 0 && value[0] == '/') {
        copy_text(buffer, value, capacity);
        return 0;
    }
    if (user_getenv("HOME", value, sizeof value) > 0 && value[0] == '/') {
        copy_text(buffer, value, capacity);
        return append_text(buffer, capacity, "/.config");
    }
    return -1;
}

/* Builds the configuration file path: <base>/piux/wallpaper.conf. */
static int config_file(char *base, int base_capacity, char *file, int file_capacity) {
    if (config_base(base, base_capacity) < 0) return -1;
    copy_text(file, base, file_capacity);
    return append_text(file, file_capacity, "/" CONFIG_DIRECTORY "/" CONFIG_NAME);
}

void wallpaper_load_config(void) {
    char base[PATH_LIMIT];
    char file[PATH_LIMIT];
    char text[WALLPAPER_PATH_SIZE + 8];
    int descriptor;
    int count;
    int length;

    if (config_file(base, sizeof base, file, sizeof file) < 0) return;
    descriptor = user_open(file, VFS_O_READ);
    if (descriptor < 0) return;
    count = user_read(descriptor, text, (int)sizeof text - 1);
    user_close(descriptor);
    if (count <= 0) return;
    text[count] = '\0';
    for (int index = 0; index < count; index++) {
        if (text[index] == '\n' || text[index] == '\r') {
            text[index] = '\0';
            break;
        }
    }
    /* "none" and anything that is not an absolute path mean the gradient. */
    if (text[0] != '/') return;

    /* Migrate a saved .ppm path to .png (one-time, transparent to the user). */
    length = text_length(text);
    if (length > 4 &&
        text[length-4] == '.' && text[length-3] == 'p' &&
        text[length-2] == 'p' && text[length-1] == 'm') {
        text[length-3] = 'p';
        text[length-2] = 'n';
        text[length-1] = 'g';
    }

    wallpaper_load(text);
}

int wallpaper_save_config(const char *path) {
    char base[PATH_LIMIT];
    char file[PATH_LIMIT];
    char folder[PATH_LIMIT];
    char temporary[PATH_LIMIT];
    char text[WALLPAPER_PATH_SIZE + 2];
    int length;
    int descriptor;

    if (config_file(base, sizeof base, file, sizeof file) < 0) return -1;
    copy_text(folder, base, sizeof folder);
    if (append_text(folder, sizeof folder, "/" CONFIG_DIRECTORY) < 0) return -1;
    /* mkdir is not recursive, and fails harmlessly when the folder exists. */
    user_mkdir(base);
    user_mkdir(folder);

    copy_text(temporary, file, sizeof temporary);
    if (append_text(temporary, sizeof temporary, ".tmp") < 0) return -1;

    if (path && path[0]) copy_text(text, path, sizeof text - 1);
    else copy_text(text, "none", sizeof text - 1);
    length = text_length(text);
    text[length++] = '\n';
    text[length] = '\0';

    /* Same order as Notepad: ext2 cannot shrink a file, so the old one is
       removed before the new one is renamed into place. */
    user_unlink(temporary);
    descriptor = user_open(temporary, VFS_O_WRITE | VFS_O_CREATE);
    if (descriptor < 0) return -1;
    if (user_write_fd(descriptor, text, length) != length) {
        user_close(descriptor);
        user_unlink(temporary);
        return -1;
    }
    user_close(descriptor);
    user_unlink(file);
    if (user_rename(temporary, file) != 0) return -1;
    return 0;
}
