#include <stdint.h>
#include "imageviewer.h"
#include "../../lib/api.h"
#include "../../lib/png.h"
#include "../../../kernel/fs/vfs.h"

/*
 * "Image Viewer": shows a PNG file scaled to fit the window. The File Manager
 * opens images here through open_path (the program that mimeapps.list names
 * for image/png). Left/Right (or a click on the left/right half of the image)
 * move to the previous/next PNG in the same folder.
 */

#define IV_PATH_LIMIT    256
#define IV_NAME_LIMIT    64
#define IV_FILE_LIMIT    32
#define IV_LISTING_LIMIT 2048
#define IV_MAX_WIDTH     1920
#define IV_MAX_HEIGHT    1080
#define IV_BAND          32
#define IV_INPUT_MAX     (2 * 1024 * 1024)
/* Bump heap for the PNG decoder: file copy + inflated data + RGB pixels. */
#define IV_HEAP_SIZE     (16 * 1024 * 1024)
#define IV_FOOTER_H      26
#define IV_PAD           8

#define C_BACKGROUND 0x0C1016u
#define C_FOOTER     0x1C222Bu
#define C_TEXT       0xE0E0E0u
#define C_MUTED      0x9098A0u
#define C_ERROR      0xFF8080u

static uint8_t input_buffer[IV_INPUT_MAX];
static uint8_t decode_heap[IV_HEAP_SIZE];
static uint32_t band_pixels[IV_MAX_WIDTH * IV_BAND];

static const uint8_t *pixels;       /* RGB, source_width * source_height * 3 */
static int source_width;
static int source_height;
static char current_path[IV_PATH_LIMIT];
static char message[96];
static int message_error;
static int have_state;

static char listing[IV_LISTING_LIMIT];
static char names[IV_FILE_LIMIT][IV_NAME_LIMIT];
static int name_count;
static int name_index;

static int text_length(const char *text) {
    int length = 0;
    while (text[length]) length++;
    return length;
}

static int text_equal(const char *left, const char *right) {
    int index = 0;
    while (left[index] && left[index] == right[index]) index++;
    return left[index] == right[index];
}

