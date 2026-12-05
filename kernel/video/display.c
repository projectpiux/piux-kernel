/*
 * Display mode management.
 *
 * The kernel owns everything about the display configuration: the mode table,
 * detection, the /etc/xdg/piux/display file format, crash-safe persistence and the
 * boot-time apply. user/coreutils/setdisplay only parses its arguments and
 * calls SYS_DISPLAY_QUERY / SYS_DISPLAY_SET.
 *
 * /etc/xdg/piux/display is a fixed-size record so that every rewrite keeps the same
 * length (ext2_write_file refuses to shrink a file):
 *
 *     # Piux display configuration (managed by setdisplay)
 *     resolution=720
 *     refresh_rate=60
 *     checksum=<8 hex digits over the two lines above>
 *
 * Every save first writes the complete record to /etc/xdg/piux/display.new, reads it
 * back and compares it, and only then rewrites /etc/xdg/piux/display the same way.
 * Interrupting a save therefore leaves at least one valid copy on disk, and
 * boot recovers from it.
 */

#include <stdint.h>
#include "display.h"
#include "video.h"
#include "../core/vga_log.h"
#include "../core/timer.h"
#include "../core/paths.h"
#include "../core/xdg.h"
#include "../fs/ext2.h"

#define DISPLAY_CONFIG_NEW_PATH PIUX_PATH_DISPLAY_NEW
#define DISPLAY_RECORD_SIZE 128u
#define DISPLAY_BPP 32u

struct display_mode_entry {
    uint32_t resolution;
    uint32_t width;
    uint32_t height;
};

/* 480p is 854x480 as requested; hardware that rounds XRES reports the granted
   width through the framebuffer geometry. */
static const struct display_mode_entry mode_table[] = {
    { 480, 854, 480 },
    { 720, 1280, 720 },
    { 1080, 1920, 1080 },
};
#define MODE_COUNT ((int)(sizeof(mode_table) / sizeof(mode_table[0])))

/* Automatic detection tries these in order and keeps the first one the
   hardware can drive. */
static const uint32_t preferred_order[] = { 720, 1080, 480 };
#define PREFERRED_COUNT ((int)(sizeof(preferred_order) / sizeof(preferred_order[0])))

static const uint32_t refresh_table[] = { 30, 60 };
#define REFRESH_COUNT ((int)(sizeof(refresh_table) / sizeof(refresh_table[0])))

struct display_config {
    uint32_t resolution;
    uint32_t refresh_rate;
};

static struct display_config configured = { 0, 60 };
static uint32_t config_source = DISPLAY_SOURCE_DEFAULT;
static uint32_t active_resolution;
static uint32_t active_refresh = 60;
static uint32_t supported_mask;

static void probe_supported_modes(void) {
    supported_mask = 0;
    for (int i = 0; i < MODE_COUNT; i++)
        if (video_mode_supported(mode_table[i].width, mode_table[i].height, DISPLAY_BPP))
            supported_mask |= 1u << i;
}

static int mode_index(uint32_t resolution) {
    for (int i = 0; i < MODE_COUNT; i++)
        if (mode_table[i].resolution == resolution) return i;
    return -1;
}

static int refresh_valid(uint32_t refresh) {
    for (int i = 0; i < REFRESH_COUNT; i++)
        if (refresh_table[i] == refresh) return 1;
    return 0;
}

static void copy_string(char *destination, const char *source, uint32_t capacity) {
    uint32_t i = 0;
    if (!capacity) return;
    while (source[i] && i + 1 < capacity) {
        destination[i] = source[i];
        i++;
    }
    destination[i] = '\0';
}

/* Writes "value" in decimal at out and returns the number of characters. */
static uint32_t put_decimal(char *out, uint32_t value) {
    char digits[10];
    uint32_t count = 0, length = 0;
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    while (count) out[length++] = digits[--count];
    return length;
}

static uint32_t put_text(char *out, const char *text) {
    uint32_t length = 0;
    while (text[length]) {
        out[length] = text[length];
        length++;
    }
    return length;
}

static uint32_t put_hex32(char *out, uint32_t value) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) out[i] = hex[(value >> (28 - i * 4)) & 0xF];
    return 8;
}

static uint32_t body_checksum(const char *body, uint32_t length) {
    uint32_t hash = 5381u;
    for (uint32_t i = 0; i < length; i++) hash = hash * 33u + (uint8_t)body[i];
    return hash;
}

/* Renders the fixed-size record. Returns the length of the meaningful part. */
static void config_render(char *record, const struct display_config *config) {
    char body[64];
    uint32_t body_length = 0, length = 0;
    body_length += put_text(body + body_length, "resolution=");
    body_length += put_decimal(body + body_length, config->resolution);
    body[body_length++] = '\n';
    body_length += put_text(body + body_length, "refresh_rate=");
    body_length += put_decimal(body + body_length, config->refresh_rate);
    body[body_length++] = '\n';

    length += put_text(record + length, "# Piux display configuration (managed by setdisplay)\n");
    for (uint32_t i = 0; i < body_length; i++) record[length++] = body[i];
    length += put_text(record + length, "checksum=");
    length += put_hex32(record + length, body_checksum(body, body_length));
    record[length++] = '\n';
    while (length < DISPLAY_RECORD_SIZE - 1) record[length++] = ' ';
    record[length] = '\n';
}

