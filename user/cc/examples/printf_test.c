#include <stdio.h>

int sum(int count, ...) {
    int *ap = __va_start();
    int total = 0;
    int i;
    for (i = 0; i < count; i = i + 1) {
        total = total + *ap;
        ap = ap + 1;
    }
    return total;
}

int main() {
    printf("%d %s %x %c %%\n", 42, "hi", 255, 'A');
    printf("sum of 1 2 3 4 = %d\n", sum(4, 1, 2, 3, 4));
    printf("%d\n", 0 - 7);
    return 0;
}
