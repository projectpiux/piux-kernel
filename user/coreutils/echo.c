#include "common.h"

#define ECHO_MAX_TOKENS 16
#define ECHO_TOKEN_SIZE 256

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Splits the argument on blanks; quotes group words and \n is an escape. */
static int tokenize(const char *input, char tokens[][ECHO_TOKEN_SIZE], int max_tokens) {
    int count = 0;
    const char *p = input;

    while (*p && count < max_tokens) {
        while (is_space(*p)) p++;
        if (!*p) break;

        char quote = 0;
        if (*p == '"' || *p == '\'') {
            quote = *p;
            p++;
        }

        char *out = tokens[count];
        while (*p) {
            if (quote) {
                if (*p == quote) {
                    p++;
                    break;
                }
            } else if (is_space(*p)) {
                break;
            }
            if (*p == '\\' && quote && p[1]) {
                p++;
                if (*p == 'n') {
                    *out++ = '\n';
                } else {
                    *out++ = *p;
                }
                p++;
                continue;
            }
            *out++ = *p++;
        }
        *out = '\0';
        count++;
    }
    return count;
}

void _start(void) {
    char args[COREUTILS_ARGS_SIZE];
    char tokens[ECHO_MAX_TOKENS][ECHO_TOKEN_SIZE];
    int count;

    get_arguments(args);
    count = tokenize(args, tokens, ECHO_MAX_TOKENS);
    for (int i = 0; i < count; i++) {
        put_text(tokens[i]);
        if (i + 1 < count) put_text(" ");
    }
    put_text("\n");
    user_exit(0);
}
