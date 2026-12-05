#ifndef PIUX_TERMINAL_APP_H
#define PIUX_TERMINAL_APP_H

#include "../app.h"

extern const app_definition_t terminal_application;

/* Types a command line into the open terminal and runs it. Fails (-1) when
   no terminal is open or a background job is still running. */
int terminal_run_command(const char *command);

#endif
