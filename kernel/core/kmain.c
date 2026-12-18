/* This is the main kernel file, dont touch it! */

#include <stdint.h>
#include "io.h"
#include "keyboard.h"
#include "../fs/ext2.h"
#include "../fs/vfs.h"
#include "syscall.h"
#include "process.h"
#include "memory.h"
#include "gdt.h"
#include "fpu.h"
#include "timer.h"
#include "auth.h"
#include "../video/video.h"
#include "../video/display.h"
#include "system.h"
#include "../video/shell.h"
#include "module.h"
#include "../fs/vfs_core.h"
#include "job.h"
#include "../../bin/commands.h"
#include "../../tui/installer/installer.h"
#include "vga_log.h"
#include "paths.h"
#include "package_names.h"
#include "xdg.h"

#define VGA_MEMORY 0xB8000
#define VGA_WIDTH (video_framebuffer_ready ? video_columns : 80)
#define VGA_HEIGHT (video_framebuffer_ready ? video_rows : 25)

#define SHELL_LINE_SIZE 80
#define SHELL_HISTORY_SIZE 16
#define POWER_OFF_SPIN_LIMIT 0x10000

uint16_t *vga_buffer = (uint16_t *)VGA_MEMORY;
uint32_t cursor_x = 0;
uint32_t cursor_y = 0;

static void vga_update_cursor(void) {
    if (video_framebuffer_ready) return;
    uint32_t width = VGA_WIDTH;
    uint32_t limit = width * VGA_HEIGHT;
    uint32_t position = cursor_y * width + cursor_x;
    if (position >= limit) position = limit - 1;
    outb(0x3D4, 0x0F);
    outb(0x3D5, position & 0xFF);
    outb(0x3D4, 0x0E);
    outb(0x3D5, (position >> 8) & 0xFF);
}

extern ext2_filesystem_t fs;
extern int ramfs_init(void);

uint32_t PM1a_CNT_BLK = 0;
uint32_t PM1b_CNT_BLK = 0;

uint8_t SLP_TYPa = 0;
uint8_t SLP_TYPb = 0;

#define ACPI_SLP_EN (1 << 13) 

static void power_off(void) {

    __asm__ __volatile__("cli"); 

    uint16_t pm1a_cmd = (SLP_TYPa << 10) | ACPI_SLP_EN;
    if (PM1a_CNT_BLK) outw((uint16_t)PM1a_CNT_BLK, pm1a_cmd);
    uint16_t pm1b_cmd = (SLP_TYPb << 10) | ACPI_SLP_EN;
    if (PM1b_CNT_BLK) outw((uint16_t)PM1b_CNT_BLK, pm1b_cmd);

    outw(0xB004, 0x2000);

    outw(0x604, 0x2000);

    outw(0x4004, 0x3400);

    outb(0x600, 0x34);

    for(;;) __asm__ __volatile__("cli; hlt");
}

static void reboot_system(void) {
    for (int spin = 0; spin < POWER_OFF_SPIN_LIMIT && (inb(0x64) & 0x02); spin++) {
    }
    outb(0x64, 0xFE);
    for (int spin = 0; spin < POWER_OFF_SPIN_LIMIT; spin++) {
        asm volatile ("pause");
    }
    outb(0xCF9, 0x06);
    for (;;) {
        asm volatile ("cli; hlt");
    }
}

void core_symbols_init(void);
void core_services_init(void);
void mod_command(const char *parameter, void (*puts)(const char *), void (*putc)(char));

static command_t *(*dispatch_command_lookup)(const char *name);
static int (*dispatch_installer_run)(void (*)(void), void (*)(const char *),
                                     void (*)(char), void (*)(void), void (*)(void));

static void load_kernel_modules(void) {
    static const char *const modules[] = { "vfs", "installer", "net", "commands" };
    for (int index = 0; index < (int)(sizeof(modules) / sizeof(modules[0])); index++) {
        int result = module_load_by_name(modules[index]);
        if (result < 0) {
            vga_puts("[!] module ");
            vga_puts(modules[index]);
            vga_puts(" failed: ");
            vga_puts(module_last_detail[0] ? module_last_detail : "unknown error");
            vga_puts("\n");
        } else if (result > 0) {
            vga_puts("[*] module ");
            vga_puts(modules[index]);
            vga_puts(" already loaded\n");
        } else {
            vga_puts("[ OK ] module ");
            vga_puts(modules[index]);
            vga_puts(" loaded\n");
        }
    }

    {
        const module_image_t *commands = module_find("commands");
        const module_image_t *installer = module_find("installer");
        if (commands && commands->entry) {
            dispatch_command_lookup = (command_t *(*)(const char *))(uintptr_t)commands->entry;
        }
        if (installer && installer->entry) {
            dispatch_installer_run = (int (*)(void (*)(void), void (*)(const char *),
                                               void (*)(char), void (*)(void),
                                               void (*)(void)))(uintptr_t)installer->entry;
        }
    }
}

