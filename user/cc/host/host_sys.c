/*
 * host_sys.c: test-only replacement of the Piux syscall gate, so that cc can
 * run on Linux (32-bit) and be tested without booting Piux. Piux syscall
 * numbers are translated to the Linux i386 ones. The argument string that
 * SYS_GETARGS returns is taken from the PIUX_ARGS environment variable.
 *
 * Build: gcc -m32 -std=gnu11 -fwrapv -fno-builtin -Wno-int-conversion \
 *            -iquote user/libc user/cc/cc.c user/cc/host/host_sys.c
 * (-iquote, not -I: user/libc has its own stdlib.h, and this file needs the one
 * of the host.)
 * Run:   PIUX_ARGS="hello.c -o hello" ./a.out
 *
 * The programs cc produces use the Piux syscall numbers directly, so they do
 * not run on Linux: their output is checked by reading the ELF file, and
 * their behaviour is checked on Piux under QEMU.
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PIUX_READ 0
#define PIUX_WRITE 1
#define PIUX_OPEN 2
#define PIUX_CLOSE 3
#define PIUX_EXIT 8
#define PIUX_GETARGS 27
#define PIUX_UNLINK 35
#define PIUX_BRK 38
#define PIUX_SLEEP 39

#define LINUX_READ 3
#define LINUX_WRITE 4
#define LINUX_OPEN 5
#define LINUX_CLOSE 6
#define LINUX_UNLINK 10
#define LINUX_EXIT 1

#define LINUX_O_WRONLY 01
#define LINUX_O_CREAT 0100
#define LINUX_O_TRUNC 01000
#define PIUX_WRITE_FLAG 2

/* The heap of the program: SYS_BRK moves heap_end inside this area. */
#define HOST_HEAP_SIZE (32 * 1024 * 1024)
static char host_heap[HOST_HEAP_SIZE] __attribute__((aligned(4096)));
static char *host_heap_end = host_heap;

static int raw_syscall(int number, int a, int b, int c) {
    int result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "b"(a), "c"(b), "d"(c)
                     : "memory");
    return result;
}

int __syscall(int n, int a, int b, int c) {
    if (n == PIUX_READ) return raw_syscall(LINUX_READ, a, b, c);
    if (n == PIUX_WRITE) return raw_syscall(LINUX_WRITE, a, b, c);
    if (n == PIUX_OPEN) {
        int flags = (b & PIUX_WRITE_FLAG) ?
            (LINUX_O_WRONLY | LINUX_O_CREAT | LINUX_O_TRUNC) : 0;
        return raw_syscall(LINUX_OPEN, a, flags, 0644);
    }
    if (n == PIUX_CLOSE) return raw_syscall(LINUX_CLOSE, a, 0, 0);
    if (n == PIUX_UNLINK) return raw_syscall(LINUX_UNLINK, a, 0, 0);
    if (n == PIUX_EXIT) {
        raw_syscall(LINUX_EXIT, a, 0, 0);
        return 0;
    }
    if (n == PIUX_GETARGS) {
        char *text = getenv("PIUX_ARGS");
        char *buffer = (char *)a;
        int capacity = b > 0 ? b : 128;
        memset(buffer, 0, (size_t)capacity);
        if (text) {
            strncpy(buffer, text, (size_t)capacity - 1);
        }
        return 0;
    }
    if (n == PIUX_BRK) {
        char *end = (char *)a;
        if (end >= host_heap && end <= host_heap + HOST_HEAP_SIZE) {
            if (end > host_heap_end) memset(host_heap_end, 0, (size_t)(end - host_heap_end));
            host_heap_end = end;
        }
        return (int)host_heap_end;
    }
    if (n == PIUX_SLEEP) {
        struct timespec time = { a / 1000, a % 1000 * 1000000L };
        nanosleep(&time, 0);
        return 0;
    }
    return -1;
}
