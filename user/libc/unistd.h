/*
 * unistd.h: heap and time for Piux programs, in the C subset that cc
 * understands.
 */

#include "piux.h"

/* Sets the end of the heap. Returns 0, or -1 if the kernel refuses. */
int brk(char *end) {
    if (sys_brk(end) == end) {
        return 0;
    }
    return 0 - 1;
}

/* Moves the end of the heap by n bytes and returns the previous end. On failure
   it returns the address -1, not 0. sbrk(0) returns the current end. */
char *sbrk(int n) {
    char *old = heap_grow(n);
    if (old == 0) {
        return 0 - 1;
    }
    return old;
}

/* Sleeps for at least this many seconds. Returns the seconds left, 0 normally. */
int sleep(int seconds) {
    int left;
    while (seconds > 1000000) {
        left = sys_sleep(1000000000);
        if (left != 0) {
            return seconds - 1000000 + (left + 999) / 1000;
        }
        seconds = seconds - 1000000;
    }
    if (seconds <= 0) {
        return 0;
    }
    return (sys_sleep(seconds * 1000) + 999) / 1000;
}

/* Sleeps for at least this many microseconds, rounded up to a millisecond. */
int usleep(int microseconds) {
    if (microseconds < 0) {
        return 0 - 1;
    }
    if (sys_sleep(microseconds / 1000 + (microseconds % 1000 != 0)) != 0) {
        return 0 - 1;
    }
    return 0;
}
