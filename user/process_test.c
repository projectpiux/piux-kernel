/*
 * process-test: exercises the process manager from ring 3.
 *
 *   process-test              run every group except fpu87, limit and output
 *   process-test <group>...   run only the named groups: spawn regs fpu fpu87
 *                             brk oom sleep timer args fd files fault stress
 *                             limit output
 *
 * The report goes to the standard output and to /tmp/process-test.log; the exit
 * status is the number of failed checks.
 *
 * The program starts copies of itself: "@role arguments" selects what a child
 * does, and its exit status is 0 when the child is satisfied.
 */
#include <stdint.h>
#include "lib/api.h"
#include "lib/ustr.h"
#include "../kernel/fs/vfs.h"

#define SELF "/usr/bin/process-test"
#define LOG_PATH "/tmp/process-test.log"
#define TICK_MS 10
#define PAGE 4096u
#define USER_STACK_BOTTOM 0x83FF0000u

/* ---- report ------------------------------------------------------------- */

static char report[24576];
static int report_length;
static int failures;
static int checks;

static void out(const char *text) {
    int length = (int)u_strlen(text);
    user_write(text, length);
    for (int index = 0; index < length && report_length < (int)sizeof(report) - 1; index++)
        report[report_length++] = text[index];
}

static void out_number(int value) {
    char digits[12];
    int length = 11;
    unsigned int magnitude = value < 0 ? 0u - (unsigned int)value : (unsigned int)value;
    digits[length] = '\0';
    do {
        digits[--length] = (char)('0' + magnitude % 10);
        magnitude /= 10;
    } while (magnitude);
    if (value < 0) digits[--length] = '-';
    out(digits + length);
}

static void check(const char *name, int passed) {
    checks++;
    if (!passed) failures++;
    out(passed ? "  PASS  " : "  FAIL  ");
    out(name);
    out("\n");
}

static void check_value(const char *name, int passed, int value) {
    checks++;
    if (!passed) failures++;
    out(passed ? "  PASS  " : "  FAIL  ");
    out(name);
    out(" [");
    out_number(value);
    out("]\n");
}

static void save_report(void) {
    int fd;
    user_unlink(LOG_PATH);
    fd = user_open(LOG_PATH, VFS_O_WRITE | VFS_O_CREATE);
    if (fd < 0) return;
    user_write_fd(fd, report, report_length);
    user_close(fd);
}

/* ---- helpers ------------------------------------------------------------ */

static uint32_t now(void) {
    syscall_display_info_t info;
    user_display_query(&info);
    return info.ticks;
}

static void yield(void) { syscall_invoke(SYS_YIELD, 0, 0, 0); }

static int parse_number(const char **cursor) {
    int value = 0;
    while (**cursor == ' ') (*cursor)++;
    while (**cursor >= '0' && **cursor <= '9') value = value * 10 + (*(*cursor)++ - '0');
    return value;
}

static char *append(char *cursor, const char *text) {
    while (*text) *cursor++ = *text++;
    *cursor = '\0';
    return cursor;
}

