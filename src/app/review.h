#ifndef DSK_APP_REVIEW_H
#define DSK_APP_REVIEW_H

#include "core/buf.h"
#include "core/str.h"

/* Read-only code review scaffolding for a background task. */
const char *review_system_prompt(void);
const char *const *review_tools(size_t *n);

/* Build the reviewer prompt for a diff of changes since `base`. */
void review_build_prompt(const char *base, str diff, buf *out);

/* Run `git diff <base>...HEAD` in `cwd`, capturing the patch and any error text. */
bool review_collect_diff(const char *cwd, const char *base, buf *diff, buf *err);

#endif
