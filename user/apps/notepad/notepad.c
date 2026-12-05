#include <stdint.h>
#include "notepad.h"
#include "../../lib/api.h"
#include "../../../kernel/fs/vfs.h"

/*
 * "Notepad": a plain text editor for one file at a time.
 *
 *   keys      letters and digits type, Enter starts a line, Backspace and Del
 *             erase, arrows move, Tab inserts four spaces
 *             Ctrl+S saves (asks for a path when the text has none yet)
 *             Ctrl+O opens a file by its absolute path
 *   mouse     a click places the cursor, the wheel scrolls
 *
 * The whole file is held in one buffer: a file larger than NP_TEXT_LIMIT, or
 * one with NUL bytes, is refused. Lines longer than the window are scrolled
 * sideways with the cursor. A save writes "<file>.piux-tmp" first and then
 * replaces the file with it: ext2 can not shrink a file in place and can not
 * rename over an existing name, so the old text is kept until the new one is
 * complete.
 *
 * The File Manager opens text files through open_path, with the program that
 * mimeapps.list names for text/plain (see user/apps/filemanager).
 */

#define NP_TEXT_LIMIT    8192
#define NP_PATH_LIMIT    256
#define NP_MESSAGE_LIMIT 120
#define NP_COLUMNS_LIMIT 256
#define NP_STATUS_LIMIT  320
#define NP_TAB_WIDTH     4
#define NP_PAD           8
#define NP_STATUS_H      26
#define NP_LINE_H        (PIXFONT_HEIGHT + 2)
#define NP_CHAR_ADVANCE  (PIXFONT_WIDTH + PIXFONT_SCALE)
#define NP_SAVE_SUFFIX   ".piux-tmp"
#define NP_WHEEL_LINES   3

#define NP_KEY_SAVE   19    /* Ctrl+S */
#define NP_KEY_OPEN   15    /* Ctrl+O */
#define NP_KEY_ESCAPE 27

#define C_BACKGROUND 0x14181Fu
#define C_TEXT       0xE0E0E0u
#define C_CARET      0x7FBAFFu
#define C_STATUS     0x1C222Bu
#define C_ERROR      0xFF8080u
#define C_OK         0x80E0A0u
#define C_INPUT      0xFFFFFFu
#define C_MUTED      0x9098A0u

#define NP_HINT_KEYS   "Ctrl+S save   Ctrl+O open   Enter new line   Tab indent   Backspace erase"
#define NP_HINT_PROMPT "Enter confirm   Esc cancel"
#define NP_HINT_EMPTY  "Start typing. Ctrl+O opens a file, Ctrl+S saves it."

typedef enum {
    PROMPT_NONE,
    PROMPT_OPEN,
    PROMPT_SAVE_AS
} np_prompt_t;

typedef struct {
    char text[NP_TEXT_LIMIT + 1];
    int length;
    int cursor;
    int top_line;
    int left_column;
    char path[NP_PATH_LIMIT];       /* empty while the text has no file yet */
    int modified;
    np_prompt_t prompt;
    char input[NP_PATH_LIMIT];
    char message[NP_MESSAGE_LIMIT];
    int message_error;
} np_state_t;

/* One window at a time: the desktop focuses the open window instead of
   starting a second one. */
static np_state_t notepad_state;

