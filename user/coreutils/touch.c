#include "common.h"
#include "../../kernel/fs/vfs.h"

/*
 * touch creates the file through the VFS. If the create is refused, it opens
 * the path read-only to tell an existing file apart from a real failure.
 */
void _start(void) {
    char filename[COREUTILS_ARGS_SIZE];
    int fd;

    get_arguments(filename);
    if (filename[0] == '\0') {
        put_text("Usage: touch <filename>\n");
        user_exit(1);
    }

    fd = user_open(filename, VFS_O_WRITE | VFS_O_CREATE);
    if (fd < 0) {
        int existing = user_open(filename, VFS_O_READ);
        if (existing >= 0) {
            user_close(existing);
            put_text("File already exists: ");
            put_text(filename);
            put_text("\n");
        } else {
            put_text("Error creating file\n");
        }
        user_exit(1);
    }
    user_close(fd);
    put_text("File created: ");
    put_text(filename);
    put_text("\n");
    user_exit(0);
}
