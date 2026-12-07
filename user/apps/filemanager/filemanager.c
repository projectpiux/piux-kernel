#include <stdint.h>
#include "filemanager.h"
#include "../terminal/terminal.h"
#include "../../lib/api.h"
#include "../../lib/png.h"
#include "../../../kernel/fs/vfs.h"
#include "../../lib/mime.h"
#include "../../desktop/desktop.h"
#include "../../desktop/desktop_entries.h"

/*
 * "File Manager": the folder of the current path as a grid of icons.
 *
 *   mouse     click selects, double click opens (folder: enter it, file: the
 *             program that mimeapps.list names for its type),
 *             toolbar buttons act on the selection, the path bar takes a path,
 *             wheel scrolls
 *   keys      arrows move, Enter opens, Backspace goes up, Del deletes,
 *             N new folder, F new file, R rename, / go to path, H home
 *
 * Creating, renaming and deleting happen in a bottom bar that becomes a text
 * field (Enter confirms, Esc cancels). Every path is absolute, so the working
 * directory of the Terminal never matters here. Icons are 32×32 PNG files
 * in /usr/share/icons/filemanager, pre-scaled at build time and decoded at
 * runtime by the PNG decoder.
 */

#define FM_PATH_LIMIT     256
#define FM_NAME_LIMIT     96
#define FM_ENTRY_LIMIT    64
#define FM_LISTING_LIMIT  4096
#define FM_INPUT_LIMIT    96
#define FM_MESSAGE_LIMIT  160
#define FM_DELETE_DEPTH   6
#define FM_WINDOWS        4
#define FM_DOUBLE_CLICK_TICKS 50    /* the timer runs at 100 Hz */

#define FM_ICON_SIZE  32
#define FM_ICON_BYTES (FM_ICON_SIZE * FM_ICON_SIZE * 4)
#define FM_ICON_FOLDER "/usr/share/icons/filemanager/folder.png"
#define FM_ICON_FILE   "/usr/share/icons/filemanager/file.png"
#define FM_ICON_PNG_MAX  8192
#define FM_ICON_HEAP_SIZE (128 * 1024)

#define FM_CELL_WIDTH   112
#define FM_CELL_HEIGHT  84
#define FM_TOOLBAR_H    36
#define FM_PATHBAR_H    26
#define FM_STATUS_H     26
#define FM_GRID_TOP     (FM_TOOLBAR_H + FM_PATHBAR_H)
#define FM_PAD          8
#define FM_BUTTON_GAP   6
#define FM_BUTTON_PAD   8
#define FM_CHAR_ADVANCE (PIXFONT_WIDTH + PIXFONT_SCALE)

#define C_BACKGROUND      0x14181Fu
#define C_TOOLBAR         0x1C222Bu
#define C_BUTTON          0x2A3340u
#define C_BUTTON_TEXT     0xE0E0E0u
#define C_PATHBAR        0x0F1318u
#define C_PATH_TEXT       0x7FBAFFu
#define C_SELECTED        0x0B60B0u
#define C_TEXT            0xE0E0E0u
#define C_TEXT_FILE       0xB8C0C8u
#define C_MUTED           0x9098A0u
#define C_STATUS          0x1C222Bu
#define C_ERROR           0xFF8080u
#define C_OK              0x80E0A0u
#define C_INPUT           0xFFFFFFu
#define C_FALLBACK_FOLDER 0xE0B040u
#define C_FALLBACK_FILE   0xB0B8C0u

enum {
    BUTTON_UP,
    BUTTON_HOME,
    BUTTON_GO,
    BUTTON_NEW_FOLDER,
    BUTTON_NEW_FILE,
    BUTTON_RENAME,
    BUTTON_DELETE,
    BUTTON_COUNT
};

static const char *const button_labels[BUTTON_COUNT] = {
    "Up", "Home", "Go to", "New folder", "New file", "Rename", "Delete"
};

typedef struct {
    char name[FM_NAME_LIMIT];
    int is_directory;
} fm_entry_t;

typedef enum {
    MODE_BROWSE,
    MODE_INPUT,
    MODE_CONFIRM
} fm_mode_t;

typedef enum {
    INPUT_NEW_FOLDER,
    INPUT_NEW_FILE,
    INPUT_RENAME,
    INPUT_GOTO
} fm_input_t;

typedef struct {
    int in_use;
    char home[FM_PATH_LIMIT];
    char cwd[FM_PATH_LIMIT];
    fm_entry_t entries[FM_ENTRY_LIMIT];
    int entry_count;
    int truncated;
    int readable;
    int selected;
    int scroll_row;
    fm_mode_t mode;
    fm_input_t input_kind;
    char input[FM_INPUT_LIMIT];
    int input_length;
    char message[FM_MESSAGE_LIMIT];
    int message_is_error;
    int last_click;
    uint32_t last_click_ticks;
} fm_state_t;

static fm_state_t states[FM_WINDOWS];
static uint8_t icon_folder[FM_ICON_BYTES];
static uint8_t icon_file[FM_ICON_BYTES];
static int icons_attempted;
static int icon_folder_ready;
static int icon_file_ready;
static uint8_t icon_heap[FM_ICON_HEAP_SIZE];
/* Shared by all windows: deletion runs to completion inside one event. */
static char delete_listing[FM_DELETE_DEPTH][FM_LISTING_LIMIT];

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