static char *append_number(char *cursor, uint32_t value) {
    char digits[11];
    int length = 10;
    digits[length] = '\0';
    do {
        digits[--length] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    return append(cursor, digits + length);
}

static int spawn_role(const char *role, int first, int second) {
    char arguments[64];
    char *cursor = append(arguments, role);
    cursor = append(cursor, " ");
    cursor = append_number(cursor, (uint32_t)first);
    cursor = append(cursor, " ");
    append_number(cursor, (uint32_t)second);
    return user_spawn(SELF, arguments);
}

/* Waits for `count` children; returns how many exited with status 0. */
static int collect(int count) {
    int good = 0;
    for (int index = 0; index < count; index++) {
        int status = -1;
        if (user_wait(-1, &status) > 0 && status == 0) good++;
    }
    return good;
}

static char proc_text[2048];

static const char *read_proc(const char *path) {
    int fd = user_open(path, VFS_O_READ);
    int length;
    proc_text[0] = '\0';
    if (fd < 0) return 0;
    length = user_read(fd, proc_text, sizeof(proc_text) - 1);
    user_close(fd);
    if (length < 0) return 0;
    proc_text[length] = '\0';
    return proc_text;
}

/* Number after `key` in a /proc file, or -1. */
static int proc_value(const char *path, const char *key) {
    const char *text = read_proc(path);
    uint32_t length = u_strlen(key);
    if (!text) return -1;
    for (; *text; text++) {
        if (u_strncmp(text, key, length) != 0) continue;
        text += length;
        while (*text == ' ' || *text == '\t') text++;
        return parse_number(&text);
    }
    return -1;
}

static int process_value(int pid, const char *key) {
    char path[40];
    append(append_number(append(path, "/proc/"), (uint32_t)pid), "/status");
    return proc_value(path, key);
}

static int free_kb(void) { return proc_value("/proc/meminfo", "MemFree:"); }

/* Free memory plus the whole kernel heap. The heap keeps some freed pages for
   itself, so MemFree alone moves by up to 128 KiB without any leak; this sum
   with an unchanged number of blocks does not. */
static int total_kb(void) {
    return free_kb() + proc_value("/proc/meminfo", "KernelHeap:") +
           proc_value("/proc/meminfo", "KernelHeapFree:");
}

static int kernel_blocks(void) { return proc_value("/proc/meminfo", "KernelBlocks:"); }

/* Children that init has to collect may still be there: give the figures a
   moment to come back before calling the difference a leak. */
static void check_no_leak(int total_before, int blocks_before) {
    for (int attempt = 0; attempt < 50; attempt++) {
        if (total_kb() == total_before && kernel_blocks() == blocks_before) break;
        user_sleep_ms(20);
    }
    check_value("every frame is accounted for (KiB missing)", total_kb() == total_before, total_before - total_kb());
    check_value("no kernel block is left behind (blocks more)", kernel_blocks() == blocks_before,
                kernel_blocks() - blocks_before);
}

/* ---- processes ---------------------------------------------------------- */

/* Sends a message to the given process after a while. */
static int role_send(int pid, int milliseconds) {
    piux_ipc_msg_t message;
    u_memset(&message, 0, sizeof(message));
    message.magic = PIUX_IPC_MAGIC;
    message.version = PIUX_IPC_VERSION;
    user_sleep_ms((uint32_t)milliseconds);
    return user_ipc_send(pid, &message) == 0 ? 0 : 1;
}

/* A blocking receive also ends when a child does, but only if that child is
   still there to be collected. */
static void test_receive(void) {
    piux_ipc_msg_t message;
    int status = -1;
    int child = spawn_role("@exit", 7, 0);
    check("a child is collected by its pid", child > 0 && user_wait(child, &status) == child && status == 7);
    child = spawn_role("@send", user_getpid(), 100);
    check("a receive after that waits for the message", child > 0 && user_ipc_recv(&message) == 0);
    check("the sender is collected", user_wait(child, &status) == child && status == 0);
    child = spawn_role("@sleep", 50, 0);
    check("the end of a child interrupts a receive", child > 0 && user_ipc_recv(&message) == -4);
    check("and the child can be collected", user_wait(-1, &status) == child && status == 0);
}

static void test_spawn(void) {
    int good = 0;
    int status;
    uint32_t seen = 0;
    out("spawn: creation and termination\n");
    for (int index = 0; index < 20; index++) {
        int pid = spawn_role("@exit", index + 1, 0);
        status = -1;
        if (pid > 0 && user_wait(pid, &status) == pid && status == index + 1) good++;
    }
    check_value("20 children in sequence, exit status returned", good == 20, good);
    good = 0;
    for (int index = 0; index < 12; index++) if (spawn_role("@exit", index + 1, 0) > 0) good++;
    for (int index = 0; index < good; index++) {
        if (user_wait(-1, &status) > 0 && status >= 1 && status <= 12) seen |= 1u << status;
    }
    check_value("12 children at once, each status seen once", good == 12 && seen == 0x1FFEu, good);
    check("a missing program is refused", user_spawn("/usr/bin/no-such-program", 0) < 0);
    check("waiting with no children fails", user_wait(-1, &status) < 0);
}

/* Loads every general register and DF with a pattern, spins across several
   time slices and looks for changes. Returns the number of changed registers. */
static int registers_survive(uint32_t seed, uint32_t spins) {
    int changed;
    asm volatile (
        "pushl %%ebp\n\t"
        "movl %%eax, %%ebp\n\t"
        "leal 1(%%ebp), %%ebx\n\t"
        "leal 2(%%ebp), %%edx\n\t"
        "leal 3(%%ebp), %%esi\n\t"
        "leal 4(%%ebp), %%edi\n\t"
        "std\n\t"
        "1: decl %%ecx\n\t"
        "jnz 1b\n\t"
        "pushfl\n\t"
        "popl %%ecx\n\t"
        "cld\n\t"
        "andl $0x400, %%ecx\n\t"
        "xorl $0x400, %%ecx\n\t"
        "subl %%ebp, %%ebx\n\t" "xorl $1, %%ebx\n\t" "orl %%ebx, %%ecx\n\t"
        "subl %%ebp, %%edx\n\t" "xorl $2, %%edx\n\t" "orl %%edx, %%ecx\n\t"
        "subl %%ebp, %%esi\n\t" "xorl $3, %%esi\n\t" "orl %%esi, %%ecx\n\t"
        "subl %%ebp, %%edi\n\t" "xorl $4, %%edi\n\t" "orl %%edi, %%ecx\n\t"
        "subl %%ebp, %%eax\n\t" "orl %%eax, %%ecx\n\t"
        "popl %%ebp"
        : "=c"(changed) : "a"(seed), "c"(spins) : "ebx", "edx", "esi", "edi", "memory", "cc");
    return changed;
}

static int role_registers(int seed, int ticks) {
    uint32_t end = now() + (uint32_t)ticks;
    while ((int32_t)(end - now()) > 0) {
        if (registers_survive((uint32_t)seed * 0x01010101u, 2000000u)) return 1;
        yield();
    }
    return 0;
}

static void test_registers(void) {
    int children = 0;
    int good;
    out("regs: general registers across preemption\n");
    for (int index = 0; index < 5; index++) if (spawn_role("@regs", index + 1, 60) > 0) children++;
    good = collect(children);
    check_value("5 busy processes keep their registers and flags", children == 5 && good == 5, good);
}

/* ---- FPU and SSE --------------------------------------------------------- */

static uint8_t pattern[512] __attribute__((aligned(16)));
static uint8_t current[512] __attribute__((aligned(16)));
static uint8_t entry_state[512] __attribute__((aligned(16)));

static uint32_t cpu_features(void) {
    uint32_t eax = 1, ebx, ecx = 0, edx;
    uint32_t before, after;
    asm volatile ("pushfl; popl %0; movl %0, %1; xorl $0x200000, %1; pushl %1; popfl;"
                  "pushfl; popl %1; pushl %0; popfl" : "=&r"(before), "=&r"(after) :: "cc");
    if (!((before ^ after) & 0x200000u)) return 1;      /* pre-CPUID: assume x87 only */
    asm volatile ("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    return edx;
}

#define HAS_FPU(features)  ((features) & 1u)
#define HAS_FXSR(features) ((features) & (1u << 24))
#define HAS_SSE(features)  ((features) & (1u << 25))

static void clear_image(uint8_t *image) {
    for (int index = 0; index < 512; index++) image[index] = 0;
}

static int same_bytes(const uint8_t *left, const uint8_t *right, int offset, int length) {
    for (int index = 0; index < length; index++)
        if (left[offset + index] != right[offset + index]) return 0;
    return 1;
}

/* One 80-bit register value that only this seed and register produce. */
static void put_st(uint8_t *place, int seed, int number) {
    for (int byte = 0; byte < 7; byte++) place[byte] = (uint8_t)(seed * 17 + number * 5 + byte);
    place[7] = (uint8_t)(0x80 | seed);          /* explicit integer bit: a normal number */
    place[8] = (uint8_t)(number + seed);
    place[9] = 0x3F;
}

/* Full state with FXSAVE: x87 registers, rounding modes and XMM0-XMM7. */
static int role_fxsave(int seed, int ticks, int with_sse) {
    uint32_t end;
    clear_image(pattern);
    pattern[0] = 0x7F;
    pattern[1] = (uint8_t)(0x03 | ((seed & 3) << 2));                 /* x87 rounding mode */
    pattern[4] = 0xFF;                                                /* all registers in use */
    for (int number = 0; number < 8; number++) put_st(&pattern[32 + 16 * number], seed, number);
    pattern[24] = 0x80;
    pattern[25] = (uint8_t)(0x1F | ((with_sse ? seed & 3 : 0) << 5)); /* SSE rounding mode */
    if (with_sse)
        for (int byte = 0; byte < 128; byte++) pattern[160 + byte] = (uint8_t)(seed * 31 + byte);
    asm volatile ("fxrstor %0" :: "m"(pattern));
    end = now() + (uint32_t)ticks;
    while ((int32_t)(end - now()) > 0) {
        for (volatile uint32_t spin = 0; spin < 300000; spin++) { }
        asm volatile ("fxsave %0" : "=m"(current));
        if (!same_bytes(pattern, current, 0, 2) || pattern[4] != current[4]) return 1;
        for (int number = 0; number < 8; number++)
            if (!same_bytes(pattern, current, 32 + 16 * number, 10)) return 2;
        if (with_sse && !same_bytes(pattern, current, 24, 4)) return 3;
        if (with_sse && !same_bytes(pattern, current, 160, 128)) return 4;
        if (seed & 1) yield();
    }
    return 0;
}

/* x87 only, for CPUs without FXSR (and for kernels that do not enable SSE). */
static int role_x87(int seed, int ticks) {
    uint32_t end;
    clear_image(pattern);
    pattern[0] = 0x7F;
    pattern[1] = (uint8_t)(0x03 | ((seed & 3) << 2));
    pattern[2] = pattern[3] = pattern[6] = pattern[7] = 0xFF;
    for (int number = 0; number < 8; number++) put_st(&pattern[28 + 10 * number], seed, number);
    asm volatile ("frstor %0" :: "m"(pattern));
    end = now() + (uint32_t)ticks;
    while ((int32_t)(end - now()) > 0) {
        for (volatile uint32_t spin = 0; spin < 300000; spin++) { }
        asm volatile ("fnsave %0; frstor %0" : "+m"(current));
        if (!same_bytes(pattern, current, 0, 2)) return 1;
        if (!same_bytes(pattern, current, 28, 80)) return 2;
        if (seed & 1) yield();
    }
    return 0;
}

/* entry_state was taken before anything else ran: a new process must get a
   reset FPU, with nothing left over from the process that used it before. */
static int role_fresh(int features) {
    int first = HAS_FXSR(features) ? 32 : 28;
    int last = HAS_SSE(features) ? 288 : HAS_FXSR(features) ? 160 : 108;
    if (entry_state[0] != 0x7F || entry_state[1] != 0x03) return 1;
    if (HAS_FXSR(features) ? entry_state[4] != 0 : (entry_state[8] & entry_state[9]) != 0xFF) return 2;
    if (HAS_SSE(features) && (entry_state[24] != 0x80 || entry_state[25] != 0x1F)) return 3;
    for (int offset = first; offset < last; offset++) if (entry_state[offset]) return 4;
    return 0;
}

static void fpu_group(const char *role, const char *name, const char *fresh_name, int fresh) {
    int children = 0;
    int good;
    for (int index = 0; index < 6; index++) if (spawn_role(role, index + 1, 100) > 0) children++;
    good = 0;
    if (fresh) {
        /* Started while the others fill the registers. */
        for (int index = 0; index < 8; index++) {
            int status = -1;
            int pid = spawn_role("@fresh", 0, 0);
            if (pid > 0 && user_wait(pid, &status) == pid && status == 0) good++;
        }
        check_value(fresh_name, good == 8, good);
    }
    good = collect(children);
    check_value(name, children == 6 && good == 6, good);
}

static void test_fpu(int x87_only) {
    uint32_t features = cpu_features();
    out(x87_only ? "fpu87: x87 registers only\n" : "fpu: x87 and SSE registers\n");
    if (!HAS_FPU(features)) {
        out("  SKIP  this CPU has no FPU\n");
        return;
    }
    if (x87_only || !HAS_FXSR(features)) {
        fpu_group("@x87", "6 busy processes keep their x87 registers",
                  "8 new processes start with a clean x87", !x87_only);
        return;
    }
    if (!HAS_SSE(features)) {
        fpu_group("@fxsr", "6 busy processes keep their x87 registers (FXSAVE)",
                  "8 new processes start with a clean x87", 1);
        return;
    }
    fpu_group("@sse", "6 busy processes keep x87, MXCSR and XMM0-XMM7",
              "8 new processes start with a clean x87 and SSE", 1);
}

/* ---- heap ---------------------------------------------------------------- */

static int range_is(const uint8_t *start, uint32_t size, uint8_t value) {
    for (uint32_t index = 0; index < size; index++) if (start[index] != value) return 0;
    return 1;
}

static void fill(uint8_t *start, uint32_t size, uint8_t value) {
    for (uint32_t index = 0; index < size; index++) start[index] = value;
}

static int role_heap(int seed, int ticks) {
    const uint32_t size = 600000;
    uint8_t *heap = user_sbrk((int)size);
    uint32_t end = now() + (uint32_t)ticks;
    if (heap == USER_SBRK_FAILED) return 1;
    if (!range_is(heap, size, 0)) return 2;
    fill(heap, size, (uint8_t)seed);
    while ((int32_t)(end - now()) > 0) {
        yield();
        if (!range_is(heap, size, (uint8_t)seed)) return 3;
    }
    return 0;
}

static void test_brk(void) {
    uint32_t start = user_brk(0);
    uint8_t *block;
    uint32_t end;
    int before, during, after, children, good;
    out("brk: heap of the process\n");
    check("brk(0) returns a page-aligned break", start >= 0x80000000u && start % PAGE == 0);
    block = user_sbrk(1);
    check("growing by one byte returns the old break", (uint32_t)(uintptr_t)block == start);
    *block = 0x5A;
    check("the break moved by exactly one byte", user_brk(0) == start + 1);
    user_sbrk(3 * (int)PAGE);
    check("new pages read as zero", block[0] == 0x5A && range_is(block + 1, 3 * PAGE, 0));

    before = free_kb();
    block = user_sbrk(4 * 1024 * 1024);
    check("growing by 4 MiB", block != USER_SBRK_FAILED);
    fill(block, 4 * 1024 * 1024, 0xA5);
    check("4 MiB written and read back", range_is(block, 4 * 1024 * 1024, 0xA5));
    during = free_kb();
    check_value("4 MiB of frames in use (KiB)", before - during >= 4096 && before - during <= 4112, before - during);
    check("shrinking returns the old break",
          (uint32_t)(uintptr_t)user_sbrk(-4 * 1024 * 1024) == (uint32_t)(uintptr_t)block + 4 * 1024 * 1024);
    after = free_kb();
    /* The page tables stay until the process exits: 2 at most here. */
    check_value("shrinking gives the frames back (KiB missing)", before - after >= 0 && before - after <= 8, before - after);
    end = user_brk(0);
    check("released pages are no longer mapped",
          user_write_fd(1, (const char *)(uintptr_t)((end + PAGE - 1) / PAGE * PAGE), 1) < 0);
    block = user_sbrk(4 * 1024 * 1024);
    check("memory taken again reads as zero",
          block != USER_SBRK_FAILED && range_is((uint8_t *)(uintptr_t)((end + PAGE - 1) / PAGE * PAGE), 4 * 1024 * 1024 - PAGE, 0));

    end = user_brk(0);
    check("a break below the heap is refused", user_brk(start - 1) == end && user_brk(0x1000) == end);
    check("a break inside the stack is refused", user_brk(USER_STACK_BOTTOM + PAGE) == end);
    check("a break next to the stack is refused", user_brk(USER_STACK_BOTTOM) == end);
    check("a break above user space is refused",
          user_brk(0x84000000u) == end && user_brk(0xFFFFFFFFu) == end);
    check("sbrk with an impossible size fails",
          user_sbrk(0x7FFFFFFF) == USER_SBRK_FAILED && user_sbrk(-0x7FFFFFFF) == USER_SBRK_FAILED);
    check("refused requests leave the heap usable", user_brk(0) == end);
    check("back to an empty heap", user_brk(start) == start);

    children = 0;
    for (int index = 0; index < 4; index++) if (spawn_role("@heap", index + 1, 60) > 0) children++;
    good = collect(children);
    check_value("4 processes with separate heaps", children == 4 && good == 4, good);
}

/* Takes memory until the kernel refuses, then proves what it got is usable. */
static int role_hog(int ticks) {
    uint32_t pages = 0;
    uint8_t *first = user_sbrk(0);
    while (user_sbrk(64 * (int)PAGE) != USER_SBRK_FAILED) pages += 64;
    while (user_sbrk((int)PAGE) != USER_SBRK_FAILED) pages++;
    for (uint32_t page = 0; page < pages; page++) first[page * PAGE] = (uint8_t)page;
    user_sleep_ms((uint32_t)ticks * TICK_MS);
    for (uint32_t page = 0; page < pages; page++) if (first[page * PAGE] != (uint8_t)page) return 1;
    return (int)(pages / 256) + 1000;
}

static void test_oom(void) {
    int before = free_kb();
    int total = total_kb(), blocks = kernel_blocks();
    int children = 0;
    int taken = 0;
    int lowest;
    out("oom: requests beyond the available memory\n");
    /* Each process can map at most its 64 MiB window. */
    for (int index = 0; index < before / (48 * 1024) + 2 && index < 12; index++)
        if (spawn_role("@hog", 100, 0) > 0) children++;
    user_sleep_ms(700);
    lowest = free_kb();
    out("  free memory went from ");
    out_number(before);
    out(" to ");
    out_number(lowest);
    out(" KiB with ");
    out_number(children);
    out(" processes\n");
    {
        int survivors = 0;
        for (int index = 0; index < children; index++) {
            int status = -1;
            if (user_wait(-1, &status) > 0 && status >= 1000) {
                survivors++;
                taken += status - 1000;
            }
        }
        check_value("every process was refused and kept its memory", survivors == children, survivors);
    }
    check_value("memory taken by the children (MiB)", taken > 0, taken);
    check_no_leak(total, blocks);
    check("the system still starts programs", spawn_role("@exit", 0, 0) > 0 && collect(1) == 1);
}

/* ---- sleep ---------------------------------------------------------------- */

/* Ends with 0, or with 1000 plus the delay if it is above the allowed one (200
   ms if not given). */
static int role_sleep(int milliseconds, int allowed) {
    uint32_t start = now();
    uint32_t elapsed;
    if (user_sleep_ms((uint32_t)milliseconds) != 0) return 1;
    elapsed = (now() - start) * TICK_MS;
    if (elapsed < (uint32_t)milliseconds) return 2;
    elapsed -= (uint32_t)milliseconds;
    return elapsed > (uint32_t)(allowed ? allowed : 200) ? 1000 + (int)elapsed : 0;
}

/* A message for a sleeping process must wait until the sleep is over. */
static int role_sleep_message(int milliseconds) {
    piux_ipc_msg_t message;
    int status = role_sleep(milliseconds, 0);
    if (status) return status;
    return user_ipc_try_recv(&message) == 0 ? 0 : 4;
}

static void test_sleep(void) {
    int pids[8];
    int ticks_before[8], switches_before[8];
    int good, children, status, order_ok, quiet;
    uint32_t start, elapsed;
    out("sleep: timed blocking\n");
    start = now();
    check("sleep returns 0", user_sleep_ms(300) == 0);
    elapsed = (now() - start) * TICK_MS;
    check_value("300 ms: never shorter, at most 30 ms longer", elapsed >= 300 && elapsed <= 330, (int)elapsed);
    start = now();
    for (int index = 0; index < 10; index++) user_sleep_ms(1);
    elapsed = now() - start;
    check_value("10 sleeps of 1 ms last at least 10 ms (ticks)", elapsed >= 1 && elapsed <= 30, (int)elapsed);
    check("a zero sleep only yields", user_sleep_ms(0) == 0);

    start = now();
    children = 0;
    for (int index = 0; index < 8; index++) {
        pids[index] = spawn_role("@sleep", 400 + (7 - index) * 100, 0);
        if (pids[index] > 0) children++;
    }
    order_ok = 1;
    good = 0;
    for (int index = 0; index < children; index++) {
        int pid = user_wait(-1, &status);
        if (status == 0) good++;
        if (pid != pids[7 - index]) order_ok = 0;
    }
    elapsed = (now() - start) * TICK_MS;
    check_value("8 processes asleep together, each on time", children == 8 && good == 8, good);
    check("they end in the order of their deadlines", order_ok);
    check_value("the sleeps overlap (ms for 6000 ms of sleep)", elapsed < 2000, (int)elapsed);

    children = 0;
    for (int index = 0; index < 8; index++) {
        pids[index] = spawn_role("@sleep", 1500, 0);
        if (pids[index] > 0) children++;
    }
    user_sleep_ms(300);
    for (int index = 0; index < 8; index++) {
        ticks_before[index] = process_value(pids[index], "CpuTicks:");
        switches_before[index] = process_value(pids[index], "Switches:");
    }
    check("a sleeping process is reported as S (sleeping)",
          process_value(pids[0], "State:\tS (sleeping)\nPid:") == pids[0]);
    user_sleep_ms(700);
    quiet = 0;
    for (int index = 0; index < 8; index++)
        if (switches_before[index] > 0 && process_value(pids[index], "CpuTicks:") == ticks_before[index] &&
            process_value(pids[index], "Switches:") == switches_before[index]) quiet++;
    check_value("8 sleeping processes were never run for 700 ms", quiet == 8, quiet);
    check_value("and then ended on time", collect(children) == 8, children);

    {
        piux_ipc_msg_t message;
        int pid = spawn_role("@sleepmsg", 500, 0);
        u_memset(&message, 0, sizeof(message));
        message.magic = PIUX_IPC_MAGIC;
        message.version = PIUX_IPC_VERSION;
        user_sleep_ms(150);
        check("a message can be sent to a sleeping process", user_ipc_send(pid, &message) == 0);
        status = -1;
        user_wait(pid, &status);
        check_value("it neither shortens the sleep nor gets lost", status == 0, status);
    }
    {
        /* The middle process exits at once; init has to collect the sleeper. */
        int middle = spawn_role("@orphan", 400, 0);
        int orphan = 0;
        user_wait(middle, &orphan);
        check_value("the parent of a sleeping process can exit", process_value(orphan, "PPid:") == 1, orphan);
        user_sleep_ms(800);
        check("the orphan ended and init collected it", process_value(orphan, "Pid:") < 0);
    }
}

/* ---- the clock ------------------------------------------------------------- */

/*
 * The time stamp counter measures real time without asking the kernel, so it
 * shows whether the kernel's own clock and its sleeps are right. Units of 4096
 * cycles: about a microsecond, and 32 bits last for more than an hour.
 */
#define HAS_TSC(features) ((features) & (1u << 4))
#define LONG_FILE "/usr/share/backgrounds/piux/piux-bg1.png"

static uint32_t units_per_tick;

static uint32_t stamp(void) {
    uint32_t low, high;
    asm volatile ("rdtsc" : "=a"(low), "=d"(high));
    return (low >> 12) | (high << 20);
}

static uint32_t to_us(uint32_t units) {
    return units / units_per_tick * 10000u + units % units_per_tick * 10000u / units_per_tick;
}

/* Moment at which the kernel's clock moves to the next tick. If another process
   ran between the last look at the old tick and the first at the new one, the
   moment is not known and the next tick is taken. */
#define CLOSE_LOOKS 100u

static uint32_t next_tick_stamp(uint32_t *tick) {
    for (int attempt = 0; ; attempt++) {
        uint32_t old_look = stamp();        /* before a look that gave the old tick */
        uint32_t first = now();
        uint32_t look = stamp();
        uint32_t moment;
        while ((*tick = now()) == first) {
            old_look = look;
            look = stamp();
        }
        moment = stamp();
        if (moment - old_look < CLOSE_LOOKS || attempt == 200) return moment;
    }
}

static void measure_tick(void) {
    uint32_t tick_start, tick_end;
    uint32_t start = next_tick_stamp(&tick_start);
    uint32_t end;
    user_sleep_ms(1000);
    end = next_tick_stamp(&tick_end);
    units_per_tick = (end - start) / (tick_end - tick_start);
}

static void out_us(const char *label, uint32_t us) {
    out(label);
    out_number((int)(us / 1000));
    out(".");
    out_number((int)(us / 100 % 10));
    out(" ms");
}

/* Reads a large file again and again: each read is one system call of many
   milliseconds. Returns the longest one in microseconds. */
static uint32_t long_calls(uint8_t *buffer, int size, uint32_t ticks) {
    uint32_t start = stamp();
    uint32_t longest = 0;
    int fd = user_open(LONG_FILE, VFS_O_READ);
    while (stamp() - start < ticks * units_per_tick) {
        uint32_t before = stamp();
        syscall_invoke(SYS_SEEK, (uint32_t)fd, 0, 0);
        if (user_read(fd, buffer, size) <= 0) break;
        before = stamp() - before;
        if (before > longest) longest = before;
    }
    user_close(fd);
    return to_us(longest);
}

#define LONG_READ (1200 * 1024)

static int role_long_calls(int ticks, int units) {
    uint8_t *buffer = user_sbrk(LONG_READ);
    units_per_tick = (uint32_t)units;
    if (buffer == USER_SBRK_FAILED) return 1;
    long_calls(buffer, LONG_READ, (uint32_t)ticks);
    return 0;
}

static int role_spin(int ticks, int units) {
    uint32_t start = stamp();
    while (stamp() - start < (uint32_t)ticks * (uint32_t)units) { }
    return 0;
}

/* Sleeps many times and reports by how much each one was too long. */
static void measure_sleeps(const char *name, uint32_t allowed_us) {
    static const uint32_t lengths[] = { 1, 10, 25, 100, 300 };
    int early = 0;
    uint32_t worst = 0;
    out("  ");
    out(name);
    out("\n");
    for (int index = 0; index < 5; index++) {
        uint32_t least = 0xFFFFFFFFu, most = 0, sum = 0;
        uint32_t rounds = lengths[index] > 50 ? 8 : 20;
        for (uint32_t round = 0; round < rounds; round++) {
            uint32_t before = stamp();
            uint32_t took;
            user_sleep_ms(lengths[index]);
            took = to_us(stamp() - before);
            /* A microsecond of rounding in the units above. */
            if (took + 5 < lengths[index] * 1000) early++;
            took = took > lengths[index] * 1000 ? took - lengths[index] * 1000 : 0;
            if (took < least) least = took;
            if (took > most) most = took;
            sum += took;
        }
        out("    sleep of ");
        out_number((int)lengths[index]);
        out_us(" ms, longer by ", least);
        out_us(" to ", most);
        out_us(", average ", sum / rounds);
        out("\n");
        if (most > worst) worst = most;
    }
    check_value("no sleep ended early", early == 0, early);
    check_value("none was longer than allowed (us)", worst <= allowed_us, (int)worst);
}

static void test_timer(void) {
    uint32_t tick_start, tick_end, start, end, longest, real;
    uint8_t *buffer;
    int difference, children, good;
    out("timer: the clock of the kernel against the time stamp counter\n");
    if (!HAS_TSC(cpu_features())) {
        out("  SKIP  this CPU has no time stamp counter\n");
        return;
    }
    measure_tick();
    measure_sleeps("alone", 12000);

    buffer = user_sbrk(LONG_READ);
    if (buffer == USER_SBRK_FAILED) buffer = 0;
    start = next_tick_stamp(&tick_start);
    longest = buffer ? long_calls(buffer, LONG_READ, 300) : 0;
    end = next_tick_stamp(&tick_end);
    out_us("  longest system call ", longest);
    real = to_us(end - start) / 100;
    out("\n  real time ");
    out_number((int)real / 10);
    out(" ms, kernel clock ");
    out_number((int)((tick_end - tick_start) * TICK_MS));
    out(" ms\n");
    difference = (int)(tick_end - tick_start) * TICK_MS - (int)(real / 10);
    check_value("3 s of long system calls: the clock is right (ms)", longest && difference >= -10 && difference <= 10, difference);
    if (buffer) user_sbrk(-LONG_READ);

    children = spawn_role("@longcalls", 400, (int)units_per_tick) > 0;
    user_sleep_ms(50);
    measure_sleeps("while another process makes long system calls", 25000);
    good = collect(children);
    children = 0;
    for (int index = 0; index < 3; index++) if (spawn_role("@spin", 400, (int)units_per_tick) > 0) children++;
    measure_sleeps("while 3 processes never stop computing", 25000);
    good += collect(children);
    check_value("the other processes ended correctly", good == 4, good);
}

/* ---- arguments and environment ------------------------------------------- */

static char long_text[5000];

static int role_args(const char *arguments, int expected) {
    char legacy[128];
    int length = syscall_invoke(SYS_GETARGS, 0, 0, 0);
    int index = 6;
    if (length != expected || (int)u_strlen(arguments) != expected) return 1;
    while (arguments[index] != ' ') index++;        /* "@args <length> aaa..." */
    for (index++; arguments[index]; index++) if (arguments[index] != 'a') return 2;
    /* The original form of the call: no capacity, never more than 128 bytes. */
    u_memset(legacy, 'x', sizeof(legacy));
    if (syscall_invoke(SYS_GETARGS, (uint32_t)(uintptr_t)legacy, 0, 0) != 0) return 3;
    if (u_strlen(legacy) != (uint32_t)(expected > 127 ? 127 : expected)) return 4;
    return 0;
}

static int spawn_with_length(int length) {
    char *cursor = append(long_text, "@args ");
    cursor = append_number(cursor, (uint32_t)length);
    cursor = append(cursor, " ");
    while (cursor - long_text < length) *cursor++ = 'a';
    *cursor = '\0';
    return user_spawn(SELF, long_text);
}

static int role_environment(void) {
    char value[2001];
    if (user_getenv("PROCESS_TEST_BIG", value, sizeof(value)) != 2000) return 1;
    for (int index = 0; index < 2000; index++) if (value[index] != 'e') return 2;
    /* The copy belongs to the child: the parent checks its own is unchanged. */
    return user_setenv("PROCESS_TEST_BIG", "child") == 0 ? 0 : 3;
}

static void test_arguments(void) {
    int lengths[] = { 60, 127, 128, 1000, 4095 };
    char value[2001];
    int accepted = 0;
    int status;
    out("args: arguments and environment\n");
    for (int index = 0; index < 5; index++) {
        int pid = spawn_with_length(lengths[index]);
        status = -1;
        if (pid > 0) user_wait(pid, &status);
        check_value("arguments of this many bytes reach the child", status == 0, lengths[index]);
    }
    check("arguments of 4096 bytes are refused", spawn_with_length(4096) < 0);
    for (int index = 0; index < 2000; index++) value[index] = 'e';
    value[2000] = '\0';
    check("a 2000-byte variable is stored", user_setenv("PROCESS_TEST_BIG", value) == 0);
    status = -1;
    {
        int pid = spawn_role("@env", 0, 0);
        if (pid > 0) user_wait(pid, &status);
    }
    check_value("a child inherits it", status == 0, status);
    check("and its changes stay in the child", user_getenv("PROCESS_TEST_BIG", value, sizeof(value)) == 2000);
    for (int index = 0; index < 100; index++) {
        char name[40];
        append_number(append(name, "PROCESS_TEST_"), (uint32_t)index);
        value[60] = '\0';
        if (user_setenv(name, value) == 0) accepted++;
    }
    check_value("the environment is bounded: part of 100 more variables fits", accepted > 10 && accepted < 100, accepted);
    for (int index = 0; index < 100; index++) {
        char name[40];
        append_number(append(name, "PROCESS_TEST_"), (uint32_t)index);
        user_setenv(name, 0);
    }
    user_setenv("PROCESS_TEST_BIG", 0);
    check("variables can be removed", user_getenv("PROCESS_TEST_BIG", value, sizeof(value)) < 0);
}

/* ---- many processes ------------------------------------------------------- */

/* Opens a file, or /proc, and ends without closing it. */
static int role_open(int proc) {
    return user_open(proc ? "/proc/meminfo" : "/etc/xdg/mimeapps.list", VFS_O_READ) >= 3 ? 0 : 1;
}

#define SHARED_FILE "/etc/xdg/mimeapps.list"
#define FIRST_FILE 3
#define FILES_PER_PROCESS 32
#define OPEN_FILES_HERE (FILES_PER_PROCESS - FIRST_FILE)

/* Every operation on a descriptor that is not open must fail. */
static int refuses(int fd) {
    char byte = 'x';
    return user_read(fd, &byte, 1) < 0 && user_write_fd(fd, &byte, 1) < 0 &&
           syscall_invoke(SYS_SEEK, (uint32_t)fd, 0, 0) < 0 && user_close(fd) < 0 && byte == 'x';
}

/* The parent has files open on 3 and on 4: here those numbers must mean nothing
   until this process opens something itself. */
static int role_strangers(void) {
    char text[9];
    int fd;
    for (fd = FIRST_FILE; fd < FILES_PER_PROCESS; fd++) if (!refuses(fd)) return fd;
    fd = user_open(SHARED_FILE, VFS_O_READ);
    if (fd != FIRST_FILE) return 40;
    if (user_read(fd, text, 9) != 9) return 41;
    if (syscall_invoke(SYS_SEEK, (uint32_t)fd, 1, 0) != 0 || user_read(fd, text, 1) != 1) return 42;
    return user_close(fd) == 0 ? 0 : 43;
}

/* Takes every descriptor a process may have and keeps them for a while. */
static int role_many_files(int milliseconds) {
    int fds[FILES_PER_PROCESS];
    int count = 0;
    char byte;
    while (count < FILES_PER_PROCESS) {
        fds[count] = user_open(count % 4 ? SHARED_FILE : "/proc/version", VFS_O_READ);
        if (fds[count] < 0) break;
        count++;
    }
    user_sleep_ms((uint32_t)milliseconds);
    for (int index = 0; index < count; index++) if (user_read(fds[index], &byte, 1) != 1) return 1;
    return count == OPEN_FILES_HERE ? 0 : 2;                    /* left open on purpose */
}

static void test_fd(void) {
    static const int wrong[] = { -1, -2147483647 - 1, 3, 31, 32, 33, 1000, 0x7FFFFFFF };
    char first[16], text[16];
    int total, blocks, good, status, one, two, pid;
    out("fd: every process has its own descriptors\n");
    total = total_kb();
    blocks = kernel_blocks();

    good = 0;
    for (int index = 0; index < 8; index++) if (refuses(wrong[index])) good++;
    check_value("8 numbers that are not open files are refused", good == 8, good);
    check("a write to 1 and 2 works", user_write_fd(1, "", 0) == 0 && user_write_fd(2, "", 0) == 0);
    check("0 cannot be written, 1 cannot be read", user_write_fd(0, "x", 1) < 0 && user_read(1, text, 1) < 0);
    check("0 can be read without blocking", user_read(0, text, 0) == 0);
    check("0, 1 and 2 cannot be closed", user_close(0) < 0 && user_close(1) < 0 && user_close(2) < 0);

    one = user_open(SHARED_FILE, VFS_O_READ);
    two = user_open(SHARED_FILE, VFS_O_READ);
    check("the first free numbers are given", one == FIRST_FILE && two == FIRST_FILE + 1);
    good = user_read(one, first, 16);
    check("two descriptors of one file have their own position",
          good == 16 && user_read(two, text, 4) == 4 && same_bytes((uint8_t *)first, (uint8_t *)text, 0, 4));
    status = -1;
    pid = spawn_role("@strangers", 0, 0);
    user_wait(pid, &status);
    check_value("a child can neither use nor close them", status == 0, status);
    check("and its use of the same file does not move them",
          user_read(two, text + 4, 12) == 12 && same_bytes((uint8_t *)first, (uint8_t *)text, 0, 16));
    check("closing one leaves the other open",
          user_close(one) == 0 && syscall_invoke(SYS_SEEK, (uint32_t)two, 0, 0) == 0 && user_read(two, text, 1) == 1);
    check("a closed descriptor is refused, also by a second close", refuses(one));
    check("its number is used again", user_open(SHARED_FILE, VFS_O_READ) == one);
    check("both are closed", user_close(one) == 0 && user_close(two) == 0);

    status = -1;
    pid = spawn_role("@manyfiles", 300, 0);
    user_sleep_ms(100);
    one = user_open(SHARED_FILE, VFS_O_READ);
    check("a process with all its descriptors in use does not stop the others",
          one == FIRST_FILE && user_read(one, text, 1) == 1 && user_close(one) == 0);
    user_wait(pid, &status);
    check_value("that process had 29 files and no more", status == 0, status);
    good = 0;
    for (int index = 0; index < 10; index++) if (spawn_role("@manyfiles", 500, 0) > 0) good++;
    good = collect(good);
    check_value("10 processes with 29 files each, 290 at the same time", good == 10, good);

    good = 0;
    for (int index = 0; index < 1000; index++) {
        one = user_open(index & 1 ? SHARED_FILE : "/proc/uptime", VFS_O_READ);
        if (one == FIRST_FILE && user_read(one, text, 1) == 1 && user_close(one) == 0) good++;
    }
    check_value("1000 times open, read and close", good == 1000, good);

    /* The bit the VFS uses for its own /proc files. */
    one = user_open(SHARED_FILE, VFS_O_READ | VFS_O_PROCFS);
    check("the internal flag of /proc files has no effect from a program",
          one >= 0 && user_read(one, text, 16) == 16 && same_bytes((uint8_t *)first, (uint8_t *)text, 0, 16));
    user_close(one);
    one = user_open(SHARED_FILE, VFS_O_READ);
    check("a read into a constant of the program is refused", user_read(one, (void *)(uintptr_t)SHARED_FILE, 1) < 0);
    user_close(one);
    {
        /* One byte before the end of the heap: the disk works by sectors, and
           the rest of the sector has no place here. */
        uint8_t *end = user_sbrk((int)PAGE);
        end = (uint8_t *)(uintptr_t)user_brk((user_brk(0) + PAGE - 1) / PAGE * PAGE);
        one = user_open("/dev/hda", VFS_O_READ);
        end[-1] = 0x5A;
        check("one byte of the disk is one byte in memory", user_read(one, end - 1, 1) == 1 && end[-1] != 0x5A);
        user_close(one);
        user_sbrk(-(int)PAGE);
    }
    check("this process has no file left open", process_value(user_getpid(), "Files:") == FIRST_FILE + 1);
    check_no_leak(total, blocks);
}

/* Descriptors that programs do not close are closed when they end. */
static void test_files(void) {
    int good = 0, fd;
    out("files: descriptors left open by programs that end\n");
    for (int index = 0; index < 60; index++) if (spawn_role("@open", 0, 0) > 0) good += collect(1);
    check_value("60 programs in sequence leave a file open", good == 60, good);
    good = 0;
    for (int index = 0; index < 20; index++) if (spawn_role("@open", 1, 0) > 0) good += collect(1);
    check_value("20 programs in sequence leave /proc open", good == 20, good);
    fd = user_open("/etc/xdg/mimeapps.list", VFS_O_READ);
    check("files can still be opened", fd >= 3);
    good = spawn_role("@exit", 0, 0) > 0 ? collect(1) : 0;
    {
        char byte;
        check("the end of a child does not close the files of its parent",
              good == 1 && user_read(fd, &byte, 1) == 1);
    }
    check("and the parent can close them", user_close(fd) == 0);
}

/* ---- faults in ring 3 ----------------------------------------------------- */

#define KERNEL_ADDRESS ((volatile uint32_t *)0x00100000u)

static int __attribute__((noinline)) recurse(volatile int depth) {
    volatile char block[4096];
    block[0] = (char)depth;
    return depth == 0x7FFFFFFF ? 0 : recurse(depth + 1) + block[0];
}

static void set_x87_control(uint16_t control) {
    asm volatile ("fninit; fldcw %0" :: "m"(control));
}

/* Each case ends with a processor exception; its vector is the expected exit
   status minus 128. The return is never reached. */
#define NULL_DS_CASE 17
#define NO_EXCEPTION 99

static int role_fault(int which) {
    volatile int zero = 0;
    static const char text[] = "read only";
    switch (which) {
        case 0: *KERNEL_ADDRESS; break;                           /* kernel memory, read */
        case 1: *KERNEL_ADDRESS = 1; break;                       /* kernel memory, write */
        case 2: *(volatile int *)0x82000000u; break;              /* a hole in user space */
        case 3: *(volatile char *)text = 'x'; break;              /* program constants */
        case 4: return recurse(0);                                /* through the stack guard */
        case 5: ((void (*)(void))0x00100000u)(); break;           /* jump into the kernel */
        case 6: asm volatile ("divl %0" :: "m"(zero), "a"(1), "d"(0)); break;
        case 7: asm volatile ("ud2"); break;
        case 8: asm volatile ("cli"); break;
        case 9: asm volatile ("hlt"); break;
        case 10: asm volatile ("outb %%al, $0x80" :: "a"(0)); break;
        case 11: asm volatile ("int $14"); break;                 /* pushes no error code */
        case 12: asm volatile ("int $8"); break;
        case 13: asm volatile ("int $0x20"); break;               /* the timer vector */
        case 14: asm volatile ("int $0x50"); break;               /* no gate */
        case 15: asm volatile ("int3"); break;
        case 16: asm volatile ("movw %w0, %%ds" :: "r"(0x10)); break;
        case NULL_DS_CASE:                                        /* null DS: the handler must reload it */
            asm volatile ("movw %w0, %%ds; movl 0, %%eax" :: "r"(0) : "eax");
            break;
        case 18: asm volatile ("pushfl; orl $0x100, (%%esp); popfl; nop; nop" ::: "cc", "memory"); break;
        case 19:
            set_x87_control(0x037B);                              /* division by zero unmasked */
            asm volatile ("fld1; fldz; fdivrp; fwait");
            break;
        case 20: {
            uint32_t control = 0x1F80u & ~(1u << 9);
            asm volatile ("ldmxcsr %0; xorps %%xmm1, %%xmm1; pcmpeqd %%xmm0, %%xmm0; pslld $25, %%xmm0;"
                          "psrld $2, %%xmm0; divps %%xmm1, %%xmm0" :: "m"(control));
            break;
        }
        case 21: user_open("/etc/xdg/mimeapps.list", VFS_O_READ); *KERNEL_ADDRESS; break;
        case 22: user_sbrk(600000); spawn_role("@sleep", 100, 0); *KERNEL_ADDRESS; break;
        case 23: syscall_invoke(SYS_VIDEO_BEGIN_FRAME, 0, 0, 0); *KERNEL_ADDRESS; break;
    }
    return 99;
}

static int fault_status(int which) {
    int status = -1;
    int pid = spawn_role("@fault", which, 0);
    return pid > 0 && user_wait(pid, &status) == pid ? status : -1;
}

static void test_fault(void) {
    static const struct { const char *name; int vector; } cases[] = {
        { "reading kernel memory", 14 }, { "writing kernel memory", 14 },
        { "reading an address that is not mapped", 14 }, { "writing a constant of the program", 14 },
        { "a recursion that leaves the stack", 14 }, { "jumping into the kernel", 14 },
        { "a division by zero", 0 }, { "an invalid instruction", 6 }, { "cli", 13 }, { "hlt", 13 },
        { "an access to an I/O port", 13 }, { "int 14, the page fault vector", 13 },
        { "int 8, the double fault vector", 13 }, { "int 0x20, the timer vector", 13 },
        { "int 0x50, a vector without a gate", 13 }, { "int3", 3 },
        { "loading a kernel selector in DS", 13 }, { "an access with a null DS", 13 },
        { "the single step flag", 1 }, { "an unmasked x87 division by zero", 16 },
        { "an unmasked SSE division by zero", 19 }
    };
    uint32_t features = cpu_features();
    int total = total_kb(), blocks = kernel_blocks();
    int sleepers = 0, busy = 0, good;
    out("fault: programs stopped by a processor exception\n");
    /* Each fault writes about seven lines to the console, which take 10 ms each in
       QEMU without KVM: how late the sleepers are is measured by the timer test. */
    for (int index = 0; index < 3; index++) if (spawn_role("@sleep", 400, 1000) > 0) sleepers++;
    if (spawn_role("@regs", 5, 100) > 0) busy++;
    for (int index = 0; index < (int)(sizeof(cases) / sizeof(cases[0])); index++) {
        int status;
        if ((cases[index].vector == 16 && !HAS_FPU(features)) ||
            (cases[index].vector == 19 && !HAS_SSE(features))) continue;
        /* Collecting by pid: the sleepers stay for the check below. */
        status = fault_status(index);
        if (cases[index].vector == 19 && status == NO_EXCEPTION) {
            out("  SKIP  this CPU does not raise SSE exceptions (QEMU without KVM)\n");
            continue;
        }
        /* QEMU without KVM does not check null selectors: address 0 is not mapped,
           and the access ends in a page fault instead. */
        check_value(cases[index].name, status == 128 + cases[index].vector ||
                    (index == NULL_DS_CASE && status == 128 + 14), status);
    }
    good = collect(sleepers + busy);
    check_value("the processes running meanwhile were not disturbed", good == 4, good);
    good = 0;
    for (int index = 0; index < 60; index++) if (fault_status(21) == 142) good++;
    check_value("60 programs stopped with a file open", good == 60, good);
    good = user_open("/etc/xdg/mimeapps.list", VFS_O_READ);
    check("files can still be opened", good >= 3 && user_close(good) == 0);
    good = 0;
    for (int index = 0; index < 20; index++) if (fault_status(22) == 142) good++;
    check_value("20 programs stopped with a heap and a child", good == 20, good);
    check_value("a program stopped with a frame open", fault_status(23) == 142, 142);
    user_sleep_ms(300);
    check_no_leak(total, blocks);
}

static void test_stress(int wanted) {
    int total, blocks, started, good, status;
    uint32_t start;
    out("stress: many processes and leaks\n");
    total = total_kb();
    blocks = kernel_blocks();

    start = now();
    started = 0;
    while (started < wanted && spawn_role("@sleep", 3000, 0) > 0) started++;
    check_value("processes alive at the same time", started == wanted, started);
    good = 0;
    for (int index = 0; index < started; index++)
        if (user_wait(-1, &status) > 0 && status == 0) good++;
    check_value("all of them ended correctly", good == started, good);
    out("  elapsed ms: ");
    out_number((int)((now() - start) * TICK_MS));
    out("\n");

    good = 0;
    for (int round = 0; round < 20; round++) {
        started = 0;
        for (int index = 0; index < 4; index++) {
            if (spawn_role("@heap", index + 1, 2) > 0) started++;
            if (spawn_role("@exit", 0, 0) > 0) started++;
        }
        good += collect(started);
    }
    check_value("20 rounds of 8 processes with heaps", good == 160, good);

    status = 0;
    for (int index = 0; index < 10; index++) if (user_spawn("/etc/xdg/mimeapps.list", 0) >= 0) status++;
    check("programs that are not ELF files are refused", status == 0);

    check_no_leak(total, blocks);
}

/* Waits for a message, so that it stays until the parent lets it go. */
static int role_wait(void) {
    piux_ipc_msg_t message;
    while (user_ipc_recv(&message) != 0) { }
    return 0;
}

static void test_limit(void) {
    static int pids[4096];
    int total = total_kb(), blocks = kernel_blocks();
    int started = 0, good = 0, status;
    piux_ipc_msg_t message;
    out("limit: processes until the kernel refuses\n");
    while (started < 4096 && (pids[started] = spawn_role("@wait", 0, 0)) > 0) started++;
    check_value("more than the 32 of the old table", started > 32, started);
    out("  free KiB at that point: ");
    out_number(free_kb());
    out("\n");
    u_memset(&message, 0, sizeof(message));
    message.magic = PIUX_IPC_MAGIC;
    message.version = PIUX_IPC_VERSION;
    for (int index = 0; index < started; index++) user_ipc_send(pids[index], &message);
    for (int index = 0; index < started; index++)
        if (user_wait(-1, &status) > 0 && status == 0) good++;
    check_value("each of them got its message and ended", good == started, good);
    check_no_leak(total, blocks);
    check("and programs start again", spawn_role("@exit", 0, 0) > 0 && collect(1) == 1);
}

/* Started from the Terminal, the output of all the children goes through the
   4 KiB buffer of one job: several writers find it full at the same time. */
static int role_talk(int number) {
    char line[64];
    for (int index = 0; index < 64; index++) line[index] = (char)('0' + number);
    line[63] = '\n';
    for (int index = 0; index < 200; index++) if (user_write(line, 64) != 64) return 1;
    return 0;
}

static void test_output(void) {
    int children = 0, good;
    out("output: 6 processes write 12800 bytes each into the same job\n");
    for (int index = 0; index < 6; index++) if (spawn_role("@talk", index, 0) > 0) children++;
    good = collect(children);
    check_value("every writer got to the end", children == 6 && good == 6, good);
}

/* ---- entry ---------------------------------------------------------------- */

static int starts_with(const char *text, const char *word) {
    while (*word) if (*text++ != *word++) return 0;
    return *text == '\0' || *text == ' ';
}

static int run_role(const char *arguments) {
    const char *cursor = arguments;
    uint32_t features = cpu_features();
    int first, second;
    while (*cursor && *cursor != ' ') cursor++;
    first = parse_number(&cursor);
    second = parse_number(&cursor);
    if (starts_with(arguments, "@exit")) return first;
    if (starts_with(arguments, "@regs")) return role_registers(first, second);
    if (starts_with(arguments, "@sse")) return role_fxsave(first, second, 1);
    if (starts_with(arguments, "@fxsr")) return role_fxsave(first, second, 0);
    if (starts_with(arguments, "@x87")) return role_x87(first, second);
    if (starts_with(arguments, "@fresh")) return role_fresh((int)features);
    if (starts_with(arguments, "@heap")) return role_heap(first, second);
    if (starts_with(arguments, "@hog")) return role_hog(first);
    if (starts_with(arguments, "@sleep")) return role_sleep(first, second);
    if (starts_with(arguments, "@sleepmsg")) return role_sleep_message(first);
    if (starts_with(arguments, "@orphan")) return spawn_role("@sleep", first, 0);
    if (starts_with(arguments, "@args")) return role_args(arguments, first);
    if (starts_with(arguments, "@env")) return role_environment();
    if (starts_with(arguments, "@wait")) return role_wait();
    if (starts_with(arguments, "@send")) return role_send(first, second);
    if (starts_with(arguments, "@open")) return role_open(first);
    if (starts_with(arguments, "@strangers")) return role_strangers();
    if (starts_with(arguments, "@manyfiles")) return role_many_files(first);
    if (starts_with(arguments, "@longcalls")) return role_long_calls(first, second);
    if (starts_with(arguments, "@spin")) return role_spin(first, second);
    if (starts_with(arguments, "@talk")) return role_talk(first);
    if (starts_with(arguments, "@fault")) return role_fault(first);
    return 99;
}

static int selected(const char *arguments, const char *group) {
    while (*arguments == ' ') arguments++;
    /* fpu covers fpu87, limit takes long with much memory, output is noisy. */
    if (!*arguments) return u_strcmp(group, "fpu87") != 0 && u_strcmp(group, "limit") != 0 &&
                            u_strcmp(group, "output") != 0;
    while (*arguments) {
        if (starts_with(arguments, group)) return 1;
        while (*arguments && *arguments != ' ') arguments++;
        while (*arguments == ' ') arguments++;
    }
    return 0;
}

static char arguments[4096];

static void __attribute__((noreturn, used)) process_test_main(void) {
    user_getargs(arguments, sizeof(arguments));
    if (arguments[0] == '@') user_exit(run_role(arguments));
    if (selected(arguments, "spawn")) {
        test_spawn();
        test_receive();
    }
    if (selected(arguments, "regs")) test_registers();
    if (selected(arguments, "fpu")) test_fpu(0);
    if (selected(arguments, "fpu87")) test_fpu(1);
    if (selected(arguments, "brk")) test_brk();
    if (selected(arguments, "oom")) test_oom();
    if (selected(arguments, "sleep")) test_sleep();
    if (selected(arguments, "timer")) test_timer();
    if (selected(arguments, "args")) test_arguments();
    if (selected(arguments, "fd")) test_fd();
    if (selected(arguments, "files")) test_files();
    if (selected(arguments, "fault")) test_fault();
    if (selected(arguments, "stress")) test_stress(100);
    if (selected(arguments, "limit")) test_limit();
    if (selected(arguments, "output")) test_output();
    out("process-test: ");
    out_number(checks - failures);
    out("/");
    out_number(checks);
    out(" checks passed\n");
    save_report();
    user_exit(failures);
}

/* Takes the FPU state before any other code runs, if there is an FPU. */
static void __attribute__((used)) capture_entry_state(void) {
    uint32_t features = cpu_features();
    if (HAS_FXSR(features)) asm volatile ("fxsave %0" : "=m"(entry_state));
    else if (HAS_FPU(features)) asm volatile ("fnsave %0; frstor %0" : "+m"(entry_state));
}

asm (".globl _start\n"
     "_start:\n\t"
     "call capture_entry_state\n\t"
     "call process_test_main\n");
