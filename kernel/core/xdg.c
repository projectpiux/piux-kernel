#include <stdint.h>
#include "xdg.h"
#include "paths.h"
#include "auth.h"
#include "process.h"
#include "../fs/ext2.h"

#define XDG_PATH_SIZE 192
#define XDG_ROOT_HOME "/root"

/* Appends text to out, which must already hold a NUL-terminated string. */
static int text_cat(char *out, uint32_t capacity, const char *text) {
    uint32_t length = 0;
    uint32_t index = 0;
    if (!out || !capacity) return -1;
    while (out[length]) length++;
    while (text[index]) {
        if (length + 1 >= capacity) {
            out[length] = '\0';
            return -1;
        }
        out[length++] = text[index++];
    }
    out[length] = '\0';
    return 0;
}

static int text_set(char *out, uint32_t capacity, const char *text) {
    if (!out || !capacity) return -1;
    out[0] = '\0';
    return text_cat(out, capacity, text);
}

static uint32_t text_length(const char *text) {
    uint32_t length = 0;
    while (text[length]) length++;
    return length;
}

static void append_decimal(char *out, uint32_t capacity, uint32_t value) {
    char digits[12];
    uint32_t count = 0;
    char single[2];
    do {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value && count < sizeof(digits));
    single[1] = '\0';
    while (count > 0) {
        single[0] = digits[--count];
        text_cat(out, capacity, single);
    }
}

/* The logged-in user's home directory, independent of the environment. */
static int user_home(char *out, uint32_t capacity) {
    const char *user = auth_current_username();
    if (!user || user[0] == '\0' || auth_current_uid() == 0) return text_set(out, capacity, XDG_ROOT_HOME);
    if (text_set(out, capacity, "/home/") < 0) return -1;
    return text_cat(out, capacity, user);
}

int xdg_resolve(const char *variable, const char *home_suffix, const char *relative,
                char *out, uint32_t capacity) {
    char base[XDG_PATH_SIZE];
    int value_length;

    if (!variable || !home_suffix || !relative || !out || !capacity) return -1;

    value_length = process_env_get(variable, base, sizeof(base));
    if (value_length <= 0 || base[0] != '/') {
        if (user_home(base, sizeof(base)) < 0) return -1;
        if (text_cat(base, sizeof(base), home_suffix) < 0) return -1;
    }
    if (text_set(out, capacity, base) < 0) return -1;
    if (text_cat(out, capacity, "/") < 0) return -1;
    if (text_cat(out, capacity, relative) < 0) return -1;
    return (int)text_length(out);
}

static int ensure_directory(const char *path) {
    if (ext2_find_inode_by_path(path) >= 0) return 0;
    return ext2_create_directory_by_path(path) < 0 ? -1 : 0;
}

int xdg_mkdir_p(const char *path) {
    char current[XDG_PATH_SIZE];
    uint32_t length = 0;

    if (!path || path[0] != '/' || !ext2_is_mounted()) return -1;
    for (uint32_t index = 0; path[index]; index++) {
        char c = path[index];
        if (c == '/' && length > 0 && current[length - 1] == '/') continue;
        if (c == '/' && length > 1) {
            current[length] = '\0';
            if (ensure_directory(current) < 0) return -1;
        }
        if (length + 1 >= sizeof(current)) return -1;
        current[length++] = c;
        current[length] = '\0';
    }
    if (length > 1 && current[length - 1] != '/') return ensure_directory(current);
    return 0;
}

int xdg_mkdir_parent(const char *path) {
    char parent[XDG_PATH_SIZE];
    int last = -1;

    if (!path) return -1;
    for (int index = 0; path[index]; index++) {
        if (path[index] == '/') last = index;
    }
    if (last <= 0) return 0;
    if (last >= (int)sizeof(parent)) return -1;
    for (int index = 0; index < last; index++) parent[index] = path[index];
    parent[last] = '\0';
    return xdg_mkdir_p(parent);
}

static void export_home_child(const char *variable, const char *home, const char *suffix) {
    char value[XDG_PATH_SIZE];
    if (text_set(value, sizeof(value), home) < 0) return;
    if (text_cat(value, sizeof(value), suffix) < 0) return;
    process_env_set(variable, value);
}

void xdg_session_begin(void) {
    char home[XDG_PATH_SIZE];
    char runtime[XDG_PATH_SIZE];
    const char *user = auth_current_username();
    uint32_t uid = auth_current_uid();

    if (user_home(home, sizeof(home)) < 0) return;
    process_env_set("HOME", home);
    process_env_set("USER", (!user || user[0] == '\0') ? "root" : user);
    export_home_child("XDG_CONFIG_HOME", home, "/.config");
    export_home_child("XDG_CACHE_HOME", home, "/.cache");
    export_home_child("XDG_DATA_HOME", home, "/.local/share");
    export_home_child("XDG_STATE_HOME", home, "/.local/state");

    /* XDG_RUNTIME_DIR has no default; it is per user and created on login. */
    if (text_set(runtime, sizeof(runtime), PIUX_RUNTIME_BASE_DIR "/") < 0) return;
    append_decimal(runtime, sizeof(runtime), uid);
    if (xdg_mkdir_p(runtime) < 0) return;
    process_env_set("XDG_RUNTIME_DIR", runtime);
}
