/*
 * heap_test.c: malloc, free, realloc, sbrk and sleep, compiled by cc on Piux.
 * Every allocated block is filled with its own pattern and checked before it is
 * freed, so overlapping blocks are found. Prints one line per check; the exit
 * status is the number of failures.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SLOTS 200

char *slot_data[SLOTS];
int slot_size[SLOTS];
int seed = 12345;
int failures;

int next_random(int limit) {
    seed = seed * 1103515245 + 12345;
    return ((seed >> 16) & 0x7FFF) % limit;
}

void check(char *name, int passed) {
    if (passed) {
        printf("PASS  %s\n", name);
    } else {
        printf("FAIL  %s\n", name);
        failures = failures + 1;
    }
}

void fill(char *p, int n, int value) {
    int i;
    for (i = 0; i < n; i++) {
        p[i] = value;
    }
}

int holds(char *p, int n, int value) {
    int i;
    for (i = 0; i < n; i++) {
        if (p[i] != value) {
            return 0;
        }
    }
    return 1;
}

int main() {
    int i;
    int s;
    int ok;
    int sum;
    char *start;
    char *a;
    char *b;
    char *c;

    start = sbrk(0);
    a = sbrk(4096);
    check("sbrk returns the previous end", a == start && sbrk(0) == start + 4096);
    check("new memory is zero", holds(a, 4096, 0));
    check("sbrk shrinks", sbrk(0 - 4096) == start + 4096 && sbrk(0) == start);
    check("brk refuses an address in the stack", brk(0x83FF8000) == 0 - 1 && sbrk(0) == start);
    check("sbrk refuses more than the address space", sbrk(0x10000000) == 0 - 1);

    a = malloc(100);
    b = malloc(100);
    c = malloc(100);
    check("blocks are distinct and aligned", a != 0 && b >= a + 100 && c >= b + 100 && (b & 7) == 0);
    free(b);
    check("a freed block is used again", malloc(90) == b);
    free(a);
    free(b);
    free(c);
    check("neighbours merge", malloc(300) == a);
    free(a);
    check("malloc refuses impossible sizes", malloc(0) == 0 && malloc(0 - 5) == 0 && malloc(0x7F000000) == 0);

    /* More than the 1 MiB that the library used to reserve. */
    a = malloc(6000000);
    check("a block of 6 MB", a != 0);
    fill(a, 6000000, 77);
    check("all of it is usable", holds(a, 6000000, 77));
    free(a);
    check("and goes back to the kernel", sbrk(0) < start + 300000);

    a = malloc(50);
    fill(a, 50, 9);
    a = realloc(a, 50000);
    check("realloc keeps the content", a != 0 && holds(a, 50, 9));
    free(a);
    a = calloc(1000, 4);
    check("calloc clears", a != 0 && holds(a, 4000, 0));
    free(a);

    ok = 1;
    for (i = 0; i < 20000; i++) {
        s = next_random(SLOTS);
        if (slot_data[s] != 0) {
            if (!holds(slot_data[s], slot_size[s], s & 127)) {
                ok = 0;
            }
            free(slot_data[s]);
            slot_data[s] = 0;
        } else {
            slot_size[s] = 1 + next_random(2000);
            slot_data[s] = malloc(slot_size[s]);
            if (slot_data[s] == 0) {
                ok = 0;
            } else {
                fill(slot_data[s], slot_size[s], s & 127);
            }
        }
    }
    check("20000 random operations", ok);
    for (s = 0; s < SLOTS; s++) {
        free(slot_data[s]);
    }
    /* The last block may have gone back to the kernel as well. */
    check("everything merges back", free_list == 0 || free_list[1] == 0);

    sum = 0;
    for (i = 0; i < 300; i++) {
        a = alloc(10000);
        fill(a, 10000, i & 127);
        sum = sum + holds(a, 10000, i & 127);
    }
    check("alloc gives 3 MB", sum == 300);

    check("sleep and usleep return 0", sleep(1) == 0 && usleep(1500) == 0);
    printf("heap_test: %d failures\n", failures);
    return failures;
}