static int text_starts_with(const char *text, const char *prefix) {
    int index = 0;
    while (prefix[index]) {
        if (text[index] != prefix[index]) return 0;
        index++;
    }
    return 1;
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

/* Appends source; returns -1 (and keeps what fits) when it does not all fit. */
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

static int text_contains(const char *text, char character) {
    for (int index = 0; text[index]; index++)
        if (text[index] == character) return 1;
    return 0;
}

static char to_lower(char character) {
    return (character >= 'A' && character <= 'Z') ? (char)(character + 32) : character;
}

/* Case-insensitive ordering used to sort the entries. */
static int name_before(const char *left, const char *right) {
    int index = 0;
    while (left[index] && to_lower(left[index]) == to_lower(right[index])) index++;
    return to_lower(left[index]) < to_lower(right[index]);
}

static void append_number(char *destination, int capacity, int value) {
    char digits[12];
    char reversed[12];
    int count = 0;
    int out = 0;
    if (value <= 0) value = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value > 0 && count < 11);
    while (count > 0) reversed[out++] = digits[--count];
    reversed[out] = '\0';
    text_append(destination, capacity, reversed);
}

/* Copies text into out, cut with ".." so that it fits max_width pixels. */
static void fit_text(char *out, int capacity, const char *text, int max_width) {
    int length = text_length(text);
    int max_chars = max_width / FM_CHAR_ADVANCE;
    int keep;
    if (capacity <= 0) return;
    if (length <= max_chars) {
        text_copy(out, text, capacity);
        return;
    }
    if (max_chars <= 0) {
        out[0] = '\0';
        return;
    }
    keep = max_chars - 2;
    if (keep < 0) keep = 0;
    if (keep > capacity - 4) keep = capacity - 4;
    for (int index = 0; index < keep; index++) out[index] = text[index];
    out[keep] = '\0';
    text_append(out, capacity, "..");
}

/* ---- paths and names ---- */

/* Joins a directory and a file name into out. Returns -1 when it does not fit. */
static int join_path(char *out, int capacity, const char *directory, const char *name) {
    text_copy(out, directory, capacity);
    if (!text_equal(directory, "/") && text_append(out, capacity, "/") < 0) return -1;
    return text_append(out, capacity, name);
}

static void parent_of(char *out, int capacity, const char *path) {
    int last = 0;
    int index = 0;
    while (path[index]) {
        if (path[index] == '/') last = index;
        index++;
    }
    if (last == 0) {
        text_copy(out, "/", capacity);
        return;
    }
    text_copy(out, path, last + 1 < capacity ? last + 1 : capacity);
    out[last] = '\0';
}

/* Turns what the user typed (absolute, or relative to base) into a clean
   absolute path: "." is dropped, ".." removes the last component. */
static int resolve_path(char *out, int capacity, const char *base, const char *typed) {
    char source[FM_PATH_LIMIT];
    int length = 0;
    int index = 0;
    if (typed[0] == '/') {
        text_copy(source, typed, sizeof source);
    } else {
        text_copy(source, base, sizeof source);
        if (text_append(source, sizeof source, "/") < 0 ||
            text_append(source, sizeof source, typed) < 0) return -1;
    }
    out[0] = '\0';
    while (source[index]) {
        int start;
        int end;
        int count;
        while (source[index] == '/') index++;
        if (!source[index]) break;
        start = index;
        while (source[index] && source[index] != '/') index++;
        end = index;
        count = end - start;
        if (count == 1 && source[start] == '.') continue;
        if (count == 2 && source[start] == '.' && source[start + 1] == '.') {
            while (length > 0 && out[length - 1] != '/') length--;
            if (length > 0) length--;
            out[length] = '\0';
            continue;
        }
        if (length + 1 + count >= capacity) return -1;
        out[length++] = '/';
        for (int k = 0; k < count; k++) out[length++] = source[start + k];
        out[length] = '\0';
    }
    if (length == 0) text_copy(out, "/", capacity);
    return 0;
}

static int valid_name(const char *name) {
    int index = 0;
    if (!name[0]) return 0;
    if (text_equal(name, ".") || text_equal(name, "..")) return 0;
    while (name[index]) {
        if (name[index] == '/' || (unsigned char)name[index] < 32 || index >= FM_NAME_LIMIT - 1) return 0;
        index++;
    }
    return 1;
}

/* /proc and /dev are generated by the kernel: they can be browsed, not changed. */
static int path_is_readonly(const char *path) {
    if (text_equal(path, "/proc") || text_equal(path, "/dev")) return 1;
    return text_starts_with(path, "/proc/") || text_starts_with(path, "/dev/");
}

/* ---- directory contents ---- */

/* True when something already sits at path. Probing by open also sees names
   that the capped listing missed in a large folder. */
static int path_exists(const char *path) {
    int fd = user_open(path, VFS_O_READ);
    if (fd < 0) return 0;
    user_close(fd);
    return 1;
}

