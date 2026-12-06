#include <stdio.h>

enum Color { RED, GREEN = 5, BLUE };

int counter = 10;
char letter = 'z';
int table[4] = {1, 2, 3, 4};
char greeting[] = "hi";
char *words[] = {"one", "two"};
int zero_var;

int pick(int x) {
    switch (x) {
    case 1:
        return 100;
    case RED:
        return 200;
    case BLUE:
        return 300;
    default:
        return 400;
    }
}

int main() {
    int i = 0;
    int j;
    int k = 5;
    int *p;
    printf("%d %d %d\n", RED, GREEN, BLUE);
    printf("%d %c %d\n", counter, letter, table[2]);
    printf("%s %s\n", greeting, words[1]);
    printf("%d %d\n", sizeof(int), sizeof(greeting));
    printf("%d %d\n", sizeof(table), zero_var);
    i++;
    ++i;
    i += 10;
    i *= 2;
    printf("%d\n", i);
    j = i--;
    printf("%d %d\n", j, i);
    printf("%d %d\n", k > 3 ? 1 : 2, k > 9 ? 1 : 2);
    do {
        k = k - 1;
    } while (k > 2);
    printf("%d\n", k);
    printf("%d %d %d %d\n", pick(1), pick(RED), pick(BLUE), pick(7));
    switch (3) {
    case 1:
        printf("no\n");
        break;
    default:
        printf("default ok\n");
    }
    p = table;
    p += 1;
    printf("%d\n", *p);
    for (i = 0; i < 10; i++) {
        if (i == 3) {
            break;
        }
    }
    printf("%d\n", i);
    i = 5;
    i <<= 2;
    i >>= 1;
    printf("%d\n", i);
    return 0;
}
