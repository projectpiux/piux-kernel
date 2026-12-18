#include <stdint.h>
#include "../kernel/core/io.h"
#include "../kernel/core/timer.h"

typedef void (*vga_puts_t)(const char*);
typedef void (*vga_putc_t)(char);

static int is_now(const char *param) {
	return param[0] == 'n' && param[1] == 'o' && param[2] == 'w' && param[3] == '\0';
}

#define SHUTDOWN_DELAY_TICKS (60 * TIMER_HZ)

/* Sleeps until the timer or a device interrupts, over and over. */
static void wait_ticks(uint32_t count) {
	uint32_t end = timer_ticks() + count;
	while ((int32_t)(end - timer_ticks()) > 0) asm volatile ("sti; hlt");
}

static void power_off(void) {
	outw(0x604, 0x2000);
	outw(0xB004, 0x2000);

	for (;;) {
		asm volatile ("cli; hlt");
	}
}

void cmd_shutdown(const char *param, vga_puts_t vga_puts, vga_putc_t vga_putc) {
	(void)vga_putc;

	if (param[0] != '\0' && !is_now(param)) {
		vga_puts("Usage: shutdown [now]\n");
		return;
	}

	if (is_now(param)) {
		vga_puts("Shutting down now...\n");
		power_off();
	}

	vga_puts("Shutdown scheduled in 60 seconds...\n");
	wait_ticks(SHUTDOWN_DELAY_TICKS);
	power_off();
}