static int find_entry(const fm_state_t *state, const char *name) {
    for (int index = 0; index < state->entry_count; index++)
        if (text_equal(state->entries[index].name, name)) return index;
    return -1;
}

/* Folders first, then files, each group sorted by name. */
static int entry_before(const fm_entry_t *left, const fm_entry_t *right) {
    if (left->is_directory != right->is_directory) return left->is_directory;
    return name_before(left->name, right->name);
}

static void load_directory(fm_state_t *state) {
    /* The kernel fills this with "[DIR]  name" and "[FILE] name" lines. Static
       so the 4 KiB buffer does not sit on the desktop's small user stack. */
    static char listing[FM_LISTING_LIMIT];
    char *line;
    int result;
    state->entry_count = 0;
    state->truncated = 0;
    listing[0] = '\0';
    result = user_listdir(state->cwd, listing, sizeof listing);
    listing[FM_LISTING_LIMIT - 1] = '\0';
    state->readable = result == 0;
    line = listing;
    while (state->readable && *line) {
        char *end = line;
        char *next;
        int is_directory;
        while (*end && *end != '\n') end++;
        next = end;
        if (*end == '\n') {
            *end = '\0';
            next = end + 1;
        }
        /* ext2 answers a regular file with this line instead of an error. */
        if (text_starts_with(line, "Error reading")) {
            state->readable = 0;
            break;
        }
        if (text_starts_with(line, "[DIR]  ")) is_directory = 1;
        else if (text_starts_with(line, "[FILE] ")) is_directory = 0;
        else {
            line = next;
            continue;
        }
        if (!text_equal(line + 7, ".") && !text_equal(line + 7, "..")) {
            if (text_length(line + 7) >= FM_NAME_LIMIT || state->entry_count >= FM_ENTRY_LIMIT) {
                state->truncated = 1;
            } else {
                fm_entry_t *entry = &state->entries[state->entry_count++];
                text_copy(entry->name, line + 7, FM_NAME_LIMIT);
                entry->is_directory = is_directory;
            }
        }
        line = next;
    }
    for (int index = 1; index < state->entry_count; index++) {
        fm_entry_t item = state->entries[index];
        int position = index - 1;
        while (position >= 0 && entry_before(&item, &state->entries[position])) {
            state->entries[position + 1] = state->entries[position];
            position--;
        }
        state->entries[position + 1] = item;
    }
    if (state->selected >= state->entry_count) state->selected = state->entry_count - 1;
    if (state->selected < 0) state->selected = 0;
}

/* Reloads the folder and selects the entry called select_name, if any. */
static void refresh(fm_state_t *state, const char *select_name) {
    int index;
    load_directory(state);
    if (select_name && (index = find_entry(state, select_name)) >= 0) state->selected = index;
}

static void set_message(fm_state_t *state, const char *text, int is_error) {
    text_copy(state->message, text, sizeof state->message);
    state->message_is_error = is_error;
}

static void navigate(fm_state_t *state, const char *path) {
    char previous[FM_PATH_LIMIT];
    text_copy(previous, state->cwd, sizeof previous);
    text_copy(state->cwd, path, sizeof state->cwd);
    load_directory(state);
    if (!state->readable) {
        text_copy(state->cwd, previous, sizeof state->cwd);
        load_directory(state);
        set_message(state, "Cannot open that folder", 1);
        return;
    }
    state->selected = 0;
    state->scroll_row = 0;
    state->message[0] = '\0';
}

/* ---- deleting folders ---- */

/* Removes a folder and everything in it, depth first. Bounded by
   FM_DELETE_DEPTH; anything that fails stops the walk and is reported. */
static int delete_tree(const char *path, int depth) {
    char *listing = delete_listing[depth];
    char child[FM_PATH_LIMIT];
    char *line;
    if (depth >= FM_DELETE_DEPTH) return -1;
    listing[0] = '\0';
    if (user_listdir(path, listing, FM_LISTING_LIMIT) != 0) return -1;
    listing[FM_LISTING_LIMIT - 1] = '\0';
    if (text_starts_with(listing, "Error reading")) return -1;
    line = listing;
    while (*line) {
        char *end = line;
        char *next;
        int is_directory;
        while (*end && *end != '\n') end++;
        next = end;
        if (*end == '\n') {
            *end = '\0';
            next = end + 1;
        }
        if (text_starts_with(line, "[DIR]  ")) is_directory = 1;
        else if (text_starts_with(line, "[FILE] ")) is_directory = 0;
        else {
            line = next;
            continue;
        }
        if (!text_equal(line + 7, ".") && !text_equal(line + 7, "..")) {
            if (join_path(child, sizeof child, path, line + 7) < 0) return -1;
            if (is_directory) {
                if (delete_tree(child, depth + 1) < 0) return -1;
            } else if (user_unlink(child) != 0) {
                return -1;
            }
        }
        line = next;
    }
    return user_rmdir(path) == 0 ? 0 : -1;
}

/* ---- actions ---- */

/* Files are shown with cat in the Terminal: cat is a program on PATH, so it
   runs as a background job and cannot block the desktop. Paths are passed
   unquoted, so names with spaces or quotes are refused rather than risked. */
