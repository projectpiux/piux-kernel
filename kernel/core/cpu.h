#ifndef CPU_H
#define CPU_H

#include <stdint.h>

/* Feature bits of CPUID function 1 (EDX). */
#define CPU_FEATURE_FPU  0x00000001u
#define CPU_FEATURE_TSC  0x00000010u
#define CPU_FEATURE_FXSR 0x01000000u
#define CPU_FEATURE_SSE  0x02000000u

/* This EFLAGS bit can be changed only if the CPU has the CPUID instruction. */
#define CPU_EFLAGS_ID 0x00200000u

static inline int cpu_has_cpuid(void) {
    uint32_t before, after;
    asm volatile ("pushfl\n\t"
                  "popl %0\n\t"
                  "movl %0, %1\n\t"
                  "xorl %2, %1\n\t"
                  "pushl %1\n\t"
                  "popfl\n\t"
                  "pushfl\n\t"
                  "popl %1\n\t"
                  "pushl %0\n\t"
                  "popfl"
                  : "=&r"(before), "=&r"(after) : "i"(CPU_EFLAGS_ID) : "cc");
    return ((before ^ after) & CPU_EFLAGS_ID) != 0;
}

/* 0 for a CPU older than CPUID. */
static inline uint32_t cpu_features(void) {
    uint32_t eax, ebx, ecx, edx;
    if (!cpu_has_cpuid()) return 0;
    asm volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0), "c"(0));
    if (eax < 1) return 0;
    asm volatile ("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    return edx;
}

#endif
