#include <stdint.h>
#include "fpu.h"
#include "cpu.h"
#include "vga_log.h"

#define CR0_MP 0x00000002u          /* WAIT honours TS */
#define CR0_EM 0x00000004u          /* every FPU instruction raises #NM */
#define CR0_TS 0x00000008u          /* the next FPU instruction raises #NM */
#define CR0_NE 0x00000020u          /* FPU errors raise #MF instead of IRQ 13 */

#define CR4_OSFXSR     0x00000200u  /* FXSAVE covers SSE; SSE instructions legal */
#define CR4_OSXMMEXCPT 0x00000400u  /* SSE errors raise #XM instead of #UD */

#define FNSAVE_SIZE       108
#define FNSAVE_REGISTERS  28        /* offset of ST0-ST7 in the FNSAVE image */
#define FXSAVE_MXCSR      24        /* offset of MXCSR in the FXSAVE image */
#define FPU_CONTROL_RESET 0x037Fu   /* FNINIT: exceptions masked, 64-bit precision */
#define MXCSR_RESET       0x1F80u   /* exceptions masked, round to nearest */

typedef enum {
    FPU_NONE,
    FPU_FNSAVE,
    FPU_FXSAVE
} fpu_method_t;

static fpu_method_t method = FPU_NONE;
static fpu_state_t initial_state;

static uint32_t read_cr0(void) {
    uint32_t value;
    asm volatile ("mov %%cr0, %0" : "=r"(value));
    return value;
}

static void write_cr0(uint32_t value) {
    asm volatile ("mov %0, %%cr0" :: "r"(value) : "memory");
}

static uint32_t read_cr4(void) {
    uint32_t value;
    asm volatile ("mov %%cr4, %0" : "=r"(value));
    return value;
}

static void write_cr4(uint32_t value) {
    asm volatile ("mov %0, %%cr4" :: "r"(value) : "memory");
}

/* CPUs older than CPUID: FNINIT clears the status word only if an FPU answers. */
static int fpu_answers(void) {
    volatile uint16_t status = 0x5A5A;
    asm volatile ("fninit; fnstsw %0" : "=m"(status));
    return (status & 0xFF) == 0;
}

static void copy_state(fpu_state_t *destination, const fpu_state_t *source) {
    for (uint32_t index = 0; index < sizeof(destination->image); index++)
        destination->image[index] = source->image[index];
}

static void put16(uint32_t offset, uint16_t value) {
    initial_state.image[offset] = (uint8_t)value;
    initial_state.image[offset + 1] = (uint8_t)(value >> 8);
}

/*
 * The initial image is written by hand instead of saving the registers after
 * FNINIT: that instruction leaves the old ST and XMM contents in place, and
 * they would be handed to every process.
 */
static void build_initial_state(void) {
    for (uint32_t index = 0; index < sizeof(initial_state.image); index++)
        initial_state.image[index] = 0;
    if (method == FPU_FXSAVE) {
        put16(0, FPU_CONTROL_RESET);        /* the abridged tag 0 means "empty" */
        put16(FXSAVE_MXCSR, MXCSR_RESET);
    } else if (method == FPU_FNSAVE) {
        asm volatile ("fninit; fnsave %0" : "=m"(initial_state.image));
        for (uint32_t index = FNSAVE_REGISTERS; index < FNSAVE_SIZE; index++)
            initial_state.image[index] = 0;
    }
}

void fpu_init(void) {
    uint32_t features = cpu_features();
    int has_cpuid = cpu_has_cpuid();
    int present;

    write_cr0((read_cr0() & ~(CR0_EM | CR0_TS)) | CR0_MP | CR0_NE);
    present = has_cpuid ? (features & CPU_FEATURE_FPU) != 0 : fpu_answers();
    if (!present) {
        /* EM without MP is the documented setting for a missing FPU. */
        write_cr0((read_cr0() & ~CR0_MP) | CR0_EM);
        method = FPU_NONE;
        vga_log_warn("fpu: not present, floating point is unavailable to programs");
        return;
    }
    method = FPU_FNSAVE;
    if (features & CPU_FEATURE_FXSR) {
        uint32_t cr4 = read_cr4() | CR4_OSFXSR;
        if (features & CPU_FEATURE_SSE) cr4 |= CR4_OSXMMEXCPT;
        write_cr4(cr4);
        method = FPU_FXSAVE;
    }
    build_initial_state();
    fpu_restore(&initial_state);
    vga_log_info("fpu: x87 state switched with %s, SSE %s",
                 method == FPU_FXSAVE ? "FXSAVE" : "FNSAVE",
                 (features & CPU_FEATURE_FXSR) && (features & CPU_FEATURE_SSE) ? "enabled" : "not available");
}

void fpu_state_init(fpu_state_t *state) {
    copy_state(state, &initial_state);
}

void fpu_save(fpu_state_t *state) {
    if (method == FPU_FXSAVE) asm volatile ("fxsave %0" : "=m"(state->image));
    else if (method == FPU_FNSAVE) asm volatile ("fnsave %0" : "=m"(state->image));
}

void fpu_restore(const fpu_state_t *state) {
    if (method == FPU_FXSAVE) asm volatile ("fxrstor %0" :: "m"(state->image));
    else if (method == FPU_FNSAVE) asm volatile ("frstor %0" :: "m"(state->image));
}