/* The MIME type of a file, from its extension. Unknown types get the
   generic one, so the default application for them can still be set. */
static const char *mime_for_name(const char *name) {
    int length = text_length(name);
    const char *dot = 0;
    for (int index = 0; index < length; index++)
        if (name[index] == '.') dot = name + index;
    if (dot) {
        if (text_equal(dot, ".png")) return "image/png";
        if (text_equal(dot, ".txt") || text_equal(dot, ".md") || text_equal(dot, ".c") ||
            text_equal(dot, ".h") || text_equal(dot, ".sh") || text_equal(dot, ".conf") ||
            text_equal(dot, ".cfg") || text_equal(dot, ".log")) return "text/plain";
    }
    return "application/octet-stream";
}

/* The command line is typed into a shell or started by the desktop: paths
   with spaces or quotes are refused there. */
static int path_is_shell_safe(const char *path) {
    return !text_contains(path, ' ') && !text_contains(path, '\'') &&
           !text_contains(path, '"') && !text_contains(path, '\\');
}

/* Opens a file with the program that mimeapps.list names for its type (the
   user file first, then /etc/xdg): a built-in window, a program started by
   the desktop, or a command typed into a Terminal. Falls back to showing the
   file with cat in the Terminal when no program is set. */
static void open_file(fm_state_t *state, int index) {
    char path[FM_PATH_LIMIT];
    char command[FM_PATH_LIMIT + 8];
    char handler[FM_NAME_LIMIT];
    const char *name = state->entries[index].name;
    if (join_path(path, sizeof path, state->cwd, name) < 0) {
        set_message(state, "Path is too long", 1);
        return;
    }
    if (mime_default_application(mime_for_name(name), handler, sizeof handler) == 0) {
        int count = desktop_entries_count();
        for (int entry = 0; entry < count; entry++) {
            const desktop_entry_t *item = desktop_entries_get(entry);
            if (!item || !text_equal(item->id, handler)) continue;
            if (item->builtin) {
                if (desktop_open_builtin(item->builtin, path) == 0) set_message(state, "Opened", 0);
                else set_message(state, "Could not open it: not text, too large, or unsaved changes are open", 1);
                return;
            }
            if (!path_is_shell_safe(path)) {
                set_message(state, "Paths with spaces or quotes can not be opened from here", 1);
                return;
            }
            text_copy(command, item->exec, sizeof command);
            text_append(command, sizeof command, " ");
            text_append(command, sizeof command, path);
            if (item->terminal) {
                if (terminal_run_command(command) == 0) set_message(state, "Started in the Terminal", 0);
                else set_message(state, "Open a Terminal window first, and let its command finish", 1);
            } else if (desktop_entry_spawn(command) == 0) {
                set_message(state, "Opened with the default program", 0);
            } else {
                set_message(state, "Could not start the default program", 1);
            }
            return;
        }
    }
    if (!path_is_shell_safe(path)) {
        set_message(state, "Paths with spaces or quotes can not be opened from here", 1);
        return;
    }
    text_copy(command, "cat ", sizeof command);
    text_append(command, sizeof command, path);
    if (terminal_run_command(command) == 0) set_message(state, "Printed in the Terminal with cat", 0);
    else set_message(state, "Open a Terminal window first, and let its command finish", 1);
}

static void open_entry(fm_state_t *state, int index) {
    char path[FM_PATH_LIMIT];
    if (index < 0 || index >= state->entry_count) return;
    if (!state->entries[index].is_directory) {
        open_file(state, index);
        return;
    }
    if (join_path(path, sizeof path, state->cwd, state->entries[index].name) < 0) {
        set_message(state, "Path is too long", 1);
        return;
    }
    navigate(state, path);
}

static void go_up(fm_state_t *state) {
    char parent[FM_PATH_LIMIT];
    parent_of(parent, sizeof parent, state->cwd);
    navigate(state, parent);
}

static void begin_input(fm_state_t *state, fm_input_t kind, const char *prefill) {
    state->mode = MODE_INPUT;
    state->input_kind = kind;
    text_copy(state->input, prefill, sizeof state->input);
    state->input_length = text_length(state->input);
    state->message[0] = '\0';
}

static void begin_confirm(fm_state_t *state) {
    if (state->entry_count == 0) return;
    if (path_is_readonly(state->cwd)) {
        set_message(state, "This folder is read-only", 1);
        return;
    }
    state->mode = MODE_CONFIRM;
    state->message[0] = '\0';
}

static void cancel_mode(fm_state_t *state) {
    state->mode = MODE_BROWSE;
    state->input[0] = '\0';
    state->input_length = 0;
}

static void commit_delete(fm_state_t *state) {
    char path[FM_PATH_LIMIT];
    const fm_entry_t *entry;
    int result;
    state->mode = MODE_BROWSE;
    if (state->selected < 0 || state->selected >= state->entry_count) return;
    entry = &state->entries[state->selected];
    if (join_path(path, sizeof path, state->cwd, entry->name) < 0) {
        set_message(state, "Path is too long", 1);
        return;
    }
    if (entry->is_directory) result = delete_tree(path, 0);
    else result = user_unlink(path) == 0 ? 0 : -1;
    refresh(state, 0);
    if (result == 0) {
        char text[FM_MESSAGE_LIMIT] = "Deleted ";
        text_append(text, sizeof text, path);
        set_message(state, text, 0);
    } else {
        char text[FM_MESSAGE_LIMIT] = "Could not delete ";
        text_append(text, sizeof text, path);
        set_message(state, text, 1);
    }
}

