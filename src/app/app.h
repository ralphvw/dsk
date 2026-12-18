#ifndef DSK_APP_APP_H
#define DSK_APP_APP_H

#include "app/config.h"

typedef struct {
    bool debug_keys; /* show decoded key events instead of the chat */
    const dsk_config *config;
} app_options;

/* Run the interactive UI until the user quits. Returns a process exit code. */
int app_run(const app_options *opts);

#endif
