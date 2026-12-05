#ifndef PIUX_PATHS_H
#define PIUX_PATHS_H

/*
 * Filesystem locations used by Piux, laid out after the XDG Base Directory
 * Specification (https://specifications.freedesktop.org/basedir-spec/).
 *
 *   System-wide configuration   /etc/xdg/piux/        (XDG_CONFIG_DIRS, default /etc/xdg)
 *   System state and accounts   /var/lib/piux/        (no XDG equivalent: FHS /var/lib)
 *   Per-user files              $XDG_*_HOME/piux/     (resolved at run time, see xdg.h)
 *   Per-user runtime files      $XDG_RUNTIME_DIR      (/run/user/<uid>)
 *
 * This header is the single source of truth: the kernel, modules, init,
 * installer and userspace tools all include it instead of hardcoding paths.
 * Keep it free of code so userspace can include it too.
 */

#define PIUX_XDG_CONFIG_DIR        "/etc/xdg"
#define PIUX_SYSTEM_CONFIG_DIR     "/etc/xdg/piux"
#define PIUX_SYSTEM_STATE_DIR      "/var/lib/piux"
#define PIUX_RUNTIME_BASE_DIR      "/run/user"

/* System-wide configuration, read at boot before anybody logs in. */
#define PIUX_PATH_KEYBOARD_CONF    "/etc/xdg/piux/keyboard.conf"
#define PIUX_PATH_SYSTEM_CONF      "/etc/xdg/piux/system.conf"
#define PIUX_PATH_DISK_CONF        "/etc/xdg/piux/disk.conf"
#define PIUX_PATH_SUDOERS          "/etc/xdg/piux/sudoers"
#define PIUX_PATH_INIT_CONF        "/etc/xdg/piux/init.conf"
#define PIUX_PATH_DISPLAY          "/etc/xdg/piux/display"
#define PIUX_PATH_DISPLAY_NEW      "/etc/xdg/piux/display.new"

/* System state: accounts and installation markers. */
#define PIUX_PATH_PASSWD           "/var/lib/piux/passwd"
#define PIUX_PATH_USERS            "/var/lib/piux/users"
#define PIUX_PATH_SUDO_USER        "/var/lib/piux/sudo-user"
#define PIUX_PATH_INSTALLED        "/var/lib/piux/installed"
#define PIUX_PATH_FIRST_BOOT       "/var/lib/piux/first-boot"

/* Installed add-on packages (FHS 3.0, section 3.13): /opt/<pkg>/bin/<pkg>. */
#define PIUX_PACKAGE_DIR           "/opt"

/* Per-user locations, relative to the matching XDG variable. */
#define PIUX_USER_KEYBOARD_CONF    "piux/keyboard.conf"
#define PIUX_USER_HTTP_CACHE       "piux/http_fetch.txt"

#endif
