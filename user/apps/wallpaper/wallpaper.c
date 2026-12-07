#include <stdint.h>
#include "wallpaper.h"
#include "../../desktop/desktop.h"
#include "../../lib/api.h"

/*
 * "Wallpaper": lists the backgrounds installed in /usr/share/backgrounds/piux
 * and sets the desktop background. Up/Down select, Enter or a click applies.
 * PNG files in the folder are listed directly (no sidecar conversion needed).
 */

#define BACKGROUND_DIRECTORY "/usr/share/backgrounds/piux"
#define DEFAULT_NAME         "Default (gradient)"
#define HEADER_HEIGHT        64
#define LIST_TOP             (HEADER_HEIGHT + 12)
#define ROW_HEIGHT           24
#define LIST_LEFT            16
#define TEXT_LEFT            16
#define FOOTER_HEIGHT       24
#define STATUS_HEIGHT       24
#define ITEM_LIMIT          16
#define NAME_LIMIT          48
#define PATH_LIMIT          128
#define LISTING_LIMIT       1024
#define STATUS_LIMIT        96

#define COLOR_HEADER     0x0B60B0u
#define COLOR_TITLE      0xFFFFFFu
#define COLOR_SUBTITLE   0xD0E0F0u
#define COLOR_BACKGROUND 0x14181Fu
#define COLOR_ROW        0x1C222Bu
#define COLOR_ROW_ON     0x242830u
#define COLOR_TEXT       0xE0E0E0u
#define COLOR_MUTED      0x9098A0u
#define COLOR_HEADING    0x7FBAFFu
#define COLOR_FOOTER     0x606870u

typedef struct {
    char name[NAME_LIMIT];
    char path[PATH_LIMIT];
} wallpaper_item_t;

static wallpaper_item_t items[ITEM_LIMIT];
static int item_count;
static int selected;
static int top_item;
static int visible_rows;
static char status[STATUS_LIMIT];
static char listing[LISTING_LIMIT];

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

