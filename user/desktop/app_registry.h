#ifndef PIUX_APP_REGISTRY_H
#define PIUX_APP_REGISTRY_H

#include "../apps/app.h"

/* Built-in windows, looked up by the identifier used in X-Piux-Builtin=. */
const app_definition_t *app_registry_find(const char *identifier);

#endif
