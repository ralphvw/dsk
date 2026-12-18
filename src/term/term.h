#ifndef FATHOM_TERM_TERM_H
#define FATHOM_TERM_TERM_H

#include "core/common.h"

typedef struct {
    int cols, rows;
} term_size;

typedef struct {
    bool truecolor;
} term_caps;

/*
 * Take over the terminal: raw mode, alternate screen, bracketed paste and the
 * kitty keyboard protocol (ignored by terminals that lack it). Returns false if
 * stdin/stdout is not a tty. The terminal is restored at exit and on crashes.
 */
bool term_open(void);
/* Restore the terminal. Idempotent and async-signal-safe. */
void term_close(void);
/* Hand the terminal back to the shell for Ctrl+Z, then take it again on resume. */
void term_suspend(void);

term_size term_get_size(void);
const term_caps *term_get_caps(void);
int term_input_fd(void);
void term_write(const char *s, size_t n);

#endif
