#ifndef MEMORY_INTERNAL_H
#define MEMORY_INTERNAL_H

/*
 * Interface between the physical memory manager (memory.c) and the kernel
 * heap (heap.c). Not exported to modules.
 */

#include <stdint.h>

/* Takes count frames starting at address, all of them or none: every frame
   must be managed and free. Returns 0 on success, -1 otherwise. */
int pmm_claim_range(uint32_t address, uint32_t count);

/* Gives count frames starting at address back to the PMM. */
void pmm_release_range(uint32_t address, uint32_t count);

/* Opens an empty heap whose first byte is base (page aligned). */
void heap_init(uint32_t base);

/* The kernel is uniprocessor: masking interrupts is enough to keep the timer
   (and the scheduler it drives) out of the allocator's critical sections. */
static inline uint32_t memory_lock(void) {
    uint32_t flags;
    asm volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static inline void memory_unlock(uint32_t flags) {
    asm volatile ("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

#endif
