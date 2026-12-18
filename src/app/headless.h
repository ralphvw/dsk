#ifndef DSK_APP_HEADLESS_H
#define DSK_APP_HEADLESS_H

#include "app/config.h"

/*
 * One-shot mode for scripts: send `prompt` (or stdin when it is "-"), stream
 * the answer to stdout. `verbose` adds the chain of thought and a usage line
 * on stderr. Returns a process exit code.
 */
int headless_run(const dsk_config *cfg, const char *prompt, bool verbose);

#endif
