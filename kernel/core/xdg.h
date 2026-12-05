#ifndef PIUX_XDG_H
#define PIUX_XDG_H

#include <stdint.h>

/*
 * XDG Base Directory resolution for Piux.
 *
 * A per-user location is looked up in the current process environment first.
 * When the variable is unset, empty or not an absolute path, the specification
 * default under the user's home directory is used instead (for example
 * $HOME/.cache for XDG_CACHE_HOME).
 */

/* Writes the resolved path of relative (for example "piux/http_fetch.txt")
   under the XDG variable, or under home_suffix when the variable is unusable.
   Returns the length of out, or -1. */
int xdg_resolve(const char *variable, const char *home_suffix, const char *relative,
                char *out, uint32_t capacity);

/* Creates every missing directory of path, like mkdir -p. Returns 0 or -1. */
int xdg_mkdir_p(const char *path);

/* Creates the directories that hold path (the file itself is not touched). */
int xdg_mkdir_parent(const char *path);

/* Publishes the logged-in user's environment (HOME, USER, XDG_* and
   XDG_RUNTIME_DIR) into the idle process, so every program spawned afterwards
   inherits it. Call after authentication, or with no user for the boot shell. */
void xdg_session_begin(void);

#endif