static void text_copy(char *destination, const char *source, int capacity) {
    int index = 0;
    if (capacity <= 0) return;
    while (source[index] && index + 1 < capacity) {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static int text_append(char *destination, int capacity, const char *source) {
    int length = text_length(destination);
    int index = 0;
    while (source[index]) {
        if (length + 1 >= capacity) { destination[length] = '\0'; return -1; }
        destination[length++] = source[index++];
    }
    destination[length] = '\0';
    return 0;
}

static void set_message(const char *text, int error) {
    text_copy(message, text, sizeof message);
    message_error = error;
}

static int ends_with_png(const char *name) {
    int length = text_length(name);
    return length > 4 && text_equal(name + length - 4, ".png");
}

/* Splits an absolute path into its folder (no trailing slash; "/" stays "/")
   and base name. */
static void split_path(const char *path, char *folder, int folder_capacity,
                       char *base, int base_capacity) {
    int length = text_length(path);
    int slash = length;
    while (slash > 0 && path[slash - 1] != '/') slash--;
    text_copy(base, path + slash, base_capacity);
    if (slash <= 1) {
        text_copy(folder, "/", folder_capacity);
    } else {
        int count = slash - 1;
        if (count >= folder_capacity) count = folder_capacity - 1;
        for (int index = 0; index < count; index++) folder[index] = path[index];
        folder[count] = '\0';
    }
}

/* Reads the PNG names of a folder into names[] and selects base. */
static void scan_folder(const char *folder, const char *base) {
    char *line;
    name_count = 0;
    name_index = 0;
    listing[0] = '\0';
    if (user_listdir(folder, listing, sizeof listing) != 0) return;
    listing[IV_LISTING_LIMIT - 1] = '\0';
    line = listing;
    while (*line) {
        char *end = line;
        char *next;
        while (*end && *end != '\n') end++;
        next = *end == '\n' ? end + 1 : end;
        *end = '\0';
        /* Lines look like "[FILE] name". */
        if (line[0] == '[' && line[1] == 'F' && line[2] == 'I' && line[3] == 'L' &&
            line[4] == 'E' && line[5] == ']' && line[6] == ' ') {
            const char *name = line + 7;
            if (ends_with_png(name) && name_count < IV_FILE_LIMIT) {
                text_copy(names[name_count], name, IV_NAME_LIMIT);
                if (text_equal(name, base)) name_index = name_count;
                name_count++;
            }
        }
        line = next;
    }
}

/* Decodes the file at path. On failure the image on screen is kept. */
static int load_image(const char *path) {
    int descriptor;
    uint32_t total = 0;
    int width = 0;
    int height = 0;
    uint8_t *decoded;

    descriptor = user_open(path, VFS_O_READ);
    if (descriptor < 0) { set_message("Could not open the file", 1); return -1; }
    while (total < IV_INPUT_MAX) {
        int count = user_read(descriptor, input_buffer + total, (int)(IV_INPUT_MAX - total));
        if (count <= 0) break;
        total += (uint32_t)count;
    }
    user_close(descriptor);
    if (total == 0 || total >= IV_INPUT_MAX) {
        set_message("File is empty or larger than 2 MB", 1);
        return -1;
    }

    png_heap_set(decode_heap, IV_HEAP_SIZE);
    decoded = png_decode(input_buffer, (int)total, &width, &height, 3);
    if (!decoded) { set_message("Not a PNG image, or too large to decode", 1); return -1; }
    if (width <= 0 || height <= 0 || width > IV_MAX_WIDTH || height > IV_MAX_HEIGHT) {
        set_message("Image is larger than 1920x1080", 1);
        return -1;
    }
    pixels = decoded;
    source_width = width;
    source_height = height;
    text_copy(current_path, path, sizeof current_path);
    set_message("", 0);
    return 0;
}

static int open_image(const char *path) {
    char folder[IV_PATH_LIMIT];
    char base[IV_NAME_LIMIT];
    if (!path || path[0] != '/') return -1;
    if (load_image(path) < 0) return -1;
    split_path(path, folder, sizeof folder, base, sizeof base);
    scan_folder(folder, base);
    return 0;
}

static void step_image(int delta) {
    char folder[IV_PATH_LIMIT];
    char base[IV_NAME_LIMIT];
    char path[IV_PATH_LIMIT];
    if (name_count < 2 || !current_path[0]) return;
    split_path(current_path, folder, sizeof folder, base, sizeof base);
    name_index = (name_index + delta + name_count) % name_count;
    text_copy(path, folder, sizeof path);
    if (!text_equal(folder, "/")) text_append(path, sizeof path, "/");
    text_append(path, sizeof path, names[name_index]);
    if (load_image(path) < 0) {
        /* Keep the old name selected so the listing stays consistent. */
        name_index = (name_index - delta + name_count) % name_count;
    }
}

static void draw_image(int x, int y, int width, int height) {
    int draw_width;
    int draw_height;
    int origin_x;
    int origin_y;

    if (!pixels || width <= 0 || height <= 0) return;
    if (width > IV_MAX_WIDTH) width = IV_MAX_WIDTH;

    /* Fit inside the area, keeping the aspect ratio. */
    if ((uint32_t)source_width * (uint32_t)height > (uint32_t)source_height * (uint32_t)width) {
        draw_width = width;
        draw_height = (int)((uint32_t)source_height * (uint32_t)width / (uint32_t)source_width);
    } else {
        draw_height = height;
        draw_width = (int)((uint32_t)source_width * (uint32_t)height / (uint32_t)source_height);
    }
    if (draw_width < 1) draw_width = 1;
    if (draw_height < 1) draw_height = 1;
    origin_x = x + (width - draw_width) / 2;
    origin_y = y + (height - draw_height) / 2;

    for (int row = 0; row < draw_height; row += IV_BAND) {
        int band = draw_height - row;
        if (band > IV_BAND) band = IV_BAND;
        for (int line = 0; line < band; line++) {
            uint32_t source_y = (uint32_t)(row + line) * (uint32_t)source_height / (uint32_t)draw_height;
            const uint8_t *source_row = pixels + source_y * (uint32_t)source_width * 3u;
            uint32_t *destination = band_pixels + line * draw_width;
            for (int column = 0; column < draw_width; column++) {
                uint32_t source_x = (uint32_t)column * (uint32_t)source_width / (uint32_t)draw_width;
                const uint8_t *pixel = source_row + source_x * 3u;
                destination[column] = ((uint32_t)pixel[0] << 16) | ((uint32_t)pixel[1] << 8) | pixel[2];
            }
        }
        video_restore_region(origin_x, origin_y + row, draw_width, band, (const uint8_t *)band_pixels);
    }
}

static void imageviewer_render(app_context_t *context) {
    int x = context->content.x;
    int y = context->content.y;
    int width = context->content.width;
    int height = context->content.height;
    int footer_y = y + height - IV_FOOTER_H;
    int text_y = footer_y + (IV_FOOTER_H - PIXFONT_HEIGHT) / 2;
    char info[IV_PATH_LIMIT + 32];

    pixel_fill_rect(x, y, width, height, C_BACKGROUND);
    if (pixels) {
        draw_image(x + IV_PAD, y + IV_PAD, width - 2 * IV_PAD, height - IV_FOOTER_H - 2 * IV_PAD);
    } else {
        pixel_draw_text(x + IV_PAD * 2, y + IV_PAD * 2, "No image open", C_TEXT);
        pixel_draw_text(x + IV_PAD * 2, y + IV_PAD * 2 + 20,
                        "Open a PNG file from the File Manager.", C_MUTED);
    }

    pixel_fill_rect(x, footer_y, width, IV_FOOTER_H, C_FOOTER);
    if (message[0]) {
        pixel_draw_text(x + IV_PAD, text_y, message, message_error ? C_ERROR : C_TEXT);
    } else if (pixels) {
        char number[12];
        int value;
        int length = 0;
        char digits[12];
        info[0] = '\0';
        text_append(info, sizeof info, current_path);
        text_append(info, sizeof info, "  ");
        value = source_width;
        do { digits[length++] = (char)('0' + value % 10); value /= 10; } while (value);
        for (int i = 0; i < length; i++) number[i] = digits[length - 1 - i];
        number[length] = '\0';
        text_append(info, sizeof info, number);
        text_append(info, sizeof info, "x");
        value = source_height; length = 0;
        do { digits[length++] = (char)('0' + value % 10); value /= 10; } while (value);
        for (int i = 0; i < length; i++) number[i] = digits[length - 1 - i];
        number[length] = '\0';
        text_append(info, sizeof info, number);
        pixel_draw_text(x + IV_PAD, text_y, info, C_MUTED);
        if (name_count > 1) {
            const char *hint = "Left/Right: previous/next";
            pixel_draw_text(x + width - IV_PAD - pixel_text_width(hint), text_y, hint, C_MUTED);
        }
    }
}

static int imageviewer_initialize(app_context_t *context) {
    (void)context;
    /* The decoded image lives in static memory, so a window closed and
       reopened starts empty. */
    pixels = 0;
    source_width = 0;
    source_height = 0;
    current_path[0] = '\0';
    message[0] = '\0';
    message_error = 0;
    name_count = 0;
    name_index = 0;
    context->state = &have_state;
    return 0;
}

static void imageviewer_handle_event(app_context_t *context, const app_event_t *event) {
    if (event->type == APP_EVENT_KEY) {
        if (event->key == KEY_ARROW_LEFT || event->key == KEY_ARROW_UP) step_image(-1);
        else if (event->key == KEY_ARROW_RIGHT || event->key == KEY_ARROW_DOWN) step_image(1);
        return;
    }
    if (event->buttons & MOUSE_BUTTON_LEFT) {
        if (event->x < context->content.x + context->content.width / 2) step_image(-1);
        else step_image(1);
    }
}

static int imageviewer_open_path(app_context_t *context, const char *path) {
    (void)context;
    return open_image(path);
}

static void imageviewer_shutdown(app_context_t *context) {
    context->state = 0;
    pixels = 0;
}

const app_definition_t imageviewer_application = {
    "imageviewer",
    "Image Viewer",
    imageviewer_initialize,
    imageviewer_render,
    imageviewer_handle_event,
    imageviewer_shutdown,
    0,
    imageviewer_open_path
};
