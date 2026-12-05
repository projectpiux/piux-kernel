#include "common.h"
#include "../../kernel/fs/vfs.h"

#define CAT_BUFFER_SIZE 512

static char buffer[CAT_BUFFER_SIZE];

/*
 * cat is a plain VFS client: open, read until EOF, write to stdout. The same
 * path works for regular files, /dev nodes and /proc entries.
 */
void _start(void) {
    char filename[COREUTILS_ARGS_SIZE];
    int fd;
    int bytes;
    int total = 0;
    char last = 0;

    get_arguments(filename);
    if (filename[0] == '\0') {
        put_text("usage: cat <filename>\n");
        user_exit(1);
    }

    fd = user_open(filename, VFS_O_READ);
    if (fd < 0) {
        put_text("File not found\n");
        user_exit(1);
    }

    for (;;) {
        bytes = user_read(fd, buffer, CAT_BUFFER_SIZE);
        if (bytes < 0) {
            put_text("read error\n");
            user_close(fd);
            user_exit(1);
        }
        if (bytes == 0) break;
        user_write(buffer, bytes);
        last = buffer[bytes - 1];
        total += bytes;
    }
    user_close(fd);

    if (total == 0) put_text("(empty file)\n");
    else if (last != '\n') put_text("\n");
    user_exit(0);
}