static int text_length(const char *text) {
    int length = 0;
    while (text[length]) length++;
    return length;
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

/* Appends source; stops at the capacity. Returns -1 when source did not fit. */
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

static const char *base_name(const char *path) {
    const char *name = path;
    for (const char *cursor = path; *cursor; cursor++)
        if (*cursor == '/') name = cursor + 1;
    return name;
}

static void set_message(np_state_t *state, const char *text, int error) {
    text_copy(state->message, text, sizeof state->message);
    state->message_error = error;
}

static void text_metrics(const app_rect_t *content, int *columns, int *rows) {
    *columns = (content->width - NP_PAD * 2) / NP_CHAR_ADVANCE;
    *rows = (content->height - NP_STATUS_H - NP_PAD * 2) / NP_LINE_H;
    if (*columns < 1) *columns = 1;
    if (*columns > NP_COLUMNS_LIMIT) *columns = NP_COLUMNS_LIMIT;
    if (*rows < 1) *rows = 1;
}

/* Start of the line that holds position. */
static int line_start(const np_state_t *state, int position) {
    while (position > 0 && state->text[position - 1] != '\n') position--;
    return position;
}

/* Position of the '\n' that ends the line of position, or the text length. */
static int line_end(const np_state_t *state, int position) {
    while (position < state->length && state->text[position] != '\n') position++;
    return position;
}

static int line_number(const np_state_t *state, int position) {
    int number = 0;
    for (int index = 0; index < position && index < state->length; index++)
        if (state->text[index] == '\n') number++;
    return number;
}

/* Start of the line with this number; the last line when it is past the end. */
static int line_at(const np_state_t *state, int number) {
    int position = 0;
    while (number > 0) {
        int end = line_end(state, position);
        if (end >= state->length) break;
        position = end + 1;
        number--;
    }
    return position;
}

static int line_count(const np_state_t *state) {
    return line_number(state, state->length) + 1;
}

/* Scrolls so that the cursor is inside the visible text. */
static void keep_cursor_visible(np_state_t *state, int columns, int rows) {
    int line = line_number(state, state->cursor);
    int column = state->cursor - line_start(state, state->cursor);
    if (line < state->top_line) state->top_line = line;
    if (line >= state->top_line + rows) state->top_line = line - rows + 1;
    if (column < state->left_column) state->left_column = column;
    if (column >= state->left_column + columns) state->left_column = column - columns + 1;
}

static int insert_character(np_state_t *state, char character) {
    if (state->length >= NP_TEXT_LIMIT) return -1;
    for (int index = state->length; index > state->cursor; index--)
        state->text[index] = state->text[index - 1];
    state->text[state->cursor++] = character;
    state->length++;
    state->text[state->length] = '\0';
    state->modified = 1;
    return 0;
}

static void remove_at(np_state_t *state, int position) {
    if (position < 0 || position >= state->length) return;
    for (int index = position; index + 1 < state->length; index++)
        state->text[index] = state->text[index + 1];
    state->length--;
    state->text[state->length] = '\0';
    state->modified = 1;
}

static void move_up(np_state_t *state) {
    int start = line_start(state, state->cursor);
    int column;
    int previous_end;
    int previous_start;
    int previous_length;
    if (start == 0) return;
    column = state->cursor - start;
    previous_end = start - 1;
    previous_start = line_start(state, previous_end);
    previous_length = previous_end - previous_start;
    state->cursor = previous_start + (column < previous_length ? column : previous_length);
}

static void move_down(np_state_t *state) {
    int end = line_end(state, state->cursor);
    int column;
    int next_start;
    int next_length;
    if (end >= state->length) return;
    column = state->cursor - line_start(state, state->cursor);
    next_start = end + 1;
    next_length = line_end(state, next_start) - next_start;
    state->cursor = next_start + (column < next_length ? column : next_length);
}

/* Reads a whole file into loaded. Returns 0 when read, 1 when it does not
   exist yet (it is created on save), -1 when it can not be shown here. */
static int read_document(const char *path, char *loaded, int *length) {
    int fd = user_open(path, VFS_O_READ);
    int total = 0;
    int extra = 0;
    char probe;
    if (fd < 0) return 1;
    while (total < NP_TEXT_LIMIT) {
        int count = user_read(fd, loaded + total, NP_TEXT_LIMIT - total);
        if (count <= 0) break;
        total += count;
    }
    if (total == NP_TEXT_LIMIT) extra = user_read(fd, &probe, 1);
    user_close(fd);
    if (extra > 0) return -1;
    for (int index = 0; index < total; index++)
        if (loaded[index] == '\0') return -1;
    loaded[total] = '\0';
    *length = total;
    return 0;
}

static void reset_document(np_state_t *state) {
    state->text[0] = '\0';
    state->length = 0;
    state->cursor = 0;
    state->top_line = 0;
    state->left_column = 0;
    state->path[0] = '\0';
    state->modified = 0;
}

static int open_document(np_state_t *state, const char *path) {
    static char loaded[NP_TEXT_LIMIT + 1];
    int length = 0;
    int result;
    if (state->modified) {
        set_message(state, "Save the changes first (Ctrl+S)", 1);
        return -1;
    }
    result = read_document(path, loaded, &length);
    if (result < 0) {
        set_message(state, "Too large, or not a text file", 1);
        return -1;
    }
    reset_document(state);
    for (int index = 0; index <= length; index++) state->text[index] = loaded[index];
    state->length = length;
    text_copy(state->path, path, sizeof state->path);
    set_message(state, result == 0 ? "Opened" : "New file: Ctrl+S saves it", 0);
    return 0;
}

/* Writes the text to path, through a temporary sibling file. Returns 0 or -1. */
static int save_document(np_state_t *state, const char *path) {
    char temporary[NP_PATH_LIMIT];
    char message[NP_MESSAGE_LIMIT];
    int fd;
    if (text_length(path) + text_length(NP_SAVE_SUFFIX) >= NP_PATH_LIMIT) {
        set_message(state, "Path is too long", 1);
        return -1;
    }
    text_copy(temporary, path, sizeof temporary);
    text_append(temporary, sizeof temporary, NP_SAVE_SUFFIX);
    user_unlink(temporary);   /* left over by an earlier save that failed */

    fd = user_open(temporary, VFS_O_WRITE | VFS_O_CREATE);
    if (fd < 0) {
        set_message(state, "Could not create the file next to it", 1);
        return -1;
    }
    if (state->length > 0 && user_write_fd(fd, state->text, state->length) != state->length) {
        user_close(fd);
        user_unlink(temporary);
        set_message(state, "Could not write the file (is the disk full?)", 1);
        return -1;
    }
    user_close(fd);

    fd = user_open(path, VFS_O_READ);
    if (fd >= 0) {
        user_close(fd);
        if (user_unlink(path) != 0) {
            user_unlink(temporary);
            set_message(state, "Could not replace the old file", 1);
            return -1;
        }
    }
    if (user_rename(temporary, path) != 0) {
        message[0] = '\0';
        text_append(message, sizeof message, "Could not finish: the text is in ");
        text_append(message, sizeof message, base_name(temporary));
        set_message(state, message, 1);
        return -1;
    }
    text_copy(state->path, path, sizeof state->path);
    state->modified = 0;
    set_message(state, "Saved", 0);
    return 0;
}

static void request_save(np_state_t *state) {
    if (state->path[0] == '\0') {
        state->prompt = PROMPT_SAVE_AS;
        state->input[0] = '\0';
        set_message(state, "Type the path of the new file, then Enter", 0);
        return;
    }
    save_document(state, state->path);
}

static void begin_prompt(np_state_t *state, np_prompt_t kind) {
    state->prompt = kind;
    state->input[0] = '\0';
    set_message(state, "Type an absolute path, then Enter (Esc cancels)", 0);
}

/* Enter in the prompt: the prompt closes only when the action succeeds. */
static void finish_prompt(np_state_t *state) {
    np_prompt_t kind = state->prompt;
    int result;
    if (state->input[0] != '/') {
        set_message(state, "The path must start with /", 1);
        return;
    }
    if (kind == PROMPT_OPEN) result = open_document(state, state->input);
    else result = save_document(state, state->input);
    if (result == 0) state->prompt = PROMPT_NONE;
}

static void handle_prompt_key(np_state_t *state, int key) {
    int length = text_length(state->input);
    if (key == '\n' || key == '\r') {
        finish_prompt(state);
    } else if (key == NP_KEY_ESCAPE) {
        state->prompt = PROMPT_NONE;
        set_message(state, "Cancelled", 0);
    } else if (key == '\b' || key == KEY_DELETE) {
        if (length > 0) state->input[length - 1] = '\0';
    } else if (key >= 32 && key < 127 && length < NP_PATH_LIMIT - 1) {
        state->input[length] = (char)key;
        state->input[length + 1] = '\0';
    }
}

static void handle_key(np_state_t *state, int key) {
    if (state->prompt != PROMPT_NONE) {
        handle_prompt_key(state, key);
        return;
    }
    set_message(state, "", 0);
    switch (key) {
    case NP_KEY_SAVE:
        request_save(state);
        break;
    case NP_KEY_OPEN:
        begin_prompt(state, PROMPT_OPEN);
        break;
    case KEY_ARROW_LEFT:
        if (state->cursor > 0) state->cursor--;
        break;
    case KEY_ARROW_RIGHT:
        if (state->cursor < state->length) state->cursor++;
        break;
    case KEY_ARROW_UP:
        move_up(state);
        break;
    case KEY_ARROW_DOWN:
        move_down(state);
        break;
    case '\n':
    case '\r':
        if (insert_character(state, '\n') < 0) set_message(state, "The file is full", 1);
        break;
    case '\t':
        for (int space = 0; space < NP_TAB_WIDTH; space++) insert_character(state, ' ');
        break;
    case '\b':
        if (state->cursor > 0) {
            state->cursor--;
            remove_at(state, state->cursor);
        }
        break;
    case KEY_DELETE:
        remove_at(state, state->cursor);
        break;
    default:
        if (key >= 32 && key < 127 && insert_character(state, (char)key) < 0)
            set_message(state, "The file is full", 1);
        break;
    }
}

static void handle_click(np_state_t *state, const app_rect_t *content, int x, int y) {
    int columns;
    int rows;
    int row = 0;
    int column = 0;
    int start;
    int target;
    int end;
    text_metrics(content, &columns, &rows);
    if (y >= content->height - NP_STATUS_H) return;
    if (y - NP_PAD >= 0) row = (y - NP_PAD) / NP_LINE_H;
    if (x - NP_PAD >= 0) column = (x - NP_PAD) / NP_CHAR_ADVANCE;
    if (row >= rows) row = rows - 1;
    if (column >= columns) column = columns - 1;
    start = line_at(state, state->top_line + row);
    target = start + state->left_column + column;
    end = line_end(state, start);
    if (target > end) target = end;
    state->cursor = target;
}

static void draw_clipped(int x, int y, const char *text, uint32_t color, int right) {
    char clipped[NP_STATUS_LIMIT];
    int count = 0;
    int limit = (right - x) / NP_CHAR_ADVANCE;
    if (limit <= 0) return;
    while (text[count] && count < limit && count < NP_STATUS_LIMIT - 1) {
        clipped[count] = text[count];
        count++;
    }
    clipped[count] = '\0';
    if (count > 0) pixel_draw_text(x, y, clipped, color);
}

static void draw_text(const np_state_t *state, const app_rect_t *content, int columns, int rows) {
    int position = line_at(state, state->top_line);
    int cursor_line = line_number(state, state->cursor);
    int cursor_start = line_start(state, state->cursor);
    char view[NP_COLUMNS_LIMIT + 1];
    for (int row = 0; row < rows && position <= state->length; row++) {
        int end = line_end(state, position);
        int count = 0;
        int y = content->y + NP_PAD + row * NP_LINE_H;
        for (int index = position + state->left_column; index < end && count < columns; index++) {
            char character = state->text[index];
            view[count++] = (character < 32 || character > 126) ? ' ' : character;
        }
        view[count] = '\0';
        if (count > 0) pixel_draw_text(content->x + NP_PAD, y, view, C_TEXT);
        if (state->top_line + row == cursor_line) {
            int column = state->cursor - cursor_start - state->left_column;
            if (column >= 0 && column < columns)
                pixel_fill_rect(content->x + NP_PAD + column * NP_CHAR_ADVANCE, y, 2, NP_LINE_H - 2, C_CARET);
        }
        if (end >= state->length) break;
        position = end + 1;
    }
}

static void draw_status(const np_state_t *state, const app_rect_t *content) {
    char left[NP_STATUS_LIMIT];
    int y = content->y + content->height - NP_STATUS_H;
    int text_y = y + (NP_STATUS_H - PIXFONT_HEIGHT) / 2;
    int right = content->x + content->width - NP_PAD;
    int x = content->x + NP_PAD;
    left[0] = '\0';
    pixel_fill_rect(content->x, y, content->width, NP_STATUS_H, C_STATUS);
    if (state->prompt != PROMPT_NONE) {
        text_append(left, sizeof left, state->prompt == PROMPT_OPEN ? "Open file: " : "Save as: ");
        text_append(left, sizeof left, state->input);
        text_append(left, sizeof left, "_");
        draw_clipped(x, text_y, left, C_INPUT, right);
    } else {
        text_copy(left, state->path[0] ? base_name(state->path) : "Untitled", sizeof left);
        if (state->modified) text_append(left, sizeof left, " *");
        draw_clipped(x, text_y, left, C_TEXT, right);
    }
    x += pixel_text_width(left) + NP_CHAR_ADVANCE * 3;
    if (state->message[0]) {
        draw_clipped(x, text_y, state->message, state->message_error ? C_ERROR : C_OK, right);
    } else {
        draw_clipped(x, text_y, state->prompt == PROMPT_NONE ? NP_HINT_KEYS : NP_HINT_PROMPT,
                     C_MUTED, right);
    }
}

static int notepad_initialize(app_context_t *context) {
    np_state_t *state = &notepad_state;
    reset_document(state);
    state->prompt = PROMPT_NONE;
    state->input[0] = '\0';
    set_message(state, "", 0);
    context->state = state;
    return 0;
}

static void notepad_render(app_context_t *context) {
    const np_state_t *state = (const np_state_t *)context->state;
    const app_rect_t *content = &context->content;
    int columns;
    int rows;
    if (!state) return;
    text_metrics(content, &columns, &rows);
    pixel_fill_rect(content->x, content->y, content->width, content->height, C_BACKGROUND);
    draw_text(state, content, columns, rows);
    if (state->length == 0 && state->prompt == PROMPT_NONE)
        draw_clipped(content->x + NP_PAD, content->y + NP_PAD, NP_HINT_EMPTY, C_MUTED,
                     content->x + content->width - NP_PAD);
    draw_status(state, content);
}

static void notepad_handle_event(app_context_t *context, const app_event_t *event) {
    np_state_t *state = (np_state_t *)context->state;
    int columns;
    int rows;
    if (!state) return;
    text_metrics(&context->content, &columns, &rows);
    if (event->type == APP_EVENT_KEY) {
        handle_key(state, event->key);
    } else if (event->wheel) {
        int lines = line_count(state);
        state->top_line += event->wheel * NP_WHEEL_LINES;
        if (state->top_line < 0) state->top_line = 0;
        if (state->top_line > lines - 1) state->top_line = lines - 1;
        return;
    } else if (event->buttons & MOUSE_BUTTON_LEFT) {
        /* A press outside the prompt's own bar ends the prompt. */
        if (state->prompt != PROMPT_NONE) state->prompt = PROMPT_NONE;
        handle_click(state, &context->content, event->x, event->y);
    } else {
        return;
    }
    keep_cursor_visible(state, columns, rows);
}

static int notepad_open_path(app_context_t *context, const char *path) {
    np_state_t *state = (np_state_t *)context->state;
    if (!state || !path || path[0] != '/') return -1;
    return open_document(state, path);
}

static void notepad_shutdown(app_context_t *context) {
    context->state = 0;
}

const app_definition_t notepad_application = {
    "notepad",
    "Notepad",
    notepad_initialize,
    notepad_render,
    notepad_handle_event,
    notepad_shutdown,
    0,
    notepad_open_path
};
