#ifndef ELF_H
#define ELF_H

#include <stdint.h>
#include "memory.h"

int elf_load(const char *path, uint32_t *entry_point);
/* Maps and copies a program. image_end receives the first address past its
   highest segment (.bss included): that is where the process heap can start. */
int elf_load_into(const memory_address_space_t *address_space, const char *path,
                  uint32_t *entry_point, uint32_t *image_end);

#endif
