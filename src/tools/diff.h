#ifndef DSK_TOOLS_DIFF_H
#define DSK_TOOLS_DIFF_H

#include "core/buf.h"

/*
 * Line diff from `a` to `b`, appended to `out` as unified-diff hunks (no file
 * header lines) with `context` lines around each change. Counts the lines
 * added and removed. Identical inputs produce nothing.
 */
void diff_unified(str a, str b, int context, buf *out, int *added, int *removed);

#endif
