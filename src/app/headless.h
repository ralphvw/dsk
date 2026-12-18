#ifndef DSK_APP_HEADLESS_H
#define DSK_APP_HEADLESS_H

#include "app/config.h"
#include "app/resume.h"

typedef struct {
    bool verbose; /* the chain of thought and token usage on stderr */
    bool yes;     /* approve every tool call; otherwise those that need asking are refused */
    resume_options resume;
} headless_options;

/*
 * One-shot mode for scripts: send `prompt` (or stdin when it is "-") and work
 * until the model answers, streaming the answer to stdout and tool activity to
 * stderr. Returns a process exit code.
 */
int headless_run(const dsk_config *cfg, const char *prompt, const headless_options *opts);

#endif
