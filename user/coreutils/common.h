#ifndef PIUX_COREUTILS_COMMON_H
#define PIUX_COREUTILS_COMMON_H

#include <stdint.h>
#include "../lib/api.h"
#include "../lib/ustr.h"

/*
 * Shared helpers for the coreutils. Each utility is a separate ELF started by
 * the kernel shell through the PATH search (see docs/USERSPACE.md). The
 * arguments arrive as one string, exactly as typed after the command name.
 */

/* As long as the longest line the kernel shell runs. */
#define COREUTILS_ARGS_SIZE 256

static inline void put_text(const char *text) {
    user_write(text, (int)u_strlen(text));
}

static inline void get_arguments(char *buffer) {
    user_getargs(buffer, COREUTILS_ARGS_SIZE);
}

#endif