static void commit_input(fm_state_t *state) {
    char path[FM_PATH_LIMIT];
    char text[FM_MESSAGE_LIMIT];
    const char *name = state->input;
    state->mode = MODE_BROWSE;

    if (state->input_kind == INPUT_GOTO) {
        char target[FM_PATH_LIMIT];
        if (resolve_path(target, sizeof target, state->cwd, state->input) < 0) {
            set_message(state, "Path is too long", 1);
            return;
        }
        navigate(state, target);
        return;
    }

    if (!valid_name(name)) {
        set_message(state, "Invalid name: no '/', and not '.' or '..'", 1);
        return;
    }
    if (path_is_readonly(state->cwd)) {
        set_message(state, "This folder is read-only", 1);
        return;
    }
    if (state->input_kind == INPUT_RENAME) {
        if (state->selected < 0 || state->selected >= state->entry_count) return;
        if (text_equal(state->entries[state->selected].name, name)) {
            cancel_mode(state);
            return;
        }
    }
    if (join_path(path, sizeof path, state->cwd, name) < 0) {
        set_message(state, "Path is too long", 1);
        return;
    }
    if (find_entry(state, name) >= 0 || path_exists(path)) {
        text[0] = '\0';
        text_append(text, sizeof text, "'");
        text_append(text, sizeof text, name);
        text_append(text, sizeof text, "' already exists here");
        set_message(state, text, 1);
        return;
    }

    if (state->input_kind == INPUT_NEW_FOLDER) {
        if (user_mkdir(path) == 0) {
            refresh(state, name);
            set_message(state, "Folder created", 0);
        } else {
            set_message(state, "Could not create the folder", 1);
        }
    } else if (state->input_kind == INPUT_NEW_FILE) {
        int fd = user_open(path, VFS_O_WRITE | VFS_O_CREATE);
        if (fd >= 0) {
            user_close(fd);
            refresh(state, name);
            set_message(state, "File created", 0);
        } else {
            set_message(state, "Could not create the file", 1);
        }
    } else {
        char from[FM_PATH_LIMIT];
        join_path(from, sizeof from, state->cwd, state->entries[state->selected].name);
        if (user_rename(from, path) == 0) {
            refresh(state, name);
            set_message(state, "Renamed", 0);
        } else {
            set_message(state, "Could not rename it (folders only move within their own folder)", 1);
        }
    }
}

static void start_rename(fm_state_t *state) {
    if (state->selected < 0 || state->selected >= state->entry_count) return;
    if (path_is_readonly(state->cwd)) {
        set_message(state, "This folder is read-only", 1);
        return;
    }
    begin_input(state, INPUT_RENAME, state->entries[state->selected].name);
}

/* ---- layout ---- */

static void grid_metrics(const app_rect_t *content, int *columns, int *visible_rows) {
    *columns = content->width / FM_CELL_WIDTH;
    if (*columns < 1) *columns = 1;
    *visible_rows = (content->height - FM_GRID_TOP - FM_STATUS_H) / FM_CELL_HEIGHT;
    if (*visible_rows < 1) *visible_rows = 1;
}

static int grid_left(const app_rect_t *content, int columns) {
    int left = (content->width - columns * FM_CELL_WIDTH) / 2;
    return left < 0 ? 0 : left;
}

static void clamp_scroll(fm_state_t *state, int columns, int visible_rows) {
    int rows = (state->entry_count + columns - 1) / columns;
    int maximum = rows - visible_rows;
    if (maximum < 0) maximum = 0;
    if (state->scroll_row > maximum) state->scroll_row = maximum;
    if (state->scroll_row < 0) state->scroll_row = 0;
}

static void keep_selection_visible(fm_state_t *state, int columns, int visible_rows) {
    int row = state->selected / columns;
    if (row < state->scroll_row) state->scroll_row = row;
    if (row >= state->scroll_row + visible_rows) state->scroll_row = row - visible_rows + 1;
    clamp_scroll(state, columns, visible_rows);
}

static void move_selection(fm_state_t *state, const app_rect_t *content, int delta) {
    int columns;
    int visible_rows;
    int target;
    if (state->entry_count == 0) return;
    grid_metrics(content, &columns, &visible_rows);
    target = state->selected + delta;
    if (target < 0) target = 0;
    if (target >= state->entry_count) target = state->entry_count - 1;
    state->selected = target;
    keep_selection_visible(state, columns, visible_rows);
}

/* Toolbar buttons are laid out from their label widths, left to right. */
static void button_rect(int index, int *x, int *width) {
    int position = FM_PAD;
    for (int button = 0; button < index; button++)
        position += pixel_text_width(button_labels[button]) + 2 * FM_BUTTON_PAD + FM_BUTTON_GAP;
    *x = position;
    *width = pixel_text_width(button_labels[index]) + 2 * FM_BUTTON_PAD;
}

