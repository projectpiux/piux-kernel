#ifndef PIUX_DESKTOP_ENTRIES_H
#define PIUX_DESKTOP_ENTRIES_H

#include "../apps/app.h"

/*
 * Start menu entries, read from XDG desktop files (see docs/DESKTOP.md):
 *   $XDG_DATA_HOME/applications/<name>.desktop        (user, read first)
 *   $XDG_DATA_DIRS/applications/<name>.desktop        (system, default /usr/local/share:/usr/share)
 * A file in a directory read earlier hides a file with the same name later on.
 */

#define DESKTOP_ID_SIZE      64
#define DESKTOP_NAME_SIZE    48
#define DESKTOP_COMMENT_SIZE 96
#define DESKTOP_EXEC_SIZE    128

typedef struct {
    char id[DESKTOP_ID_SIZE];
    char name[DESKTOP_NAME_SIZE];
    char comment[DESKTOP_COMMENT_SIZE];
    /* Command line from Exec=, with the field codes (%f, %U, ...) removed. */
    char exec[DESKTOP_EXEC_SIZE];
    int terminal;
    /* Set when the entry names a built-in window (X-Piux-Builtin=). */
    const app_definition_t *builtin;
} desktop_entry_t;

/* Scans the search path once. Returns the number of entries. */
int desktop_entries_load(void);
int desktop_entries_count(void);
const desktop_entry_t *desktop_entries_get(int index);

/* Starts an Exec= command line detached, with its arguments. Returns 0 or -1. */
int desktop_entry_spawn(const char *exec);

#endif
