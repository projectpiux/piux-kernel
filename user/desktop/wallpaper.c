#include <stdint.h>
#include "wallpaper.h"
#include "../lib/api.h"
#include "../lib/png.h"
#include "../../kernel/fs/vfs.h"

/*
 * Desktop background.  The PNG file is decoded once into a static heap and
 * the pixel pointer is kept until the next load.  Every screen row is
 * produced from the decoded pixels; a rectangle is drawn in bands with
 * video_restore_region (32-bit pixels 0x00RRGGBB, row stride = width).
 */

#define WALLPAPER_MAX_WIDTH   1920
#define WALLPAPER_MAX_HEIGHT  1080
#define WALLPAPER_BAND        32
#define WALLPAPER_CHUNK       65536
#define PATH_LIMIT            256
#define CONFIG_DIRECTORY      "piux"
#define CONFIG_NAME           "wallpaper.conf"

/* PNG input file read from disk — large enough for any wallpaper PNG. */
#define PNG_INPUT_MAX  (2 * 1024 * 1024)
/* Bump heap for stb_image: covers IDAT + decompressed IDAT + pixel buffer
   + format-conversion buffer for the largest supported image (1920×1080). */
#define PNG_HEAP_SIZE  (22 * 1024 * 1024)

static uint8_t png_input[PNG_INPUT_MAX];
static uint8_t png_heap[PNG_HEAP_SIZE];

static const uint8_t *pixels;
static int source_width;
static int source_height;
static int loaded;
static char loaded_path[WALLPAPER_PATH_SIZE];

/* Source column and row for every screen column and row, rebuilt when the
   screen size changes. */
static int map_width;
static int map_height;
static int x_map[WALLPAPER_MAX_WIDTH];
static int y_map[WALLPAPER_MAX_HEIGHT];

static uint32_t band_pixels[WALLPAPER_MAX_WIDTH * WALLPAPER_BAND];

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

/* ---- loading and mapping ---- */

int wallpaper_load(const char *path) {
    int descriptor;
    uint32_t total = 0;
    int width = 0;
    int height = 0;
    uint8_t *decoded;

    if (!path || !path[0]) {
        loaded = 0;
        loaded_path[0] = '\0';
        map_width = 0;
        map_height = 0;
        return 0;
    }
    /* Skip disk read if the same file is already in memory. */
    if (loaded && text_equal(loaded_path, path)) return 0;

    loaded = 0;
    loaded_path[0] = '\0';
    map_width = 0;
    map_height = 0;

    descriptor = user_open(path, VFS_O_READ);
    if (descriptor < 0) return -1;
    while (total < PNG_INPUT_MAX) {
        uint32_t want = PNG_INPUT_MAX - total;
        int count;
        if (want > WALLPAPER_CHUNK) want = WALLPAPER_CHUNK;
        count = user_read(descriptor, png_input + total, (int)want);
        if (count <= 0) break;
        total += (uint32_t)count;
    }
    user_close(descriptor);
    if (total == 0 || total >= PNG_INPUT_MAX) return -1;

    png_heap_set(png_heap, PNG_HEAP_SIZE);
    decoded = png_decode(png_input, (int)total, &width, &height, 3);
    if (!decoded) return -1;
    if (width <= 0 || height <= 0 ||
        width > WALLPAPER_MAX_WIDTH || height > WALLPAPER_MAX_HEIGHT) return -1;

    pixels = decoded;
    source_width = width;
    source_height = height;
    copy_text(loaded_path, path, WALLPAPER_PATH_SIZE);
    loaded = 1;
    return 0;
}

int wallpaper_change(const char *path) {
    char previous[WALLPAPER_PATH_SIZE];
    copy_text(previous, loaded_path, sizeof previous);
    if (wallpaper_load(path) == 0) return 0;
    /* Keep the background that was on screen. */
    if (previous[0]) wallpaper_load(previous);
    return -1;
}

const char *wallpaper_path(void) {
    return loaded ? loaded_path : "";
}

/* Cover mapping: the largest window with the screen's aspect ratio is taken
   from the centre of the image and stretched to the screen. */
static void build_maps(int screen_width, int screen_height) {
    int window_width;
    int window_height;
    int origin_x;
    int origin_y;

    if ((uint32_t)source_width * (uint32_t)screen_height > (uint32_t)source_height * (uint32_t)screen_width) {
        window_height = source_height;
        window_width = source_height * screen_width / screen_height;
    } else {
        window_width = source_width;
        window_height = source_width * screen_height / screen_width;
    }
    if (window_width <= 0) window_width = 1;
    if (window_height <= 0) window_height = 1;
    origin_x = (source_width - window_width) / 2;
    origin_y = (source_height - window_height) / 2;

    for (int column = 0; column < screen_width; column++)
        x_map[column] = origin_x + column * window_width / screen_width;
    for (int row = 0; row < screen_height; row++)
        y_map[row] = origin_y + row * window_height / screen_height;
    map_width = screen_width;
    map_height = screen_height;
}

int wallpaper_draw(int x, int y, int width, int height) {
    int screen_width = video_pixel_width;
    int screen_height = video_pixel_height;

    if (!loaded || screen_width <= 0 || screen_height <= 0 ||
        screen_width > WALLPAPER_MAX_WIDTH || screen_height > WALLPAPER_MAX_HEIGHT) return -1;

    if (x < 0) { width += x; x = 0; }
    if (y < 0) { height += y; y = 0; }
    if (x + width > screen_width) width = screen_width - x;
    if (y + height > screen_height) height = screen_height - y;
    if (width <= 0 || height <= 0) return 0;

    if (map_width != screen_width || map_height != screen_height) build_maps(screen_width, screen_height);

    for (int row = y; row < y + height; row += WALLPAPER_BAND) {
        int band = y + height - row;
        if (band > WALLPAPER_BAND) band = WALLPAPER_BAND;
        for (int line = 0; line < band; line++) {
            const uint8_t *source_row = pixels + (uint32_t)y_map[row + line] * (uint32_t)source_width * 3u;
            uint32_t *destination = band_pixels + line * width;
            for (int column = 0; column < width; column++) {
                const uint8_t *pixel = source_row + (uint32_t)x_map[x + column] * 3u;
                destination[column] = ((uint32_t)pixel[0] << 16) | ((uint32_t)pixel[1] << 8) | pixel[2];
            }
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
