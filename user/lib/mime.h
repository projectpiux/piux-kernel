#ifndef PIUX_MIME_H
#define PIUX_MIME_H

/*
 * Default applications, from the XDG mimeapps.list files (see docs/XDG.md):
 *   $XDG_CONFIG_HOME/mimeapps.list   (user, read first)
 *   /etc/xdg/mimeapps.list           (system)
 * Only the [Default Applications] section is read. The value is a desktop file
 * ID such as "filemanager.desktop"; the first one listed is returned.
 */

/* Copies the desktop file ID that handles mime_type into out. Returns 0 when
   one is set, -1 when none is (or the files cannot be read). */
int mime_default_application(const char *mime_type, char *out, int capacity);

#endif
