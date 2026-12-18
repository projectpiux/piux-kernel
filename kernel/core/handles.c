#include "handles.h"
#include "memory.h"

#define HANDLES_FIRST_CAPACITY 16

int handle_add(handle_table_t *table, void *object) {
    uint32_t handle = 0;
    if (!object) return -1;
    while (handle < table->capacity && table->objects[handle]) handle++;
    if (handle == table->capacity) {
        uint32_t capacity = table->capacity ? table->capacity * 2 : HANDLES_FIRST_CAPACITY;
        void **objects = kmalloc(capacity * sizeof(*objects));
        if (!objects) return -1;
        for (uint32_t index = 0; index < capacity; index++)
            objects[index] = index < table->capacity ? table->objects[index] : 0;
        kfree(table->objects);
        table->objects = objects;
        table->capacity = capacity;
    }
    table->objects[handle] = object;
    return (int)handle;
}

void *handle_get(const handle_table_t *table, int handle) {
    return handle >= 0 && (uint32_t)handle < table->capacity ? table->objects[handle] : 0;
}

void *handle_remove(handle_table_t *table, int handle) {
    void *object = handle_get(table, handle);
    if (object) table->objects[handle] = 0;
    return object;
}
