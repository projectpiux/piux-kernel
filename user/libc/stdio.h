/*
 * stdio.h: the standard input/output of Piux programs, in the C subset that
 * cc understands. printf takes variable arguments (cc supports ... and
 * __va_start()); see docs/CC.md for the conversions it accepts.
 */

#include "piux.h"

int putchar(int c) {
    put_char(1, c);
    return c;
}

int puts(char *s) {
    put_str(1, s);
    put_char(1, '\n');
    return 0;
}

int printf(char *fmt, ...) {
    int *ap = __va_start();
    return vformat(1, fmt, ap);
}