void vga_scroll(void) {
    if (video_framebuffer_ready) {
        video_scroll();
        return;
    }
    uint32_t width = VGA_WIDTH;
    uint32_t height = VGA_HEIGHT;
    uint32_t visible = (height - 1) * width;
    uint32_t total = height * width;
    for (uint32_t i = 0; i < visible; i++) {
        vga_buffer[i] = vga_buffer[i + width];
    }
    for (uint32_t i = visible; i < total; i++) {
        vga_buffer[i] = (0x07 << 8) | ' ';
    }
}

static void vga_new_line(void) {
    cursor_x = 0;
    cursor_y++;
    if (cursor_y >= VGA_HEIGHT) {
        vga_scroll();
        cursor_y = VGA_HEIGHT - 1;
    }
}

static void vga_erase_previous(void) {
    if (cursor_x == 0 && cursor_y == 0) return;
    if (cursor_x > 0) {
        cursor_x--;
    } else {
        cursor_y--;
        cursor_x = VGA_WIDTH - 1;
    }
    if (video_framebuffer_ready) video_put_cell(cursor_x, cursor_y, ' ', 0x07);
    else vga_buffer[cursor_y * VGA_WIDTH + cursor_x] = (0x07 << 8) | ' ';
}

static void vga_put_char(char c) {
    if (c == '\n') {
        vga_new_line();
        return;
    }

    if (c == '\b') {
        vga_erase_previous();
        return;
    }

    if (c == '\r') {
        cursor_x = 0;
        return;
    }

    if (cursor_x >= VGA_WIDTH) {
        vga_new_line();
    }

    if (video_framebuffer_ready) video_put_cell(cursor_x, cursor_y, c, 0x07);
    else vga_buffer[cursor_y * VGA_WIDTH + cursor_x] = (0x07 << 8) | (unsigned char)c;
    cursor_x++;
}

void vga_putc(char c) {
    vga_put_char(c);
    vga_update_cursor();
}

void vga_puts(const char *str) {
    if (!str) return;
    for (int i = 0; str[i]; i++) {
        vga_put_char(str[i]);
    }
    vga_update_cursor();
}

void vga_clear(void) {
    if (video_framebuffer_ready) {
        video_clear();
        cursor_x = 0;
        cursor_y = 0;
        return;
    }
    uint32_t total = (uint32_t)VGA_WIDTH * VGA_HEIGHT;
    for (uint32_t i = 0; i < total; i++) {
        vga_buffer[i] = (0x07 << 8) | ' ';
    }
    cursor_x = 0;
    cursor_y = 0;
    vga_update_cursor();
}

void vga_backspace(void) {
    vga_erase_previous();
    vga_update_cursor();
}

void vga_cursor_left(void) {
    if (cursor_x > 0) cursor_x--;
    vga_update_cursor();
}

void vga_cursor_right(void) {
    if (cursor_x < VGA_WIDTH - 1) cursor_x++;
    vga_update_cursor();
}

static void vga_step_left(void) {
    if (cursor_x > 0) {
        cursor_x--;
    } else if (cursor_y > 0) {
        cursor_y--;
        cursor_x = VGA_WIDTH - 1;
    }
}

