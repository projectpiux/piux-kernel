#include <stdint.h>
#include "process.h"
#include "auth.h"
#include "elf.h"
#include "memory.h"
#include "gdt.h"
#include "vga_log.h"
#include "job.h"
#include "context.h"
#include "timer.h"
#include "panic.h"

extern void vga_clear(void);

typedef enum {
    PROCESS_RESUME_NONE = 0,
    PROCESS_RESUME_FIRST_USER = 1,
    PROCESS_RESUME_CONTEXT = 2,
    PROCESS_RESUME_TRAP = 3
} process_resume_kind_t;

#define TRAP_FRAME_SIZE 76

typedef struct {
    uint32_t gs;
    uint32_t fs;
    uint32_t es;
    uint32_t ds;
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t esp_dummy;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
    uint32_t int_number;
    uint32_t error_code;
    uint32_t eip;
    uint32_t cs;
    uint32_t eflags;
    uint32_t esp;
    uint32_t ss;
} trap_frame_t;

/* The kernel's own thread of execution (pid 0): the one that booted, waits for
   init and runs when nobody else can. It is the only process that always
   exists, so it anchors the list. */
static process_t idle_storage;
static uint8_t idle_stack[PROCESS_KERNEL_STACK_SIZE] __attribute__((aligned(16)));
static process_t *current_process;
static process_t *idle_process;
static int process_count;
static int process_maximum = PROCESS_LIMIT_MIN;
static int next_pid = 1;
static int scheduler_enabled;
static int recovery_requested;
static void (*recovery_hook)(void);
static int schedule_depth;
/* Earliest deadline among the sleeping processes, so that an ordinary tick
   costs one comparison. Meaningless while sleeping_count is 0. */
static uint64_t next_wake_us;
static int sleeping_count;
/* Last tick charged to a process, and the request of the timer to reschedule. */
static uint32_t accounted_tick;
static int reschedule_wanted;
/* Number of times that a process was given the CPU, to order the turns. */
static uint64_t turn_counter;
static uint64_t last_ordinary_turn;     /* the last one not given for a wake-up */

/* Ticks that a process may run while others are ready. */
#define PROCESS_SLICE_TICKS 2

static uint32_t interrupts_save_and_disable(void) {
    uint32_t flags;
    asm volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    return flags;
}

