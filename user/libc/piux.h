/*
 * piux.h: the C library of Piux user programs.
 *
 * It is written in the C subset that cc understands (int, char, pointers,
 * arrays, functions, if/while/for/return, #include and numeric #define), so
 * the same file is used by the host build of cc and by cc itself on Piux.
 * Include it once; a second #include of the same file is ignored.
 *
 * __syscall(n, a, b, c) is an intrinsic of cc (int 0x80 with the Piux syscall
 * number in EAX and the arguments in EBX, ECX, EDX). In the host build of the
 * tools it is provided by user/libc/start.S.
 */

#define SYS_READ 0
#define SYS_WRITE 1
#define SYS_OPEN 2
#define SYS_CLOSE 3
#define SYS_EXIT 8
#define SYS_GETARGS 27
#define SYS_UNLINK 35

#define PX_READ 1
#define PX_WRITE 2
#define PX_CREATE 4

#define HEAP_SIZE 1048576

/* Prototype for gcc; cc treats __syscall as an intrinsic and ignores it. */
int __syscall();

char heap_area[HEAP_SIZE];
int heap_used;

int sys_read(int fd, char *buf, int count) {
    return __syscall(SYS_READ, fd, buf, count);
}

int sys_write(int fd, char *buf, int count) {
    return __syscall(SYS_WRITE, fd, buf, count);
}

int sys_open(char *path, int flags) {
    return __syscall(SYS_OPEN, path, flags, 0);
}

int sys_close(int fd) {
    return __syscall(SYS_CLOSE, fd, 0, 0);
}

int sys_unlink(char *path) {
    return __syscall(SYS_UNLINK, path, 0, 0);
}

/* The kernel writes up to 128 bytes; buf must be at least that large. */
int sys_getargs(char *buf) {
    return __syscall(SYS_GETARGS, buf, 0, 0);
}

void sys_exit(int status) {
    __syscall(SYS_EXIT, status, 0, 0);
}

int str_len(char *s) {
    int n = 0;
    while (s[n]) {
        n = n + 1;
    }
    return n;
}

int str_eq(char *a, char *b) {
    int i = 0;
    while (a[i] && a[i] == b[i]) {
        i = i + 1;
    }
    return a[i] == b[i];
}

int str_copy(char *dst, char *src) {
    int i = 0;
    while (src[i]) {
        dst[i] = src[i];
        i = i + 1;
    }
    dst[i] = 0;
    return i;
}

void mem_copy(char *dst, char *src, int n) {
    int i = 0;
    while (i < n) {
        dst[i] = src[i];
        i = i + 1;
    }
}

void mem_zero(char *dst, int n) {
    int i = 0;
    while (i < n) {
        dst[i] = 0;
        i = i + 1;
    }
}

/* Writes all n bytes or returns -1. */
int write_all(int fd, char *buf, int n) {
    int done = 0;
    int r;
    while (done < n) {
        r = sys_write(fd, buf + done, n - done);
        if (r <= 0) {
            return -1;
        }
        done = done + r;
    }
    return done;
}

void put_str(int fd, char *s) {
    write_all(fd, s, str_len(s));
}

void put_char(int fd, int c) {
    char one[1];
    one[0] = c;
    write_all(fd, one, 1);
}

void put_int(int fd, int v) {
    char digits[16];
    int i = 16;
    int d;
    int negative = v < 0;
    if (v == 0) {
        i = i - 1;
        digits[i] = '0';
    }
    while (v != 0) {
        d = v % 10;
        if (d < 0) {
            d = 0 - d;
        }
        i = i - 1;
        digits[i] = '0' + d;
        v = v / 10;
    }
    if (negative) {
        i = i - 1;
        digits[i] = '-';
    }
    write_all(fd, digits + i, 16 - i);
}

/* Lowercase hexadecimal, without leading zeros. */
void put_hex(int fd, int v) {
    char buf[8];
    int n = 0;
    int i;
    if (v == 0) {
        put_char(fd, '0');
        return;
    }
    while (v != 0) {
        buf[n] = "0123456789abcdef"[v & 15];
        n = n + 1;
        v = (v >> 4) & 0x0FFFFFFF;
    }
    for (i = n - 1; i >= 0; i = i - 1) {
        put_char(fd, buf[i]);
    }
}

/* Formats fmt to fd. The arguments are read from ap, one 4-byte slot each:
   %d decimal, %x hexadecimal, %s string, %c character, %% a percent sign. */
int vformat(int fd, char *fmt, int *ap) {
    int i = 0;
    int c;
    while (fmt[i]) {
        if (fmt[i] == '%') {
            i = i + 1;
            c = fmt[i];
            if (c == 0) {
                break;
            }
            if (c == 'd') {
                put_int(fd, *ap);
                ap = ap + 1;
            } else if (c == 'x') {
                put_hex(fd, *ap);
                ap = ap + 1;
            } else if (c == 's') {
                put_str(fd, *ap);
                ap = ap + 1;
            } else if (c == 'c') {
                put_char(fd, *ap);
                ap = ap + 1;
            } else if (c == '%') {
                put_char(fd, '%');
            } else {
                put_char(fd, '%');
                put_char(fd, c);
            }
        } else {
            put_char(fd, fmt[i]);
        }
        i = i + 1;
    }
    return 0;
}

/* Bump allocator over heap_area. Memory is never freed. */
char *alloc(int n) {
    char *p;
    n = (n + 3) / 4 * 4;
    if (heap_used + n > HEAP_SIZE) {
        put_str(2, "out of memory\n");
        sys_exit(1);
    }
    p = heap_area + heap_used;
    heap_used = heap_used + n;
    return p;
}

/* Reads the whole file into buf (at most max bytes). Returns the length or -1. */
int read_file(char *path, char *buf, int max) {
    int fd;
    int total = 0;
    int n;
    fd = sys_open(path, PX_READ);
    if (fd < 0) {
        return -1;
    }
    while (total < max) {
        n = sys_read(fd, buf + total, max - total);
        if (n <= 0) {
            break;
        }
        total = total + n;
    }
    sys_close(fd);
    return total;
}

/* Replaces the file at path with n bytes. Returns 0 or -1. */
int write_file(char *path, char *buf, int n) {
    int fd;
    int result;
    sys_unlink(path);
    fd = sys_open(path, PX_WRITE + PX_CREATE);
    if (fd < 0) {
        return -1;
    }
    result = write_all(fd, buf, n);
    sys_close(fd);
    if (result != n) {
        return -1;
    }
    return 0;
}