static uint32_t parse_decimal(const char *text, uint32_t length, int *ok) {
    uint32_t value = 0;
    if (!length) *ok = 0;
    for (uint32_t i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9' || value > 100000000u) {
            *ok = 0;
            return 0;
        }
        value = value * 10u + (uint32_t)(text[i] - '0');
    }
    return value;
}

static int parse_hex32(const char *text, uint32_t length, uint32_t *out) {
    uint32_t value = 0;
    if (length != 8) return 0;
    for (uint32_t i = 0; i < length; i++) {
        char c = text[i];
        uint32_t digit;
        if (c >= '0' && c <= '9') digit = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') digit = (uint32_t)(c - 'a' + 10);
        else return 0;
        value = (value << 4) | digit;
    }
    *out = value;
    return 1;
}

static int starts_with(const char *line, uint32_t length, const char *key) {
    uint32_t i = 0;
    while (key[i]) {
        if (i >= length || line[i] != key[i]) return 0;
        i++;
    }
    return 1;
}

/* Accepts a record only when all three keys are present, both values are in
   range and the checksum matches the regenerated canonical lines. */
static int config_parse(const char *record, uint32_t length, struct display_config *config) {
    uint32_t stored_checksum = 0;
    int have_resolution = 0, have_refresh = 0, have_checksum = 0;
    uint32_t line_start = 0;
    struct display_config candidate = { 0, 0 };

    for (uint32_t i = 0; i <= length; i++) {
        if (i < length && record[i] != '\n') continue;
        {
            const char *line = record + line_start;
            uint32_t line_length = i - line_start;
            int ok = 1;
            if (starts_with(line, line_length, "resolution=")) {
                candidate.resolution = parse_decimal(line + 11, line_length - 11, &ok);
                have_resolution = ok;
            } else if (starts_with(line, line_length, "refresh_rate=")) {
                candidate.refresh_rate = parse_decimal(line + 13, line_length - 13, &ok);
                have_refresh = ok;
            } else if (starts_with(line, line_length, "checksum=")) {
                have_checksum = parse_hex32(line + 9, line_length - 9, &stored_checksum);
            }
        }
        line_start = i + 1;
    }
    if (!have_resolution || !have_refresh || !have_checksum) return 0;
    if (mode_index(candidate.resolution) < 0 || !refresh_valid(candidate.refresh_rate)) return 0;
    {
        char body[64];
        uint32_t body_length = 0;
        body_length += put_text(body + body_length, "resolution=");
        body_length += put_decimal(body + body_length, candidate.resolution);
        body[body_length++] = '\n';
        body_length += put_text(body + body_length, "refresh_rate=");
        body_length += put_decimal(body + body_length, candidate.refresh_rate);
        body[body_length++] = '\n';
        if (body_checksum(body, body_length) != stored_checksum) return 0;
    }
    *config = candidate;
    return 1;
}

