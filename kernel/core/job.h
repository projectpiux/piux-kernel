#ifndef PIUX_JOB_H
#define PIUX_JOB_H

#include <stdint.h>
#include "syscall.h"

/*
 * Background jobs: a program started by the kernel shell on behalf of a
 * desktop application. Its stdout and stderr go into a kernel ring buffer
 * instead of the console, and the owner collects them with SYS_JOB_POLL
 * without blocking. A writer that finds the buffer full is blocked until the
 * owner drains it, so no output is lost.
 *
 * A job is named by a token (never reused), not by a slot index, so a stale
 * token from a finished job cannot reach a newer one.
 */

#define JOB_MAX 8
#define JOB_BUFFER_SIZE 4096

#define JOB_FLAG_REPORT_STATUS SYSCALL_JOB_FLAG_REPORT_STATUS

uint32_t job_start(int owner_pid, uint32_t flags);
void job_set_root(uint32_t token, int root_pid);
void job_cancel(uint32_t token);
void job_release_owned_by(int owner_pid);
void job_append(uint32_t token, const char *text);
int job_write_from_process(const char *data, uint32_t size);
int job_poll(uint32_t token, int owner_pid, char *buffer, uint32_t capacity,
             int *exited, int *exit_status, uint32_t *flags);

#endif
