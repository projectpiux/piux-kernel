#include "common.h"

void _start(void) {
    char dirname[COREUTILS_ARGS_SIZE];
    int result;

    get_arguments(dirname);
    if (dirname[0] == '\0') {
        put_text("Usage: mkdir <dirname>\n");
        user_exit(1);
    }

    result = user_mkdir(dirname);
    if (result == -2) {
        put_text("mkdir requires an ext2 filesystem\n");
        user_exit(1);
    }
    if (result < 0) {
        put_text("Error creating directory\n");
        user_exit(1);
    }
    put_text("Directory created: ");
    put_text(dirname);
    put_text("\n");
    user_exit(0);
}
