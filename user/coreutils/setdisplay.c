#include "common.h"
#include "../../kernel/core/paths.h"

/*
 * setdisplay only parses its arguments and calls SYS_DISPLAY_QUERY /
 * SYS_DISPLAY_SET. The mode table, detection and /etc/xdg/piux/display handling live in
 * the kernel (kernel/video/display.c).
 */

#define SETDISPLAY_USAGE "Usage: setdisplay [-r 480|720|1080] [-fr 30|60] [-c]\n"

static void put_number(uint32_t value) {
    char digits[12];
    int count = 0;
    char one[2];
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    one[1] = '\0';
    while (count) {
        one[0] = digits[--count];
        put_text(one);
    }
}

static int parse_number(const char *text, uint32_t *out) {
    uint32_t value = 0;
    if (!*text) return 0;
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9' || value > 100000u) return 0;
        value = value * 10u + (uint32_t)(*p - '0');
    }
    *out = value;
    return 1;
}

static int in_list(uint32_t value, const uint32_t *list, int count) {
    for (int i = 0; i < count; i++)
        if (list[i] == value) return 1;
    return 0;
}

static void print_resolution_list(const syscall_display_info_t *info) {
    for (int i = 0; i < DISPLAY_MODE_COUNT; i++) {
        put_text(i ? ", " : "");
        put_number(info->mode_resolution[i]);
    }
}

static void print_modes(const syscall_display_info_t *info) {
    put_text("Available video modes:\n");
    for (int i = 0; i < DISPLAY_MODE_COUNT; i++) {
        put_text("  ");
        put_number(info->mode_resolution[i]);
        put_text("p  ");
        put_number(info->mode_width[i]);
        put_text("x");
        put_number(info->mode_height[i]);
        put_text("  ");
        put_text((info->supported_resolutions & (1u << i)) ? "supported" : "not available on this hardware");
        put_text("\n");
    }
    put_text("Refresh rates: ");
    for (int i = 0; i < DISPLAY_REFRESH_COUNT; i++) {
        put_text(i ? ", " : "");
        put_number(info->refresh_rates[i]);
    }
    put_text(" Hz\n\n");
}

static void print_configuration(const syscall_display_info_t *info) {
    put_text("Current configuration:\n");
    put_text("  mode:       ");
    put_number(info->width);
    put_text("x");
    put_number(info->height);
    put_text("\n  refresh:    ");
    put_number(info->refresh_rate);
    put_text(" Hz (software present pacing)\n  driver:     ");
    put_text(info->driver);
    put_text("\n  config:     " PIUX_PATH_DISPLAY " (resolution=");
    if (info->configured_resolution) put_number(info->configured_resolution);
    else put_text("none");
    put_text(", refresh_rate=");
    put_number(info->configured_refresh);
    put_text(")\n");
    if (info->config_source == DISPLAY_SOURCE_FALLBACK)
        put_text("  note:       the stored mode is unavailable, running the fallback mode\n");
}

static void print_refresh_note(void) {
    put_text("note: the scan-out rate is set by the display or emulator; the chosen rate limits\n");
    put_text("      how often frames are presented.\n");
}

/* Returns the next space-separated token, or 0 when none is left. */
static char *next_token(char **cursor) {
    char *start = *cursor;
    while (*start == ' ') start++;
    if (!*start) {
        *cursor = start;
        return 0;
    }
    *cursor = start;
    while (**cursor && **cursor != ' ') (*cursor)++;
    if (**cursor) *(*cursor)++ = '\0';
    return start;
}

