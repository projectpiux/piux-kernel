#ifndef PIUX_DESKTOP_WALLPAPER_H
#define PIUX_DESKTOP_WALLPAPER_H

#include <stdint.h>

#define WALLPAPER_PATH_SIZE 128

/*
 * The desktop background. Images are binary PPM files (P6, 8 bits per channel)
 * generated at build time from the PNG files (see the Makefile), because Piux
 * has no PNG decoder. The image covers the screen: the longer side is cropped
 * and the rest is scaled with nearest-neighbour sampling.
 */

/* Loads path as the background. An empty path removes it (gradient). On failure
   the background is removed and -1 is returned. */
int wallpaper_load(const char *path);

/* Loads path; when that fails the previous background is loaded again. Returns
   0 or -1. */
int wallpaper_change(const char *path);

/* Path of the loaded background, or "" when the gradient is drawn. */
const char *wallpaper_path(void);

/* Draws the background in a screen rectangle. Returns 0 when it was drawn and
   -1 when no background is loaded (the caller draws the gradient). */
int wallpaper_draw(int x, int y, int width, int height);

/* Reads $XDG_CONFIG_HOME/piux/wallpaper.conf (or $HOME/.config) and loads the
   background it names. Missing or "none" means the gradient. */
void wallpaper_load_config(void);

/* Writes the choice ("" for the gradient) to the configuration file. Returns 0
   or -1. */
int wallpaper_save_config(const char *path);

#endif