static int text_starts_with(const char *text, const char *prefix) {
    int index = 0;
    while (prefix[index] && text[index] == prefix[index]) index++;
    return prefix[index] == '\0';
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

static void append_text(char *destination, int capacity, const char *source) {
    int length = text_length(destination);
    int index = 0;
    while (source[index] && length + 1 < capacity) destination[length++] = source[index++];
    destination[length] = '\0';
}

static void add_item(const char *name, const char *path) {
    if (item_count >= ITEM_LIMIT) return;
    copy_text(items[item_count].name, name, NAME_LIMIT);
    copy_text(items[item_count].path, path, PATH_LIMIT);
    item_count++;
}

/* Lists the default entry and every <name>.png in the background folder. */
static void load_items(void) {
    char *line;

    item_count = 0;
    add_item(DEFAULT_NAME, "");

    listing[0] = '\0';
    if (user_listdir(BACKGROUND_DIRECTORY, listing, sizeof listing) != 0) return;
    listing[LISTING_LIMIT - 1] = '\0';

    line = listing;
    while (*line) {
        char *end = line;
        char *next;
        while (*end && *end != '\n') end++;
        next = *end == '\n' ? end + 1 : end;
        *end = '\0';

        /* Lines look like "[FILE] name" or "[DIR]  name". */
        if (text_starts_with(line, "[FILE] ")) {
            char *name = line + 7;
            int length = text_length(name);
            if (length > 4 && text_equal(name + length - 4, ".png") && item_count < ITEM_LIMIT) {
                char path[PATH_LIMIT];
                char label[NAME_LIMIT];
                copy_text(path, BACKGROUND_DIRECTORY, PATH_LIMIT);
                append_text(path, PATH_LIMIT, "/");
                append_text(path, PATH_LIMIT, name);
                copy_text(label, name, length - 3 < NAME_LIMIT ? length - 3 : NAME_LIMIT);
                add_item(label, path);
            }
        }
        line = next;
    }
}

static int index_of_current(void) {
    const char *current = desktop_wallpaper_path();
    for (int index = 0; index < item_count; index++)
        if (text_equal(items[index].path, current)) return index;
    return 0;
}

static void apply_selected(void) {
    const wallpaper_item_t *item = &items[selected];
    if (desktop_set_wallpaper(item->path) == 0) {
        copy_text(status, "Background set: ", STATUS_LIMIT);
        append_text(status, STATUS_LIMIT, item->name);
    } else {
        copy_text(status, "Could not load: ", STATUS_LIMIT);
        append_text(status, STATUS_LIMIT, item->name);
    }
}

static void move_selection(int delta) {
    selected += delta;
    if (selected < 0) selected = 0;
    if (selected >= item_count) selected = item_count - 1;
}

/* Keeps the selected row inside the visible part of the list. */
static void keep_visible(void) {
    if (visible_rows <= 0) return;
    if (selected < top_item) top_item = selected;
    if (selected >= top_item + visible_rows) top_item = selected - visible_rows + 1;
    if (top_item < 0) top_item = 0;
}

/* Index of the item drawn at a content y coordinate, or -1. */
static int item_at(int y) {
    int row;
    if (y < LIST_TOP) return -1;
    row = (y - LIST_TOP) / ROW_HEIGHT;
    if (row >= visible_rows) return -1;
    if (top_item + row >= item_count) return -1;
    return top_item + row;
}

static void render_header(app_context_t *context) {
    int x = context->content.x;
    int y = context->content.y;
    pixel_fill_rect(x, y, context->content.width, HEADER_HEIGHT, COLOR_HEADER);
    pixel_draw_text_scaled(x + TEXT_LEFT, y + 10, "Wallpaper", COLOR_TITLE, 2);
    pixel_draw_text(x + TEXT_LEFT, y + HEADER_HEIGHT - 24,
                    "Choose the desktop background", COLOR_SUBTITLE);
}

static void render_list(app_context_t *context) {
    int x = context->content.x;
    int y = context->content.y;
    int width = context->content.width;
    int bottom = y + context->content.height - FOOTER_HEIGHT - STATUS_HEIGHT;
    const char *current = desktop_wallpaper_path();

    visible_rows = (bottom - (y + LIST_TOP)) / ROW_HEIGHT;
    if (visible_rows > item_count) visible_rows = item_count;
    keep_visible();

    for (int row = 0; row < visible_rows; row++) {
        int index = top_item + row;
        int row_y = y + LIST_TOP + row * ROW_HEIGHT;
        int active = index == selected;
        int is_current = text_equal(items[index].path, current);
        uint32_t background = active ? COLOR_ROW_ON : COLOR_ROW;

        pixel_fill_rect(x + LIST_LEFT, row_y, width - 2 * LIST_LEFT, ROW_HEIGHT - 2, background);
        if (active) pixel_fill_rect(x + LIST_LEFT, row_y, 3, ROW_HEIGHT - 2, COLOR_HEADER);
        pixel_draw_text(x + LIST_LEFT + 12, row_y + (ROW_HEIGHT - 2 - PIXFONT_HEIGHT) / 2,
                        items[index].name, active ? COLOR_TITLE : COLOR_TEXT);
        if (is_current)
            pixel_draw_text(x + width - LIST_LEFT - 12 - pixel_text_width("current"),
                            row_y + (ROW_HEIGHT - 2 - PIXFONT_HEIGHT) / 2, "current", COLOR_HEADING);
    }
    if (item_count == 1) {
        pixel_draw_text(x + LIST_LEFT + 12, y + LIST_TOP + ROW_HEIGHT + 8,
                        "No backgrounds found in /usr/share/backgrounds/piux", COLOR_MUTED);
    }
}

static void wallpaper_render(app_context_t *context) {
    int x = context->content.x;
    int y = context->content.y;
    int width = context->content.width;
    int height = context->content.height;
    int status_y = y + height - FOOTER_HEIGHT - STATUS_HEIGHT;

    pixel_fill_rect(x, y, width, height, COLOR_BACKGROUND);
    render_header(context);
    render_list(context);

    pixel_draw_text(x + TEXT_LEFT, status_y + (STATUS_HEIGHT - PIXFONT_HEIGHT) / 2,
                    status, COLOR_HEADING);
    pixel_fill_rect(x, y + height - FOOTER_HEIGHT, width, FOOTER_HEIGHT, COLOR_ROW);
    pixel_draw_text(x + TEXT_LEFT, y + height - FOOTER_HEIGHT + (FOOTER_HEIGHT - PIXFONT_HEIGHT) / 2,
                    "Up/Down: select   Enter or click: set background", COLOR_FOOTER);
}

static int wallpaper_initialize(app_context_t *context) {
    (void)context;
    status[0] = '\0';
    top_item = 0;
    visible_rows = 0;
    load_items();
    selected = index_of_current();
    return 0;
}

static void wallpaper_handle_event(app_context_t *context, const app_event_t *event) {
    (void)context;
    if (event->type == APP_EVENT_KEY) {
        if (event->key == KEY_ARROW_UP) move_selection(-1);
        else if (event->key == KEY_ARROW_DOWN) move_selection(1);
        else if ((event->key == '\n' || event->key == '\r') && item_count > 0) apply_selected();
        return;
    }
    if (event->buttons & MOUSE_BUTTON_LEFT) {
        int index = item_at(event->y);
        if (index >= 0) {
            selected = index;
            apply_selected();
        }
    }
}

static void wallpaper_shutdown(app_context_t *context) {
    (void)context;
}

const app_definition_t wallpaper_application = {
    "wallpaper",
    "Wallpaper",
    wallpaper_initialize,
    wallpaper_render,
    wallpaper_handle_event,
    wallpaper_shutdown,
    0,
    0
};
