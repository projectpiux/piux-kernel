#include <stdint.h>
#include "job.h"
#include "process.h"

typedef struct {
    uint8_t used;
    uint8_t exited;
    uint8_t reserved[2];
    uint32_t token;
    uint32_t flags;
    int owner_pid;
    int root_pid;
    int exit_status;
    /* Non-zero while at least one writer is blocked on a full buffer. */
    int writers_waiting;
    uint32_t head;
    uint32_t count;
    char buffer[JOB_BUFFER_SIZE];
} job_t;

static job_t jobs[JOB_MAX];
static uint32_t next_token = 1;

static job_t *job_by_token(uint32_t token) {
    if (!token) return 0;
    for (int index = 0; index < JOB_MAX; index++) {
        if (jobs[index].used && jobs[index].token == token) return &jobs[index];
    }
    return 0;
}

static void job_free(job_t *job) {
    if (job->writers_waiting) process_wake_job(job->token);
    job->used = 0;
    job->writers_waiting = 0;
    job->count = 0;
    job->head = 0;
}

void job_set_root(uint32_t token, int root_pid) {
    job_t *job = job_by_token(token);
    if (job) job->root_pid = root_pid;
}

/* Drops a job that could not be started. */
void job_cancel(uint32_t token) {
    job_t *job = job_by_token(token);
    if (job) job_free(job);
}

/* Called on process exit: the owner is gone, so its jobs are discarded. */
void job_release_owned_by(int owner_pid) {
    for (int index = 0; index < JOB_MAX; index++) {
        if (jobs[index].used && jobs[index].owner_pid == owner_pid) job_free(&jobs[index]);
    }
}

uint32_t job_start(int owner_pid, uint32_t flags) {
    job_t *job = 0;
    for (int index = 0; index < JOB_MAX && !job; index++)
        if (!jobs[index].used) job = &jobs[index];
    /* Reclaim a finished job nobody collected and that holds no output. */
    for (int index = 0; index < JOB_MAX && !job; index++)
        if (jobs[index].exited && jobs[index].count == 0) job = &jobs[index];
    if (!job) return 0;
    job->used = 1;
    job->exited = 0;
    job->token = next_token++;
    if (!next_token) next_token = 1;
    job->flags = flags;
    job->owner_pid = owner_pid;
    job->root_pid = 0;
    job->exit_status = -1;
    job->writers_waiting = 0;
    job->head = 0;
    job->count = 0;
    return job->token;
}

/*
 * Copies the caller's output into the job, blocking while the buffer is full.
 * If the job has been released (owner gone or collected) the output is
 * discarded, so a late writer never reaches the console.
 */
int job_write_from_process(const char *data, uint32_t size) {
    uint32_t token = process_job_token();
    uint32_t done = 0;
    while (done < size) {
        job_t *job = job_by_token(token);
        uint32_t space;
        if (!job) return (int)size;
        space = JOB_BUFFER_SIZE - job->count;
        if (space == 0) {
            job->writers_waiting = 1;
            process_block_current();
            continue;
        }
        while (done < size && space > 0) {
            uint32_t slot = (job->head + job->count) % JOB_BUFFER_SIZE;
            job->buffer[slot] = data[done++];
            job->count++;
            space--;
        }
    }
    return (int)size;
}

/* Adds a message of the kernel to the output of a job. It never blocks: what
   does not fit in the buffer is lost here (the kernel log has it too). */
void job_append(uint32_t token, const char *text) {
    job_t *job = job_by_token(token);
    if (!job) return;
    while (*text && job->count < JOB_BUFFER_SIZE) {
        job->buffer[(job->head + job->count) % JOB_BUFFER_SIZE] = *text++;
        job->count++;
    }
}

/*
 * Non-blocking collection for the owner. Copies up to capacity bytes, wakes the
 * blocked writers if room was freed, and reports whether the root process has
 * finished. A finished job whose output is fully drained is released here.
 * Returns the number of bytes copied, or -1 for an unknown or foreign token.
 */
int job_poll(uint32_t token, int owner_pid, char *buffer, uint32_t capacity,
             int *exited, int *exit_status, uint32_t *flags) {
    job_t *job = job_by_token(token);
    uint32_t copied = 0;
    if (!job || job->owner_pid != owner_pid) return -1;
    if (!job->exited && job->root_pid > 0) {
        int status = -1;
        int result = process_wait(job->root_pid, 0, &status);
        if (result == job->root_pid || result < 0) {
            job->exited = 1;
            job->exit_status = result == job->root_pid ? status : -1;
        }
    }
    while (copied < capacity && copied < JOB_BUFFER_SIZE && job->count > 0) {
        buffer[copied++] = job->buffer[job->head];
        job->head = (job->head + 1) % JOB_BUFFER_SIZE;
        job->count--;
    }
    if (job->writers_waiting && job->count < JOB_BUFFER_SIZE) {
        job->writers_waiting = 0;
        process_wake_job(job->token);
    }
    *exited = job->exited;
    *exit_status = job->exit_status;
    *flags = job->flags;
    if (job->exited && job->count == 0) job_free(job);
    return (int)copied;
}
