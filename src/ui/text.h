#ifndef FATHOM_UI_TEXT_H
#define FATHOM_UI_TEXT_H

#include "core/str.h"

typedef void (*text_line_fn)(str line, void *ud);

/*
 * Greedy word wrap to `width` columns. Breaks at spaces where possible, hard
 * breaks at '\n', and splits words longer than a line. Always emits at least
 * one line. Trailing spaces at a break are dropped.
 */
void text_wrap(str s, int width, text_line_fn fn, void *ud);

#endif
