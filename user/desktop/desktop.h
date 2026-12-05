#ifndef PIUX_DESKTOP_H
#define PIUX_DESKTOP_H

#include "../apps/app.h"

#define DESKTOP_MAX_WINDOWS 4

#define DESKTOP_BORDER      2
#define DESKTOP_TITLEBAR_H  26

typedef struct {
    int open;
    int minimized;
    int x;
    int y;
    int width;
    int height;
    const app_definition_t *application;
    app_context_t context;
} desktop_window_t;

int desktop_run(void);

/* Opens path in the built-in window of application (see desktop.c). Returns
   0 when the window shows the file, -1 otherwise. */
int desktop_open_builtin(const app_definition_t *application, const char *path);

#endif
