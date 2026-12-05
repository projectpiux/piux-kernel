#ifndef PIUX_PACKAGE_NAMES_H
#define PIUX_PACKAGE_NAMES_H

/*
 * Package name rules shared by pix (install, remove) and the kernel's
 * migration of the legacy /pkgs store. Keep this the only definition.
 *
 * A package lives in /opt/<name>/ (FHS 3.0, section 3.13). FHS reserves the
 * top-level names bin, doc, include, info, lib and man under /opt, so a
 * package may not use them: /opt/info would collide with the reserved
 * directory.
 */

#define PIUX_PACKAGE_NAME_MAX 48

static inline int piux_package_name_valid(const char *name) {
    static const char *const reserved[] = { "bin", "doc", "include", "info", "lib", "man" };
    int length = 0;
    if (!name) return 0;
    for (int index = 0; name[index]; index++) {
        char character = name[index];
        length++;
        if (length > PIUX_PACKAGE_NAME_MAX) return 0;
        if (!((character >= 'a' && character <= 'z') ||
              (character >= 'A' && character <= 'Z') ||
              (character >= '0' && character <= '9') || character == '-' || character == '_')) return 0;
    }
    if (length == 0) return 0;
    for (unsigned int item = 0; item < sizeof(reserved) / sizeof(reserved[0]); item++) {
        int index = 0;
        while (reserved[item][index] && name[index] == reserved[item][index]) index++;
        if (!reserved[item][index] && !name[index]) return 0;
    }
    return 1;
}

#endif
