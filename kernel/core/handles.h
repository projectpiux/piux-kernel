#ifndef HANDLES_H
#define HANDLES_H

#include <stdint.h>

/*
 * Small numbers for kernel objects: a table that grows as needed, so the number
 * of objects is bounded by memory. Numbers start from 0 and the lowest free one
 * is given. The table does not own the objects.
 */
typedef struct {
    void **objects;
    uint32_t capacity;
} handle_table_t;

/* Number given to the object, or -1 when memory is short. */
int handle_add(handle_table_t *table, void *object);
/* The object behind a number, or 0. */
void *handle_get(const handle_table_t *table, int handle);
/* Frees the number and returns the object that had it, or 0. */
void *handle_remove(handle_table_t *table, int handle);

#endif
