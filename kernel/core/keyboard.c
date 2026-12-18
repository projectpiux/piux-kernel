#include <stdint.h>
#include "io.h"
#include "keyboard.h"
#include "paths.h"
#include "xdg.h"
#include "../fs/ext2.h"

/*
 * PC keyboard (scancode set 1) with two layouts, US and IT.
 *
 * Every key is one row of keyboard_keymap_t, indexed by its make code:
 *   plain        no modifier
 *   shift        Shift (or Caps Lock for letters)
 *   altgr        AltGr, the right Alt key (IT only: US has no third level)
 *   altgr_shift  AltGr with Shift
 * A zero means the key makes no ASCII character on that level. The IT
 * letters with accents and the symbols £ € ° § ¬ ¦ are not ASCII, and the
 * text pipeline (font and applications) is 7-bit, so they produce nothing.
 *
 * Keys handled outside the tables: Ctrl+letter control codes, the keypad
 * (digits with Num Lock, navigation without it), the function keys and the
 * navigation cluster (Home, End, Page Up/Down, Insert, Delete, arrows).
 */

typedef struct {
    unsigned char plain;
    unsigned char shift;
    unsigned char altgr;
    unsigned char altgr_shift;
} keyboard_keymap_t;

#define KEYBOARD_MAP_SIZE 0x59

/* US (English) layout, ANSI keys. */
static const keyboard_keymap_t keymap_us[KEYBOARD_MAP_SIZE] = {
    [0x02] = {'1', '!'}, [0x03] = {'2', '@'}, [0x04] = {'3', '#'}, [0x05] = {'4', '$'},
    [0x06] = {'5', '%'}, [0x07] = {'6', '^'}, [0x08] = {'7', '&'}, [0x09] = {'8', '*'},
    [0x0A] = {'9', '('}, [0x0B] = {'0', ')'}, [0x0C] = {'-', '_'}, [0x0D] = {'=', '+'},
    [0x0E] = {'\b', '\b'}, [0x0F] = {'\t', '\t'},
    [0x10] = {'q', 'Q'}, [0x11] = {'w', 'W'}, [0x12] = {'e', 'E'}, [0x13] = {'r', 'R'},
    [0x14] = {'t', 'T'}, [0x15] = {'y', 'Y'}, [0x16] = {'u', 'U'}, [0x17] = {'i', 'I'},
    [0x18] = {'o', 'O'}, [0x19] = {'p', 'P'}, [0x1A] = {'[', '{'}, [0x1B] = {']', '}'},
    [0x1C] = {'\n', '\n'},
    [0x1E] = {'a', 'A'}, [0x1F] = {'s', 'S'}, [0x20] = {'d', 'D'}, [0x21] = {'f', 'F'},
    [0x22] = {'g', 'G'}, [0x23] = {'h', 'H'}, [0x24] = {'j', 'J'}, [0x25] = {'k', 'K'},
    [0x26] = {'l', 'L'}, [0x27] = {';', ':'}, [0x28] = {'\'', '"'}, [0x29] = {'`', '~'},
    [0x2B] = {'\\', '|'},
    [0x2C] = {'z', 'Z'}, [0x2D] = {'x', 'X'}, [0x2E] = {'c', 'C'}, [0x2F] = {'v', 'V'},
    [0x30] = {'b', 'B'}, [0x31] = {'n', 'N'}, [0x32] = {'m', 'M'}, [0x33] = {',', '<'},
    [0x34] = {'.', '>'}, [0x35] = {'/', '?'},
    [0x39] = {' ', ' '},
};

/* IT (Italian) layout, as in the XKB "it" layout: the AltGr (right Alt) level
   holds [ ] { } @ # ` ~ and the Shift level holds the other symbols. */
