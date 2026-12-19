#ifndef DSK_APP_REVIEW_H
#define DSK_APP_REVIEW_H

#include "core/buf.h"
#include "core/str.h"

/* Read-only code review scaffolding for a background task. */
const char *review_system_prompt(void);
const char *const *review_tools(size_t *n);

/* Maximum diff size to send for a model with this context window (0 if unknown). */
size_t review_diff_limit(long context_window);

/* Build the reviewer prompt for a diff of changes since `base`. */
void review_build_prompt(const char *base, str diff, buf *out);

/* Run `git diff <base>...HEAD` in `cwd`, capturing the patch and any error text.
   The diff is truncated to `max_bytes` (0 for the default cap) with a notice. */
bool review_collect_diff(const char *cwd, const char *base, size_t max_bytes, buf *diff, buf *err);

#endif