static void interrupts_restore(uint32_t flags) {
    asm volatile ("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
}

static uint32_t page_align_up(uint32_t address) {
    return (address + PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1);
}

static void copy_name(char *destination, const char *source) {
    int index = 0;
    while (source[index] && index < PROCESS_NAME_SIZE - 1) {
        destination[index] = source[index];
        index++;
    }
    destination[index] = '\0';
}

static void copy_args(char *destination, uint32_t capacity, const char *source) {
    uint32_t index = 0;
    if (!capacity) return;
    if (source) {
        while (source[index] && index + 1 < capacity) {
            destination[index] = source[index];
            index++;
        }
    }
    destination[index] = '\0';
}

/* ---- environment blocks ------------------------------------------------ */

static process_t *env_owner(void) {
    return current_process ? current_process : idle_process;
}

static uint32_t env_text_length(const char *text) {
    uint32_t length = 0;
    while (text[length]) length++;
    return length;
}

static int entry_matches(const char *entry, const char *name, uint32_t name_length) {
    uint32_t index = 0;
    while (index < name_length && entry[index] == name[index]) index++;
    return index == name_length && entry[index] == '=';
}

/* Returns the "NAME=VALUE" entry for name, or 0. */
static char *env_find(char *block, const char *name) {
    uint32_t name_length = env_text_length(name);
    char *entry = block;
    while (*entry) {
        if (entry_matches(entry, name, name_length)) return entry;
        entry += env_text_length(entry) + 1;
    }
    return 0;
}

static void env_remove(char *entry) {
    char *next = entry + env_text_length(entry) + 1;
    char *last = next;
    while (*last) last += env_text_length(last) + 1;
    /* move everything after the entry, including the final empty string */
    for (char *source = next, *target = entry; source <= last; source++, target++) *target = *source;
}

/* Bytes of a block, the final empty string included. */
static uint32_t env_size(const char *block) {
    const char *end = block;
    while (*end) end += env_text_length(end) + 1;
    return (uint32_t)(end - block) + 1;
}

static void copy_bytes(char *destination, const char *source, uint32_t size) {
    for (uint32_t index = 0; index < size; index++) destination[index] = source[index];
}

/* Builds a new block with the variable set and swaps it in, so a failure leaves
   the environment as it was. */
static int env_replace(process_t *process, const char *name, const char *value) {
    uint32_t name_length = env_text_length(name);
    uint32_t entry_size = name_length + 1 + env_text_length(value) + 1;
    uint32_t size = env_size(process->env) + entry_size;
    char *old_entry = env_find(process->env, name);
    char *block;
    char *cursor;
    if (old_entry) size -= env_text_length(old_entry) + 1;
    if (size > PROCESS_ENV_MAX) return -1;
    block = kmalloc(size);
    if (!block) return -1;
    cursor = block;
    for (char *entry = process->env; *entry;) {
        uint32_t length = env_text_length(entry) + 1;
        if (entry != old_entry) {
            copy_bytes(cursor, entry, length);
            cursor += length;
        }
        entry += length;
    }
    copy_bytes(cursor, name, name_length);
    cursor[name_length] = '=';
    copy_bytes(cursor + name_length + 1, value, entry_size - name_length - 1);
    cursor[entry_size] = '\0';
    kfree(process->env);
    process->env = block;
    return 0;
}

int process_env_valid_name(const char *name) {
    if (!name || !(name[0] == '_' || (name[0] >= 'A' && name[0] <= 'Z') ||
                   (name[0] >= 'a' && name[0] <= 'z'))) return 0;
    for (uint32_t index = 1; name[index]; index++) {
        char c = name[index];
        if (!(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9'))) return 0;
    }
    return 1;
}

int process_env_get(const char *name, char *buffer, uint32_t capacity) {
    char *entry;
    uint32_t value_length;
    if (!process_env_valid_name(name) || !buffer || !capacity) return -1;
    entry = env_find(env_owner()->env, name);
    if (!entry) return -1;
    entry += env_text_length(name) + 1;
    value_length = env_text_length(entry);
    if (value_length + 1 > capacity) value_length = capacity - 1;
    for (uint32_t index = 0; index < value_length; index++) buffer[index] = entry[index];
    buffer[value_length] = '\0';
    return (int)value_length;
}

int process_env_set(const char *name, const char *value) {
    char *entry;
    if (!process_env_valid_name(name)) return -1;
    if (value) return env_replace(env_owner(), name, value);
    entry = env_find(env_owner()->env, name);
    if (entry) env_remove(entry);
    return 0;
}

const char *process_env_entry(int index) {
    char *entry = env_owner()->env;
    while (*entry && index > 0) {
        entry += env_text_length(entry) + 1;
        index--;
    }
    return (*entry && index == 0) ? entry : 0;
}

/* ---- process list ------------------------------------------------------- */

#define STACK_CANARY 0x4B435453u            /* "STCK" */
#define STACK_CANARY_WORDS 4

/* Visits every process except the kernel's own. The body may not free it. */
#define for_each_process(process) \
    for (process_t *process = idle_process->next; process != idle_process; process = process->next)

static process_t *process_by_pid(int pid) {
    if (pid <= 0) return 0;
    for_each_process(candidate) {
        if (candidate->pid == pid) return candidate;
    }
    return 0;
}

/* The stack grows down: its lowest words change first if it overflows. */
static void stack_arm(process_t *process) {
    uint32_t *words = (uint32_t *)(uintptr_t)process->kernel_stack;
    for (int index = 0; index < STACK_CANARY_WORDS; index++) words[index] = STACK_CANARY;
}

static void stack_check(const process_t *process) {
    const uint32_t *words = (const uint32_t *)(uintptr_t)process->kernel_stack;
    for (int index = 0; index < STACK_CANARY_WORDS; index++)
        if (words[index] != STACK_CANARY) kernel_panic_msg("process: kernel stack overflow");
}

static uint32_t stack_top(const process_t *process) {
    return (uint32_t)(uintptr_t)(process->kernel_stack + PROCESS_KERNEL_STACK_SIZE);
}

/* Frees a process that is not in the list and whose kernel stack is not in use. */
static void process_free(process_t *process) {
    files_close_all(&process->files);
    memory_address_space_destroy(&process->address_space);
    kfree(process->kernel_stack);
    kfree(process->args);
    kfree(process->env);
    kfree(process);
}

/* A process with a copy of the arguments and of the parent's environment, an
   empty address space and a kernel stack; 0 if memory is short. */
static process_t *process_allocate(const char *args, const char *env) {
    uint32_t args_size = env_text_length(args) + 1;
    uint32_t env_bytes = env_size(env);
    process_t *process = kmalloc(sizeof(*process));
    if (!process) return 0;
    for (uint32_t index = 0; index < sizeof(*process); index++) ((uint8_t *)process)[index] = 0;
    process->kernel_stack = kmalloc(PROCESS_KERNEL_STACK_SIZE);
    process->args = kmalloc(args_size);
    process->env = kmalloc(env_bytes);
    if (!process->kernel_stack || !process->args || !process->env ||
        memory_address_space_create(&process->address_space) < 0) {
        process_free(process);
        return 0;
    }
    stack_arm(process);
    files_init(&process->files);
    copy_bytes(process->args, args, args_size);
    copy_bytes(process->env, env, env_bytes);
    return process;
}

/* Makes a complete process visible to the scheduler. */
static void list_insert(process_t *process) {
    uint32_t flags = interrupts_save_and_disable();
    process->turn = turn_counter;       /* after those already waiting */
    process->next = idle_process;
    process->previous = idle_process->previous;
    process->previous->next = process;
    idle_process->previous = process;
    process_count++;
    interrupts_restore(flags);
}

/* Removes a zombie and frees what it still holds. */
static void process_collect(process_t *process) {
    uint32_t flags = interrupts_save_and_disable();
    process->previous->next = process->next;
    process->next->previous = process->previous;
    process_count--;
    interrupts_restore(flags);
    process_free(process);
}

/* Pids grow up to the last one, then start again after init and skip the ones
   still in use. */
#define PROCESS_PID_LAST 0x7fffffff
static int next_free_pid(void) {
    int pid;
    do {
        pid = next_pid;
        next_pid = pid == PROCESS_PID_LAST ? 2 : pid + 1;
    } while (process_by_pid(pid));
    return pid;
}

int process_limit(void) {
    return process_maximum;
}

uint32_t process_job_token(void) {
    return current_process ? current_process->job_token : 0;
}

void process_attach_job(int pid, uint32_t token) {
    process_t *process = process_by_pid(pid);
    if (process) process->job_token = token;
}

/* Blocks the current process until process_wake_job; used by a writer whose job
   buffer is full. The scheduler runs others in the meantime. Any waker may
   resume it, so the caller checks its condition again. */
void process_block_current(void) {
    uint32_t flags = interrupts_save_and_disable();
    if (!scheduler_enabled || !current_process) {
        interrupts_restore(flags);
        return;
    }
    current_process->state = PROCESS_BLOCKED;
    process_schedule();
    interrupts_restore(flags);
}

/* Wakes every blocked process that writes to the job: a job covers a whole
   process tree, so more than one writer may be waiting for room. */
void process_wake_job(uint32_t token) {
    if (!token) return;
    for_each_process(process) {
        if (process->state == PROCESS_BLOCKED && process->job_token == token)
            process->state = PROCESS_READY;
    }
}

void process_init(void) {
    memory_pmm_stats_t memory;
    idle_process = &idle_storage;
    idle_process->next = idle_process;
    idle_process->previous = idle_process;
    idle_process->pid = 0;
    idle_process->state = PROCESS_RUNNING;
    idle_process->kernel_stack = idle_stack;
    stack_arm(idle_process);
    idle_process->args = kmalloc(1);
    idle_process->env = kmalloc(1);
    if (!idle_process->args || !idle_process->env) kernel_panic_msg("process: no memory for the kernel process");
    idle_process->args[0] = '\0';
    idle_process->env[0] = '\0';
    current_process = idle_process;
    process_env_set("PATH", "/usr/bin");
    copy_name(idle_process->name, "kernel");
    files_init(&idle_process->files);
    next_pid = 1;
    process_count = 0;
    scheduler_enabled = 0;
    recovery_requested = 0;
    memory_pmm_stats(&memory);
    if (memory.managed_frames / PROCESS_FRAMES_EACH > PROCESS_LIMIT_MIN)
        process_maximum = (int)(memory.managed_frames / PROCESS_FRAMES_EACH);
    vga_log_info("process: up to %d processes", process_maximum);
    gdt_set_esp0(stack_top(idle_process));
}

void process_enable_scheduler(void) {
    scheduler_enabled = 1;
}

int scheduler_is_enabled(void) {
    return scheduler_enabled;
}

void process_disable_scheduler(void) {
    scheduler_enabled = 0;
    /* A panic during boot comes here before there are processes and paging. */
    if (!idle_process) return;
    current_process = idle_process;
    idle_process->state = PROCESS_RUNNING;
    memory_address_space_activate(0);
    gdt_set_esp0(stack_top(idle_process));
}

void process_set_recovery_hook(void (*hook)(void)) {
    recovery_hook = hook;
}

int process_pid1_alive(void) {
    process_t *init = process_by_pid(1);
    return init && (init->state == PROCESS_RUNNING || init->state == PROCESS_READY ||
                    init->state == PROCESS_BLOCKED || init->state == PROCESS_SLEEPING);
}

/* The children of a process that ends: zombies are collected, the others pass
   to init, which collects them when they end. */
static void reap_children_of(process_t *parent) {
    process_t *child = idle_process->next;
    while (child != idle_process) {
        process_t *next = child->next;
        if (child->parent_pid == parent->pid && child != parent) {
            if (child->state == PROCESS_ZOMBIE) process_collect(child);
            else child->parent_pid = 1;
        }
        child = next;
    }
}

/*
 * Builds the process completely before the scheduler can see it. The program
 * is mapped into the new address space through the physical frames, so the
 * caller's own address space stays active and `path` and `args` stay readable.
 */
static int spawn_common(const char *path, const char *args, int parent_pid) {
    process_t *process;
    uint32_t entry_point;
    uint32_t image_end;
    if (!path || env_text_length(path) >= PROCESS_PATH_SIZE) return -1;
    if (!args) args = "";
    if (env_text_length(args) >= PROCESS_ARGS_MAX) return -1;
    if (process_count >= process_maximum) {
        vga_log_warn("process: limit of %d processes reached", process_maximum);
        return -1;
    }
    process = process_allocate(args, env_owner()->env);
    if (!process) return -1;
    if (memory_user_map_into(&process->address_space, PROCESS_USER_STACK_BOTTOM,
                             PROCESS_USER_STACK_SIZE, 1) < 0 ||
        elf_load_into(&process->address_space, path, &entry_point, &image_end) < 0) {
        process_free(process);
        return -1;
    }
    process->pid = next_free_pid();
    process->parent_pid = parent_pid;
    process->uid = (uint32_t)auth_current_uid();
    process->exit_status = -1;
    copy_name(process->name, path);
    /* A child writes into its parent's job, so a job covers the whole tree. */
    process->job_token = env_owner()->job_token;
    process->entry_point = entry_point;
    process->heap_start = page_align_up(image_end);
    process->heap_end = process->heap_start;
    process->heap_limit = PROCESS_USER_STACK_BOTTOM - PROCESS_HEAP_GUARD_SIZE;
    /* A program that reaches the guard has no heap: only its own start is valid. */
    if (process->heap_limit < process->heap_start) process->heap_limit = process->heap_start;
    fpu_state_init(&process->fpu_state);
    process->state = PROCESS_READY;
    list_insert(process);
    vga_log_ok("Started %s", process->name);
    return process->pid;
}

int process_spawn_user(const char *path, const char *args) {
    return spawn_common(path, args, process_getpid());
}

int process_spawn_and_wait(const char *path, const char *args) {
    if (!scheduler_enabled) return -1;
    int pid = spawn_common(path, args, process_getpid());
    if (pid < 0) return -1;
    return process_wait(pid, 1, 0);
}

int process_wait(int pid, int block, int *status) {
    for (;;) {
        uint32_t flags = interrupts_save_and_disable();
        int found = 0;
        for_each_process(child) {
            if (child->parent_pid != process_getpid()) continue;
            if (pid > 0 && child->pid != pid) continue;
            found = 1;
            if (child->state == PROCESS_ZOMBIE) {
                int exit_status = child->exit_status;
                int child_pid = child->pid;
                process_collect(child);
                if (status) *status = exit_status;
                interrupts_restore(flags);
                return child_pid;
            }
        }
        /* Every exited child has been collected. */
        if (pid <= 0 && current_process) current_process->child_exited = 0;
        if (!block || !found || !scheduler_enabled) {
            if (status) *status = -1;
            interrupts_restore(flags);
            return found ? 0 : -1;
        }
        current_process->state = PROCESS_BLOCKED;
        process_schedule();
        interrupts_restore(flags);
    }
}

int process_getpid(void) {
    return current_process ? current_process->pid : 0;
}

int process_getuid(void) {
    if (!current_process) return (int)auth_current_uid();
    return (int)current_process->uid;
}

void process_get_args(char *destination, uint32_t capacity) {
    if (!destination || !capacity) return;
    copy_args(destination, capacity, current_process ? current_process->args : 0);
}

uint32_t process_args_length(void) {
    return current_process ? env_text_length(current_process->args) : 0;
}

static void notify_parent(process_t *process) {
    process_t *parent = process->parent_pid ? process_by_pid(process->parent_pid) : idle_process;
    if (!parent) return;
    parent->child_exited = 1;
    if (parent->state == PROCESS_BLOCKED) parent->state = PROCESS_READY;
}

static void __attribute__((noreturn)) exit_current_process(int status) {
    process_t *process = current_process;
    if (!process) for (;;) asm volatile ("cli; hlt");
    if (process == idle_process) {
        vga_log_fail("user process faulted while kernel main active (status %d)", status);
        if (recovery_hook) {
            recovery_hook();
        }
        for (;;) asm volatile ("cli; hlt");
    }
    process->exit_status = status;
    process->state = PROCESS_ZOMBIE;
    /* Memory and files of the program go back now, not when the parent collects
       the exit status. The kernel stack and the structure stay until then. */
    memory_address_space_activate(0);
    memory_address_space_destroy(&process->address_space);
    files_close_all(&process->files);
    reap_children_of(process);
    job_release_owned_by(process->pid);
    syscall_release_owned_by(process->pid);
    notify_parent(process);
    vga_log_info("Process %s (pid %d) exited with status %d", process->name, process->pid, status);
    if (process->pid == 1) recovery_requested = 1;
    process_schedule();
    for (;;) asm volatile ("cli; hlt");
}

void process_exit(int status) {
    exit_current_process(status);
}

void process_yield(void) {
    uint32_t flags = interrupts_save_and_disable();
    if (!scheduler_enabled) {
        if (current_process && current_process->state == PROCESS_BLOCKED) {
            current_process->state = PROCESS_RUNNING;
        }
        interrupts_restore(flags);
        return;
    }
    if (current_process && current_process->state == PROCESS_RUNNING) {
        current_process->state = PROCESS_READY;
    }
    process_schedule();
    interrupts_restore(flags);
}

void process_preempt_point(void) {
    if (!reschedule_wanted || !scheduler_enabled || !current_process) return;
    if (current_process == idle_process || current_process->state != PROCESS_RUNNING) return;
    current_process->interrupted = current_process->slice_ticks < PROCESS_SLICE_TICKS;
    process_schedule();
}

/* ---- heap --------------------------------------------------------------- */

/*
 * Whole pages are mapped when the break first enters them and given back when
 * it leaves them. Mapping is immediate (there is no demand paging), so a break
 * that has been granted can always be used.
 */
uint32_t process_brk(uint32_t address) {
    process_t *process = current_process;
    uint32_t mapped_end;
    uint32_t wanted_end;
    uint32_t flags;
    if (!process || process == idle_process) return 0;
    if (address < process->heap_start || address > process->heap_limit) return process->heap_end;
    flags = interrupts_save_and_disable();
    mapped_end = page_align_up(process->heap_end);
    wanted_end = page_align_up(address);
    if (wanted_end > mapped_end) {
        uint32_t size = wanted_end - mapped_end;
        if (!memory_heap_frames_available(size / PAGE_SIZE) ||
            memory_user_map_into(&process->address_space, mapped_end, size, 1) < 0) {
            /* A partial mapping goes away: the old break is still in force. */
            memory_user_unmap_into(&process->address_space, mapped_end, size);
            interrupts_restore(flags);
            return process->heap_end;
        }
    } else if (wanted_end < mapped_end) {
        memory_user_unmap_into(&process->address_space, wanted_end, mapped_end - wanted_end);
    }
    process->heap_end = address;
    interrupts_restore(flags);
    return address;
}

/* ---- sleeping ----------------------------------------------------------- */

/*
 * The deadline lives in the process itself and there is no separate queue, so
 * a process that goes away leaves no pointer behind.
 */
uint32_t process_sleep(uint32_t milliseconds) {
    uint32_t flags;
    uint64_t deadline;
    uint64_t now;
    if (milliseconds == 0) {
        process_yield();
        return 0;
    }
    flags = interrupts_save_and_disable();
    /* The kernel main thread is what runs when nobody else can. */
    if (!scheduler_enabled || current_process == idle_process) {
        interrupts_restore(flags);
        return milliseconds;
    }
    /* The sleep may be longer than requested, never shorter. */
    deadline = timer_now_us() + (uint64_t)milliseconds * 1000u + timer_resolution_us();
    if (!sleeping_count || deadline < next_wake_us) next_wake_us = deadline;
    sleeping_count++;
    current_process->wake_us = deadline;
    current_process->state = PROCESS_SLEEPING;
    timer_request(deadline);
    process_schedule();
    now = timer_now_us();
    interrupts_restore(flags);
    return now >= deadline ? 0 : (uint32_t)((deadline - now) >> 10) + 1;
}

int process_next_wake(uint64_t *when_us) {
    *when_us = next_wake_us;
    return sleeping_count > 0;
}

/* Runs in the timer interrupt, which only ever finds interrupts enabled: the
   process list is consistent here because every change to it masks them. */
void process_timer_tick(uint32_t tick, uint64_t now_us) {
    uint32_t elapsed = tick - accounted_tick;
    int remaining = 0;
    accounted_tick = tick;
    if (current_process) {
        current_process->cpu_ticks += elapsed;
        current_process->slice_ticks += elapsed;
        if (current_process->slice_ticks >= PROCESS_SLICE_TICKS) reschedule_wanted = 1;
    }
    if (!sleeping_count || now_us < next_wake_us) return;
    for_each_process(process) {
        if (process->state != PROCESS_SLEEPING) continue;
        if (now_us >= process->wake_us) {
            process->state = PROCESS_READY;
            process->woken = 1;
            reschedule_wanted = 1;
            continue;
        }
        if (!remaining || process->wake_us < next_wake_us) next_wake_us = process->wake_us;
        remaining++;
    }
    sleeping_count = remaining;
}

uint32_t process_idle_ticks(void) {
    return idle_process ? idle_process->cpu_ticks : 0;
}

/* ---- scheduling --------------------------------------------------------- */

/*
 * Round robin: the ready process that has waited longest for its turn. Position
 * in the list does not count, or a process that often sleeps would always give
 * the CPU back to the one after it and the others would starve.
 *
 * A process whose sleep has just ended goes first, so that its delay does not
 * grow with the number of busy processes. The one it interrupted comes next and
 * finishes its time slice, as if nothing had happened. No process goes first
 * twice without another kind of choice in between: the others always advance.
 */
static process_t *pick_ready(void) {
    process_t *oldest = idle_process->state == PROCESS_READY ? idle_process : 0;
    process_t *interrupted = 0;
    process_t *woken = 0;
    for_each_process(process) {
        if (process->state != PROCESS_READY) continue;
        if (!oldest || process->turn < oldest->turn) oldest = process;
        if (process->interrupted && (!interrupted || process->turn < interrupted->turn)) interrupted = process;
        if (process->woken && process->turn <= last_ordinary_turn &&
            (!woken || process->wake_us < woken->wake_us)) woken = process;
    }
    if (woken) return woken;
    if (oldest) last_ordinary_turn = turn_counter + 1;
    return interrupted ? interrupted : oldest;
}

/*
 * Leaves `previous` and runs `next`; returns when `previous` is scheduled again.
 * Interrupts are off. Kept out of line: process_context_save() returns twice,
 * and here no local variable is needed after the second return.
 */
static void __attribute__((noinline)) switch_process(process_t *previous, process_t *next) {
    stack_check(previous);
    /* Eager switch: every process keeps its own x87/SSE registers. The kernel
       main thread never touches them, so it has no state to move. */
    if (previous != idle_process) fpu_save(&previous->fpu_state);
    if (next != idle_process) fpu_restore(&next->fpu_state);
    previous->kernel_stack_used = 1;
    if (process_context_save(&previous->kernel_context)) return;
    current_process = next;
    next->state = PROCESS_RUNNING;
    next->switches++;
    gdt_set_esp0(stack_top(next));
    memory_address_space_activate(&next->address_space);
    if (next->kernel_stack_used) process_context_restore(&next->kernel_context);
    process_enter_user_mode((void *)(uintptr_t)next->entry_point);
}

/*
 * Gives the CPU to the next ready process and returns when the caller is
 * scheduled again. The caller has already set its own state: RUNNING or READY
 * keeps it in the round, BLOCKED waits for a waker, SLEEPING for the timer,
 * ZOMBIE never returns.
 */
void process_schedule(void) {
    uint32_t flags = interrupts_save_and_disable();
    process_t *previous = current_process;
    process_t *next;
    if (!scheduler_enabled) {
        interrupts_restore(flags);
        return;
    }
    reschedule_wanted = 0;
    while (!(next = pick_ready())) {
        if (previous->state == PROCESS_RUNNING) {
            previous->slice_ticks = 0;
            previous->interrupted = 0;
            interrupts_restore(flags);
            return;
        }
        if (previous != idle_process) {
            next = idle_process;
            break;
        }
        /* Nothing can run: halt until an interrupt changes that. "sti; hlt" is
           atomic, so an interrupt arriving in between still ends the halt. */
        asm volatile ("sti; hlt; cli" ::: "memory");
    }
    next->turn = ++turn_counter;
    next->woken = 0;
    if (!next->interrupted) next->slice_ticks = 0;
    next->interrupted = 0;
    if (next == previous) {
        previous->state = PROCESS_RUNNING;
        interrupts_restore(flags);
        return;
    }
    if (previous->state == PROCESS_RUNNING) previous->state = PROCESS_READY;
    switch_process(previous, next);
    interrupts_restore(flags);
}

void process_idle_yield_done(void) {
    schedule_depth = 0;
}

int process_recovery_requested(void) {
    return recovery_requested;
}

void process_take_recovery(void) {
    recovery_requested = 0;
    if (recovery_hook) recovery_hook();
}

const process_t *process_current(void) {
    return current_process;
}

int process_info(int pid, process_info_t *info) {
    const process_t *process = pid == 0 ? idle_process : process_by_pid(pid);
    if (!process || !info) return -1;
    info->pid = process->pid;
    info->parent_pid = process->parent_pid;
    info->uid = process->uid;
    info->state = process->state;
    info->entry_point = process->entry_point;
    info->heap_start = process->heap_start;
    info->heap_end = process->heap_end;
    info->cpu_ticks = process->cpu_ticks;
    info->switches = process->switches;
    copy_name(info->name, process->name);
    info->args = process->args;
    return 0;
}

int process_open_files(int pid) {
    const process_t *process = pid == 0 ? idle_process : process_by_pid(pid);
    return process ? files_count(&process->files) : 0;
}

file_table_t *process_files(void) {
    return &(current_process ? current_process : idle_process)->files;
}

/* Kept for modules built before process_info(). */
const process_t *process_at(int index) {
    const process_t *process = idle_process;
    if (index < 0) return 0;
    while (index-- > 0) {
        process = process->next;
        if (process == idle_process) return 0;
    }
    return process;
}

int process_ipc_send(int target_pid, const piux_ipc_msg_t *message) {
    process_t *target = process_by_pid(target_pid);
    uint8_t slot;
    if (!target || target == current_process) return -1;
    if (target->mailbox_count >= PROCESS_IPC_MAILBOX_SIZE) return -2;
    if (!message || message->magic != PIUX_IPC_MAGIC) return -3;
    slot = (uint8_t)((target->mailbox_head + target->mailbox_count) % PROCESS_IPC_MAILBOX_SIZE);
    target->mailbox[slot] = *message;
    target->mailbox_count++;
    if (target->state == PROCESS_BLOCKED) target->state = PROCESS_READY;
    return 0;
}

static void process_ipc_dequeue(process_t *process, piux_ipc_msg_t *message) {
    *message = process->mailbox[process->mailbox_head];
    process->mailbox_head = (uint8_t)((process->mailbox_head + 1) %
                                      PROCESS_IPC_MAILBOX_SIZE);
    process->mailbox_count--;
}

int process_ipc_try_recv(piux_ipc_msg_t *message) {
    if (!current_process || !message) return -1;
    uint32_t flags = interrupts_save_and_disable();
    if (current_process->mailbox_count == 0) {
        interrupts_restore(flags);
        return -2;
    }
    process_ipc_dequeue(current_process, message);
    interrupts_restore(flags);
    return 0;
}

static int has_zombie_child(const process_t *parent) {
    for_each_process(child) {
        if (child->state == PROCESS_ZOMBIE && child->parent_pid == parent->pid) return 1;
    }
    return 0;
}

int process_ipc_recv(piux_ipc_msg_t *message) {
    if (!current_process || !message) return -1;
    for (;;) {
        uint32_t flags = interrupts_save_and_disable();
        if (current_process->mailbox_count > 0) {
            process_ipc_dequeue(current_process, message);
            interrupts_restore(flags);
            return 0;
        }
        /* init waits for messages and for children in one place: without this
           an exited child would stay a zombie until the next message. The flag
           reports each exit once; the child may have been collected since. */
        if (current_process->child_exited) {
            current_process->child_exited = 0;
            if (has_zombie_child(current_process)) {
                interrupts_restore(flags);
                return PROCESS_IPC_CHILD_EXITED;
            }
        }
        if (!scheduler_enabled) {
            interrupts_restore(flags);
            return -2;
        }
        current_process->state = PROCESS_BLOCKED;
        process_schedule();
        interrupts_restore(flags);
    }
}

int process_exec(const char *path) {
    if (!scheduler_enabled) return -1;
    int status = -1;
    int pid = spawn_common(path, 0, process_getpid());
    if (pid < 0) return -1;
    if (process_wait(pid, 1, &status) < 0) return -1;
    return status;
}

/* ---- faults in ring 3 --------------------------------------------------- */

#define EXCEPTION_PAGE_FAULT 14
/* Bits of the error code of a page fault. */
#define PAGE_FAULT_PRESENT 1u
#define PAGE_FAULT_WRITE   2u

static char *append_text(char *cursor, const char *end, const char *text) {
    while (*text && cursor < end) *cursor++ = *text++;
    *cursor = '\0';
    return cursor;
}

static char *append_hex(char *cursor, const char *end, uint32_t value) {
    char digits[11] = "0x";
    for (int index = 0; index < 8; index++)
        digits[2 + index] = "0123456789abcdef"[(value >> (28 - 4 * index)) & 15];
    digits[10] = '\0';
    return append_text(cursor, end, digits);
}

/* "Page Fault at 0x80000120, write to 0x00100000 (not allowed)" */
static void describe_fault(const panic_frame_t *frame, char *text, uint32_t size) {
    const char *end = text + size - 1;
    char *cursor = append_text(text, end, exception_name(frame->vector));
    cursor = append_text(cursor, end, " at ");
    cursor = append_hex(cursor, end, frame->eip);
    if (frame->vector == EXCEPTION_PAGE_FAULT) {
        cursor = append_text(cursor, end, frame->error_code & PAGE_FAULT_WRITE ? ", write to " : ", read of ");
        cursor = append_hex(cursor, end, frame->cr2);
        append_text(cursor, end, frame->error_code & PAGE_FAULT_PRESENT ? " (not allowed)" : " (not mapped)");
    }
}

void process_handle_user_exception(const panic_frame_t *frame) {
    process_t *process = current_process;
    int status = 128 + (int)frame->vector;
    char text[96];
    /* Ring 3 without a process cannot happen unless the kernel is broken. */
    if (!process || process == idle_process)
        kernel_panic(frame, "a fault in ring 3 with no process running");
    describe_fault(frame, text, sizeof(text));
    /* A program that owned the whole screen leaves its last picture there: clear
       it, so that what follows can be read. After init comes the recovery shell,
       whatever was on the screen. */
    if (process->pid == 1 || (!process->job_token && syscall_owns_screen(process->pid))) {
        syscall_close_frame();
        vga_clear();
    }
    vga_log_fail("%s (pid %d) stopped: %s", process->name, process->pid, text);
    vga_log_info("  error %x  esp %x  eflags %x", frame->error_code, frame->user_esp, frame->eflags);
    vga_log_info("  eax %x  ebx %x  ecx %x  edx %x", frame->eax, frame->ebx, frame->ecx, frame->edx);
    vga_log_info("  esi %x  edi %x  ebp %x", frame->esi, frame->edi, frame->ebp);
    /* Whoever started it from a terminal reads why it ended there. */
    if (process->job_token) {
        job_append(process->job_token, process->name);
        job_append(process->job_token, ": ");
        job_append(process->job_token, text);
        job_append(process->job_token, "\n");
    }
    exit_current_process(status);
}
