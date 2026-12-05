#include "common.h"

#define LS_LISTING_SIZE 4096

static char listing[LS_LISTING_SIZE];

/*
 * ls asks the kernel for the formatted listing (ext2, /proc, /dev or ramfs)
 * through SYS_LISTDIR. An empty argument lists the current directory.
 */
void _start(void) {
    char path[COREUTILS_ARGS_SIZE];
    int result;

    get_arguments(path);
    put_text("Files in system:\n");
    result = user_listdir(path, listing, sizeof(listing));
    if (result == -1) put_text("Directory not found\n");
    else if (result == -2) put_text("Paths require an ext2 filesystem\n");
    else put_text(listing);
    user_exit(0);
}
