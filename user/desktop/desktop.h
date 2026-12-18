#ifndef PIUX_DESKTOP_H
#define PIUX_DESKTOP_H

#include "../apps/app.h"

/* Every built-in application has one window at most: there is room for all. */
#define DESKTOP_MAX_WINDOWS 8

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

/* Sets the background to the PNG file path ("" for the gradient), saves the
   choice in the user's configuration and redraws the desktop. Returns 0, or -1
   when the file cannot be loaded (the previous background stays). */
int desktop_set_wallpaper(const char *path);

/* Path of the background in use, "" when the gradient is drawn. */
const char *desktop_wallpaper_path(void);

#endif
