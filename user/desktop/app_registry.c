#include "app_registry.h"
#include "../apps/systeminfo/systeminfo.h"
#include "../apps/terminal/terminal.h"
#include "../apps/about/about.h"
#include "../apps/filemanager/filemanager.h"
#include "../apps/notepad/notepad.h"
#include "../apps/wallpaper/wallpaper.h"
#include "../apps/imageviewer/imageviewer.h"

static const app_definition_t *const applications[] = {
    &terminal_application,
    &systeminfo_application,
    &about_application,
    &filemanager_application,
    &notepad_application,
    &wallpaper_application,
    &imageviewer_application
};

const app_definition_t *app_registry_find(const char *identifier) {
    if (!identifier) return 0;
    for (unsigned int index = 0; index < sizeof(applications) / sizeof(applications[0]); index++) {
        const app_definition_t *application = applications[index];
        int character = 0;
        while (application->identifier[character] &&
               identifier[character] == application->identifier[character]) character++;
        if (identifier[character] == application->identifier[character]) return application;
    }
    return 0;
}
