#include "piux.h"

int square(int x) {
    return x * x;
}

int sum_to(int n) {
    int i;
    int total = 0;
    for (i = 1; i <= n; i = i + 1) {
        total = total + i;
    }
    return total;
}

int main() {
    char name[16];
    char *text = "cc works";
    int i;
    str_copy(name, text);
    put_str(1, name);
    put_str(1, "\n");
    put_int(1, square(7));
    put_str(1, "\n");
    put_int(1, sum_to(10));
    put_str(1, "\n");
    i = 0;
    while (i < 3) {
        if (i == 1) {
            put_str(1, "one\n");
        } else {
            put_str(1, "not one\n");
        }
        i = i + 1;
    }
    for (i = 0;; i = i + 1) {
        if (i == 4) {
            break;
        }
    }
    put_int(1, i);
    put_str(1, "\n");
    return 0;
}
