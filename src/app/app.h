#ifndef FATHOM_APP_APP_H
#define FATHOM_APP_APP_H

#include "core/common.h"

typedef struct {
    bool debug_keys; /* show decoded key events instead of the chat */
} app_options;

/* Run the interactive UI until the user quits. Returns a process exit code. */
int app_run(const app_options *opts);

#endif
