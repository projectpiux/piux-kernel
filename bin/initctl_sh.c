#include <stdint.h>
#include "../kernel/core/process.h"

typedef void (*vga_puts_t)(const char *);
typedef void (*vga_putc_t)(char);

void cmd_initctl(const char *param, vga_puts_t vga_puts, vga_putc_t vga_putc) {
    (void)vga_putc;
    if (!param || !*param) {
        vga_puts("Usage: initctl <start|stop|restart|reload|status> [service]\n");
        return;
    }
    int status = process_spawn_and_wait("/usr/bin/initctl", param);
    if (status < 0) vga_puts("initctl: cannot start the initctl client\n");
}
