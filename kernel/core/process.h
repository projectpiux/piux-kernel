#ifndef PROCESS_H
#define PROCESS_H

#include <stdint.h>
#include "memory.h"
#include "syscall.h"
#include "fpu.h"
#include "panic.h"
#include "files.h"

/*
 * Processes are allocated from the kernel heap when they are created, so their
 * number is bounded by memory and not by a table. process_limit() is the bound:
 * one process for every PROCESS_FRAMES_EACH frames of RAM. The smallest program
 * takes about 30 frames (page directory and tables, 64 KiB stack, image, kernel
 * stack), so a small program that starts copies of itself without end is stopped
 * before it has taken all the memory. Never below PROCESS_LIMIT_MIN.
 */
#define PROCESS_FRAMES_EACH 64
#define PROCESS_LIMIT_MIN 32
#define PROCESS_NAME_SIZE 32
/* Longest program path, final NUL included (the VFS keeps no more). */
#define PROCESS_PATH_SIZE 256
#define PROCESS_USER_STACK_SIZE USER_STACK_SIZE
#define PROCESS_KERNEL_STACK_SIZE 8192
/* Arguments and environment take exactly the memory they need. One page is the
   most a process may keep of each: it is also the longest string the system
   calls accept. */
#define PROCESS_ARGS_MAX PAGE_SIZE
#define PROCESS_ENV_MAX PAGE_SIZE
/* Buffer size that SYS_GETARGS assumes when the caller does not give one. */
#define PROCESS_ARGS_LEGACY_SIZE 128
#define PROCESS_IPC_MAILBOX_SIZE 4

typedef enum {
    PROCESS_UNUSED,
    PROCESS_READY,
    PROCESS_RUNNING,
    PROCESS_BLOCKED,
    PROCESS_ZOMBIE,
    /* Waiting for its wake_us and for nothing else: unlike BLOCKED, only the
       timer ends this state, so messages and children do not cut a sleep short. */
    PROCESS_SLEEPING
} process_state_t;

typedef struct {
    uint32_t eip;
    uint32_t esp;
    uint32_t ebp;
    uint32_t ebx;
    uint32_t esi;
    uint32_t edi;
    uint32_t eflags;
} process_context_t;

typedef struct process_struct {
    /* pid to name keep their place: a vfs.mod built before process_info() reads
       them directly. */
    int pid;
    int parent_pid;
    uint32_t uid;
    process_state_t state;
    int exit_status;
    char name[PROCESS_NAME_SIZE];
    /* Circular list of every process, the kernel's own included. Changed only
       with interrupts off, because the timer walks it. */
    struct process_struct *next;
    struct process_struct *previous;
    char *args;
    /* Environment block: "NAME=VALUE" strings, each NUL-terminated, followed
       by an empty string. Copied from the parent at spawn time. */
    char *env;
    /* Background job whose stdout/stderr this process writes to (0 = console). */
    uint32_t job_token;
    memory_address_space_t address_space;
    uint32_t entry_point;
    process_context_t kernel_context;
    uint8_t has_kernel_context;
    uint8_t kernel_stack_used;
    uint8_t *kernel_stack;          /* PROCESS_KERNEL_STACK_SIZE bytes */
    piux_ipc_msg_t mailbox[PROCESS_IPC_MAILBOX_SIZE];
    uint8_t mailbox_head;
    uint8_t mailbox_count;
    /* A child exited and the process has not looked for it yet: makes a blocking
       SYS_IPC receive return PROCESS_IPC_CHILD_EXITED instead of sleeping on. */
    uint8_t child_exited;
    /* Heap moved by SYS_BRK: heap_start is the page-aligned end of the program,
       heap_end the current break, heap_limit the highest break allowed. */
    uint32_t heap_start;
    uint32_t heap_end;
    uint32_t heap_limit;
    uint64_t wake_us;               /* end of the sleep, valid while SLEEPING */
    uint32_t cpu_ticks;             /* timer ticks that went by while it ran */
    uint32_t slice_ticks;           /* those of the current time slice */
    int interrupted;                /* it lost the CPU before the slice was over */
    uint64_t turn;                  /* when it was last chosen: the oldest goes next */
    int woken;                      /* its sleep has ended and it has not run since */
    uint32_t switches;              /* times the scheduler gave it the CPU */
    file_table_t files;             /* its file descriptors */
    /* x87/SSE registers while the process is not running. */
    fpu_state_t fpu_state;
} process_t;

