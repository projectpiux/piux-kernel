#include <stdint.h>
#include "terminal.h"
#include "../../lib/api.h"

#define TERMINAL_MAX_LINES 200
#define TERMINAL_LINE_LENGTH 120
#define TERMINAL_MAX_INPUT 80

#define PIXEL_CHAR_ADVANCE (PIXFONT_WIDTH + PIXFONT_SCALE)
#define PIXEL_LINE_HEIGHT  (PIXFONT_HEIGHT + 2)

typedef struct {
    char lines[TERMINAL_MAX_LINES][TERMINAL_LINE_LENGTH];
    int line_count;
    char input[TERMINAL_MAX_INPUT];
    int input_length;
    int line_width;
    int scroll_offset;
    /* Background job started by the last command (job_running = 0 when none).
       The prompt comes back when it finishes. */
    uint32_t job_token;
    int job_running;
} terminal_state_t;

static terminal_state_t terminal;
static terminal_state_t *output_terminal;

static int text_length(const char *text) {
    int length = 0;
    while (text[length]) length++;
    return length;
}

static void copy_text(char *destination, const char *source, int capacity) {
    int index = 0;
    while (source[index] && index < capacity - 1) {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static void terminal_new_line(terminal_state_t *state) {
    if (state->scroll_offset > 0) state->scroll_offset += PIXEL_LINE_HEIGHT;
    if (state->line_count == TERMINAL_MAX_LINES) {
        for (int row = 1; row < TERMINAL_MAX_LINES; row++)
            copy_text(state->lines[row - 1], state->lines[row], TERMINAL_LINE_LENGTH);
        state->line_count--;
    }
    state->lines[state->line_count][0] = '\0';
    state->line_count++;
}

static void terminal_putc(char character) {
    terminal_state_t *state = output_terminal;
    int row;
    int length;
    if (!state) return;
    if (character == '\n') {
        terminal_new_line(state);
        return;
    }
    if (character == '\r') return;
    if (state->line_count == 0) terminal_new_line(state);
    row = state->line_count - 1;
    length = text_length(state->lines[row]);
    if (character == '\b') {
        if (length == 0 && state->line_count > 1) {
            state->lines[row][0] = '\0';
            state->line_count--;
            row--;
            length = text_length(state->lines[row]);
        }
        if (length > 0) state->lines[row][length - 1] = '\0';
        return;
    }
    if (length >= state->line_width || length >= TERMINAL_LINE_LENGTH - 1) {
        terminal_new_line(state);
        row = state->line_count - 1;
        length = 0;
    }
    state->lines[row][length] = character;
    state->lines[row][length + 1] = '\0';
}

static void terminal_puts(const char *text) {
    for (int index = 0; text[index]; index++) terminal_putc(text[index]);
}

static void terminal_prompt(void) {
    syscall_auth_info_t info = {0};
    user_get_auth_info(&info);
    terminal_puts(info.username[0] ? info.username : "piux");
    terminal_puts(" ");
    terminal_puts(info.current_path[0] ? info.current_path : "~");
    terminal_puts("> ");
}

static int terminal_initialize(app_context_t *context) {
    terminal_state_t *state = &terminal;
    for (int row = 0; row < TERMINAL_MAX_LINES; row++) state->lines[row][0] = '\0';
    state->line_count = 0;
    state->input_length = 0;
    state->input[0] = '\0';
    state->scroll_offset = 0;
    state->line_width = (context->content.width - 6) / PIXEL_CHAR_ADVANCE;
    if (state->line_width >= TERMINAL_LINE_LENGTH) state->line_width = TERMINAL_LINE_LENGTH - 1;
    if (state->line_width < 1) return -1;
    output_terminal = state;
    terminal_puts("Piux graphical terminal\n");
    terminal_prompt();
    context->state = state;
    return 0;
}

static void terminal_render(app_context_t *context) {
    terminal_state_t *state = context->state;
    int visible;
    int first;
    int scroll_top;
    int max_scroll;
    int chars_per_line;
    if (!state) return;

    chars_per_line = (context->content.width - 6) / PIXEL_CHAR_ADVANCE;
    if (chars_per_line >= TERMINAL_LINE_LENGTH) chars_per_line = TERMINAL_LINE_LENGTH - 1;
    state->line_width = chars_per_line;
    visible = (context->content.height - 6) / PIXEL_LINE_HEIGHT;
    if (visible <= 0) return;

    pixel_fill_rect(context->content.x, context->content.y,
                    context->content.width, context->content.height, 0x000000u);
    max_scroll = (state->line_count - visible) * PIXEL_LINE_HEIGHT;
    if (max_scroll < 0) max_scroll = 0;
    if (state->scroll_offset > max_scroll) state->scroll_offset = max_scroll;
    scroll_top = max_scroll - state->scroll_offset;
    first = scroll_top / PIXEL_LINE_HEIGHT;
    for (int row = 0; row <= visible; row++) {
        int line = first + row;
        int baseline = context->content.y + 2 + row * PIXEL_LINE_HEIGHT -
                       scroll_top % PIXEL_LINE_HEIGHT;
        if (line >= state->line_count) break;
        pixel_draw_text(context->content.x + 3, baseline, state->lines[line], 0xE0E0E0u);
    }
}

static void terminal_clear_output(void) {
    for (int row = 0; row < TERMINAL_MAX_LINES; row++) terminal.lines[row][0] = '\0';
    terminal.line_count = 0;
    terminal.scroll_offset = 0;
}

static int input_is_clear(const char *input) {
    int start = 0;
    if (input[0] == 's' && input[1] == 'u' && input[2] == 'd' &&
        input[3] == 'o' && input[4] == ' ') {
        syscall_auth_info_t info = {0};
        if (user_get_auth_info(&info) < 0 || !info.is_sudoer) return 0;
        start = 5;
    }
    return input[start] == 'c' && input[start + 1] == 'l' &&
           input[start + 2] == 'e' && input[start + 3] == 'a' &&
           input[start + 4] == 'r' &&
           (input[start + 5] == '\0' || input[start + 5] == ' ');
}

static void terminal_put_number(int value) {
    char digits[12];
    int length = 0;
    unsigned int magnitude = value < 0 ? (unsigned int)(-value) : (unsigned int)value;
    if (value < 0) terminal_putc('-');
    do {
        digits[length++] = (char)('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude > 0);
    while (length > 0) terminal_putc(digits[--length]);
}

static void terminal_submit(void) {
    char command[TERMINAL_MAX_INPUT];
    char output[1024];
    int result;
    copy_text(command, terminal.input, sizeof(command));
    terminal_putc('\n');
    if (input_is_clear(command)) terminal_clear_output();
    terminal.input_length = 0;
    terminal.input[0] = '\0';
    output[0] = '\0';
    result = user_shell_execute(command, output, sizeof(output));
    if (result >= 0 && ((uint32_t)result & SYSCALL_SHELL_JOB_FLAG)) {
        /* The program runs in the background: its output arrives through
           terminal_tick and the prompt comes back when it exits. */
        terminal.job_token = (uint32_t)result & ~SYSCALL_SHELL_JOB_FLAG;
        terminal.job_running = 1;
        return;
    }
    terminal_puts(output);
    terminal_prompt();
}

/*
 * Collects the output of the background job, if one is running. It runs once
 * per desktop loop iteration and never blocks, so the desktop keeps answering.
 */
static int terminal_tick(app_context_t *context) {
    char chunk[128];
    syscall_job_poll_t poll;
    int changed = 0;
    (void)context;
    if (!terminal.job_running) return 0;
    poll.capacity = sizeof(chunk);
    poll.buffer = chunk;
    poll.state = SYSCALL_JOB_RUNNING;
    poll.exit_status = -1;
    poll.length = 0;
    poll.flags = 0;
    if (user_job_poll(terminal.job_token, &poll) < 0) {
        terminal.job_running = 0;
        terminal_prompt();
        return 1;
    }
    for (uint32_t index = 0; index < poll.length; index++) terminal_putc(chunk[index]);
    changed = poll.length > 0;
    if (poll.state == SYSCALL_JOB_EXITED && poll.length < sizeof(chunk)) {
        changed = 1;
        if (poll.flags & SYSCALL_JOB_FLAG_REPORT_STATUS) {
            terminal_puts("Program exited with status ");
            terminal_put_number(poll.exit_status);
            terminal_putc('\n');
        }
        terminal.job_running = 0;
        terminal_prompt();
    }
    return changed;
}

static void terminal_replace_input(const char *text) {
    while (terminal.input_length > 0) {
        terminal.input_length--;
        terminal_putc('\b');
    }
    copy_text(terminal.input, text, sizeof(terminal.input));
    terminal.input_length = text_length(terminal.input);
    for (int index = 0; index < terminal.input_length; index++)
        terminal_putc(terminal.input[index]);
}

int terminal_run_command(const char *command) {
    if (!output_terminal || terminal.job_running || !command || !command[0]) return -1;
    terminal_replace_input(command);
    terminal_submit();
    return 0;
}

static void terminal_handle_event(app_context_t *context, const app_event_t *event) {
    static char history[8][TERMINAL_MAX_INPUT];
    static int history_count;
    static int history_position;
    (void)context;
    if (event->type == APP_EVENT_MOUSE) {
        terminal.scroll_offset -= event->wheel * PIXEL_LINE_HEIGHT;
        if (terminal.scroll_offset < 0) terminal.scroll_offset = 0;
        return;
    }
    if (event->type != APP_EVENT_KEY) return;
    /* Input is ignored while a background job runs; its output is still shown. */
    if (terminal.job_running) return;
    if (event->key == '\n') {
        if (terminal.input_length > 0) {
            if (history_count < 8) copy_text(history[history_count++], terminal.input, TERMINAL_MAX_INPUT);
            else {
                for (int index = 1; index < 8; index++)
                    copy_text(history[index - 1], history[index], TERMINAL_MAX_INPUT);
                copy_text(history[7], terminal.input, TERMINAL_MAX_INPUT);
            }
        }
        history_position = history_count;
        terminal_submit();
    } else if (event->key == '\b' && terminal.input_length > 0) {
        terminal.input[--terminal.input_length] = '\0';
        terminal_putc('\b');
    } else if (event->key == KEY_ARROW_UP && history_count > 0) {
        if (history_position > 0) history_position--;
        terminal_replace_input(history[history_position]);
    } else if (event->key == KEY_ARROW_DOWN && history_position < history_count) {
        history_position++;
        terminal_replace_input(history_position == history_count ? "" : history[history_position]);
    } else if (event->key >= 32 && event->key < 127 &&
               terminal.input_length < TERMINAL_MAX_INPUT - 1) {
        terminal.input[terminal.input_length++] = (char)event->key;
        terminal.input[terminal.input_length] = '\0';
        terminal_putc((char)event->key);
    }
}

static void terminal_shutdown(app_context_t *context) {
    (void)context;
    output_terminal = 0;
}

const app_definition_t terminal_application = {
    "terminal",
    "Terminal",
    terminal_initialize,
    terminal_render,
    terminal_handle_event,
    terminal_shutdown,
    terminal_tick,
    0
};
