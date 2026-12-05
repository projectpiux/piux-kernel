#include <stdint.h>
#include "desktop_entries.h"
#include "app_registry.h"
#include "../lib/api.h"
#include "../../kernel/fs/vfs.h"

#define ENTRY_LIMIT       32
#define SEEN_LIMIT        64
#define FILE_LIMIT        1536
#define LISTING_LIMIT     1024
#define PATH_LIMIT        256
#define ENV_LIMIT         256
#define DEFAULT_DATA_DIRS "/usr/local/share:/usr/share"

static desktop_entry_t entries[ENTRY_LIMIT];
static int entry_count;
static char seen_ids[SEEN_LIMIT][DESKTOP_ID_SIZE];
static int seen_count;
static char file_text[FILE_LIMIT + 1];
static char listing_text[LISTING_LIMIT];

/* ---- small string helpers (no C library in user space) ---- */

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

/* Copies source into destination, truncating to capacity - 1. */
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
        if (length + 1 >= capacity) {
            destination[length] = '\0';
            return -1;
        }
        destination[length++] = source[index++];
    }
    destination[length] = '\0';
    return 0;
}

static int is_space(char character) {
    return character == ' ' || character == '\t' || character == '\r';
}

/* Removes leading and trailing blanks in place and returns the trimmed text. */
static char *text_trim(char *text) {
    char *start = text;
    int length;
    while (is_space(*start)) start++;
    length = text_length(start);
    while (length > 0 && is_space(start[length - 1])) start[--length] = '\0';
    return start;
}

static int ends_with_desktop(const char *name) {
    int length = text_length(name);
    return length > 8 && text_equal(name + length - 8, ".desktop");
}

/* ---- Exec= handling ---- */

/* Drops the XDG field codes (%f, %U, ...) that a launcher without arguments
   has nothing to substitute for; "%%" becomes "%". */
static void clean_exec(char *destination, int capacity, const char *source) {
    int length = 0;
    int index = 0;
    if (capacity <= 0) return;
    while (source[index] && length + 1 < capacity) {
        if (source[index] == '%' && source[index + 1] == '%') {
            destination[length++] = '%';
            index += 2;
        } else if (source[index] == '%' && source[index + 1] != '\0') {
            index += 2;
        } else {
            destination[length++] = source[index++];
        }
    }
    destination[length] = '\0';
}

/* ---- desktop file parsing ---- */

static void remember_id(const char *id) {
    if (seen_count >= SEEN_LIMIT) return;
    text_copy(seen_ids[seen_count], id, DESKTOP_ID_SIZE);
    seen_count++;
}

static int id_seen(const char *id) {
    for (int index = 0; index < seen_count; index++)
        if (text_equal(seen_ids[index], id)) return 1;
    return 0;
}

/* Parses the [Desktop Entry] group of a file. Returns 1 when the entry is
   valid and visible, 0 otherwise. */
static int parse_desktop_file(char *text, int length, desktop_entry_t *entry) {
    char *cursor = text;
    char *end = text + length;
    int in_entry = 0;
    int type_ok = 0;
    int hidden = 0;
    int has_name = 0;
    int has_exec = 0;
    char builtin_name[24] = "";

    entry->name[0] = '\0';
    entry->comment[0] = '\0';
    entry->exec[0] = '\0';
    entry->terminal = 0;
    entry->builtin = 0;

    while (cursor < end && *cursor) {
        char *line = cursor;
        char *equals;
        char *key;
        char *value;
        while (cursor < end && *cursor && *cursor != '\n') cursor++;
        if (cursor < end && *cursor == '\n') *cursor++ = '\0';

        line = text_trim(line);
        if (line[0] == '\0' || line[0] == '#') continue;
        if (line[0] == '[') {
            in_entry = text_equal(line, "[Desktop Entry]");
            continue;
        }
        if (!in_entry) continue;

        equals = line;
        while (*equals && *equals != '=') equals++;
        if (*equals != '=') continue;
        *equals = '\0';
        key = text_trim(line);
        value = text_trim(equals + 1);

        if (text_equal(key, "Type")) type_ok = text_equal(value, "Application");
        else if (text_equal(key, "Name") && !has_name) {
            text_copy(entry->name, value, DESKTOP_NAME_SIZE);
            has_name = value[0] != '\0';
        } else if (text_equal(key, "Comment")) text_copy(entry->comment, value, DESKTOP_COMMENT_SIZE);
        else if (text_equal(key, "Exec")) {
            clean_exec(entry->exec, DESKTOP_EXEC_SIZE, value);
            has_exec = entry->exec[0] != '\0';
        } else if (text_equal(key, "Terminal")) entry->terminal = text_equal(value, "true");
        else if (text_equal(key, "Hidden") || text_equal(key, "NoDisplay")) {
            if (text_equal(value, "true")) hidden = 1;
        } else if (text_equal(key, "X-Piux-Builtin")) text_copy(builtin_name, value, sizeof(builtin_name));
    }

    if (!type_ok || !has_name || hidden) return 0;
    if (builtin_name[0] != '\0') {
        entry->builtin = app_registry_find(builtin_name);
        return entry->builtin != 0;
    }
    return has_exec;
}

/* Lexicographic comparison: negative, zero or positive, like strcmp. */
static int text_compare(const char *left, const char *right) {
    int index = 0;
    while (left[index] && left[index] == right[index]) index++;
    return (unsigned char)left[index] - (unsigned char)right[index];
}

/* Insertion sort by name: the menu is short, and it stays stable. */
static void sort_entries(void) {
    for (int index = 1; index < entry_count; index++) {
        desktop_entry_t current = entries[index];
        int position = index;
        while (position > 0 && text_compare(entries[position - 1].name, current.name) > 0) {
            entries[position] = entries[position - 1];
            position--;
        }
        entries[position] = current;
    }
}