static const keyboard_keymap_t keymap_it[KEYBOARD_MAP_SIZE] = {
    [0x29] = {'\\', '|'},
    [0x02] = {'1', '!'}, [0x03] = {'2', '"'}, [0x04] = {'3', 0}, [0x05] = {'4', '$'},
    [0x06] = {'5', '%'}, [0x07] = {'6', '&'}, [0x08] = {'7', '/', '{'},
    [0x09] = {'8', '(', '['}, [0x0A] = {'9', ')', ']'}, [0x0B] = {'0', '=', '}'},
    [0x0C] = {'\'', '?', '`'}, [0x0D] = {0, '^', '~'},
    [0x0E] = {'\b', '\b'}, [0x0F] = {'\t', '\t'},
    [0x10] = {'q', 'Q', '@'}, [0x11] = {'w', 'W'}, [0x12] = {'e', 'E'}, [0x13] = {'r', 'R'},
    [0x14] = {'t', 'T'}, [0x15] = {'y', 'Y'}, [0x16] = {'u', 'U'}, [0x17] = {'i', 'I'},
    [0x18] = {'o', 'O'}, [0x19] = {'p', 'P'}, [0x1A] = {0, 0, '[', '{'},
    [0x1B] = {'+', '*', ']', '}'},
    [0x1C] = {'\n', '\n'},
    [0x1E] = {'a', 'A'}, [0x1F] = {'s', 'S'}, [0x20] = {'d', 'D'}, [0x21] = {'f', 'F'},
    [0x22] = {'g', 'G'}, [0x23] = {'h', 'H'}, [0x24] = {'j', 'J'}, [0x25] = {'k', 'K', 0, '&'},
    [0x26] = {'l', 'L'}, [0x27] = {0, 0, '@'}, [0x28] = {0, 0, '#'},
    [0x2B] = {0, 0, '`'},
    [0x2C] = {'z', 'Z', 0, '<'}, [0x2D] = {'x', 'X', 0, '>'}, [0x2E] = {'c', 'C'},
    [0x2F] = {'v', 'V'}, [0x30] = {'b', 'B'}, [0x31] = {'n', 'N'}, [0x32] = {'m', 'M'},
    [0x33] = {',', ';'}, [0x34] = {'.', ':'}, [0x35] = {'-', '_'},
    [0x39] = {' ', ' '},
    [0x56] = {'<', '>'},
};

#define KEYBOARD_DRAIN_LIMIT 16

static keyboard_layout_t current_layout = KEYBOARD_LAYOUT_US;
static int shift_pressed = 0;
static int ctrl_pressed = 0;
static int alt_pressed = 0;
static int altgr_pressed = 0;
static int caps_lock = 0;
static int num_lock = 1;
static uint8_t last_scancode = 0;
static int extended_scancode = 0;

static const keyboard_keymap_t *keyboard_keymap(void) {
    return current_layout == KEYBOARD_LAYOUT_IT ? keymap_it : keymap_us;
}

void keyboard_set_layout(keyboard_layout_t layout) {
    if (layout == KEYBOARD_LAYOUT_US || layout == KEYBOARD_LAYOUT_IT) {
        current_layout = layout;
    }
}

keyboard_layout_t keyboard_get_layout(void) {
    return current_layout;
}

static int keyboard_parse_layout_value(const char *text) {
    const char *cursor = text;
    if (text == 0) return -1;
    while (*cursor && *cursor != '=') cursor++;
    if (*cursor != '=') return -1;
    cursor++;
    while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n') cursor++;
    if ((cursor[0] == 'i' || cursor[0] == 'I') &&
        (cursor[1] == 't' || cursor[1] == 'T') &&
        (cursor[2] == '\0' || cursor[2] == '\n' || cursor[2] == '\r' || cursor[2] == ' ' || cursor[2] == '\t')) {
        return KEYBOARD_LAYOUT_IT;
    }
    if ((cursor[0] == 'u' || cursor[0] == 'U') &&
        (cursor[1] == 's' || cursor[1] == 'S') &&
        (cursor[2] == '\0' || cursor[2] == '\n' || cursor[2] == '\r' || cursor[2] == ' ' || cursor[2] == '\t')) {
        return KEYBOARD_LAYOUT_US;
    }
    return -1;
}

static void keyboard_load_layout_file(const char *path) {
    char buffer[32];
    int length;
    if (!ext2_is_mounted()) return;
    if (ext2_find_inode_by_path(path) < 0) return;
    length = ext2_read_file_by_path(path, buffer, sizeof(buffer) - 1);
    if (length <= 0) return;
    buffer[length] = '\0';
    {
        int parsed = keyboard_parse_layout_value(buffer);
        if (parsed >= 0) keyboard_set_layout((keyboard_layout_t)parsed);
    }
}