/* Result of a blocking receive interrupted by the exit of a child. */
#define PROCESS_IPC_CHILD_EXITED (-4)

#define PROCESS_USER_STACK_TOP USER_SPACE_TOP
#define PROCESS_USER_STACK_BOTTOM (PROCESS_USER_STACK_TOP - PROCESS_USER_STACK_SIZE)
/* Addresses never mapped between the heap and the stack: as large as the stack,
   so a function with big local arrays faults instead of writing into the heap. */
#define PROCESS_HEAP_GUARD_SIZE PROCESS_USER_STACK_SIZE

/* What the rest of the kernel and the modules see of a process. It is a copy,
   so the layout of process_t can change without breaking a loaded module. */
typedef struct {
    int pid;
    int parent_pid;
    uint32_t uid;
    process_state_t state;
    uint32_t entry_point;
    uint32_t heap_start;
    uint32_t heap_end;
    uint32_t cpu_ticks;
    uint32_t switches;
    char name[PROCESS_NAME_SIZE];
    const char *args;               /* valid until the process is collected */
} process_info_t;

/* Fills info for a live process (pid 0 is the kernel itself), or returns -1. */
int process_info(int pid, process_info_t *info);
/* File descriptors in use, the console included; 0 for an unknown process. */
int process_open_files(int pid);

/* Descriptors of the calling process. */
file_table_t *process_files(void);

/* Timer ticks during which no process had anything to do. */
uint32_t process_idle_ticks(void);

/* Called by the timer interrupt: accounts the ticks gone by and ends the sleeps
   that have expired. */
void process_timer_tick(uint32_t tick, uint64_t now_us);

/* The end of the first sleep to finish; returns 0 if nobody is sleeping. */
int process_next_wake(uint64_t *when_us);

/* Gives up the CPU if the timer asked for it: the time slice is over or a sleep
   has ended. Called where the process holds nothing of the kernel: when ring 3
   is interrupted, at the end of a system call and between the parts of a long
   one. */
void process_preempt_point(void);

/* Moves the break of the calling process and returns the resulting one, which is
   the old one when the request is invalid or memory is short. */
uint32_t process_brk(uint32_t address);

/* Blocks the calling process for at least the given time. Returns 0, or the
   milliseconds left when the sleep ended early. */
uint32_t process_sleep(uint32_t milliseconds);

void process_enable_scheduler(void);
int scheduler_is_enabled(void);
void process_disable_scheduler(void);
void process_schedule(void);
void process_set_recovery_hook(void (*hook)(void));
void process_init(void);
int process_spawn_user(const char *path, const char *args);
int process_spawn_and_wait(const char *path, const char *args);
int process_wait(int pid, int block, int *status);
int process_getpid(void);
int process_getuid(void);
void process_exit(int status) __attribute__((noreturn));
void process_yield(void);
int process_pid1_alive(void);
const process_t *process_current(void);
const process_t *process_at(int index);
int process_ipc_send(int target_pid, const piux_ipc_msg_t *message);
int process_ipc_recv(piux_ipc_msg_t *message);
int process_ipc_try_recv(piux_ipc_msg_t *message);
void process_get_args(char *destination, uint32_t capacity);
uint32_t process_args_length(void);
/* Processes that may exist at the same time on this machine. */
int process_limit(void);

/* Environment of the calling process (the kernel shell uses the process that
   is running it, or the idle context when no process is current). */
int process_env_get(const char *name, char *buffer, uint32_t capacity);
int process_env_set(const char *name, const char *value);
const char *process_env_entry(int index);
int process_env_valid_name(const char *name);

int process_exec(const char *path);

/* Background jobs and blocking helpers used by the job buffer. */
uint32_t process_job_token(void);
void process_attach_job(int pid, uint32_t token);
void process_block_current(void);
void process_wake_job(uint32_t token);
/* Called by the exception stubs for a fault raised in ring 3: reports it and ends
   the process with status 128 + vector. */
void process_handle_user_exception(const panic_frame_t *frame) __attribute__((noreturn));

#endif