static int record_matches(const char *a, const char *b) {
    for (uint32_t i = 0; i < DISPLAY_RECORD_SIZE; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* Writes one copy of the record and confirms it by reading it back. */
static int write_verified(const char *path, const char *record) {
    char check[DISPLAY_RECORD_SIZE];
    int length;
    if (ext2_find_inode_by_path(path) < 0 && ext2_create_file_by_path(path) < 0) return 0;
    if (ext2_write_file_by_path(path, record, DISPLAY_RECORD_SIZE) != (int)DISPLAY_RECORD_SIZE) {
        /* An older, larger file cannot be shrunk in place: recreate it. The
           other copy still holds the record, so this is not a data-loss risk. */
        if (ext2_delete_file_by_path(path) < 0) return 0;
        if (ext2_create_file_by_path(path) < 0) return 0;
        if (ext2_write_file_by_path(path, record, DISPLAY_RECORD_SIZE) != (int)DISPLAY_RECORD_SIZE) return 0;
    }
    length = ext2_read_file_by_path(path, check, DISPLAY_RECORD_SIZE);
    return length == (int)DISPLAY_RECORD_SIZE && record_matches(check, record);
}

static int config_store(const struct display_config *config) {
    char record[DISPLAY_RECORD_SIZE];
    if (!ext2_is_mounted()) return 0;
    config_render(record, config);
    if (xdg_mkdir_p(PIUX_SYSTEM_CONFIG_DIR) < 0) return 0;
    if (!write_verified(DISPLAY_CONFIG_NEW_PATH, record)) return 0;
    if (!write_verified(DISPLAY_CONFIG_PATH, record)) return 0;
    return 1;
}

static int config_load(const char *path, struct display_config *config) {
    char record[DISPLAY_RECORD_SIZE + 1];
    int length;
    if (ext2_find_inode_by_path(path) < 0) return 0;
    length = ext2_read_file_by_path(path, record, DISPLAY_RECORD_SIZE);
    if (length <= 0) return 0;
    return config_parse(record, (uint32_t)length, config);
}

/* Picks the preferred resolution the hardware can drive. */
static int detect_preferred(struct display_config *config) {
    for (int i = 0; i < PREFERRED_COUNT; i++) {
        int index = mode_index(preferred_order[i]);
        if (index < 0) continue;
        if (video_mode_supported(mode_table[index].width, mode_table[index].height, DISPLAY_BPP)) {
            config->resolution = preferred_order[i];
            config->refresh_rate = 60;
            return 1;
        }
    }
    return 0;
}

static int apply_resolution(uint32_t resolution) {
    int index = mode_index(resolution);
    uint32_t width, height;
    if (index < 0) return DISPLAY_EUNSUPPORTED;
    width = mode_table[index].width;
    height = mode_table[index].height;
    if (resolution == active_resolution && video_pixel_width > 0 && video_pixel_height > 0) return DISPLAY_OK;
    if (!video_mode_supported(width, height, DISPLAY_BPP)) return DISPLAY_EUNAVAILABLE;
    if (!video_set_mode(width, height, DISPLAY_BPP)) return DISPLAY_EUNAVAILABLE;
    active_resolution = resolution;
    return DISPLAY_OK;
}

void display_boot(void) {
    struct display_config config;
    uint32_t source;
    int applied;

    probe_supported_modes();

    if (!ext2_is_mounted()) {
        vga_log_warn("display: no root filesystem, keeping boot framebuffer");
        return;
    }
    if (config_load(DISPLAY_CONFIG_PATH, &config)) {
        source = DISPLAY_SOURCE_FILE;
    } else if (config_load(DISPLAY_CONFIG_NEW_PATH, &config)) {
        source = DISPLAY_SOURCE_RECOVERED;
        if (config_store(&config)) vga_log_warn("display: config repaired from .new");
    } else {
        source = DISPLAY_SOURCE_DEFAULT;
        if (!detect_preferred(&config)) {
            vga_log_warn("display: no configurable mode on this backend, keeping boot framebuffer");
            return;
        }
        if (config_store(&config)) vga_log_info("display: wrote default config");
    }

    applied = apply_resolution(config.resolution) == DISPLAY_OK;
    if (applied) {
        active_refresh = config.refresh_rate;
    } else {
        /* The stored value is not usable here: fall back to the detected mode
           and leave the user's file untouched. */
        struct display_config fallback;
        if (!detect_preferred(&fallback) || apply_resolution(fallback.resolution) != DISPLAY_OK) {
            vga_log_warn("display: no usable fallback, keeping boot framebuffer");
            return;
        }
        config = fallback;
        source = DISPLAY_SOURCE_FALLBACK;
        active_refresh = config.refresh_rate;
        vga_log_warn("display: configured mode unavailable, using fallback");
    }
    configured = config;
    config_source = source;
    vga_log_info("display: %dx%d refresh %d Hz (%s)", video_pixel_width, video_pixel_height,
                 (int)active_refresh, video_driver_name());
}

void display_query(syscall_display_info_t *info) {
    const char *driver = video_driver_name();

    info->width = (uint32_t)video_pixel_width;
    info->height = (uint32_t)video_pixel_height;
    info->resolution = active_resolution;
    info->refresh_rate = active_refresh;
    info->configured_resolution = configured.resolution;
    info->configured_refresh = configured.refresh_rate;
    info->config_source = config_source;
    info->supported_resolutions = supported_mask;
    for (int i = 0; i < MODE_COUNT; i++) {
        info->mode_resolution[i] = mode_table[i].resolution;
        info->mode_width[i] = mode_table[i].width;
        info->mode_height[i] = mode_table[i].height;
    }
    for (int i = 0; i < REFRESH_COUNT; i++) info->refresh_rates[i] = refresh_table[i];
    info->mode_generation = video_mode_generation();
    info->ticks = timer_ticks();
    copy_string(info->driver, driver, sizeof(info->driver));
}

int display_set(const syscall_display_request_t *request) {
    struct display_config next;
    int result;
    if (!request) return DISPLAY_EINVAL;
    /* Zero means "keep the value currently in effect". */
    next.resolution = active_resolution;
    next.refresh_rate = active_refresh;
    if (request->resolution) {
        if (mode_index(request->resolution) < 0) return DISPLAY_EUNSUPPORTED;
        next.resolution = request->resolution;
    }
    if (request->refresh_rate) {
        if (!refresh_valid(request->refresh_rate)) return DISPLAY_EINVAL;
        next.refresh_rate = request->refresh_rate;
    }
    if (next.resolution == 0) return DISPLAY_EUNSUPPORTED;

    result = apply_resolution(next.resolution);
    if (result != DISPLAY_OK) return result;
    active_refresh = next.refresh_rate;
    if (!request->persist) return DISPLAY_OK;
    if (!config_store(&next)) return DISPLAY_EWRITE;
    configured = next;
    config_source = DISPLAY_SOURCE_FILE;
    return DISPLAY_OK;
}