static int toolbar_button_at(int x, int content_width) {
    for (int index = 0; index < BUTTON_COUNT; index++) {
        int left;
        int width;
        button_rect(index, &left, &width);
        if (left + width > content_width) return -1;
        if (x >= left && x < left + width) return index;
    }
    return -1;
}

/* ---- drawing ---- */

static void draw_centered(int x, int width, int y, const char *text, uint32_t color) {
    char fitted[FM_MESSAGE_LIMIT];
    int text_width;
    fit_text(fitted, sizeof fitted, text, width - 2 * FM_PAD);
    text_width = pixel_text_width(fitted);
    pixel_draw_text(x + (width - text_width) / 2, y, fitted, color);
}

static void draw_icon(int x, int y, int is_directory) {
    const uint8_t *pixels = is_directory ? icon_folder : icon_file;
    int ready = is_directory ? icon_folder_ready : icon_file_ready;
    if (!ready) {
        /* Icon file missing: a plain shape keeps folders and files apart. */
        if (is_directory) pixel_fill_rect(x + 2, y + 6, FM_ICON_SIZE - 4, FM_ICON_SIZE - 10, C_FALLBACK_FOLDER);
        else pixel_fill_rect(x + 6, y + 2, FM_ICON_SIZE - 12, FM_ICON_SIZE - 4, C_FALLBACK_FILE);
        return;
    }
    for (int row = 0; row < FM_ICON_SIZE; row++) {
        for (int column = 0; column < FM_ICON_SIZE; column++) {
            const uint8_t *pixel = pixels + (row * FM_ICON_SIZE + column) * 4;
            if (!pixel[3]) continue;
            video_put_pixel(x + column, y + row,
                            ((uint32_t)pixel[0] << 16) | ((uint32_t)pixel[1] << 8) | pixel[2],
                            pixel[3]);
        }
    }
}

static void draw_toolbar(const app_rect_t *content) {
    pixel_fill_rect(content->x, content->y, content->width, FM_TOOLBAR_H, C_TOOLBAR);
    for (int index = 0; index < BUTTON_COUNT; index++) {
        int left;
        int width;
        button_rect(index, &left, &width);
        if (left + width > content->width) break;
        pixel_fill_rect(content->x + left, content->y + 6, width, FM_TOOLBAR_H - 12, C_BUTTON);
        pixel_draw_text(content->x + left + FM_BUTTON_PAD,
                        content->y + (FM_TOOLBAR_H - PIXFONT_HEIGHT) / 2,
                        button_labels[index], C_BUTTON_TEXT);
    }
}

static void draw_pathbar(const fm_state_t *state, const app_rect_t *content) {
    char fitted[FM_PATH_LIMIT];
    int y = content->y + FM_TOOLBAR_H;
    pixel_fill_rect(content->x, y, content->width, FM_PATHBAR_H, C_PATHBAR);
    fit_text(fitted, sizeof fitted, state->cwd, content->width - 2 * FM_PAD);
    pixel_draw_text(content->x + FM_PAD, y + (FM_PATHBAR_H - PIXFONT_HEIGHT) / 2, fitted, C_PATH_TEXT);
}

static void draw_grid(const fm_state_t *state, const app_rect_t *content) {
    int columns;
    int visible_rows;
    int left;
    int top = content->y + FM_GRID_TOP;
    grid_metrics(content, &columns, &visible_rows);
    left = grid_left(content, columns);
    if (!state->readable) {
        draw_centered(content->x, content->width, top + FM_CELL_HEIGHT / 2, "Cannot read this folder", C_ERROR);
        return;
    }
    if (state->entry_count == 0) {
        draw_centered(content->x, content->width, top + FM_CELL_HEIGHT / 2, "This folder is empty", C_MUTED);
        return;
    }
    for (int row = 0; row < visible_rows; row++) {
        for (int column = 0; column < columns; column++) {
            int index = (state->scroll_row + row) * columns + column;
            int x;
            int y;
            const fm_entry_t *entry;
            char fitted[FM_NAME_LIMIT];
            if (index >= state->entry_count) return;
            entry = &state->entries[index];
            x = content->x + left + column * FM_CELL_WIDTH;
            y = top + row * FM_CELL_HEIGHT;
            if (index == state->selected)
                pixel_fill_rect(x + 2, y + 2, FM_CELL_WIDTH - 4, FM_CELL_HEIGHT - 4, C_SELECTED);
            draw_icon(x + (FM_CELL_WIDTH - FM_ICON_SIZE) / 2, y + 8, entry->is_directory);
            fit_text(fitted, sizeof fitted, entry->name, FM_CELL_WIDTH - 8);
            pixel_draw_text(x + (FM_CELL_WIDTH - pixel_text_width(fitted)) / 2, y + 50,
                            fitted, entry->is_directory ? C_TEXT : C_TEXT_FILE);
        }
    }
}

static const char *input_prompt(fm_input_t kind) {
    switch (kind) {
    case INPUT_NEW_FOLDER: return "New folder name: ";
    case INPUT_NEW_FILE:   return "New file name: ";
    case INPUT_RENAME:     return "Rename to: ";
    default:               return "Go to path: ";
    }
}

