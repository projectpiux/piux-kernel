#ifndef DISPLAY_H
#define DISPLAY_H

#include <stdint.h>
#include "../core/syscall.h"
#include "../core/paths.h"

#define DISPLAY_CONFIG_PATH PIUX_PATH_DISPLAY

/* Loads the display config (or detects a default), applies it and repairs the file
   when needed. Called once, right after the root filesystem is mounted. */
void display_boot(void);

/* Implements SYS_DISPLAY_QUERY / SYS_DISPLAY_SET. */
void display_query(syscall_display_info_t *info);
int display_set(const syscall_display_request_t *request);

#endif
