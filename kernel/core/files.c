#include "files.h"
#include "memory.h"
#include "process.h"
#include "../fs/vfs.h"

#define FIRST_FREE_FD (VFS_FD_STDERR + 1)
#define READ_PART (32u * 1024u)

struct open_file {
    int vfs_fd;
    uint32_t references;
};

/* Open for as long as the system runs: the reference counted here belongs to
   the kernel, so it never becomes the last one to go. */
static open_file_t console[FIRST_FREE_FD] = {
    { VFS_FD_STDIN, 1 }, { VFS_FD_STDOUT, 1 }, { VFS_FD_STDERR, 1 }
};

static void release(open_file_t *file) {
    if (--file->references) return;
    vfs_close(file->vfs_fd);
    kfree(file);
}

static open_file_t *lookup(const file_table_t *table, int fd) {
    return fd >= 0 && fd < PROCESS_MAX_FILES ? table->slots[fd] : 0;
}

void files_init(file_table_t *table) {
    for (int fd = 0; fd < PROCESS_MAX_FILES; fd++) table->slots[fd] = 0;
    for (int fd = 0; fd < FIRST_FREE_FD; fd++) {
        table->slots[fd] = &console[fd];
        console[fd].references++;
    }
}

void files_close_all(file_table_t *table) {
    for (int fd = 0; fd < PROCESS_MAX_FILES; fd++) {
        open_file_t *file = table->slots[fd];
        table->slots[fd] = 0;
        if (file) release(file);
    }
}

int files_count(const file_table_t *table) {
    int count = 0;
    for (int fd = 0; fd < PROCESS_MAX_FILES; fd++) if (table->slots[fd]) count++;
    return count;
}

int files_open(file_table_t *table, const char *path, int flags) {
    open_file_t *file;
    int fd = FIRST_FREE_FD;
    while (fd < PROCESS_MAX_FILES && table->slots[fd]) fd++;
    if (fd == PROCESS_MAX_FILES) return -1;
    file = kmalloc(sizeof(*file));
    if (!file) return -1;
    file->vfs_fd = vfs_open(path, flags);
    if (file->vfs_fd < 0) {
        kfree(file);
        return -1;
    }
    file->references = 1;
    table->slots[fd] = file;
    return fd;
}

/* A long read goes on in parts, and the other processes run between one and the
   next: the kernel is not preempted while it reads. The table belongs to the
   caller, which is here, so nobody closes the file in the meantime. */
int files_read(file_table_t *table, int fd, void *buffer, uint32_t size) {
    open_file_t *file = lookup(table, fd);
    uint32_t done = 0;
    if (!file) return -1;
    for (;;) {
        uint32_t part = size - done < READ_PART ? size - done : READ_PART;
        int result = vfs_read(file->vfs_fd, (uint8_t *)buffer + done, part);
        if (result < 0) return done ? (int)done : result;
        done += (uint32_t)result;
        if ((uint32_t)result < part || done == size) return (int)done;
        process_preempt_point();
    }
}

int files_write(file_table_t *table, int fd, const void *buffer, uint32_t size) {
    open_file_t *file = lookup(table, fd);
    return file ? vfs_write(file->vfs_fd, buffer, size) : -1;
}

int files_seek(file_table_t *table, int fd, uint32_t offset) {
    open_file_t *file = lookup(table, fd);
    return file ? vfs_seek(file->vfs_fd, offset) : -1;
}

int files_close(file_table_t *table, int fd) {
    open_file_t *file = lookup(table, fd);
    if (!file || fd < FIRST_FREE_FD) return -1;
    table->slots[fd] = 0;
    release(file);
    return 0;
}

int files_is_console_output(const file_table_t *table, int fd) {
    open_file_t *file = lookup(table, fd);
    return file && (file == &console[VFS_FD_STDOUT] || file == &console[VFS_FD_STDERR]);
}
