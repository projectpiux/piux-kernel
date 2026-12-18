#ifndef PIUX_FPU_H
#define PIUX_FPU_H

#include <stdint.h>

/*
 * x87 / MMX / SSE state of a process. The kernel never uses these registers
 * (it is built with -mgeneral-regs-only), so they always hold the state of the
 * process that ran last in ring 3 and only a process switch has to move them.
 *
 * 512 bytes is the FXSAVE image; the FNSAVE image (108 bytes) used on CPUs
 * without FXSR fits in the same area. FXSAVE requires 16-byte alignment, which
 * is also what kmalloc() guarantees.
 */
typedef struct {
    uint8_t image[512];
} __attribute__((aligned(16))) fpu_state_t;

/* Detects the FPU, enables it and SSE, and records the initial state every
   process starts with. Without an FPU its instructions raise #NM. */
void fpu_init(void);

/* State of a process that has not touched the FPU yet. */
void fpu_state_init(fpu_state_t *state);

/* Saves the CPU registers into state, and loads them from it. No-ops without
   an FPU. Interrupts must be off. */
void fpu_save(fpu_state_t *state);
void fpu_restore(const fpu_state_t *state);

#endif