static void read_desktop_file(const char *directory, const char *name) {
    char path[PATH_LIMIT];
    desktop_entry_t entry;
    int fd;
    int total = 0;

    if (id_seen(name)) return;
    remember_id(name);

    text_copy(path, directory, sizeof(path));
    if (text_append(path, sizeof(path), "/") < 0 || text_append(path, sizeof(path), name) < 0) return;
    fd = user_open(path, VFS_O_READ);
    if (fd < 0) return;
    while (total < FILE_LIMIT) {
        int bytes = user_read(fd, file_text + total, FILE_LIMIT - total);
        if (bytes <= 0) break;
        total += bytes;
    }
    user_close(fd);
    file_text[total] = '\0';

    text_copy(entry.id, name, DESKTOP_ID_SIZE);
    if (entry_count < ENTRY_LIMIT && parse_desktop_file(file_text, total, &entry)) {
        entries[entry_count++] = entry;
    }
}

static void scan_directory(const char *directory) {
    int length = user_listdir(directory, listing_text, sizeof(listing_text) - 1);
    int cursor = 0;
    if (length < 0) return;
    listing_text[sizeof(listing_text) - 1] = '\0';
    while (listing_text[cursor]) {
        int line_start = cursor;
        int line_end = cursor;
        while (listing_text[line_end] && listing_text[line_end] != '\n') line_end++;
        listing_text[line_end] = '\0';
        if (listing_text[line_start] == '[' && listing_text[line_start + 1] == 'F') {
            char *name = listing_text + line_start + 7;
            if (ends_with_desktop(name)) read_desktop_file(directory, name);
        }
        cursor = line_end + 1;
        if (line_end >= (int)sizeof(listing_text) - 1) break;
    }
}

/* Builds "<base>/applications" and scans it. */
static void scan_data_base(const char *base) {
    char directory[PATH_LIMIT];
    text_copy(directory, base, sizeof(directory));
    if (text_append(directory, sizeof(directory), "/applications") < 0) return;
    scan_directory(directory);
}

int desktop_entries_load(void) {
    char value[ENV_LIMIT];
    char data_home[PATH_LIMIT];
    char data_dirs[ENV_LIMIT];
    int start = 0;

    entry_count = 0;
    seen_count = 0;

    /* User entries first: they hide system entries with the same file name. */
    if (user_getenv("XDG_DATA_HOME", value, sizeof(value)) > 0 && value[0] == '/') {
        text_copy(data_home, value, sizeof(data_home));
    } else if (user_getenv("HOME", value, sizeof(value)) > 0 && value[0] == '/') {
        text_copy(data_home, value, sizeof(data_home));
        text_append(data_home, sizeof(data_home), "/.local/share");
    } else {
        data_home[0] = '\0';
    }
    if (data_home[0] != '\0') scan_data_base(data_home);

    if (user_getenv("XDG_DATA_DIRS", value, sizeof(value)) > 0) text_copy(data_dirs, value, sizeof(data_dirs));
    else text_copy(data_dirs, DEFAULT_DATA_DIRS, sizeof(data_dirs));

    /* Split on ':' and skip anything that is not an absolute directory. */
    while (data_dirs[start]) {
        char base[PATH_LIMIT];
        int end = start;
        int length;
        while (data_dirs[end] && data_dirs[end] != ':') end++;
        length = end - start;
        if (length > 0 && data_dirs[start] == '/' && length < (int)sizeof(base) - 1) {
            for (int index = 0; index < length; index++) base[index] = data_dirs[start + index];
            base[length] = '\0';
            scan_data_base(base);
        }
        start = data_dirs[end] ? end + 1 : end;
    }

    sort_entries();
    return entry_count;
}

int desktop_entries_count(void) {
    return entry_count;
}

const desktop_entry_t *desktop_entries_get(int index) {
    if (index < 0 || index >= entry_count) return 0;
    return &entries[index];
}

/* Splits "program arguments", resolves a bare program name through PATH, and
   starts it detached. */
int desktop_entry_spawn(const char *exec) {
    char program[DESKTOP_EXEC_SIZE];
    char arguments[DESKTOP_EXEC_SIZE];
    char path[ENV_LIMIT];
    int index = 0;
    int length = 0;
    int fd;

    if (!exec || exec[0] == '\0') return -1;
    while (exec[index] && exec[index] != ' ' && length + 1 < (int)sizeof(program)) program[length++] = exec[index++];
    program[length] = '\0';
    while (exec[index] == ' ') index++;
    text_copy(arguments, exec + index, sizeof(arguments));

    if (program[0] != '/') {
        /* Bare names are looked up in PATH, as a shell would. */
        char candidate[PATH_LIMIT];
        int start = 0;
        int found = 0;
        if (user_getenv("PATH", path, sizeof(path)) < 0) return -1;
        while (path[start] && !found) {
            int end = start;
            int dir_length;
            while (path[end] && path[end] != ':') end++;
            dir_length = end - start;
            if (dir_length > 0 && path[start] == '/' && dir_length + 2 + text_length(program) < (int)sizeof(candidate)) {
                for (int position = 0; position < dir_length; position++) candidate[position] = path[start + position];
                candidate[dir_length] = '\0';
                text_append(candidate, sizeof(candidate), "/");
                text_append(candidate, sizeof(candidate), program);
                fd = user_open(candidate, VFS_O_READ);
                if (fd >= 0) {
                    user_close(fd);
                    text_copy(program, candidate, sizeof(program));
                    found = 1;
                }
            }
            start = path[end] ? end + 1 : end;
        }
        if (!found) return -1;
    }
    return user_spawn(program, arguments) < 0 ? -1 : 0;
}
