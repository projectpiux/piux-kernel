#include <stdint.h>
#include "mime.h"
#include "api.h"
#include "../../kernel/fs/vfs.h"

#define MIME_FILE_LIMIT 2048
#define MIME_PATH_LIMIT 256
#define MIME_SECTION "[Default Applications]"

static int text_length(const char *text) {
    int length = 0;
    while (text[length]) length++;
    return length;
}

static int text_equal_span(const char *text, int length, const char *other) {
    for (int index = 0; index < length; index++)
        if (other[index] != text[index]) return 0;
    return other[length] == '\0';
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
        if (length + 1 >= capacity) return -1;
        destination[length++] = source[index++];
    }
    destination[length] = '\0';
    return 0;
}

/* Reads a whole file into buffer (NUL-terminated). Returns the length, or -1. */
static int read_file(const char *path, char *buffer, int capacity) {
    int fd = user_open(path, VFS_O_READ);
    int total = 0;
    if (fd < 0) return -1;
    while (total + 1 < capacity) {
        int count = user_read(fd, buffer + total, capacity - 1 - total);
        if (count <= 0) break;
        total += count;
    }
    user_close(fd);
    buffer[total] = '\0';
    return total;
}

/* Searches one mimeapps.list text. Returns 1 and fills out when mime_type is
   set in [Default Applications], 0 otherwise. */
static int search_text(const char *text, const char *mime_type, char *out, int capacity) {
    const char *line = text;
    int in_section = 0;
    int mime_length = text_length(mime_type);
    while (*line) {
        const char *end = line;
        const char *value;
        int key_length;
        int value_length;
        char value_text[MIME_PATH_LIMIT];
        while (*end && *end != '\n') end++;
        /* Trim a leading blank and a trailing carriage return. */
        while (line < end && (*line == ' ' || *line == '\t')) line++;
        if (line < end && *line == '[') {
            int header_length = text_length(MIME_SECTION);
            in_section = (end - line) == header_length &&
                         text_equal_span(line, header_length, MIME_SECTION);
        } else if (in_section) {
            value = line;
            while (value < end && *value != '=') value++;
            key_length = (int)(value - line);
            /* Blanks around the '=' are allowed. */
            while (key_length > 0 && (line[key_length - 1] == ' ' || line[key_length - 1] == '\t'))
                key_length--;
            if (value < end && key_length == mime_length &&
                text_equal_span(line, key_length, mime_type)) {
                const char *item = value + 1;
                while (item < end && (*item == ' ' || *item == '\t')) item++;
                value_length = 0;
                /* Take the first entry; a ';' separates the list. */
                while (item + value_length < end && item[value_length] != ';' &&
                       item[value_length] != '\r' && value_length < MIME_PATH_LIMIT - 1) {
                    value_text[value_length] = item[value_length];
                    value_length++;
                }
                value_text[value_length] = '\0';
                if (value_length > 0) {
                    text_copy(out, value_text, capacity);
                    return 1;
                }
            }
        }
        line = *end ? end + 1 : end;
    }
    return 0;
}

int mime_default_application(const char *mime_type, char *out, int capacity) {
    static char text[MIME_FILE_LIMIT];
    char path[MIME_PATH_LIMIT];
    char config[MIME_PATH_LIMIT];
    int length;
    if (!mime_type || !out || capacity <= 0) return -1;

    /* The user's file is read first, so it overrides the system one. */
    length = user_getenv("XDG_CONFIG_HOME", config, sizeof config);
    if (length <= 0 || config[0] != '/') {
        length = user_getenv("HOME", config, sizeof config);
        if (length <= 0 || config[0] != '/') config[0] = '\0';
        text_append(config, sizeof config, "/.config");
    }
    path[0] = '\0';
    text_append(path, sizeof path, config);
    text_append(path, sizeof path, "/mimeapps.list");
    if (config[0] && read_file(path, text, sizeof text) >= 0 &&
        search_text(text, mime_type, out, capacity)) return 0;

    if (read_file("/etc/xdg/mimeapps.list", text, sizeof text) >= 0 &&
        search_text(text, mime_type, out, capacity)) return 0;
    return -1;
}