static void draw_status(const fm_state_t *state, const app_rect_t *content) {
    char text[FM_MESSAGE_LIMIT + FM_NAME_LIMIT];
    char fitted[FM_MESSAGE_LIMIT + FM_NAME_LIMIT];
    uint32_t color = C_MUTED;
    int y = content->y + content->height - FM_STATUS_H;
    int avail = content->width - 2 * FM_PAD;
    int start = 0;
    pixel_fill_rect(content->x, y, content->width, FM_STATUS_H, C_STATUS);
    text[0] = '\0';
    if (state->mode == MODE_INPUT) {
        text_copy(text, input_prompt(state->input_kind), sizeof text);
        text_append(text, sizeof text, state->input);
        text_append(text, sizeof text, "_");
        color = C_INPUT;
        /* Keep the end of what is typed visible. */
        while (text[start] && pixel_text_width(text + start) > avail) start++;
        text_copy(fitted, text + start, sizeof fitted);
    } else if (state->mode == MODE_CONFIRM && state->selected >= 0 &&
               state->selected < state->entry_count) {
        const fm_entry_t *entry = &state->entries[state->selected];
        text_append(text, sizeof text, "Delete \"");
        text_append(text, sizeof text, entry->name);
        text_append(text, sizeof text, "\"");
        if (entry->is_directory) text_append(text, sizeof text, " and everything in it");
        text_append(text, sizeof text, "?  Enter = yes, Esc = no");
        color = C_ERROR;
        fit_text(fitted, sizeof fitted, text, avail);
    } else if (state->message[0]) {
        color = state->message_is_error ? C_ERROR : C_OK;
        fit_text(fitted, sizeof fitted, state->message, avail);
    } else {
        append_number(text, sizeof text, state->entry_count);
        text_append(text, sizeof text, state->entry_count == 1 ? " item" : " items");
        if (state->truncated) text_append(text, sizeof text, " (some are not shown)");
        text_append(text, sizeof text,
                    "   Enter open   Backspace up   N folder   F file   R rename   Del delete   / path");
        fit_text(fitted, sizeof fitted, text, avail);
    }
    pixel_draw_text(content->x + FM_PAD, y + (FM_STATUS_H - PIXFONT_HEIGHT) / 2, fitted, color);
}

/* ---- application hooks ---- */

static void load_icon_once(void) {
    uint8_t png_buf[FM_ICON_PNG_MAX];

    if (icons_attempted) return;
    icons_attempted = 1;

    for (int pass = 0; pass < 2; pass++) {
        const char *path = pass == 0 ? FM_ICON_FOLDER : FM_ICON_FILE;
        uint8_t *dest = pass == 0 ? icon_folder : icon_file;
        int total = 0;
        int w = 0, h = 0;
        uint8_t *decoded;

        int fd = user_open(path, VFS_O_READ);
        if (fd >= 0) {
            while (total < FM_ICON_PNG_MAX) {
                int count = user_read(fd, png_buf + total, FM_ICON_PNG_MAX - total);
                if (count <= 0) break;
                total += count;
            }
            user_close(fd);
        }
        if (total == 0) continue;

        png_heap_set(icon_heap, FM_ICON_HEAP_SIZE);
        decoded = png_decode(png_buf, total, &w, &h, 4);
        if (!decoded || w != FM_ICON_SIZE || h != FM_ICON_SIZE) continue;

        /* Copy the RGBA pixels into the destination array. */
        for (int i = 0; i < FM_ICON_BYTES; i++) dest[i] = decoded[i];

        if (pass == 0) icon_folder_ready = 1;
        else icon_file_ready = 1;
    }
}

static int filemanager_initialize(app_context_t *context) {
    fm_state_t *state = 0;
    uint8_t *raw;
    char home[FM_PATH_LIMIT];
    int length;
    load_icon_once();
    for (int slot = 0; slot < FM_WINDOWS; slot++) {
        if (!states[slot].in_use) {
            state = &states[slot];
            break;
        }
    }
    if (!state) return -1;
    raw = (uint8_t *)state;
    for (unsigned int index = 0; index < sizeof(*state); index++) raw[index] = 0;
    state->in_use = 1;
    state->last_click = -1;

    length = user_getenv("HOME", home, sizeof home);
    if (length <= 0 || home[0] != '/') text_copy(home, "/", sizeof home);
    text_copy(state->home, home, sizeof state->home);
    text_copy(state->cwd, home, sizeof state->cwd);
    load_directory(state);
    if (!state->readable) {
        text_copy(state->cwd, "/", sizeof state->cwd);
        text_copy(state->home, "/", sizeof state->home);
        load_directory(state);
    }
    context->state = state;
    return 0;
}

static void filemanager_shutdown(app_context_t *context) {
    fm_state_t *state = (fm_state_t *)context->state;
    if (state) state->in_use = 0;
    context->state = 0;
}

static void filemanager_render(app_context_t *context) {
    const fm_state_t *state = (const fm_state_t *)context->state;
    const app_rect_t *content = &context->content;
    if (!state) return;
    pixel_fill_rect(content->x, content->y, content->width, content->height, C_BACKGROUND);
    draw_toolbar(content);
    draw_pathbar(state, content);
    draw_grid(state, content);
    draw_status(state, content);
}