static void vga_step_right(void) {
    uint32_t width = VGA_WIDTH;
    if (cursor_x >= width) {
        if (cursor_y + 1 < VGA_HEIGHT) {
            cursor_y++;
            cursor_x = 1;
        }
    } else if (cursor_x + 1 == width) {
        cursor_x = width;
    } else {
        cursor_x++;
    }
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

int strlen(const char *s) {
    const char *end = s;
    while (*end) end++;
    return (int)(end - s);
}

void strcpy(char *dest, const char *src) {
    int i = 0;
    while (src[i]) {
        dest[i] = src[i];
        i++;
    }
    dest[i] = '\0';
}

static int boot_menu_row;
static int boot_menu_fixed;

static void draw_boot_menu_items(int selected) {
    vga_puts(selected == 0 ? "> Install the system (TUI)\n" : "  Install the system (TUI)\n");
    vga_puts(selected == 1 ? "> Shell-only\n" : "  Shell-only\n");
    vga_puts(selected == 2 ? "> Shutdown\n" : "  Shutdown\n");
}

static void draw_boot_menu(int selected) {
    vga_clear();

    vga_puts("[ OK ] System correctly booted...\n\n");
    vga_puts("Welcome to Piux!\n\n");
    vga_puts("Piux is an open source UNIX-like kernel written from scratch,\n");
    vga_puts("very lightweight and minimal.\n\n");
    vga_puts("Currently, the project is experimental, incomplete, and unstable.\n");
    vga_puts("Contribute on GitHub to improve and add features:\n");
    vga_puts("https://github.com/projectpiux/piux-kernel\n\n");
    vga_puts("Piux is distributed under the GNU GPLv3 license.\n\n");
    vga_puts("-----------------------------\n");
    vga_puts("Move with up/down arrow keys:\n\n");
    boot_menu_row = (int)cursor_y;
    boot_menu_fixed = boot_menu_row + 3 < (int)VGA_HEIGHT;
    draw_boot_menu_items(selected);
}

static void update_boot_menu(int selected) {
    if (!boot_menu_fixed) {
        draw_boot_menu(selected);
        return;
    }
    cursor_x = 0;
    cursor_y = (uint32_t)boot_menu_row;
    draw_boot_menu_items(selected);
}

static int mark_first_boot_complete(void) {
    if (xdg_mkdir_parent(PIUX_PATH_FIRST_BOOT) < 0) return -1;
    if (ext2_find_inode_by_path(PIUX_PATH_FIRST_BOOT) < 0 &&
        ext2_create_file_by_path(PIUX_PATH_FIRST_BOOT) < 0) return -1;
    return ext2_write_file_by_path(PIUX_PATH_FIRST_BOOT, "1", 1) < 0 ? -1 : 0;
}

static int first_boot_menu(void) {
    int selected = 0;

    if (!ext2_is_mounted() || ext2_find_inode_by_path(PIUX_PATH_FIRST_BOOT) >= 0) return 0;

    draw_boot_menu(selected);
    while (1) {
        int key = keyboard_read_char();

        if (key == KEY_ARROW_UP && selected > 0) {
            selected--;
            update_boot_menu(selected);
        } else if (key == KEY_ARROW_DOWN && selected < 2) {
            selected++;
            update_boot_menu(selected);
        } else if (key == '\n' || key == '\r') {
            if (selected == 0) {
                int installed = dispatch_installer_run ?
                    dispatch_installer_run(vga_clear, vga_puts, vga_putc, power_off, reboot_system) : -1;
                if (installed == 1) {
                    mark_first_boot_complete();
                    return 1;
                }
                draw_boot_menu(selected);
                continue;
            }
            if (selected == 1) {
                mark_first_boot_complete();
                return 1;
            }
            vga_clear();
            vga_puts("Shutting down...\n");
            power_off();
        }
    }
}

static void redraw_input_line(const char *buffer, int from, int length, int old_length, int old_cursor, int cursor) {
    int i;
    int drawn_length = length > old_length ? length : old_length;
    for (i = old_cursor; i > from; i--) vga_step_left();
    for (i = from; i < length; i++) vga_put_char(buffer[i]);
    for (; i < old_length; i++) vga_put_char(' ');
    for (i = drawn_length; i > cursor; i--) vga_step_left();
    vga_update_cursor();
}

static int has_sudo_prefix(const char *text) {
    return text[0] == 's' && text[1] == 'u' && text[2] == 'd' &&
           text[3] == 'o' && text[4] == ' ' && text[5] != '\0';
}

#define SHELL_EXPANDED_SIZE 256
#define SHELL_ENV_NAME_SIZE 64

static int file_has_elf_magic(const char *path);

static void copy_text(char *destination, const char *source, uint32_t capacity) {
    uint32_t index = 0;
    if (!capacity) return;
    while (source[index] && index + 1 < capacity) {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static uint32_t shell_text_length(const char *text) {
    uint32_t length = 0;
    while (text[length]) length++;
    return length;
}

/*
 * Working buffers are static: the kernel shell runs with interrupts masked
 * and no process switch, and a process only has an 8 KiB kernel stack.
 */
static char shell_line[SHELL_EXPANDED_SIZE];
static char shell_command_name[SHELL_EXPANDED_SIZE];
static char shell_parameter[SHELL_EXPANDED_SIZE];
static char shell_value[SHELL_EXPANDED_SIZE];
static char shell_search_path[SHELL_EXPANDED_SIZE];
static char shell_directory[SHELL_EXPANDED_SIZE];
static char shell_candidate[SHELL_EXPANDED_SIZE];
static char shell_found_path[SHELL_EXPANDED_SIZE];

static int shell_is_name_start(char c) {
    return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int shell_is_name_char(char c) {
    return shell_is_name_start(c) || (c >= '0' && c <= '9');
}

static int shell_append(char *out, uint32_t *length, uint32_t capacity, char character) {
    if (*length + 1 >= capacity) return -1;
    out[(*length)++] = character;
    out[*length] = '\0';
    return 0;
}

/*
 * Expands $NAME and ${NAME} from the process environment. Single quotes keep
 * their contents literal; double quotes do not change expansion. An unset
 * variable expands to nothing. Returns -1 when the expanded line does not fit.
 */
static int shell_expand_line(const char *line, char *out, uint32_t capacity) {
    uint32_t length = 0;
    int single_quoted = 0;
    out[0] = '\0';
    for (uint32_t index = 0; line[index];) {
        char name[SHELL_ENV_NAME_SIZE];
        uint32_t name_length = 0;
        uint32_t next = index + 1;

        if (line[index] == '\'') {
            single_quoted = !single_quoted;
            if (shell_append(out, &length, capacity, line[index++]) < 0) return -1;
            continue;
        }
        if (single_quoted || line[index] != '$' || !line[next]) {
            if (shell_append(out, &length, capacity, line[index++]) < 0) return -1;
            continue;
        }
        if (line[next] == '{') {
            next++;
            while (line[next] && line[next] != '}' && name_length < sizeof(name) - 1)
                name[name_length++] = line[next++];
            if (line[next] != '}') {
                if (shell_append(out, &length, capacity, line[index++]) < 0) return -1;
                continue;
            }
            next++;
        } else if (shell_is_name_start(line[next])) {
            while (shell_is_name_char(line[next]) && name_length < sizeof(name) - 1)
                name[name_length++] = line[next++];
        } else {
            if (shell_append(out, &length, capacity, line[index++]) < 0) return -1;
            continue;
        }
        name[name_length] = '\0';
        if (process_env_get(name, shell_value, sizeof(shell_value)) >= 0) {
            for (uint32_t value = 0; shell_value[value]; value++)
                if (shell_append(out, &length, capacity, shell_value[value]) < 0) return -1;
        }
        index = next;
    }
    return 0;
}

/* True for a "NAME=value" word at the start of the line. */
static int shell_is_assignment(const char *text) {
    uint32_t index = 0;
    if (!shell_is_name_start(text[0])) return 0;
    while (shell_is_name_char(text[index])) index++;
    return text[index] == '=';
}

/* Sets NAME from "NAME=value"; one pair of matching quotes around value is removed. */
static int shell_set_assignment(const char *text, void (*puts)(const char *)) {
    char name[SHELL_ENV_NAME_SIZE];
    uint32_t name_length = 0;
    const char *value;
    uint32_t length;
    while (*text != '=' && name_length < sizeof(name) - 1) name[name_length++] = *text++;
    name[name_length] = '\0';
    value = text + 1;
    length = shell_text_length(value);
    if (length >= 2 && (value[0] == '"' || value[0] == '\'') && value[length - 1] == value[0]) {
        value++;
        length -= 2;
    }
    if (length >= sizeof(shell_value)) length = sizeof(shell_value) - 1;
    for (uint32_t index = 0; index < length; index++) shell_value[index] = value[index];
    shell_value[length] = '\0';
    if (process_env_set(name, shell_value) < 0) {
        puts("export: cannot set ");
        puts(name);
        puts(" (invalid name or environment full)\n");
        return -1;
    }
    return 1;
}

static int shell_run_export(const char *arguments, void (*puts)(const char *), void (*putc)(char)) {
    if (!*arguments) {
        for (int index = 0; process_env_entry(index); index++) {
            puts(process_env_entry(index));
            putc('\n');
        }
        return 1;
    }
    if (shell_is_assignment(arguments)) return shell_set_assignment(arguments, puts);
    if (!process_env_valid_name(arguments)) {
        puts("export: invalid variable name\n");
        return -1;
    }
    return 1;
}

static int shell_is_regular_file(const char *path) {
    ext2_inode_t node;
    int inode = ext2_find_inode_by_path(path);
    if (inode < 0 || ext2_read_inode((uint32_t)inode, &node) < 0) return 0;
    return (node.mode & EXT2_S_IFMT) == EXT2_S_IFREG;
}

/*
 * Finds the first regular file called `name` in the directories of PATH, in
 * order. A name containing '/' is used as it is. An empty PATH entry means the
 * current directory. Returns 1 when found, 0 otherwise.
 */
static int shell_locate_command(const char *name, char *found, uint32_t capacity) {
    const char *cursor;
    int more = 1;

    if (!ext2_is_mounted()) return 0;
    for (const char *slash = name; *slash; slash++) {
        if (*slash == '/') {
            copy_text(found, name, capacity);
            return shell_is_regular_file(found);
        }
    }
    if (process_env_get("PATH", shell_search_path, sizeof(shell_search_path)) < 0) return 0;
    cursor = shell_search_path;
    while (more) {
        uint32_t length = 0;
        while (cursor[0] && cursor[0] != ':') {
            if (length + 1 < sizeof(shell_directory)) shell_directory[length++] = *cursor;
            cursor++;
        }
        shell_directory[length] = '\0';
        if (cursor[0] == ':') cursor++;
        else more = 0;

        copy_text(shell_candidate, length ? shell_directory : ".", sizeof(shell_candidate));
        {
            uint32_t base = 0;
            while (shell_candidate[base]) base++;
            if (base > 0 && shell_candidate[base - 1] != '/' && base + 1 < sizeof(shell_candidate))
                shell_candidate[base++] = '/';
            copy_text(shell_candidate + base, name, sizeof(shell_candidate) - base);
        }
        if (shell_is_regular_file(shell_candidate)) {
            copy_text(found, shell_candidate, capacity);
            return 1;
        }
    }
    return 0;
}

/* Job token of the last program started by the shell (0 when none). */
static uint32_t shell_started_job;

uint32_t shell_take_started_job(void) {
    uint32_t token = shell_started_job;
    shell_started_job = 0;
    return token;
}

#define SHELL_START_OK 2

/*
 * Starts a program as a background job owned by the calling process. Its
 * output is collected by the owner with SYS_JOB_POLL, so the shell returns at
 * once and the desktop keeps running. Returns SHELL_START_OK or -1.
 */
static int shell_start_program(const char *name, const char *path, const char *arguments,
                               uint32_t flags, void (*puts)(const char *)) {
    uint32_t token;
    int pid;
    if (shell_text_length(arguments) >= PROCESS_ARGS_MAX) {
        puts(name);
        puts(": arguments too long (at most 4095 bytes)\n");
        return -1;
    }
    if (!file_has_elf_magic(path)) {
        puts(name);
        puts(": cannot execute ");
        puts(path);
        puts(": not an ELF executable\n");
        return -1;
    }
    if (!scheduler_is_enabled()) {
        puts(name);
        puts(": external commands need the scheduler (not available in recovery mode)\n");
        return -1;
    }
    token = job_start(process_getpid(), flags);
    if (!token) {
        puts(name);
        puts(": too many background jobs running\n");
        return -1;
    }
    pid = process_spawn_user(path, arguments);
    if (pid < 0) {
        job_cancel(token);
        puts(name);
        puts(": cannot start ");
        puts(path);
        puts("\n");
        return -1;
    }
    job_set_root(token, pid);
    process_attach_job(pid, token);
    shell_started_job = token;
    return SHELL_START_OK;
}

static int run_external_command(const char *name, const char *parameter,
                                void (*puts)(const char *)) {
    if (!shell_locate_command(name, shell_found_path, sizeof(shell_found_path))) {
        puts(name);
        puts(": command not found (searched PATH: ");
        puts(shell_search_path);
        puts(")\n");
        return -1;
    }
    return shell_start_program(name, shell_found_path, parameter, 0, puts);
}

int shell_execute_command_line(const char *line, void (*puts)(const char *), void (*putc)(char)) {
    char *text;
    int space_pos = -1;
    if (!line) return 0;
    if (shell_expand_line(line, shell_line, sizeof(shell_line)) < 0) {
        puts("line too long after variable expansion\n");
        return -1;
    }
    text = shell_line;
    while (*text == ' ') text++;
    if (!*text) return 0;
    if (has_sudo_prefix(text)) {
        if (!auth_current_user_is_sudoer()) {
            puts("Permission denied: user is not a sudoer.\n");
            return -1;
        }
        text += 5;
        while (*text == ' ') text++;
        if (!*text) return 0;
    }

    if (text[0] == 'm' && text[1] == 'o' && text[2] == 'd' &&
        (text[3] == '\0' || text[3] == ' ')) {
        mod_command(text[3] ? text + 4 : "", puts, putc);
        return 1;
    }

    if (shell_is_assignment(text)) return shell_set_assignment(text, puts);

    if (text[0] == 'e' && text[1] == 'x' && text[2] == 'p' && text[3] == 'o' &&
        text[4] == 'r' && text[5] == 't' && (text[6] == '\0' || text[6] == ' ')) {
        char *arguments = text + 6;
        while (*arguments == ' ') arguments++;
        return shell_run_export(arguments, puts, putc);
    }

    if (!core_vfs_ready()) {
        puts("vfs module is not loaded: run 'mod load vfs'.\n");
        return -1;
    }
    for (int index = 0; text[index]; index++)
        if (text[index] == ' ') {
            space_pos = index;
            break;
        }
    if (space_pos > 0) {
        for (int index = 0; index < space_pos; index++)
            shell_command_name[index] = text[index];
        shell_command_name[space_pos] = '\0';
        copy_text(shell_parameter, text + space_pos + 1, sizeof(shell_parameter));
    } else {
        copy_text(shell_command_name, text, sizeof(shell_command_name));
        shell_parameter[0] = '\0';
    }
    /* `run <path>` and `initctl <args>` are programs too: they run as background
       jobs instead of blocking the caller until they exit. */
    if (!strcmp(shell_command_name, "run") && shell_parameter[0]) {
        return shell_start_program("run", shell_parameter, "", JOB_FLAG_REPORT_STATUS, puts);
    }
    if (!strcmp(shell_command_name, "initctl") && shell_parameter[0]) {
        return shell_start_program("initctl", "/usr/bin/initctl", shell_parameter, 0, puts);
    }
    {
        command_t *command = dispatch_command_lookup ? dispatch_command_lookup(shell_command_name) : 0;
        if (command) {
            vfs_console_putc_t previous_output = vfs_set_console_output(putc);
            command->handler(shell_parameter, puts, putc);
            vfs_set_console_output(previous_output);
            return 1;
        }
    }
    return run_external_command(shell_command_name, shell_parameter, puts);
}

void shell(void) {
    char buffer[SHELL_LINE_SIZE];
    char draft[SHELL_LINE_SIZE];
    char history[SHELL_HISTORY_SIZE][SHELL_LINE_SIZE];
    int history_count = 0;
    int history_pos;
    int pos;
    int length;

    while (1) {
        if (auth_current_username()[0]) vga_puts(auth_current_username());
        else vga_puts("piux");
        if (ext2_is_mounted()) {
            vga_puts(" ");
            vga_puts(fs.current_path);
        }
        vga_puts("> ");
        pos = 0;
        length = 0;
        buffer[0] = '\0';
        draft[0] = '\0';
        history_pos = history_count;

        while (1) {
            int c = keyboard_read_char();

            if (c == '\n' || c == '\r') {
                while (pos < length) {
                    vga_step_right();
                    pos++;
                }
                vga_update_cursor();
                vga_putc('\n');
                buffer[length] = '\0';
                break;
            }

            if (c == KEY_ARROW_LEFT && pos > 0) {
                pos--;
                vga_step_left();
                vga_update_cursor();
                continue;
            }

            if (c == KEY_ARROW_RIGHT && pos < length) {
                pos++;
                vga_step_right();
                vga_update_cursor();
                continue;
            }

            if (c == KEY_ARROW_UP && history_pos > 0) {
                int old_length = length;
                int old_pos = pos;
                if (history_pos == history_count) {
                    buffer[length] = '\0';
                    strcpy(draft, buffer);
                }
                history_pos--;
                strcpy(buffer, history[history_pos]);
                length = strlen(buffer);
                pos = length;
                redraw_input_line(buffer, 0, length, old_length, old_pos, pos);
                continue;
            }

            if (c == KEY_ARROW_DOWN && history_pos < history_count) {
                int old_length = length;
                int old_pos = pos;
                history_pos++;
                if (history_pos < history_count) strcpy(buffer, history[history_pos]);
                else strcpy(buffer, draft);
                length = strlen(buffer);
                pos = length;
                redraw_input_line(buffer, 0, length, old_length, old_pos, pos);
                continue;
            }

            if (c == '\b' && pos > 0) {
                for (int i = pos - 1; i < length; i++) buffer[i] = buffer[i + 1];
                pos--;
                length--;
                buffer[length] = '\0';
                redraw_input_line(buffer, pos, length, length + 1, pos + 1, pos);
                continue;
            }

            if (c == KEY_DELETE && pos < length) {
                for (int i = pos; i < length; i++) buffer[i] = buffer[i + 1];
                length--;
                buffer[length] = '\0';
                redraw_input_line(buffer, pos, length, length + 1, pos, pos);
                continue;
            }

            if (c >= 32 && c < 127 && length < SHELL_LINE_SIZE - 1) {
                for (int i = length; i > pos; i--) buffer[i] = buffer[i - 1];
                buffer[pos++] = (char)c;
                length++;
                buffer[length] = '\0';
                redraw_input_line(buffer, pos - 1, length, length - 1, pos - 1, pos);
            }
        }

        {
            int first = 0;
            while (buffer[first] == ' ') first++;
            if (buffer[first] == '\0') continue;
        }

        if (history_count == 0 || strcmp(history[history_count - 1], buffer) != 0) {
            if (history_count < SHELL_HISTORY_SIZE) {
                strcpy(history[history_count++], buffer);
            } else {
                for (int i = 1; i < SHELL_HISTORY_SIZE; i++) strcpy(history[i - 1], history[i]);
                strcpy(history[SHELL_HISTORY_SIZE - 1], buffer);
            }
        }

        shell_execute_command_line(buffer, vga_puts, vga_putc);
    }
}

static int startup_word_is(const char *line, const char *word) {
    int index = 0;
    while (word[index] && line[index] == word[index]) index++;
    return !word[index] && (line[index] == '\0' || line[index] == ' ' || line[index] == '\t');
}

#define LEGACY_INIT_PATH "/sbin/init"
#define NEW_INIT_PATH "/sbin/init.elf"
#define INIT_CONF_PATH PIUX_PATH_INIT_CONF

/* Locations used before the XDG layout (see docs/XDG.md). Each file is moved
   to its new place the first time a disk booted by this kernel is seen. */
struct legacy_path {
    const char *from;
    const char *to;
};

static const struct legacy_path legacy_paths[] = {
    { "/.config/keyboard.conf", PIUX_PATH_KEYBOARD_CONF },
    { "/.config/system.conf",   PIUX_PATH_SYSTEM_CONF },
    { "/.config/disk.conf",     PIUX_PATH_DISK_CONF },
    { "/.config/sudoers",       PIUX_PATH_SUDOERS },
    { "/.config/passwd",        PIUX_PATH_PASSWD },
    { "/.config/users",         PIUX_PATH_USERS },
    { "/.config/sudo-user",     PIUX_PATH_SUDO_USER },
    { "/.config/installed",     PIUX_PATH_INSTALLED },
    { "/.piux-first-boot",      PIUX_PATH_FIRST_BOOT },
    { "/etc/piux/init.conf",    PIUX_PATH_INIT_CONF },
    { "/etc/display",           PIUX_PATH_DISPLAY },
    { "/etc/display.new",       PIUX_PATH_DISPLAY_NEW },
};

/* Copies one legacy file to its new path and removes the old one. A file is
   only removed after the copy has been written, so a failure keeps the data. */
static int migrate_one_path(const struct legacy_path *entry) {
    static char data[1024];
    int length;
    if (ext2_find_inode_by_path(entry->from) < 0) return 0;
    if (ext2_find_inode_by_path(entry->to) >= 0) return 0;
    length = ext2_read_file_by_path(entry->from, data, sizeof(data));
    if (length < 0 || length >= (int)sizeof(data)) return -1;
    if (xdg_mkdir_parent(entry->to) < 0) return -1;
    if (ext2_create_file_by_path(entry->to) < 0) return -1;
    if (ext2_write_file_by_path(entry->to, data, (uint32_t)length) != length) return -1;
    if (ext2_delete_file_by_path(entry->from) < 0) return -1;
    vga_log_warn("migrated %s to %s", entry->from, entry->to);
    return 0;
}

/* The former package store: /pkgs/<pkg>/{<pkg>,info} becomes
   /opt/<pkg>/bin/<pkg> and /opt/<pkg>/info (FHS 3.0). */
#define LEGACY_PACKAGE_DIR "/pkgs"
#define PACKAGE_LISTING_SIZE 1024

static char package_listing[PACKAGE_LISTING_SIZE];
static uint32_t package_listing_length;
static int package_listing_overflow;

/* Output callback for ext2_print_dir_by_path. It only copies text: the driver
   reuses its block buffer while listing, so no ext2 call may happen here. */
static void package_listing_puts(const char *text) {
    while (*text) {
        if (package_listing_length + 1 >= PACKAGE_LISTING_SIZE) {
            package_listing_overflow = 1;
            return;
        }
        package_listing[package_listing_length++] = *text++;
    }
    package_listing[package_listing_length] = '\0';
}

/* Concatenates up to four parts; returns -1 when they do not fit. */
static int path_join(char *out, uint32_t capacity, const char *a, const char *b, const char *c, const char *d) {
    const char *parts[4] = { a, b, c, d };
    uint32_t length = 0;
    for (int part = 0; part < 4; part++) {
        for (uint32_t index = 0; parts[part][index]; index++) {
            if (length + 1 >= capacity) return -1;
            out[length++] = parts[part][index];
        }
    }
    if (length >= capacity) return -1;
    out[length] = '\0';
    return 0;
}

static void migrate_one_package(const char *name) {
    char from_dir[160], from_bin[200], from_info[200];
    char to_bin_dir[160], to_bin[200], to_info[200];

    if (path_join(from_dir, sizeof(from_dir), LEGACY_PACKAGE_DIR "/", name, "", "") < 0 ||
        path_join(from_bin, sizeof(from_bin), from_dir, "/", name, "") < 0 ||
        path_join(from_info, sizeof(from_info), from_dir, "/info", "", "") < 0 ||
        path_join(to_bin_dir, sizeof(to_bin_dir), PIUX_PACKAGE_DIR "/", name, "/bin", "") < 0 ||
        path_join(to_bin, sizeof(to_bin), to_bin_dir, "/", name, "") < 0 ||
        path_join(to_info, sizeof(to_info), PIUX_PACKAGE_DIR "/", name, "/info", "") < 0) {
        vga_log_fail("cannot migrate package %s: path too long", name);
        return;
    }

    if (ext2_find_inode_by_path(from_bin) >= 0) {
        if (xdg_mkdir_p(to_bin_dir) < 0 || ext2_rename_by_path(from_bin, to_bin) < 0)
            vga_log_fail("cannot move %s to %s", from_bin, to_bin);
        else
            vga_log_warn("migrated %s to %s", from_bin, to_bin);
    }
    if (ext2_find_inode_by_path(from_info) >= 0) {
        if (xdg_mkdir_p(PIUX_PACKAGE_DIR) < 0 || ext2_rename_by_path(from_info, to_info) < 0)
            vga_log_fail("cannot move %s to %s", from_info, to_info);
        else
            vga_log_warn("migrated %s to %s", from_info, to_info);
    }
    /* Removed only when every file has moved: a leftover keeps the directory. */
    if (ext2_find_inode_by_path(from_dir) >= 0 && ext2_delete_directory_by_path(from_dir) < 0)
        vga_log_warn("%s kept: it still holds files", from_dir);
}

static void migrate_packages(void) {
    const char *cursor;
    if (ext2_find_inode_by_path(LEGACY_PACKAGE_DIR) < 0) return;

    /* Read the whole listing first, then migrate: see package_listing_puts. */
    package_listing_length = 0;
    package_listing_overflow = 0;
    package_listing[0] = '\0';
    ext2_print_dir_by_path(LEGACY_PACKAGE_DIR, package_listing_puts);
    if (package_listing_overflow) {
        vga_log_fail("cannot migrate %s: too many entries", LEGACY_PACKAGE_DIR);
        return;
    }

    cursor = package_listing;
    while (*cursor) {
        const char *line_end = cursor;
        const char *name = cursor + 7;
        char copy[PIUX_PACKAGE_NAME_MAX + 1];
        uint32_t length = 0;
        while (*line_end && *line_end != '\n') line_end++;
        if (line_end - cursor > 7 && cursor[0] == '[' && cursor[1] == 'D') {
            /* "[DIR]  name": skip "." and ".." and anything that is not a valid name. */
            while (name < line_end && length < sizeof(copy) - 1) copy[length++] = *name++;
            copy[length] = '\0';
            if (name == line_end && !(copy[0] == '.' && (copy[1] == '\0' || (copy[1] == '.' && copy[2] == '\0')))) {
                if (piux_package_name_valid(copy)) migrate_one_package(copy);
                else vga_log_fail("skipped invalid package directory %s", copy);
            }
        }
        cursor = *line_end ? line_end + 1 : line_end;
    }

    if (ext2_delete_directory_by_path(LEGACY_PACKAGE_DIR) < 0)
        vga_log_warn("%s kept: it still holds entries", LEGACY_PACKAGE_DIR);
    else
        vga_log_warn("removed %s", LEGACY_PACKAGE_DIR);
}

/* Must run right after the root filesystem is mounted: the login check, the
   display and the keyboard layout all read the new paths. */
static void migrate_legacy_paths(void) {
    for (unsigned int index = 0; index < sizeof(legacy_paths) / sizeof(legacy_paths[0]); index++) {
        if (migrate_one_path(&legacy_paths[index]) < 0) vga_log_fail("cannot migrate %s", legacy_paths[index].from);
    }
    migrate_packages();
}

static int file_has_elf_magic(const char *path) {
    uint8_t header[4];
    int length = ext2_read_file_by_path(path, header, sizeof(header));
    return length == (int)sizeof(header) && header[0] == 0x7f &&
           header[1] == 'E' && header[2] == 'L' && header[3] == 'F';
}

static int migrate_legacy_config(void) {
    static char legacy[1024];
    int length;
    if (file_has_elf_magic(LEGACY_INIT_PATH)) return 0;
    if (ext2_find_inode_by_path(INIT_CONF_PATH) >= 0) return 0;
    length = ext2_is_mounted() ? ext2_read_file_by_path(LEGACY_INIT_PATH, legacy, sizeof(legacy) - 1) : -1;
    if (length <= 0) return -1;
    legacy[length] = '\0';
    if (xdg_mkdir_parent(INIT_CONF_PATH) < 0) return -1;
    if (ext2_create_file_by_path(INIT_CONF_PATH) < 0) return -1;
    if (ext2_write_file_by_path(INIT_CONF_PATH, legacy, (uint32_t)length) < 0) return -1;
    vga_log_warn("migrated %s to %s", LEGACY_INIT_PATH, INIT_CONF_PATH);
    return 0;
}

static void recovery_shell(void) {
    if (scheduler_is_enabled()) {
        vga_log_warn("shutting down scheduler for recovery shell");
        process_disable_scheduler();
    }
    syscall_close_frame();
    vga_puts("\nType 'help' for essential commands explaination use.\n\n");
    shell();
    for (;;) asm volatile ("hlt");
}

static int run_init(void) {
    if (!ext2_is_mounted()) {
        vga_log_warn("no root filesystem, starting recovery shell");
        return 0;
    }
    migrate_legacy_config();
    if (!file_has_elf_magic(NEW_INIT_PATH)) {
        vga_log_warn("%s missing or not an ELF, starting recovery shell", NEW_INIT_PATH);
        return 0;
    }
    process_enable_scheduler();
    process_set_recovery_hook(recovery_shell);
    if (process_spawn_user(NEW_INIT_PATH, 0) < 0) {
        vga_log_fail("cannot start %s, starting recovery shell", NEW_INIT_PATH);
        return 0;
    }
    for (;;) {
        int status = 0;
        int pid = process_wait(-1, 1, &status);
        if (pid == 1) {
            vga_log_fail("init exited with status %d, starting recovery shell", status);
            return 0;
        }
    }
}

void kernel_main(uint32_t magic, uint32_t addr) {
    asm volatile ("cli");
    {
        extern void vga_log_info(const char *, ...);
        vga_log_info("kernel_main entered magic=0x%x", magic);
    }
    system_info_init(magic, addr);
    vga_log_info("system info done");
    video_init(magic, addr);
    vga_log_info("video init done");
    vga_clear();
    vga_update_cursor();
    vga_log_info("clear done");

    memory_init(magic, addr);
    video_backbuffer_init();
    vga_log_info("memory init done");
    gdt_init();
    fpu_init();
    ramfs_init();
    ext2_mount();
    vga_log_info("ext2 mounted=%d", ext2_is_mounted());
    if (ext2_is_mounted()) migrate_legacy_paths();
    display_boot();
    keyboard_load_layout_from_config();
    module_init();
    core_symbols_init();
    core_services_init();
    process_init();
    syscall_init();
    timer_init();
    keyboard_init();
    load_kernel_modules();
#ifdef PIUX_MEMTEST
    memory_selftest();
#endif

    if (!first_boot_menu()) {
        vga_puts("Welcome to Piux!\n");
        vga_puts("Type 'help' for essential commands explaination use.\n\n");
    }

    if (ext2_find_inode_by_path(PIUX_PATH_PASSWD) >= 0) {
        auth_login(vga_clear, vga_puts, vga_putc);
    }
    xdg_session_begin();
    keyboard_load_user_layout();

    if (!run_init()) {
        recovery_shell();
    }
    for (;;) asm volatile ("hlt");
}