void _start(void) {
    char args[COREUTILS_ARGS_SIZE];
    char *cursor;
    char *token;
    syscall_display_info_t info;
    syscall_display_request_t request;
    uint32_t value;
    int show_config = 0, has_resolution = 0, has_refresh = 0;
    int result;

    get_arguments(args);
    if (user_display_query(&info) < 0) {
        put_text("setdisplay: display service unavailable\n");
        user_exit(1);
    }

    if (args[0] == '\0') {
        print_modes(&info);
        print_configuration(&info);
        user_exit(0);
    }

    request.resolution = 0;
    request.refresh_rate = 0;
    request.persist = 1;
    cursor = args;
    while ((token = next_token(&cursor)) != 0) {
        if (token[0] == '-' && token[1] == 'c' && token[2] == '\0') {
            show_config = 1;
        } else if (token[0] == '-' && token[1] == 'r' && token[2] == '\0') {
            char *argument = next_token(&cursor);
            if (!argument) {
                put_text("setdisplay: -r needs a resolution (");
                print_resolution_list(&info);
                put_text(")\n");
                user_exit(1);
            }
            if (!parse_number(argument, &value)) {
                put_text("setdisplay: invalid resolution '");
                put_text(argument);
                put_text("'\n");
                user_exit(1);
            }
            if (!in_list(value, info.mode_resolution, DISPLAY_MODE_COUNT)) {
                put_text("setdisplay: resolution ");
                put_number(value);
                put_text(" is not supported (use ");
                print_resolution_list(&info);
                put_text(")\n");
                user_exit(1);
            }
            for (int i = 0; i < DISPLAY_MODE_COUNT; i++)
                if (info.mode_resolution[i] == value && !(info.supported_resolutions & (1u << i))) {
                    put_text("setdisplay: ");
                    put_number(value);
                    put_text("p cannot be driven by this hardware (not enough video memory); nothing changed\n");
                    user_exit(1);
                }
            request.resolution = value;
            has_resolution = 1;
        } else if (token[0] == '-' && token[1] == 'f' && token[2] == 'r' && token[3] == '\0') {
            char *argument = next_token(&cursor);
            if (!argument) {
                put_text("setdisplay: -fr needs a refresh rate (30 or 60)\n");
                user_exit(1);
            }
            if (!parse_number(argument, &value) || !in_list(value, info.refresh_rates, DISPLAY_REFRESH_COUNT)) {
                put_text("setdisplay: invalid refresh rate '");
                put_text(argument);
                put_text("' (use ");
                for (int i = 0; i < DISPLAY_REFRESH_COUNT; i++) {
                    put_text(i ? " or " : "");
                    put_number(info.refresh_rates[i]);
                }
                put_text(")\n");
                user_exit(1);
            }
            request.refresh_rate = value;
            has_refresh = 1;
        } else {
            put_text("setdisplay: unknown option '");
            put_text(token);
            put_text("'\n");
            put_text(SETDISPLAY_USAGE);
            user_exit(1);
        }
    }

    if (show_config && !has_resolution && !has_refresh) {
        print_configuration(&info);
        user_exit(0);
    }
    if (!has_resolution && !has_refresh) {
        put_text(SETDISPLAY_USAGE);
        user_exit(1);
    }

    result = user_display_set(&request);
    if (result == DISPLAY_EINVAL) {
        put_text("setdisplay: invalid value, nothing changed\n");
        user_exit(1);
    }
    if (result == DISPLAY_EUNSUPPORTED) {
        put_text("setdisplay: mode not supported, nothing changed\n");
        user_exit(1);
    }
    if (result == DISPLAY_EUNAVAILABLE) {
        put_text("setdisplay: mode not available on this hardware, nothing changed\n");
        user_exit(1);
    }
    if (user_display_query(&info) < 0) user_exit(1);
    if (result == DISPLAY_EWRITE) {
        put_text("setdisplay: mode applied, but " PIUX_PATH_DISPLAY " could not be written\n");
        user_exit(1);
    }
    put_text("Display set to ");
    put_number(info.width);
    put_text("x");
    put_number(info.height);
    put_text(" @ ");
    put_number(info.refresh_rate);
    put_text(" Hz (saved to " PIUX_PATH_DISPLAY ")\n");
    if (has_resolution) {
        for (int i = 0; i < DISPLAY_MODE_COUNT; i++) {
            if (info.mode_resolution[i] != request.resolution) continue;
            if (info.mode_width[i] != info.width || info.mode_height[i] != info.height) {
                put_text("note: the hardware granted ");
                put_number(info.width);
                put_text("x");
                put_number(info.height);
                put_text(" instead of the requested ");
                put_number(info.mode_width[i]);
                put_text("x");
                put_number(info.mode_height[i]);
                put_text("\n");
            }
        }
    }
    if (has_refresh) print_refresh_note();
    user_exit(0);
}
