#ifndef CONTEXT_H
#define CONTEXT_H

#include <stdint.h>
#include "process.h"

/*
 * Kernel context switch primitives (context.asm, switch.asm).
 *
 * process_context_save() works like setjmp(): it returns 0 when it saves and 1
 * when process_context_restore() resumes the context later. returns_twice tells
 * the compiler, which otherwise may reuse stack slots that are still needed on
 * the second return.
 */
int process_context_save(process_context_t *context) __attribute__((returns_twice));
void process_context_restore(process_context_t *context) __attribute__((noreturn));
void process_enter_user_mode(void *entry) __attribute__((noreturn));

#endif