/* System-wide layout (XDG_CONFIG_DIRS): applied at boot, before login. */
void keyboard_load_layout_from_config(void) {
    keyboard_load_layout_file(PIUX_PATH_KEYBOARD_CONF);
}

/* Per-user override ($XDG_CONFIG_HOME/piux/keyboard.conf): applied after login. */
void keyboard_load_user_layout(void) {
    char path[160];
    if (xdg_resolve("XDG_CONFIG_HOME", "/.config", PIUX_USER_KEYBOARD_CONF, path, sizeof(path)) < 0) return;
    keyboard_load_layout_file(path);
}

static int keyboard_decode_scancode(uint8_t scancode);

int keyboard_try_read_char(void) {
    uint32_t flags;
    int result;

    asm volatile ("pushfl\n\tpopl %0\n\tcli" : "=r"(flags));
    for (int drained = 0; drained < KEYBOARD_DRAIN_LIMIT; drained++) {
        uint8_t status = inb(0x64);
        uint8_t scancode;

        if (!(status & 1)) break;
        if (status & 0x20) break;
        scancode = inb(0x60);
        result = keyboard_decode_scancode(scancode);
        if (result < 0) continue;
        asm volatile ("pushl %0\n\tpopfl" : : "r"(flags));
        return result;
    }
    asm volatile ("pushl %0\n\tpopfl" : : "r"(flags));
    return -1;
}

/* Keypad keys (make codes 0x37 and 0x47-0x53): digits with Num Lock on,
   navigation with it off. Returns 0 when scancode is not a keypad key. */
static int keyboard_decode_keypad(uint8_t scancode) {
    switch (scancode) {
    case 0x37: return '*';
    case 0x4A: return '-';
    case 0x4E: return '+';
    default: break;
    }
    if (num_lock) {
        switch (scancode) {
        case 0x52: return '0';
        case 0x4F: return '1';
        case 0x50: return '2';
        case 0x51: return '3';
        case 0x4B: return '4';
        case 0x4C: return '5';
        case 0x4D: return '6';
        case 0x47: return '7';
        case 0x48: return '8';
        case 0x49: return '9';
        case 0x53: return '.';
        default: return 0;
        }
    }
    switch (scancode) {
    case 0x47: return KEY_HOME;
    case 0x48: return KEY_ARROW_UP;
    case 0x49: return KEY_PAGE_UP;
    case 0x4B: return KEY_ARROW_LEFT;
    case 0x4D: return KEY_ARROW_RIGHT;
    case 0x4F: return KEY_END;
    case 0x50: return KEY_ARROW_DOWN;
    case 0x51: return KEY_PAGE_DOWN;
    case 0x52: return KEY_INSERT;
    case 0x53: return KEY_DELETE;
    default: return 0;
    }
}

/* Keys E0-prefixed: the navigation cluster, the right Ctrl and right Alt
   (AltGr), and the keypad Enter and slash. */
static int keyboard_decode_extended(uint8_t scancode) {
    if (scancode & 0x80) {
        uint8_t released = scancode & ~0x80;
        if (released == 0x38) altgr_pressed = alt_pressed = 0;
        else if (released == 0x1D) ctrl_pressed = 0;
        return -1;
    }
    switch (scancode) {
    case 0x1D: ctrl_pressed = 1; return -1;
    case 0x38: altgr_pressed = alt_pressed = 1; return -1;
    case 0x1C: return '\n';
    case 0x35: return '/';
    case 0x47: return KEY_HOME;
    case 0x48: return KEY_ARROW_UP;
    case 0x49: return KEY_PAGE_UP;
    case 0x4B: return KEY_ARROW_LEFT;
    case 0x4D: return KEY_ARROW_RIGHT;
    case 0x4F: return KEY_END;
    case 0x50: return KEY_ARROW_DOWN;
    case 0x51: return KEY_PAGE_DOWN;
    case 0x52: return KEY_INSERT;
    case 0x53: return KEY_DELETE;
    default: return -1;
    }
}

/* Character of a key on the current layout, with Shift, Caps Lock (letters
   only) and AltGr (IT only). Returns -1 when the key makes no character. */