static void press_button(fm_state_t *state, int button) {
    switch (button) {
    case BUTTON_UP:
        go_up(state);
        break;
    case BUTTON_HOME:
        navigate(state, state->home);
        break;
    case BUTTON_GO:
        begin_input(state, INPUT_GOTO, state->cwd);
        break;
    case BUTTON_NEW_FOLDER:
        begin_input(state, INPUT_NEW_FOLDER, "");
        break;
    case BUTTON_NEW_FILE:
        begin_input(state, INPUT_NEW_FILE, "");
        break;
    case BUTTON_RENAME:
        start_rename(state);
        break;
    case BUTTON_DELETE:
        begin_confirm(state);
        break;
    default:
        break;
    }
}

static void handle_key(fm_state_t *state, const app_rect_t *content, int key) {
    int columns;
    int visible_rows;
    if (state->mode == MODE_INPUT) {
        if (key == '\n' || key == '\r') {
            commit_input(state);
        } else if (key == 27) {
            cancel_mode(state);
        } else if (key == '\b' || key == KEY_DELETE) {
            if (state->input_length > 0) state->input[--state->input_length] = '\0';
        } else if (key >= 32 && key < 127 && state->input_length < FM_INPUT_LIMIT - 1) {
            state->input[state->input_length++] = (char)key;
            state->input[state->input_length] = '\0';
        }
        return;
    }
    if (state->mode == MODE_CONFIRM) {
        if (key == '\n' || key == '\r') commit_delete(state);
        else if (key == 27) cancel_mode(state);
        return;
    }
    grid_metrics(content, &columns, &visible_rows);
    switch (key) {
    case KEY_ARROW_LEFT:  move_selection(state, content, -1); break;
    case KEY_ARROW_RIGHT: move_selection(state, content, 1); break;
    case KEY_ARROW_UP:    move_selection(state, content, -columns); break;
    case KEY_ARROW_DOWN:  move_selection(state, content, columns); break;
    case '\n':
    case '\r':
        open_entry(state, state->selected);
        break;
    case '\b':
        go_up(state);
        break;
    case KEY_DELETE:
        begin_confirm(state);
        break;
    case 'n':
    case 'N':
        begin_input(state, INPUT_NEW_FOLDER, "");
        break;
    case 'f':
    case 'F':
        begin_input(state, INPUT_NEW_FILE, "");
        break;
    case 'r':
    case 'R':
        start_rename(state);
        break;
    case '/':
        begin_input(state, INPUT_GOTO, state->cwd);
        break;
    case 'h':
    case 'H':
        navigate(state, state->home);
        break;
    default:
        break;
    }
}

static void handle_click(fm_state_t *state, const app_rect_t *content, int x, int y) {
    int columns;
    int visible_rows;
    int left;
    int column;
    int row;
    int index;
    syscall_display_info_t display;
    uint32_t ticks = 0;

    if (y < FM_TOOLBAR_H) {
        int button = toolbar_button_at(x, content->width);
        if (button >= 0) press_button(state, button);
        return;
    }
    if (y < FM_GRID_TOP) {
        begin_input(state, INPUT_GOTO, state->cwd);
        return;
    }
    if (y >= content->height - FM_STATUS_H) return;

    grid_metrics(content, &columns, &visible_rows);
    left = grid_left(content, columns);
    if (x < left) return;
    column = (x - left) / FM_CELL_WIDTH;
    row = (y - FM_GRID_TOP) / FM_CELL_HEIGHT;
    if (column >= columns || row >= visible_rows) return;
    index = (state->scroll_row + row) * columns + column;
    if (index >= state->entry_count) return;

    if (user_display_query(&display) == 0) ticks = display.ticks;
    if (index == state->last_click && ticks - state->last_click_ticks <= FM_DOUBLE_CLICK_TICKS) {
        state->last_click = -1;
        state->selected = index;
        open_entry(state, index);
    } else {
        state->selected = index;
        state->last_click = index;
        state->last_click_ticks = ticks;
    }
}

static void filemanager_handle_event(app_context_t *context, const app_event_t *event) {
    fm_state_t *state = (fm_state_t *)context->state;
    const app_rect_t *content = &context->content;
    int columns;
    int visible_rows;
    if (!state) return;

    if (event->type == APP_EVENT_KEY) {
        handle_key(state, content, event->key);
        return;
    }
    if (event->wheel) {
        grid_metrics(content, &columns, &visible_rows);
        state->scroll_row += event->wheel;
        clamp_scroll(state, columns, visible_rows);
        return;
    }
    /* The desktop sends one press (buttons set) and pointer movement without
       buttons; only presses act. A press outside the bar being edited ends it. */
    if (!(event->buttons & MOUSE_BUTTON_LEFT)) return;
    if (state->mode != MODE_BROWSE) cancel_mode(state);
    handle_click(state, content, event->x, event->y);
}

const app_definition_t filemanager_application = {
    "filemanager",
    "File Manager",
    filemanager_initialize,
    filemanager_render,
    filemanager_handle_event,
    filemanager_shutdown,
    0,
    0
};
