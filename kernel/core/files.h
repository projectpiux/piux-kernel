#ifndef FILES_H
#define FILES_H

#include <stdint.h>

/*
 * File descriptors of the processes.
 *
 *   process A: fd 3 --.
 *                      >-- open_file_t --> descriptor of the VFS --> file
 *   process B: fd 5 --'
 *
 * A descriptor is an index in the table of one process and means nothing in the
 * others. It points to an open file, which holds the position and the mode (in
 * the VFS) and counts the descriptors that refer to it: the file is closed when
 * the last one goes away. Today only 0, 1 and 2 are shared, between all the
 * processes; a duplicated or inherited descriptor is one more reference.
 *
 * The kernel itself (program loader, network commands) calls the VFS directly
 * and takes no descriptor from the process it is working for.
 */
#define PROCESS_MAX_FILES 32

typedef struct open_file open_file_t;

typedef struct {
    open_file_t *slots[PROCESS_MAX_FILES];
} file_table_t;

/* A table with only 0, 1 and 2, the console. */
void files_init(file_table_t *table);
/* Closes everything. The table stays valid and empty. */
void files_close_all(file_table_t *table);
int files_count(const file_table_t *table);

/* As the functions of the VFS, on the descriptors of a process. 0, 1 and 2
   cannot be closed. */
int files_open(file_table_t *table, const char *path, int flags);
int files_read(file_table_t *table, int fd, void *buffer, uint32_t size);
int files_write(file_table_t *table, int fd, const void *buffer, uint32_t size);
int files_seek(file_table_t *table, int fd, uint32_t offset);
int files_close(file_table_t *table, int fd);

/* True if the descriptor is the console output (1 and 2 of a new process), which
   a program started by a terminal sends to its job instead. */
int files_is_console_output(const file_table_t *table, int fd);

#endif