static int keyboard_decode_character(uint8_t scancode) {
    const keyboard_keymap_t *entry;
    int shifted;
    unsigned char character;
    if (scancode >= KEYBOARD_MAP_SIZE) return -1;
    entry = &keyboard_keymap()[scancode];
    if (entry->plain >= 'a' && entry->plain <= 'z') shifted = shift_pressed ^ caps_lock;
    else shifted = shift_pressed;
    if (altgr_pressed && current_layout == KEYBOARD_LAYOUT_IT) {
        character = shifted ? entry->altgr_shift : entry->altgr;
    } else {
        character = shifted ? entry->shift : entry->plain;
    }
    return character ? (int)character : -1;
}

static int keyboard_decode_scancode(uint8_t scancode) {
    int result = -1;
    last_scancode = scancode;

    if (scancode == 0xE0) {
        extended_scancode = 1;
        return -1;
    }
    if (extended_scancode) {
        extended_scancode = 0;
        return keyboard_decode_extended(scancode);
    }
    if (scancode & 0x80) {
        uint8_t released = scancode & ~0x80;
        if (released == 0x2A || released == 0x36) shift_pressed = 0;
        else if (released == 0x1D) ctrl_pressed = 0;
        else if (released == 0x38) altgr_pressed = alt_pressed = 0;
        return -1;
    }
    if (scancode == 0x2A || scancode == 0x36) {
        shift_pressed = 1;
    } else if (scancode == 0x1D) {
        ctrl_pressed = 1;
    } else if (scancode == 0x38) {
        altgr_pressed = alt_pressed = 1;
    } else if (scancode == 0x3A) {
        caps_lock = !caps_lock;
    } else if (scancode == 0x45) {
        num_lock = !num_lock;
    } else if (ctrl_pressed) {
        if (scancode == 0x10) result = 17;
        else if (scancode == 0x2E) result = 3;
        else if (scancode == 0x1F) result = 19;
        else if (scancode == 0x2D) result = 24;
        else if (scancode == 0x1E) result = 1;
        else if (scancode == 0x30) result = 26;
        else if (scancode == 0x17) result = 9;
        else if (scancode == 0x23) result = 16;
        else if (scancode == 0x18) result = 15;   /* Ctrl+O */
    } else if (scancode >= 0x3B && scancode <= 0x44) {
        result = KEY_F1 + (scancode - 0x3B);      /* F1-F10 */
    } else if (scancode == 0x57 || scancode == 0x58) {
        result = KEY_F1 + 10 + (scancode - 0x57); /* F11, F12 */
    } else if (scancode == 0x37 || scancode == 0x4A || scancode == 0x4E ||
               (scancode >= 0x47 && scancode <= 0x53)) {
        result = keyboard_decode_keypad(scancode);
        if (result == 0) result = -1;
    } else {
        result = keyboard_decode_character(scancode);
    }
    return result;
}

extern void net_poll(void);

/* The network has no interrupt: this many packets are handled at each wake-up,
   at least one hundred times a second. */
#define NET_POLLS_PER_WAKE 8

void keyboard_init(void) {
    uint32_t flags;
    asm volatile ("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) :: "memory");
    outb(0x21, inb(0x21) & (uint8_t)~0x02);
    asm volatile ("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

/*
 * Stops the processor until an interrupt: a key, the mouse or the timer, which
 * comes at every tick even if the first two never do. The controller is looked
 * at with interrupts off, and "sti; hlt" lets them in only once the processor is
 * halted: a key that arrives in between still wakes it. The interrupt flag goes
 * back as it was, because an editor started by a system call waits here too.
 */
static void keyboard_wait(void) {
    uint32_t flags;
    asm volatile ("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) :: "memory");
    if (!(inb(0x64) & 1) || (inb(0x64) & 0x20)) asm volatile ("sti; hlt" ::: "memory");
    asm volatile ("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

int keyboard_read_char(void) {
    int character;
    while ((character = keyboard_try_read_char()) < 0) {
        for (int poll = 0; poll < NET_POLLS_PER_WAKE; poll++) net_poll();
        keyboard_wait();
    }
    return character;
}

int keyboard_is_shift_pressed(void) {
    return shift_pressed;
}

int keyboard_is_ctrl_pressed(void) {
    return ctrl_pressed;
}

int keyboard_is_alt_pressed(void) {
    return alt_pressed;
}

uint8_t keyboard_get_last_scancode(void) {
    return last_scancode;
}
